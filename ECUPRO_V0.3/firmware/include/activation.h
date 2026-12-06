#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <esp_system.h>
#if __has_include(<esp_mac.h>)
#include <esp_mac.h>
#endif
#include <mbedtls/md.h>
#include "activation_key.h"
namespace activation {
static bool unlocked=false;
static String sn;
static char line[96];
static size_t used=0;
static bool overflow=false;
static bool expected(uint8_t out[32]) {
    if(sn.length()!=12) return false;
    String msg=String("ECUPRO:V1:")+sn;
    auto md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return md && mbedtls_md_hmac(md,ECUPRO_KEY,sizeof(ECUPRO_KEY),reinterpret_cast<const unsigned char*>(msg.c_str()),msg.length(),out)==0;
}
static bool equal(const uint8_t* a,const uint8_t* b) {
    volatile uint8_t diff=0; for(size_t i=0;i<32;i++) diff|=a[i]^b[i]; return diff==0;
}
static bool verify() {
    uint8_t stored[32], want[32]; Preferences p;
    if(!expected(want)||!p.begin("ecupro_act",true)) return false;
    bool ok=p.getBytesLength("token")==32 && p.getBytes("token",stored,32)==32 && equal(stored,want);
    p.end(); return ok;
}
static int nibble(char c) { if(c>='0'&&c<='9') return c-'0'; if(c>='A'&&c<='F') return c-'A'+10; if(c>='a'&&c<='f') return c-'a'+10; return -1; }
static bool save(const char* hex) {
    uint8_t token[32],want[32]; if(strlen(hex)!=64||!expected(want)) return false;
    for(size_t i=0;i<32;i++) { int a=nibble(hex[i*2]),b=nibble(hex[i*2+1]); if(a<0||b<0)return false; token[i]=(a<<4)|b; }
    if(!equal(token,want)) return false;
    Preferences p; if(!p.begin("ecupro_act",false))return false;
    bool ok=p.putBytes("token",token,32)==32; p.end(); return ok&&verify();
}
static void begin() {
    uint8_t mac[6]; char id[13];
    if(esp_efuse_mac_get_default(mac)==ESP_OK) { snprintf(id,sizeof(id),"%02X%02X%02X%02X%02X%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]); sn=id; }
    unlocked=verify(); Serial.println(unlocked?"ACT:UNLOCKED":"ACT:LOCKED");
}
static bool command(const char* s) {
    if(!strcmp(s,"GET_SN")) { Serial.print("ACT:SN:"); Serial.println(sn); }
    else if(!strcmp(s,"GET_FW")) Serial.println("ACT:FW:R06-C3C");
    else if(!strcmp(s,"GET_LOCK")) Serial.println(unlocked?"ACT:UNLOCKED":"ACT:LOCKED");
    else if(!strcmp(s,"VERIFY")) Serial.println(verify()?"ACT:VALID":"ACT:INVALID");
    else if(!strncmp(s,"ACTIVATE ",9)) {
        if(unlocked) Serial.println("ACT:ALREADY_ACTIVE");
        else Serial.println(save(s+9)?"ACT:SAVED_REBOOT_REQUIRED":"ACT:REJECTED");
    } else if(!strcmp(s,"REBOOT")) { Serial.println("ACT:REBOOTING"); delay(200); ESP.restart(); }
    else return false;
    return true;
}
// Shared serial parser; oversized lines discarded completely.
static void poll(void (*diagnostic)(String)) {
    while(Serial.available()) { int c=Serial.read();
        if(c=='\r'||c=='\n') { if(!overflow&&used) { line[used]=0; if(!command(line)) { if(unlocked&&used<24) diagnostic(String(line)); else if(!unlocked) Serial.println("ACT:LOCKED"); } } used=0; overflow=false; }
        else if(!overflow) { if(used<sizeof(line)-1) line[used++]=char(c); else overflow=true; }
    }
}
}
