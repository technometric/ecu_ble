#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <esp_system.h>
#if __has_include(<esp_mac.h>)
#include <esp_mac.h>
#endif
#include "ecupro_public_keys.h"
#include "ecupro_version.h"
#include "signed_verify.h"
namespace activation {
static bool unlocked=false;
static String sn;
static char line[192]; static size_t used=0; static bool overflow=false;
static bool valid(const uint8_t* sig,size_t n){
    if(sn.length()!=12||n<8||n>72)return false;
    const String msg=String("ECUPRO:ACT:V2:ECUPRO-C3:")+sn;
    return verifySigned(ACT_PUBLIC,sizeof(ACT_PUBLIC),(const uint8_t*)msg.c_str(),msg.length(),sig,n);
}
static bool verify(){
    Preferences p; uint8_t sig[72]; if(!p.begin("ecupro_act",true))return false;
    const size_t n=p.getBytesLength("sig_v2");
    const bool ok=n>=8&&n<=sizeof(sig)&&p.getBytes("sig_v2",sig,n)==n&&valid(sig,n);p.end();return ok;
}
static int nibble(char c){if(c>='0'&&c<='9')return c-'0';if(c>='A'&&c<='F')return c-'A'+10;if(c>='a'&&c<='f')return c-'a'+10;return -1;}
static bool save(const char* hex){
    size_t n=strlen(hex);if(n%2||n<16||n>144)return false;n/=2;uint8_t sig[72];
    for(size_t i=0;i<n;i++){int a=nibble(hex[2*i]),b=nibble(hex[2*i+1]);if(a<0||b<0)return false;sig[i]=(a<<4)|b;}
    if(!valid(sig,n))return false;Preferences p;if(!p.begin("ecupro_act",false))return false;
    bool ok=p.putBytes("sig_v2",sig,n)==n;p.end();return ok&&verify();
}
static void begin(){uint8_t mac[6];char id[13];if(esp_efuse_mac_get_default(mac)==ESP_OK){snprintf(id,sizeof(id),"%02X%02X%02X%02X%02X%02X",mac[0],mac[1],mac[2],mac[3],mac[4],mac[5]);sn=id;}unlocked=verify();Serial.println(unlocked?"ACT:UNLOCKED":"ACT:LOCKED");}
static bool command(const char* s){
    if(!strcmp(s,"GET_SN")){Serial.print("ACT:SN:");Serial.println(sn);}
    else if(!strcmp(s,"GET_FW"))Serial.println("ACT:FW:" ECUPRO_FW_VERSION);
    else if(!strcmp(s,"GET_LOCK"))Serial.println(unlocked?"ACT:UNLOCKED":"ACT:LOCKED");
    else if(!strcmp(s,"VERIFY"))Serial.println(verify()?"ACT:VALID":"ACT:INVALID");
    else if(!strncmp(s,"ACTIVATE ",9))Serial.println(unlocked?"ACT:ALREADY_ACTIVE":save(s+9)?"ACT:SAVED_REBOOT_REQUIRED":"ACT:REJECTED");
    else if(!strcmp(s,"REBOOT")){Serial.println("ACT:REBOOTING");delay(200);ESP.restart();}
    else return false;return true;
}
static void poll(void (*diagnostic)(String)){
    while(Serial.available()){int c=Serial.read();if(c=='\r'||c=='\n'){if(!overflow&&used){line[used]=0;if(!command(line)){if(unlocked&&used<24)diagnostic(String(line));else if(!unlocked)Serial.println("ACT:LOCKED");}}used=0;overflow=false;}else if(!overflow){if(used<sizeof(line)-1)line[used++]=char(c);else overflow=true;}}
}
}
