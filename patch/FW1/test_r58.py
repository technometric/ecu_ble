from pathlib import Path
import re, subprocess
s=Path('FLASHPRO/src/main.cpp').read_text()
def extract(start):
 p=s.index(start);b=s.index('{',p);dep=1;i=b+1
 while dep:
  dep+=(s[i]=='{')-(s[i]=='}');i+=1
 return s[p:i]
helper=extract('static bool fpR58WaitExpired(')
# Exercise actual OBD tick and FI wait tick, substituting only transport/state side effects.
code=r'''
#include <cstdint>
#include <cassert>
#include <string>
#include <vector>
#include <map>
#include <iostream>
#include <atomic>
using namespace std;
static constexpr uint32_t FP_R58_IGNITION_WAIT_MS=30000U, FP_R53_OFF_MS=5000U;
uint32_t nowMs=0; uint32_t millis(){return nowMs;} uint32_t micros(){return nowMs*1000U;}
struct Cell{template<class T> Cell& operator=(T){return *this;}}; struct JsonDocument{Cell operator[](const char*){return {};}};
unsigned sends=0;void sendJson(JsonDocument&){++sends;}
struct S{bool hasClient(){return client;} bool client=true;void println(const char*){} } Serial,SerialBT;
struct U{int available(){return 0;}void end(){}} YamahaKLineSerial;
int digitalRead(int){return 1;} int fpLedYmhRead(){return -1;} const int HIGH=1,KLINE_TX_PIN=17,KLINE_RX_PIN=16;
void fpKlineIdlePins(int,int){}
std::vector<std::string> statuses; void fpYmhStatus(const char* x){statuses.emplace_back(x);}
bool fpR50DiagArmed=false,fpR51Generic=false,fpR22CoPending=false,fpR6NeedsCycle=false,fpR53SecondBoot=false,fpR53OffDelay=false,fpR56DiagIntent=false,fpR8Recording=false,fpR51BootAck=false,fpYmhConnected=false,fpR17FiEvidence=false,fpR55CoBenchEnabled=false;
uint32_t fpR58FiStarted=0,fpR53OffStarted=0,fpR50NextProbeUs=0,fpR51AckMs=0,fpR55CoLastUs=0;
unsigned fpR8TraceCount=0;bool guard=true;bool fpR6Guard(){return guard;}
enum class FPYmhMode{Off,FI}; FPYmhMode fpYmhMode=FPYmhMode::Off;
void fpYmhStop(){fpR50DiagArmed=fpR51Generic=fpR22CoPending=fpR53OffDelay=fpR53SecondBoot=fpR56DiagIntent=fpR51BootAck=fpYmhConnected=false;}
bool ack=false; unsigned exchangeMs=0,exchanges=0;bool fpR6Exchange(uint8_t,uint8_t (&f)[5],bool){++exchanges;nowMs+=exchangeMs;f[0]=0;return ack;}
bool fpR50ArmBoot(){fpR58FiStarted=millis();fpR50NextProbeUs=micros();fpR50DiagArmed=true;fpYmhStatus("ymh_key_off");return true;}
void fpR53BeginOffDelay(){fpR50DiagArmed=true;fpR53OffDelay=true;fpR53OffStarted=millis();fpYmhStatus("ymh_key_on");}
unsigned diag=0;void fpR50CompleteEntry(uint8_t (&)[5]){++diag;}
struct CoProbe{void start(){}}fpR55CoProbe;void fpR55CoFinish(const char*){}void fpR55CoTick(){}void fpR6DiagFail(const char*){}
bool fpR51ObdArmed=false,fpR51ObdExt=false,canAck=false,canLink=false;uint32_t fpR51ObdRate=500,fpR51ObdEpoch=0,fpR51ObdNext=0,fpR58ObdStarted=0,obdSupported=0;std::atomic<uint32_t> fpBtEpoch{0};
bool obdCanGuard(){return guard;} void fpR51ObdCancel(){fpR51ObdArmed=false;}void obdStop(){canLink=false;} const char* obdName(){return "CAN";} unsigned canProbeMs=0;
bool obdCanConnect(uint32_t,bool){nowMs+=canProbeMs;canLink=canAck;return canAck;}
'''
code+='\n'+helper+'\n'+extract('static void fpR58FiTimeout()')+'\n'+extract('static void fpR50DiagWaitTick()')+'\n'+extract('static void fpR58ObdTimeout()')+'\n'+extract('static void fpR51ObdTick()')
code+=r'''
void armFi(uint32_t at,bool generic=true){fpYmhStop();nowMs=at;fpR51Generic=generic;fpR50ArmBoot();ack=false;exchangeMs=0;statuses.clear();sends=0;}
void armObd(uint32_t at){nowMs=at;fpR58ObdStarted=fpR51ObdNext=at;fpR51ObdArmed=true;canAck=false;canProbeMs=0;sends=0;}
int main(){
 assert(!fpR58WaitExpired(29999,0)&&fpR58WaitExpired(30000,0));assert(fpR58WaitExpired(29999,UINT32_MAX));cout<<"PASS timer boundary and millis rollover\n";
 armFi(100);nowMs=30099;fpR50DiagWaitTick();assert(fpR50DiagArmed&&sends==0);nowMs=30100;fpR50DiagWaitTick();assert(!fpR50DiagArmed&&sends==1&&statuses.back()=="ymh_connect_failed");fpR50DiagWaitTick();assert(sends==1);cout<<"PASS FI no ACK, one timeout result\n";
 armFi(100);nowMs=5000;ack=true;fpR50DiagWaitTick();assert(!fpR50DiagArmed&&fpR51BootAck&&statuses.back()=="ymh_connected");cout<<"PASS FI early ACK\n";
 armFi(100);nowMs=30099;ack=true;exchangeMs=2;fpR50DiagWaitTick();assert(!fpR50DiagArmed&&statuses.back()=="ymh_connect_failed");cout<<"PASS FI late ACK rejected\n";
 armFi(100,false);ack=true;nowMs=400;fpR50DiagWaitTick();assert(fpR53OffDelay);nowMs=5399;fpR50DiagWaitTick();assert(fpR53OffDelay);nowMs=5400;fpR50DiagWaitTick();assert(fpR53SecondBoot&&fpR58FiStarted==5400);ack=false;nowMs=35399;fpR50DiagWaitTick();assert(fpR50DiagArmed);nowMs=35400;fpR50DiagWaitTick();assert(!fpR50DiagArmed&&statuses.back()=="ymh_disconnected");cout<<"PASS independent second DIAG window after 5s quiet interval\n";
 armFi(100,false);ack=true;nowMs=400;fpR50DiagWaitTick();nowMs=5400;fpR50DiagWaitTick();nowMs=6000;fpR50DiagWaitTick();assert(diag==1&&!fpR50DiagArmed);cout<<"PASS second ACK triggers existing DIAG immediately\n";
 armFi(100);SerialBT.client=false;fpR50DiagWaitTick();assert(!fpR50DiagArmed&&sends==0);SerialBT.client=true;cout<<"PASS FI disconnect cancels\n";
 armObd(100);nowMs=30099;fpR51ObdTick();assert(fpR51ObdArmed&&sends==0);nowMs=30100;fpR51ObdTick();assert(!fpR51ObdArmed&&!canLink&&sends==1);fpR51ObdTick();assert(sends==1);cout<<"PASS OBD2 timeout once and cleanup\n";
 armObd(100);canAck=true;nowMs=900;fpR51ObdTick();assert(!fpR51ObdArmed&&canLink&&sends==1);cout<<"PASS OBD2 early response\n";
 armObd(100);canAck=true;canProbeMs=2;nowMs=30099;fpR51ObdTick();assert(!fpR51ObdArmed&&!canLink&&sends==1);cout<<"PASS OBD2 late response rejected\n";
 armObd(100);SerialBT.client=false;fpR51ObdTick();assert(!fpR51ObdArmed&&!canLink&&sends==0);cout<<"PASS OBD2 disconnect cancels\n";
}
'''
Path('test_r58.cpp').write_text(code)
subprocess.run(['g++','-std=c++17','test_r58.cpp','-o','/tmp/fp_r58_test'],check=True)
subprocess.run(['/tmp/fp_r58_test'],check=True)
assert 'Duplicate CONNECT; original deadline retained' in s
assert s.count('fpR58FiStarted=millis();')==1 and s.count('fpR58ObdStarted=fpR51ObdNext;')==1
print('PASS static duplicate connect retains deadline')
if Path('R57_main.cpp').exists():
    o=Path('R57_main.cpp').read_text()
    assert s.split('// R58: independent')[0]==o.split('static uint32_t fpR51ObdRate=')[0]
    print('PASS original pre-OBD source prefix unchanged')
