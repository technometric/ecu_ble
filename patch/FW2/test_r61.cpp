
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cstdio>
#include <cassert>
#include <atomic>
#include <vector>
#include <deque>
#include <string>
#include <initializer_list>
static uint32_t now=0; static uint32_t millis(){return now;} static void delay(unsigned n){now+=n;}
static uint32_t micros(){return now*1000;} static void delayMicroseconds(unsigned){++now;}
static constexpr uint32_t FP_R58_IGNITION_WAIT_MS=30000;
static bool fpR58WaitExpired(uint32_t a,uint32_t b){return uint32_t(a-b)>=30000U;}
static bool fpR51ObdArmed=false, link=true, guard=true; static uint32_t fpR58ObdStarted=0,fpR61KwpAt=0,obdCanResponder=0,obdSupported=0;
static std::atomic<uint32_t> fpBtEpoch{0};
static bool obdCanGuard(){return guard;} static bool fpR60DiagLink(){return link;}
enum class ObdLink : uint8_t { Off,CAN,KWP }; static ObdLink obdLink=ObdLink::KWP;
struct ObdPacket{uint8_t source;uint8_t data[64];size_t len;};
static std::deque<uint8_t> rx; static std::deque<std::vector<uint8_t>> replies; static std::vector<uint8_t> lastTx; static unsigned txCount=0;static bool echo=true;
struct FakeSerial {int available(){return rx.size();}void end(){rx.clear();}} KLineSerial;
static int fpLedKlineRead(){if(rx.empty())return -1;auto b=rx.front();rx.pop_front();return b;}
static size_t fpLedKlineWrite(const uint8_t*p,size_t n){++txCount;lastTx.assign(p,p+n);if(echo)for(auto b:lastTx)rx.push_back(b);if(!replies.empty()){for(auto b:replies.front())rx.push_back(b);replies.pop_front();}return n;}
struct FakeLog{template<class... T> void printf(const char*,T...) {}} Serial;
static std::string encodeHex(const uint8_t*,size_t){return {};}
#define UART_NUM_2 2
#define pdMS_TO_TICKS(x) (x)
#define ESP_OK 0
static int uart_wait_tx_done(int,unsigned){return 0;}
#define KLINE_TX_PIN 17
#define KLINE_RX_PIN 16
#define HIGH 1
#define LOW 0
static void fpKlineIdlePins(int,int){} static bool fpKlineIdleOk(int,const char*){return true;}
static void digitalWrite(int,int){} static void fpKlineBegin(FakeSerial&,int,int){}
static void obdStop(){obdLink=ObdLink::Off;obdCanResponder=0;obdSupported=0;rx.clear();}
static size_t obdCanRequest(uint8_t,int,ObdPacket*,size_t){return 0;}
static bool fpR56DtcPayload(const uint8_t* data,size_t n){
 if(n<2||data[0]!=0x43||n!=2U+2U*data[1])return false;
 for(size_t i=2;i<n;i+=2)if(!data[i]&&!data[i+1])return false;
 return true;
}
static bool fpR56ClearAllowed(bool armed,uint32_t now,uint32_t at,bool sameLink,bool readValid,bool rpmZero){return armed&&sameLink&&readValid&&rpmZero&&uint32_t(now-at)<60000U;}
static bool fpR61KwpGuard(uint32_t epoch){return obdCanGuard()&&fpR60DiagLink()&&fpBtEpoch.load(std::memory_order_relaxed)==epoch&&(!fpR51ObdArmed||!fpR58WaitExpired(millis(),fpR58ObdStarted));}
// Parser: exact physical response header addressed to tester, length and checksum.
static bool fpR61KwpFrame(const uint8_t* f,size_t n){
 if(n<5||(f[0]&0xC0)!=0x80||f[1]!=0xF1||f[2]==0xF1||f[2]==0x33||n!=size_t(4+(f[0]&63))||(f[0]&63)==0)return false;
 uint8_t sum=0;for(size_t i=0;i+1<n;++i)sum+=f[i];return sum==f[n-1];
}
// Canonicalize legacy DTC pairs to the existing CAN-shaped internal packet.
static bool fpR61KwpDtcAppend(const uint8_t* d,size_t n,ObdPacket& out){
 if(n<3||n>7||d[0]!=0x43||((n-1)&1))return false;
 for(size_t i=1;i<n;i+=2){if(!d[i]&&!d[i+1])continue;if(out.len+2>sizeof(out.data))return false;out.data[out.len++]=d[i];out.data[out.len++]=d[i+1];++out.data[1];}return true;
}
static bool fpR61KwpExchange(uint8_t sid,int pid,ObdPacket& out,bool allowClear=false){
 if(obdLink!=ObdLink::KWP||(sid!=0x81&&sid!=1&&sid!=3&&sid!=9&&!(sid==4&&allowClear&&obdCanResponder)))return false;
 const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
 if(sid!=0x81&&uint32_t(millis()-fpR61KwpAt)>4500U)return false; // expired session: never silently re-init for write
 if(sid!=0x81){while(uint32_t(millis()-fpR61KwpAt)<60U){if(!fpR61KwpGuard(epoch))return false;delay(1);}}
 if(!fpR61KwpGuard(epoch))return false;
 while(KLineSerial.available())fpLedKlineRead();
 const size_t txLen=pid<0?5:6;uint8_t tx[6]={uint8_t(pid<0?0xC1:0xC2),0x33,0xF1,sid,uint8_t(pid<0?0:pid),0};
 uint8_t cs=0;for(size_t i=0;i+1<txLen;++i)cs+=tx[i];tx[txLen-1]=cs;
 if(fpLedKlineWrite(tx,txLen)!=txLen||uart_wait_tx_done(UART_NUM_2,pdMS_TO_TICKS(25))!=ESP_OK)return false;
 const uint32_t start=millis();uint32_t last=start;uint8_t raw[256];size_t used=0;bool overflow=false;
 while(uint32_t(millis()-start)<(sid==4?900U:350U)){
  if(!fpR61KwpGuard(epoch))return false;
  while(KLineSerial.available()){int b=fpLedKlineRead();if(b<0)break;if(used<sizeof(raw))raw[used++]=uint8_t(b);else overflow=true;last=millis();}
  if(used&&uint32_t(millis()-last)>=65U){if(!(used==txLen&&memcmp(raw,tx,txLen)==0))break;}
  delay(1);
 }
 fpR61KwpAt=millis();Serial.printf("[R61 KWP] SID=%02X RX=%s\n",sid,encodeHex(raw,used).c_str());
 if(overflow||!fpR61KwpGuard(epoch))return false;
 size_t at=(used>=txLen&&memcmp(raw,tx,txLen)==0)?txLen:0;
 bool seen=false;uint8_t source=0;out=ObdPacket{};
 if(sid==3){out.data[0]=0x43;out.len=2;}
 while(at<used){const size_t n=4+(raw[at]&63);if(n>used-at||!fpR61KwpFrame(raw+at,n))return false;
  const uint8_t* f=raw+at;const uint8_t* d=f+3;const size_t len=n-4;at+=n;
  if((obdCanResponder&&f[2]!=obdCanResponder)||(seen&&f[2]!=source))return false; // only a single ECU session is supported
  if(d[0]!=uint8_t(sid+0x40)||(pid>=0&&(len<2||d[1]!=pid)))return false;
  if(sid==3){if(!fpR61KwpDtcAppend(d,len,out))return false;}
  else{if(seen||len>sizeof(out.data))return false;memcpy(out.data,d,len);out.len=len;}
  seen=true;source=f[2];
 }
 if(!seen)return false;
 out.source=source;return true;
}
static bool fpR61KwpConnect(){
 obdStop();const uint32_t epoch=fpBtEpoch.load(std::memory_order_relaxed);
 KLineSerial.end();fpKlineIdlePins(KLINE_TX_PIN,KLINE_RX_PIN);obdLink=ObdLink::KWP;
 for(unsigned i=0;i<30;++i){if(!fpR61KwpGuard(epoch)){obdStop();return false;}delay(10);}
 if(!fpKlineIdleOk(KLINE_RX_PIN,"OBD KWP")){obdStop();return false;}
 digitalWrite(KLINE_TX_PIN,LOW);delay(25);digitalWrite(KLINE_TX_PIN,HIGH);
 const uint32_t hi=micros();fpKlineBegin(KLineSerial,KLINE_RX_PIN,KLINE_TX_PIN);
 while(uint32_t(micros()-hi)<25000U)delayMicroseconds(100);
 if(uint32_t(micros()-hi)>30000U||!fpR61KwpGuard(epoch)){obdStop();return false;}
 ObdPacket p{};if(!fpR61KwpExchange(0x81,-1,p)||p.len!=3||p.data[2]!=0x8F||!(p.data[1]==0xE9||p.data[1]==0x6B||p.data[1]==0x6D||p.data[1]==0xEF)||!p.source){obdStop();return false;}
 obdCanResponder=p.source;
 if(!fpR61KwpExchange(1,0,p)||p.len!=6){obdStop();return false;}
 obdSupported=(uint32_t(p.data[2])<<24)|(uint32_t(p.data[3])<<16)|(uint32_t(p.data[4])<<8)|p.data[5];return true;
}
static size_t obdRequest(uint8_t service,int pid,ObdPacket*out,size_t cap){
 if(!out||!cap)return 0;
 if(obdLink==ObdLink::CAN)return obdCanRequest(service,pid,out,cap);
 return obdLink==ObdLink::KWP&&service!=9&&fpR61KwpExchange(service,pid,out[0])?1:0;
}

static std::vector<uint8_t> frame(std::initializer_list<uint8_t> data,uint8_t addr=0x10){std::vector<uint8_t> b={uint8_t(0x80|data.size()),0xF1,addr};b.insert(b.end(),data.begin(),data.end());uint8_t cs=0;for(auto x:b)cs+=x;b.push_back(cs);return b;}
static void reset(){now=1000;fpR61KwpAt=now;rx.clear();replies.clear();obdLink=ObdLink::KWP;obdCanResponder=0x10;echo=true;guard=true;link=true;fpR51ObdArmed=false;txCount=0;}
int main(){ObdPacket p{};
 reset();replies.push_back({0x83,0xF1,0x10,0xC1,0xE9,0x8F,0xBD});replies.push_back(frame({0x41,0,0x80,0x10,0,0}));assert(fpR61KwpConnect());assert(obdCanResponder==0x10&&obdSupported==0x80100000);puts("PASS reference fast-init response E9 8F + PID00");
 reset();replies.push_back(frame({0x43,0x01,0x33,0x02,0x44,0,0}));assert(obdRequest(3,-1,&p,1)&&fpR56DtcPayload(p.data,p.len)&&p.len==6&&p.data[1]==2);assert(lastTx==std::vector<uint8_t>({0xC1,0x33,0xF1,3,0xE8}));puts("PASS standard DTC + exact request checksum");
 reset();auto a=frame({0x43,1,0x33,2,0x44,0,0});auto b=frame({0x43,3,0x55,0,0,0,0});a.insert(a.end(),b.begin(),b.end());replies.push_back(a);assert(obdRequest(3,-1,&p,1)&&p.data[1]==3&&p.len==8);puts("PASS multiple same-ECU frames");
 reset();echo=false;replies.push_back(frame({0x43,0,0,0,0,0,0}));assert(obdRequest(3,-1,&p,1)&&p.len==2&&p.data[1]==0);puts("PASS valid zero DTC with no echo");
 reset();assert(!obdRequest(3,-1,&p,1));puts("PASS echo only rejected");
 reset();a=frame({0x43,1,2});a.back()^=1;replies.push_back(a);assert(!obdRequest(3,-1,&p,1));puts("PASS corrupt checksum rejected");
 reset();replies.push_back(frame({0x7f,3,0x21}));assert(!obdRequest(3,-1,&p,1));puts("PASS negative response rejected");
 reset();a=frame({0x43,1,2});b=frame({0x43,3,4},0x11);a.insert(a.end(),b.begin(),b.end());replies.push_back(a);assert(!obdRequest(3,-1,&p,1));puts("PASS multiple ECU response rejected");
 reset();assert(!fpR61KwpExchange(4,-1,p,false)&&txCount==0);replies.push_back(frame({0x44}));assert(fpR61KwpExchange(4,-1,p,true)&&p.len==1);puts("PASS explicit clear authorization guard and ACK parser");
 reset();now+=4501;assert(!fpR61KwpExchange(4,-1,p,true)&&txCount==0);puts("PASS expired session refuses TX");
 reset();fpR51ObdArmed=true;fpR58ObdStarted=now-30000;assert(!obdRequest(3,-1,&p,1)&&txCount==0);puts("PASS ignition deadline guard");
 assert(!fpR56ClearAllowed(false,10,0,true,true,true));assert(!fpR56ClearAllowed(true,10,0,true,true,false));assert(!fpR56ClearAllowed(true,60000,0,true,true,true));assert(fpR56ClearAllowed(true,10,0,true,true,true));puts("PASS one-shot permission / engine stopped / deadline policy");
}
