#include <fstream>
#include <vector>
#include <cassert>
#include <iostream>
#include "ota_lab.h"
static esp_partition_t running{0x10000,0x140000},target{0x150000,0x140000};
static std::vector<uint8_t> old,output;static unsigned erases=0,boots=0;static bool corrupt=false;static bool baseValid=true;
int esp_partition_read(const esp_partition_t* p,size_t off,void* buf,size_t n){auto& v=p==&running?old:output;if(off>v.size()||n>v.size()-off)return -1;memcpy(buf,v.data()+off,n);return 0;}
const esp_partition_t* esp_ota_get_running_partition(){return &running;} const esp_partition_t* esp_ota_get_next_update_partition(const esp_partition_t*){return &target;}
int esp_ota_get_state_partition(const esp_partition_t*,esp_ota_img_states_t* s){*s=baseValid?ESP_OTA_IMG_VALID:ESP_OTA_IMG_PENDING_VERIFY;return 0;} int esp_ota_mark_app_valid_cancel_rollback(){return 0;} int esp_ota_mark_app_invalid_rollback_and_reboot(){return 0;}
int esp_ota_begin(const esp_partition_t* p,size_t,esp_ota_handle_t* h){assert(p==&target);erases++;output.clear();*h=1;return 0;}
int esp_ota_write(esp_ota_handle_t,const void* p,size_t n){auto b=static_cast<const uint8_t*>(p);output.insert(output.end(),b,b+n);return 0;}
int esp_ota_end(esp_ota_handle_t){if(corrupt&&!output.empty())output.back()^=1;return 0;}
int esp_ota_abort(esp_ota_handle_t){return 0;} int esp_ota_set_boot_partition(const esp_partition_t* p){assert(p==&target);boots++;return 0;}
std::vector<uint8_t> read(const char* p){std::ifstream f(p,std::ios::binary);return {std::istreambuf_iterator<char>(f),{}};}
int main(int argc,char**argv){assert(argc==4);old=read(argv[1]);auto newImage=read(argv[2]),wire=read(argv[3]);std::vector<std::vector<uint8_t>> packets;
for(size_t pos=0;pos<wire.size();){auto n=wire[pos]|uint16_t(wire[pos+1])<<8;pos+=2;packets.emplace_back(wire.begin()+pos,wire.begin()+pos+n);pos+=n;}
ota_lab::Transfer t;bool reboot=false;auto send=[&](const std::vector<uint8_t>& p){return t.packet(p.data(),p.size(),reboot);};
auto remote=[&](const std::vector<uint8_t>& p,bool idle=true){return t.remotePacket(p.data(),p.size(),idle,reboot);};
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
assert(remote({0xa5,2})=="!O:ERR:ARM");
assert(remote(packets[0],false)=="!O:ERR:DIAG_BUSY");
baseValid=false;assert(remote(packets[0])=="!O:ERR:BASE_STATE");baseValid=true;
auto invalid=packets[0];invalid.back()^=1;assert(remote(invalid)=="!O:ERR:SIG");assert(!t.maintenance());
old[100]^=1;assert(remote(packets[0])=="!O:ERR:BASE_HASH");old[100]^=1;assert(erases==0&&boots==0&&!t.maintenance());
assert(remote(packets[0])=="!O:0");assert(t.maintenance());assert(remote({0xa5,4})=="!O:ABORT");assert(!t.maintenance());
for(auto& p:packets)assert(remote(p).rfind("!O:ERR:",0)!=0);assert(reboot&&boots==1&&output==newImage);
std::cout<<"Remote: busy, invalid base state, unsigned/corrupt ticket, wrong base, abort, valid delta PASS\n";
erases=boots=0;
#else
assert(remote(packets[0])=="!O:ERR:ROLLBACK");assert(erases==0&&boots==0);std::cout<<"Lab override cannot enable remote OTA without rollback config PASS\n";
#endif
assert(t.arm());old[100]^=1;assert(send(packets[0])=="!O:ERR:BASE_HASH");assert(erases==0&&boots==0);old[100]^=1;
assert(t.arm());auto bad=packets[0];bad.back()^=1;assert(send(bad)=="!O:ERR:SIG");assert(erases==0);
assert(t.arm());assert(send(packets[0])=="!O:0");std::vector<uint8_t> bounds={0xa5,6,0,0,0,0,0xff,0xff,0xff,0xff,1,0,0,0};assert(send(bounds)=="!O:ERR:COPY_RANGE");assert(boots==0);
assert(t.arm());assert(send(packets[0])=="!O:0");assert(send({0xa5,4})=="!O:ABORT");assert(boots==0);
assert(t.arm());for(size_t i=0;i+1<packets.size();++i){auto p=packets[i];if(p[1]==2)p.back()^=1;auto r=send(p);assert(r.rfind("!O:ERR:",0)!=0);}assert(send(packets.back())=="!O:ERR:DIGEST");assert(boots==0);
assert(t.arm());for(size_t i=0;i+1<packets.size();++i)send(packets[i]);corrupt=true;assert(send(packets.back())=="!O:ERR:READBACK");assert(boots==0);corrupt=false;
assert(t.arm());for(auto& p:packets) {auto r=send(p);assert(r.rfind("!O:ERR:",0)!=0);}assert(reboot&&boots==1&&output==newImage);
std::cout<<"Native mock: base hash, signature, copy bounds, abort, digest, readback, valid commit PASS\n";
}
