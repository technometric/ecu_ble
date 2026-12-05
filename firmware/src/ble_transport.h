#pragma once
#include <NimBLEDevice.h>
#include <atomic>
#ifndef FP_DEBUG
#define FP_DEBUG 1
#endif
#define FP_PRINTLN(...) do { if (FP_DEBUG) Serial.println(__VA_ARGS__); } while (0)
#define FP_PRINTF(...) do { if (FP_DEBUG) Serial.printf(__VA_ARGS__); } while (0)
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
static std::atomic<uint32_t> fpBtEpoch{0};
class BleTransport {
  QueueHandle_t queue=nullptr;
  NimBLEServer* server=nullptr;
  NimBLECharacteristic* tx=nullptr;
  bool dropRx=false; // NimBLE host callback context only
  std::atomic<bool> linked{false}, subscribed{false};
  std::atomic<uint16_t> handle{0xffff}, mtu{23};
  class ServerCB: public NimBLEServerCallbacks {
    BleTransport& p;
   public: explicit ServerCB(BleTransport& x):p(x){}
    void onConnect(NimBLEServer* s, NimBLEConnInfo& c) override {
      if(p.linked.load()){s->disconnect(c.getConnHandle());return;}
      FP_PRINTF("[BLE CONNECT] handle=%u\n", (unsigned)c.getConnHandle());
      xQueueReset(p.queue);p.dropRx=false;p.handle=c.getConnHandle();p.mtu=c.getMTU();p.subscribed=false;p.linked=true;++fpBtEpoch;
    }
    void onDisconnect(NimBLEServer*, NimBLEConnInfo& c, int reason) override {
      if(c.getConnHandle()!=p.handle.load())return;
      FP_PRINTF("[BLE DISCONNECT] reason=%d handle=%u\n",reason,(unsigned)c.getConnHandle());
      p.linked=false;p.subscribed=false;p.handle=0xffff;p.dropRx=false;xQueueReset(p.queue);++fpBtEpoch;NimBLEDevice::startAdvertising();
    }
    void onMTUChange(uint16_t m,NimBLEConnInfo& c) override {if(c.getConnHandle()==p.handle.load())p.mtu=m;}
  };
  class RxCB: public NimBLECharacteristicCallbacks {
    BleTransport& p;
   public: explicit RxCB(BleTransport& x):p(x){}
    void onWrite(NimBLECharacteristic* ch,NimBLEConnInfo& c) override {
      if(!p.hasClient()||c.getConnHandle()!=p.handle.load())return;
      auto v=ch->getValue();
      for(size_t i=0;i<v.size();++i){
        uint8_t b=v.data()[i];
        if(p.dropRx){if(b==10)p.dropRx=false;continue;}
        if(xQueueSend(p.queue,&b,0)!=pdTRUE){
          FP_PRINTLN("[BLE RX OVERFLOW] discard frame; link retained");
          xQueueReset(p.queue);++fpBtEpoch;p.dropRx=(b!=10);
        }
      }
    }
  };
  class TxCB: public NimBLECharacteristicCallbacks {
    BleTransport& p;
   public: explicit TxCB(BleTransport& x):p(x){}
    void onSubscribe(NimBLECharacteristic*,NimBLEConnInfo& c,uint16_t value) override {if(c.getConnHandle()==p.handle.load()){p.subscribed=(value&1)!=0;++fpBtEpoch;}}
  };
 public:
  bool begin(const char* name){
    // Buffer fragments that arrive while the firmware update writes to flash.
    queue=xQueueCreate(8192,1);if(!queue)return false;
    NimBLEDevice::init(name);NimBLEDevice::setMTU(247);
    server=NimBLEDevice::createServer();server->setCallbacks(new ServerCB(*this));
    auto* service=server->createService("6e400001-b5a3-f393-e0a9-e50e24dcca9e");
    auto* rx=service->createCharacteristic("6e400002-b5a3-f393-e0a9-e50e24dcca9e",NIMBLE_PROPERTY::WRITE,512);
    tx=service->createCharacteristic("6e400003-b5a3-f393-e0a9-e50e24dcca9e",NIMBLE_PROPERTY::NOTIFY,512);
    rx->setCallbacks(new RxCB(*this));tx->setCallbacks(new TxCB(*this));service->start();
    auto* adv=NimBLEDevice::getAdvertising();adv->addServiceUUID(service->getUUID());adv->enableScanResponse(false);return adv->start();
  }
  bool hasClient(){return linked.load()&&subscribed.load();}
  int available(){return queue?uxQueueMessagesWaiting(queue):0;}
  int read(){uint8_t b;return queue&&xQueueReceive(queue,&b,0)==pdTRUE?b:-1;}
  void resetLink(){if(linked.load())server->disconnect(handle.load());else NimBLEDevice::startAdvertising();}
  size_t write(const uint8_t* data,size_t len){size_t pos=0;auto epoch=fpBtEpoch.load();auto h=handle.load();while(pos<len&&hasClient()&&epoch==fpBtEpoch.load()){
    size_t n=std::min(len-pos,size_t(mtu.load()>3?mtu.load()-3:20));bool ok=false;
    for(int retry=0;retry<30&&hasClient()&&epoch==fpBtEpoch.load();++retry){if(tx->notify(data+pos,n,h)){ok=true;break;}delay(15);}
    if(!ok){FP_PRINTF("[BLE TX FAIL] offset=%u len=%u; link retained\n",(unsigned)pos,(unsigned)len); // terminate partial JSON if possible
      if(pos && hasClient() && epoch==fpBtEpoch.load()){const uint8_t lf=10;tx->notify(&lf,1,h);}
      break;}pos+=n;delay(10);
  }return pos;}
  size_t println(const String& s){String line="\n"+s+"\n";return write(reinterpret_cast<const uint8_t*>(line.c_str()),line.length());}
};
