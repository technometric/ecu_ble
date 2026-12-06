#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <vector>
#include <algorithm>
#include <atomic>
#include <cstring>

// BENCH ONLY: pin assignments and 10400 baud are provisional, not extracted.
// Use a proper non-inverting automotive K-line transceiver, never direct 12 V.
HardwareSerial ecu(1);
BLECharacteristic *notifyChar = nullptr;
QueueHandle_t commands;
struct Command { char text[24]; };
std::atomic<bool> connected{false};
std::atomic<bool> restartAdvertising{false};
bool ready = false;
uint8_t pollTable = 0;
uint8_t nextTable = 0;
uint8_t primaryFailures = 0;
unsigned long healthDue = 0;
std::vector<uint8_t> supported;
bool ecmIdentified = false;
unsigned long idDue = 0;
void status(const String& s) {
    Serial.println(s);
    if(connected) { notifyChar->setValue(s.c_str()); notifyChar->notify(); delay(25); }
}
unsigned long due = 0;
const char *serviceId = "6E400001-B5A3-F393-E0A9-E50E24DCCA9E";
const char *writeId = "6E400002-B5A3-F393-E0A9-E50E24DCCA9E";
const char *notifyId = "6E400003-B5A3-F393-E0A9-E50E24DCCA9E";

void enqueue(const char *s) {
    Command c{}; if (strlen(s) >= sizeof(c.text)) return;
    strncpy(c.text, s, sizeof(c.text)-1);
    xQueueSend(commands, &c, 0);
}
class RxCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *ch) override {
        auto s = ch->getValue(); enqueue(s.c_str());
    }
};
class ServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer*) override { connected = true; }
    void onDisconnect(BLEServer*) override {
        connected = false; restartAdvertising = true; enqueue("HENTI");
    }
};
void dump(const char *tag, const std::vector<uint8_t>& b) {
    Serial.print(tag); for (auto v:b) Serial.printf(" %02X",v); Serial.println();
}
uint8_t sum(const uint8_t *p,size_t n) {
    uint8_t s=0; for(size_t i=0;i<n;i++) s+=p[i]; return s;
}
// R03: recover a valid response even when the local echo is corrupted.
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
                              uint8_t header,uint8_t service,int tableId=-1) {
    while(ecu.available()) ecu.read();
    dump("TX",std::vector<uint8_t>(p,p+n));
    ecu.write(p,n); ecu.flush();
    std::vector<uint8_t> r, frame;
    unsigned long start=millis(),last=start;
    while(millis()-start<350 && r.size()<128) {
        while(ecu.available() && r.size()<128) {
            r.push_back(ecu.read()); last=millis();
        }
        frame=extractValidFrame(r,header,service,tableId);
        if(!frame.empty() && millis()-last>=25) break;
        delay(1);
    }
    dump("RX_RAW",r);
    if(r.size()>=n && std::equal(p,p+n,r.begin())) r.erase(r.begin(),r.begin()+n);
    dump("RX_NO_ECHO",r);
    frame=extractValidFrame(r,header,service,tableId);
    dump("RX_FRAME",frame);
    if(frame.empty()) Serial.println("R03 FRAME_NOT_FOUND");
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
    Serial.println(a.empty()?"R03 WAKE_FRAME_NOT_FOUND":"R03 WAKE_OK"); delay(30);
    auto b=exchange(init,sizeof(init),0x02,0x00);
    ready=valid(b) && b[0]==0x02 && b[2]==0x00; // confirmed against supplied R03 bench log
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
void publishFrame(const std::vector<uint8_t>& r) {
    if(connected && !r.empty() && r.size()<=61) {
        dump("BLE_TX",r);
        // BLE library accepts a mutable byte pointer.
        auto data=r; notifyChar->setValue(data.data(),data.size()); notifyChar->notify(); delay(25);
    }
}
void readEcmId() {
    if(!ready) return;
    const uint8_t p[]={0x72,0x05,0x71,0x00,0x18};
    auto r=exchange(p,sizeof(p),0x02,0x71,0x00);
    auto id=idNotification(r);
    ecmIdentified=!id.empty(); idDue=millis()+5000;
    if(ecmIdentified) { dump("R03 ECM_ID_AB",id); publishFrame(id); }
    else Serial.println("R03 ECM_ID_UNVERIFIED (expect 15-byte Table 00)");
}
bool table(uint8_t t, bool publish=true) {
    if(!ready) { Serial.println("Run INIT successfully first"); return false; }
    uint8_t p[]={0x72,0x05,0x71,t,0}; p[4]=uint8_t(0-sum(p,4));
    auto r=exchange(p,sizeof(p),0x02,0x71,t);
    if(!usableTable(t,r)) {
        Serial.printf("R03 TABLE_%02X %s len=%u\n",t,r.size()==5?"EMPTY":"UNUSABLE",(unsigned)r.size());
        return false;
    }
    Serial.printf("R03 TABLE_%02X DATA_OK len=%u\n",t,(unsigned)r.size());
    if(publish) publishFrame(r);
    return true;
}
bool allowed(uint8_t t) { return t==0x10||t==0x11||t==0x13||t==0x16||t==0x17||t==0x20||t==0xd1; }
void handle(String s) {
    s.trim(); s.toUpperCase();
    if(s=="HENTI"||s=="STOP") { pollTable=0; healthDue=millis()+2000; status("!STOP"); return; }
    if(s=="ID") { readEcmId(); return; }
    if(s=="INIT" || s=="AUTO") {
        supported.clear(); primaryFailures=0; initECU();
        if(!ready) return;
        readEcmId();
        for(uint8_t t: {0x10,0x11,0x13,0x16,0x17}) {
            if(table(t)) { supported.push_back(t); Serial.printf("R03 PRIMARY_TABLE=%02X\n",t); break; }
        }
        if(supported.empty()) { ready=false; status("!NO_TABLE"); return; }
        for(uint8_t t: {0x20,0xd1}) if(table(t)) supported.push_back(t);
        healthDue=millis()+2000; status("!READY"); return;
    }
    if(s=="LIVE") {
        if(!supported.empty() && ready) { pollTable=supported[0]; nextTable=0; due=millis(); status("!LIVE"); }
        else status("!NO_TABLE");
        return;
    }
    if(s=="DTC") { pollTable=0; status("!DTC_PENDING"); return; }
    bool live=s.startsWith("LIVE"); bool single=s.startsWith("T");
    if((live&&s.length()==6)||(single&&s.length()==3)) {
        String hex=s.substring(live?4:1); char *end=nullptr;
        unsigned long t=strtoul(hex.c_str(),&end,16);
        if(*end||t>255||!allowed(t)) return;
        if(live && ready && t!=0x20&&t!=0xd1) { supported={uint8_t(t),0x20,0xd1}; pollTable=t; nextTable=0; due=millis(); }
        else if(single) table(t);
        return;
    }
    Serial.println("Commands: AUTO, INIT, ID, T10/T11/T13/T16/T17/T20/TD1, LIVE17 (or 10/11/13/16), HENTI");
}
void setup() {
    Serial.begin(115200); commands=xQueueCreate(8,sizeof(Command));
    BLEDevice::init("ECUPRO-DEV"); BLEDevice::setMTU(64);
    auto server=BLEDevice::createServer(); server->setCallbacks(new ServerCallbacks());
    auto svc=server->createService(serviceId);
    auto rx=svc->createCharacteristic(writeId,BLECharacteristic::PROPERTY_WRITE);
    rx->setCallbacks(new RxCallbacks());
    notifyChar=svc->createCharacteristic(notifyId,BLECharacteristic::PROPERTY_NOTIFY);
    notifyChar->addDescriptor(new BLE2902()); svc->start();
    auto adv=BLEDevice::getAdvertising(); adv->addServiceUUID(serviceId); adv->start();
    Serial.println("ECUPRO FW R03 (R02 baseline) read-only bench; waiting for AUTO / INIT");
}
void loop() {
    static String input;
    while(Serial.available()) {
        char c=Serial.read(); if(c=='\n'||c=='\r') { if(input.length()) { handle(input); input=""; } }
        else if(input.length()<23) input+=c;
    }
    if(restartAdvertising.exchange(false)) { pollTable=0; ready=false; supported.clear(); ecmIdentified=false; primaryFailures=0; xQueueReset(commands); BLEDevice::startAdvertising(); }
    Command c; while(xQueueReceive(commands,&c,0)==pdTRUE) handle(String(c.text));
    if(pollTable && (int32_t)(millis()-due)>=0) {
        if(supported.empty()) { pollTable=0; return; }
        const bool primary = nextTable==0;
        const bool ok = table(supported[nextTable]);
        if(primary) primaryFailures=ok?0:primaryFailures+1;
        nextTable=(nextTable+1)%supported.size(); due=millis()+150;
    } else if(!pollTable && connected && ready && !supported.empty() && (int32_t)(millis()-healthDue)>=0) {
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
