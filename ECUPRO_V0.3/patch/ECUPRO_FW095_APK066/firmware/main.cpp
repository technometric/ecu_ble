#include <Arduino.h>
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <vector>
#include <algorithm>
#include <atomic>
#include <cstring>
#include "activation.h"
#include "ota_lab.h"

// R05-C3: same protocol as R05; board-specific pins from PlatformIO.
#if defined(CONFIG_IDF_TARGET_ESP32C3)
#ifndef KLINE_RX
#define KLINE_RX 4
#endif
#ifndef KLINE_TX
#define KLINE_TX 5
#endif
#else
#ifndef KLINE_RX
#define KLINE_RX 16
#endif
#ifndef KLINE_TX
#define KLINE_TX 17
#endif
#endif
#ifndef KLINE_BAUD
#define KLINE_BAUD 10400
#endif
static_assert(KLINE_RX != KLINE_TX, "K-line RX and TX must differ");
// Use a proper non-inverting automotive K-line transceiver, never direct 12 V.
HardwareSerial ecu(1);
NimBLECharacteristic *notifyChar = nullptr;
std::atomic<bool> linked{false}, stopOnUnsubscribe{false};
std::atomic<uint16_t> connHandle{0xffff}, negotiatedMtu{23};
QueueHandle_t commands;
QueueHandle_t otaPackets;
struct OtaPacket { uint16_t n; uint8_t data[244]; };
ota_lab::Transfer ota;
struct Command { char text[24]; };
std::atomic<bool> connected{false};
std::atomic<bool> restartAdvertising{false};
bool ready = false;
uint8_t pollTable = 0;
// Live only: start-to-start target periods. Actual intervals depend on ECU/BLE.
constexpr uint32_t PRIMARY_PERIOD = 100;
constexpr uint32_t O2_PERIOD = 300;
constexpr uint32_t SWITCH_PERIOD = 500;
constexpr uint32_t LIVE_NOTIFY_GAP = 10;
unsigned long tableDue[3] = {};
bool traceLive = false;
struct LiveStats {
    unsigned long started = 0, lastPrimary = 0;
    unsigned long lastGap = 0, maxGap = 0, lastRtt = 0;
    unsigned long primaryOK = 0, o2OK = 0, switchOK = 0, failed = 0;
    bool havePrimary = false;
} stats;
uint8_t primaryFailures = 0;
unsigned long healthDue = 0;
std::vector<uint8_t> supported;
bool ecmIdentified = false;
std::vector<uint8_t> currentEcmId;
unsigned long idDue = 0;
// ECUPRO uses one complete binary frame or ASCII status per notification.
// Do not use FlashPro's JSON line framing or split binary packets.
bool notifyPacket(const uint8_t* data, size_t len) {
    if(!connected.load() || !linked.load()) return false;
    const auto mtu=negotiatedMtu.load();
    if(mtu<3 || len>size_t(mtu-3)) {
        Serial.printf("[BLE TX MTU] len=%u mtu=%u\n", (unsigned)len, (unsigned)mtu);
        return false;
    }
    const auto h=connHandle.load();
    if(!notifyChar->notify(data,len,h)) {
        Serial.println("[BLE TX FAIL]"); return false;
    }
    return true;
}
void status(const String& s) {
    Serial.println(s);
    if(notifyPacket(reinterpret_cast<const uint8_t*>(s.c_str()),s.length())) delay(25);
}
// R05: wrap-safe comparisons on ESP32's 32-bit millis().
uint32_t periodFor(uint8_t t) {
    return t==0x20 ? O2_PERIOD : t==0xd1 ? SWITCH_PERIOD : PRIMARY_PERIOD;
}
// Oldest overdue deadline wins; primary wins ties. No catch-up burst.
int pickDue(uint32_t now, const unsigned long *deadlines, size_t count) {
    int best=-1; int32_t oldest=-1;
    for(size_t i=0;i<count;++i) {
        int32_t late=int32_t(now-uint32_t(deadlines[i]));
        if(late>=0 && (best<0 || late>oldest)) { best=int(i); oldest=late; }
    }
    return best;
}
void startLive(uint8_t t) {
    pollTable=t; primaryFailures=0;
    const unsigned long now=millis();
    tableDue[0]=now; tableDue[1]=now+120; tableDue[2]=now+240;
    stats=LiveStats{}; stats.started=now;
}
void reportLiveStats() {
    const unsigned long now=millis(), elapsed=now-stats.started;
    if(elapsed<2000) return;
    Serial.printf("R05 LIVE_STATS elapsed=%lu ms primary=%lu o2=%lu switch=%lu fail=%lu primary_hz=%.2f gap_last=%lu ms gap_max=%lu ms rtt_last=%lu ms\n",
        elapsed,stats.primaryOK,stats.o2OK,stats.switchOK,stats.failed,
        stats.primaryOK*1000.0/elapsed,stats.lastGap,stats.maxGap,stats.lastRtt);
    stats.started=now; stats.primaryOK=stats.o2OK=stats.switchOK=stats.failed=0; stats.maxGap=0;
}
const char *serviceId = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
const char *writeId = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";
const char *notifyId = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";

void enqueue(const char *s) {
    Command c{}; if (strlen(s) >= sizeof(c.text)) return;
    strncpy(c.text, s, sizeof(c.text)-1);
    xQueueSend(commands, &c, 0);
}
class RxCallbacks : public NimBLECharacteristicCallbacks {
    void onWrite(NimBLECharacteristic *ch, NimBLEConnInfo& c) override {
        if(!connected.load() || c.getConnHandle()!=connHandle.load()) return;
        auto v=ch->getValue();
        if(v.size() && uint8_t(v.data()[0])==ota_lab::magic) {
            if(v.size()>sizeof(OtaPacket::data))return;
            OtaPacket pkt{};pkt.n=v.size();memcpy(pkt.data,v.data(),pkt.n);
            xQueueSend(otaPackets,&pkt,0);return;
        }
        if(v.size()==0 || v.size()>=sizeof(Command::text)) return;
        Command cmd{};
        memcpy(cmd.text,v.data(),v.size());
        Serial.printf("BLE WRITE: %s\n",cmd.text);
        if(xQueueSend(commands,&cmd,0)!=pdTRUE) Serial.println("[BLE RX QUEUE FULL]");
    }
};
class TxCallbacks : public NimBLECharacteristicCallbacks {
    void onSubscribe(NimBLECharacteristic*, NimBLEConnInfo& c, uint16_t value) override {
        if(c.getConnHandle()!=connHandle.load()) return;
        connected=(value&1)!=0;
        Serial.printf("[BLE SUBSCRIBE] notify=%u\n", unsigned(connected.load()));
        if(!connected.load()) stopOnUnsubscribe=true;
    }
};
class ServerCallbacks : public NimBLEServerCallbacks {
    void onConnect(NimBLEServer* server, NimBLEConnInfo& c) override {
        if(linked.load()) { server->disconnect(c.getConnHandle()); return; }
        xQueueReset(commands); xQueueReset(otaPackets); connHandle=c.getConnHandle();
        negotiatedMtu=c.getMTU(); connected=false; linked=true;
        Serial.printf("[BLE CONNECT] handle=%u\n", unsigned(c.getConnHandle()));
    }
    void onMTUChange(uint16_t mtu, NimBLEConnInfo& c) override {
        if(c.getConnHandle()!=connHandle.load()) return;
        negotiatedMtu=mtu; Serial.printf("[BLE MTU] %u\n", unsigned(mtu));
    }
    void onDisconnect(NimBLEServer*, NimBLEConnInfo& c, int reason) override {
        if(c.getConnHandle()!=connHandle.load()) return;
        connected=false; linked=false; connHandle=0xffff; negotiatedMtu=23;
        restartAdvertising=true;
        Serial.printf("[BLE DISCONNECT] reason=%d\n", reason);
    }
};
void dump(const char *tag, const std::vector<uint8_t>& b) {
    Serial.print(tag); for (auto v:b) Serial.printf(" %02X",v); Serial.println();
}
uint8_t sum(const uint8_t *p,size_t n) {
    uint8_t s=0; for(size_t i=0;i<n;i++) s+=p[i]; return s;
}
// R05: recover a valid response even when the local echo is corrupted.
// Match response header, service, optional table ID, length and checksum.
std::vector<uint8_t> extractValidFrame(const std::vector<uint8_t>& raw,
                                      uint8_t header, uint8_t service,
                                      int tableId = -1) {
    for (size_t i=0; i+4<=raw.size(); ++i) {
        if(raw[i]!=header || raw[i+2]!=service) continue;
        const size_t len=raw[i+1];
        if(len < (tableId>=0 ? 5u : 4u) || len>raw.size()-i) continue;
        if(tableId>=0 && raw[i+3]!=uint8_t(tableId)) continue;
        if(sum(raw.data()+i,len)!=0) continue;
        return {raw.begin()+i,raw.begin()+i+len};
    }
    return {};
}
// Keep original TX/RX logs. Do not terminate on corrupted echo alone.
std::vector<uint8_t> exchange(const uint8_t *p,size_t n,
                              uint8_t header,uint8_t service,int tableId=-1,
                              bool fastLive=false) {
    while(ecu.available()) ecu.read();
    if(!fastLive || traceLive) dump("TX",std::vector<uint8_t>(p,p+n));
    ecu.write(p,n); ecu.flush();
    std::vector<uint8_t> r, frame;
    unsigned long start=millis(),last=start;
    while(millis()-start<350 && r.size()<128) {
        while(ecu.available() && r.size()<128) {
            r.push_back(ecu.read()); last=millis();
        }
        frame=extractValidFrame(r,header,service,tableId);
        // A complete matching frame with valid checksum is enough during LIVE.
        // Preserve R03's 25 ms tail wait for initialization/probing/manual reads.
        if(!frame.empty() && (fastLive || millis()-last>=25)) break;
        delay(1);
    }
    const bool detail=!fastLive || traceLive || frame.empty();
    if(detail) {
        if(fastLive && !traceLive) dump("TX",std::vector<uint8_t>(p,p+n));
        dump("RX_RAW",r);
    }
    if(r.size()>=n && std::equal(p,p+n,r.begin())) r.erase(r.begin(),r.begin()+n);
    if(detail) dump("RX_NO_ECHO",r);
    frame=extractValidFrame(r,header,service,tableId);
    if(detail) dump("RX_FRAME",frame);
    if(frame.empty()) Serial.println("R05 FRAME_NOT_FOUND");
    return frame;
}
bool valid(const std::vector<uint8_t>& r) {
    return r.size()>=4 && r.size()==r[1] && sum(r.data(),r.size())==0;
}
void initECU() {
    pollTable=0; ready=false; ecmIdentified=false; ecu.end();
    pinMode(KLINE_TX,OUTPUT); digitalWrite(KLINE_TX,HIGH); delay(20);
    digitalWrite(KLINE_TX,LOW); delay(70); digitalWrite(KLINE_TX,HIGH); delay(120);
    ecu.begin(KLINE_BAUD,SERIAL_8N1,KLINE_RX,KLINE_TX);
    const uint8_t wake[]={0xfe,0x04,0x72,0x8c};
    const uint8_t init[]={0x72,0x05,0x00,0xf0,0x99};
    auto a=exchange(wake,sizeof(wake),0x0e,0x72);
    Serial.println(a.empty()?"R05 WAKE_FRAME_NOT_FOUND":"R05 WAKE_OK"); delay(30);
    auto b=exchange(init,sizeof(init),0x02,0x00);
    ready=valid(b) && b[0]==0x02 && b[2]==0x00; // confirmed against supplied R02/R03 bench log
    status(ready?"!INIT_OK":"!INIT_FAIL");
}
// Minimum lengths match the existing Kotlin V0.3 decoder; 5-byte replies
// acknowledge the request but carry no diagnostic payload.
bool usableTable(uint8_t t, const std::vector<uint8_t>& r) {
    if(!valid(r) || r[0]!=0x02 || r[2]!=0x71 || r[3]!=t || r.size()>61) return false;
    switch(t) {
        case 0x10: case 0x11: return r.size()>=22;
        case 0x13: return r.size()>=19;
        case 0x16: return r.size()>=28;
        case 0x17: return r.size()>=21;
        case 0x20: return r.size()==8;
        case 0xd1: return r.size()==11;
        default: return false;
    }
}
std::vector<uint8_t> idNotification(const std::vector<uint8_t>& r) {
    // 02 0F 71 00 [5 ECM ID bytes] [5 additional bytes] checksum.
    // Confirmed format in published Keihin examples; bench validation pending.
    if(!valid(r) || r.size()!=15 || r[0]!=2 || r[2]!=0x71 || r[3]!=0) return {};
    if(std::all_of(r.begin()+4,r.begin()+9,[](uint8_t v){return v==0;}) ||
       std::all_of(r.begin()+4,r.begin()+9,[](uint8_t v){return v==0xff;})) return {};
    std::vector<uint8_t> out{0xab}; out.insert(out.end(),r.begin()+4,r.begin()+9); return out;
}
void publishFrame(const std::vector<uint8_t>& r, bool fastLive=false) {
    if(connected && !r.empty() && r.size()<=61) {
        if(!fastLive || traceLive) dump("BLE_TX",r);
        // Send complete frame in one notification.
        if(notifyPacket(r.data(),r.size())) delay(fastLive?LIVE_NOTIFY_GAP:25);
    }
}
void readEcmId() {
    if(!ready) return;
    const uint8_t p[]={0x72,0x05,0x71,0x00,0x18};
    auto r=exchange(p,sizeof(p),0x02,0x71,0x00);
    auto id=idNotification(r);
    currentEcmId=id; ecmIdentified=!id.empty(); idDue=millis()+5000;
    if(ecmIdentified) { dump("R05 ECM_ID_AB",id); publishFrame(id); }
    else Serial.println("R05 ECM_ID_UNVERIFIED (expect 15-byte Table 00)");
}
bool table(uint8_t t, bool publish=true, bool fastLive=false) {
    if(!ready) { Serial.println("Run INIT successfully first"); return false; }
    uint8_t p[]={0x72,0x05,0x71,t,0}; p[4]=uint8_t(0-sum(p,4));
    const unsigned long requestStart=millis();
    auto r=exchange(p,sizeof(p),0x02,0x71,t,fastLive);
    if(fastLive && t==pollTable) stats.lastRtt=millis()-requestStart;
    if(!usableTable(t,r)) {
        Serial.printf("R05 TABLE_%02X %s len=%u\n",t,r.size()==5?"EMPTY":"UNUSABLE",(unsigned)r.size());
        return false;
    }
    if(!fastLive || traceLive) Serial.printf("R05 TABLE_%02X DATA_OK len=%u\n",t,(unsigned)r.size());
    if(publish) publishFrame(r,fastLive);
    return true;
}
bool allowed(uint8_t t) { return t==0x10||t==0x11||t==0x13||t==0x16||t==0x17||t==0x20||t==0xd1; }
// Experimental read-only DTC: five pages found in reference BIN.
void readDtc() {
    pollTable=0; healthDue=millis()+2000;
    if(!ready) { status("!DTC_NOT_READY"); return; }
    status("!DTC_BEGIN"); unsigned ok=0;
    for(auto service: {0x73,0x74}) {
        for(int page=1;page<=(service==0x73?2:3);++page) {
            if(!connected || restartAdvertising) return;
            uint8_t req[]={0x72,5,uint8_t(service),uint8_t(page),0};
            req[4]=uint8_t(0-sum(req,4));
            auto r=exchange(req,5,2,service,page);
            if(valid(r)&&r.size()==12 && r[4]==0) { publishFrame(r); ++ok; }
            else Serial.printf("R05 DTC_UNSUPPORTED %02X/%02X\n",service,page);
        }
    }
    healthDue=millis()+2000;
    status(String("!DTC_END:")+String(ok));
}
// R07 experimental service 60. No retry of a state-changing command.
void service60(uint8_t sub) {
    pollTable=0; healthDue=millis()+2000;
    const auto handleAtStart=connHandle.load();
    auto active=[&](){return connected.load() && !restartAdvertising.load() && !stopOnUnsubscribe.load() && connHandle.load()==handleAtStart;};
    if(!ready || !ecmIdentified || currentEcmId.empty() || supported.empty() || !active()) { status("!S60:NOT_READY"); return; }
    // Reuse active session, verify identity and fresh engine RPM before write.
    const uint8_t idReq[]={0x72,5,0x71,0,0x18};
    auto id=idNotification(exchange(idReq,5,2,0x71,0));
    if(id.empty() || id!=currentEcmId || !active()) { status("!S60:SESSION"); return; }
    const uint8_t t=supported[0];
    uint8_t rpmReq[]={0x72,5,0x71,t,0}; rpmReq[4]=uint8_t(0-sum(rpmReq,4));
    auto r=exchange(rpmReq,5,2,0x71,t);
    if(!usableTable(t,r) || !active()) { status("!S60:SESSION"); return; }
    if(r[4]!=0 || r[5]!=0) { status("!S60:ENGINE_ON"); return; }
    // Read-only DTC probe, matching FlashPro's active-session approach.
    bool probe=false;
    for(uint8_t svc: {0x74,0x73}) {
        if(!active()) return;
        uint8_t q[]={0x72,5,svc,1,0}; q[4]=uint8_t(0-sum(q,4));
        auto page=exchange(q,5,2,svc,1);
        if(valid(page)&&page.size()==12&&page[4]==0) { probe=true; break; }
    }
    if(!probe || !active()) { status("!S60:SESSION"); return; }
    status("!S60:WORKING");
    if(!active()) return;
    uint8_t req[]={0x72,5,0x60,sub,0}; req[4]=uint8_t(0-sum(req,4));
    auto ack=exchange(req,5,2,0x60);
    if(!active()) return;
    if(ack.size()!=5 || !valid(ack) || (ack[3]!=0 && ack[3]!=1)) { status("!S60:NO_ACK"); return; }
    status("!S60:ACK");
    delay(80);
    if(active()) readDtc();
    healthDue=millis()+2000;
}
void handle(String s) {
    s.trim(); s.toUpperCase();
    if(s=="FW?") { status("!FW:" ECUPRO_FW_VERSION); return; }
    if(ota.maintenance()) return;
    if(s=="TRACEON" || s=="TRACEOFF") {
        traceLive=(s=="TRACEON"); Serial.println(traceLive?"R05 TRACE ON":"R05 TRACE OFF"); return;
    }
    if(s=="HENTI"||s=="STOP") { pollTable=0; healthDue=millis()+2000; status("!STOP"); return; }
    if(s=="ID") { readEcmId(); return; }
    if(s=="INIT" || s=="AUTO") {
        supported.clear(); primaryFailures=0; initECU();
        if(!ready) return;
        readEcmId();
        for(uint8_t t: {0x10,0x11,0x13,0x16,0x17}) {
            if(table(t)) { supported.push_back(t); Serial.printf("R05 PRIMARY_TABLE=%02X\n",t); break; }
        }
        if(supported.empty()) { ready=false; status("!NO_TABLE"); return; }
        for(uint8_t t: {0x20,0xd1}) if(table(t)) supported.push_back(t);
        healthDue=millis()+2000; status("!READY"); return;
    }
    if(s=="LIVE") {
        if(!supported.empty() && ready) { startLive(supported[0]); status("!LIVE"); }
        else status("!NO_TABLE");
        return;
    }
    if(s=="DTC") { readDtc(); return; }
    if(s=="CLEAR_DTC" || s=="RESET_ECM") { service60(s=="CLEAR_DTC"?0x01:0x03); return; }
    bool live=s.startsWith("LIVE"); bool single=s.startsWith("T");
    if((live&&s.length()==6)||(single&&s.length()==3)) {
        String hex=s.substring(live?4:1); char *end=nullptr;
        unsigned long t=strtoul(hex.c_str(),&end,16);
        if(*end||t>255||!allowed(t)) return;
        if(live && ready && t!=0x20&&t!=0xd1) { supported={uint8_t(t),0x20,0xd1}; startLive(uint8_t(t)); }
        else if(single) table(t);
        return;
    }
    Serial.println("Commands: AUTO, INIT, ID, T10/T11/T13/T16/T17/T20/TD1, LIVE17 (or 10/11/13/16), HENTI, TRACEON/TRACEOFF");
}
// Only the physical USB console can arm the bench OTA receiver.
void serialHandle(String s){
    s.trim();s.toUpperCase();
    if(s=="OTA_ARM"){
        if(pollTable||ready||linked.load()){Serial.println("OTA:DISCONNECT_SCANNER_AND_ECU_FIRST");return;}
        xQueueReset(otaPackets);xQueueReset(commands);
        Serial.println(ota.arm()?"OTA:ARMED_120S":"OTA:ROLLBACK_REQUIRED");return;
    }
    if(s=="OTA_ABORT"){ota.abort();xQueueReset(otaPackets);Serial.println("OTA:ABORT");return;}
    if(s=="OTA_STATUS"){Serial.printf("OTA:%s rollback_config=%d\n",ota.maintenance()?"ARMED":"IDLE",ota_lab::rollbackConfigured());return;}
    handle(s);
}
void setup() {
    Serial.begin(115200); delay(300);
    activation::begin();
    if(!activation::unlocked) {ota_lab::selfTest(false);return;}
    Serial.println("R09-C3C boot: starting NimBLE");
    commands=xQueueCreate(8,sizeof(Command));
    otaPackets=xQueueCreate(4,sizeof(OtaPacket));
    if(!commands||!otaPackets) {ota_lab::selfTest(false); Serial.println("[BLE QUEUE ALLOC FAIL]"); while(true) delay(1000); }
    NimBLEDevice::init("ECUPRO-DEV"); NimBLEDevice::setMTU(247);
    auto server=NimBLEDevice::createServer(); server->setCallbacks(new ServerCallbacks());
    server->advertiseOnDisconnect(false); // restart after clearing scanner state in loop
    auto svc=server->createService(serviceId);
    auto rx=svc->createCharacteristic(writeId,NIMBLE_PROPERTY::WRITE,512);
    rx->setCallbacks(new RxCallbacks());
    notifyChar=svc->createCharacteristic(notifyId,NIMBLE_PROPERTY::NOTIFY,512);
    notifyChar->setCallbacks(new TxCallbacks());
    svc->start();
    auto adv=NimBLEDevice::getAdvertising();
    adv->addServiceUUID(svc->getUUID()); adv->enableScanResponse(false);
    const bool advOK=adv->start();
    Serial.printf("[BLE ADV] %s UUID=%s\n",advOK?"OK":"FAIL",serviceId);
    ota_lab::selfTest(advOK);
    Serial.println("ECUPRO FW R11-C3C signed Delta OTA; waiting for AUTO / INIT");
    Serial.printf("KLINE UART1 TX=%d RX=%d baud=%d\n", KLINE_TX, KLINE_RX, KLINE_BAUD);
}
void loop() {
    activation::poll(serialHandle);
    if(!activation::unlocked) { delay(10); return; }
    static unsigned long lastBleLog=0;
    if(millis()-lastBleLog>=5000) { lastBleLog=millis(); Serial.printf("BLE STATE: %s\n", connected ? "SUBSCRIBED" : linked ? "LINKED" : "WAITING"); }
    if(restartAdvertising.exchange(false)) { ota.abort();xQueueReset(otaPackets);pollTable=0; ready=false; supported.clear(); ecmIdentified=false; primaryFailures=0; xQueueReset(commands); NimBLEDevice::startAdvertising(); }
    if(stopOnUnsubscribe.exchange(false)) { ota.abort();xQueueReset(otaPackets);pollTable=0; healthDue=millis()+2000; }
    if(ota.expired()){ota.abort();xQueueReset(otaPackets);Serial.println("OTA:TIMEOUT");}
    OtaPacket pkt;
    while(connected.load()&&!restartAdvertising.load()&&xQueueReceive(otaPackets,&pkt,0)==pdTRUE){
        // Runs on the same loop as K-Line. Do not admit OTA while diagnostics are active
        // or a diagnostic command is queued. Physical ECU removal is a user prerequisite.
        const bool idle=activation::unlocked && connected.load() && linked.load() &&
            !restartAdvertising.load() && !stopOnUnsubscribe.load() && !ready && !pollTable &&
            uxQueueMessagesWaiting(commands)==0;
        bool reboot=false;String reply=ota.remotePacket(pkt.data,pkt.n,idle,reboot);
        if(!notifyPacket((const uint8_t*)reply.c_str(),reply.length()))ota.abort();
        if(reboot){delay(500);ESP.restart();}
    }
    if(ota.maintenance()){xQueueReset(commands);delay(2);return;}
    Command c; while(!restartAdvertising.load() && connected.load() && xQueueReceive(commands,&c,0)==pdTRUE) handle(String(c.text));
    if(pollTable) {
        if(supported.empty() || supported.size()>3) { pollTable=0; return; }
        const unsigned long now=millis();
        const int slot=pickDue(now,tableDue,supported.size());
        if(slot>=0) {
            const uint8_t t=supported[slot];
            const bool primary=slot==0;
            // Deadline is anchored to this actual start, not the previous deadline.
            // Never enqueue multiple missed periods.
            tableDue[slot]=now+periodFor(t);
            if(primary) {
                if(stats.havePrimary) {
                    stats.lastGap=now-stats.lastPrimary;
                    stats.maxGap=std::max(stats.maxGap,stats.lastGap);
                }
                stats.lastPrimary=now; stats.havePrimary=true;
            }
            const bool ok=table(t,true,true);
            if(primary) primaryFailures=ok?0:primaryFailures+1;
            if(!ok) ++stats.failed;
            else if(primary) ++stats.primaryOK;
            else if(t==0x20) ++stats.o2OK;
            else if(t==0xd1) ++stats.switchOK;
        }
        reportLiveStats();
    } else if(connected && ready && !supported.empty() && (int32_t)(millis()-healthDue)>=0) {
        // Read-only link health check, no notification and no dashboard update.
        const bool ok=table(supported[0],false);
        primaryFailures=ok?0:primaryFailures+1;
        healthDue=millis()+2000;
    }
    if(connected && ready && !ecmIdentified && !supported.empty() && primaryFailures==0 && (int32_t)(millis()-idDue)>=0) readEcmId();
    if(primaryFailures>=3) {
        ready=false; pollTable=0; supported.clear(); primaryFailures=0;
        status("!ECU_LOST");
    }
    delay(2);
}
