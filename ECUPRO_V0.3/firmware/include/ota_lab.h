#pragma once
#include <Arduino.h>
#include <esp_ota_ops.h>
#include <mbedtls/md.h>
#include <cstring>
#include "ecupro_public_keys.h"
#include "ecupro_version.h"
#include "signed_verify.h"
namespace ota_lab {
// Signed ticket: domain + LE versionCode + LE image length + SHA256.
static constexpr char domain[]="ECUPRO:OTA:V1:ECUPRO-C3:";
static constexpr uint8_t magic=0xA5;
static uint32_t le32(const uint8_t* p){return uint32_t(p[0])|uint32_t(p[1])<<8|uint32_t(p[2])<<16|uint32_t(p[3])<<24;}
static bool rollbackConfigured(){
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE) && CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
    return true;
#else
    return false;
#endif
}
static bool permitted(){
#if defined(ECUPRO_OTA_LAB_NO_ROLLBACK) && ECUPRO_OTA_LAB_NO_ROLLBACK
    return true;
#else
    return rollbackConfigured();
#endif
}
// Called once during startup after minimum self-test, if bootloader supports pending state.
static void selfTest(bool ok){esp_ota_img_states_t state;const auto running=esp_ota_get_running_partition();if(running&&esp_ota_get_state_partition(running,&state)==ESP_OK&&state==ESP_OTA_IMG_PENDING_VERIFY){if(ok){if(esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK)esp_ota_mark_app_invalid_rollback_and_reboot();}else esp_ota_mark_app_invalid_rollback_and_reboot();}}
class Transfer {
    const esp_partition_t* part=nullptr;esp_ota_handle_t handle=0;mbedtls_md_context_t hash;
    bool active=false,armed=false;uint32_t last=0,total=0,offset=0;uint8_t expected[32]={};
public:
    Transfer(){mbedtls_md_init(&hash);}
    bool maintenance()const{return armed;}
    bool arm(){abort();if(!permitted())return false;armed=true;last=millis();return true;}
    void abort(){if(active)esp_ota_abort(handle);active=false;armed=false;part=nullptr;offset=total=0;mbedtls_md_free(&hash);mbedtls_md_init(&hash);}
    bool expired()const{return armed&&uint32_t(millis()-last)>(active?20000u:120000u);}
    // return text ACK only after successful flash write. Any failure disarms.
    String packet(const uint8_t* p,size_t n,bool& reboot){
        reboot=false;if(!armed||n<2||p[0]!=magic)return "!O:ERR:ARM";
        if(p[1]==4){abort();return "!O:ABORT";}
        if(p[1]==1){
            if(active||n<51||n>115)return fail("BEGIN");
            const uint32_t code=le32(p+2),len=le32(p+6);const size_t sn=p[42];
            if(code<=ECUPRO_FW_CODE||!len||sn<8||sn>72||n!=43+sn)return fail("META");
            uint8_t msg[sizeof(domain)-1+40];memcpy(msg,domain,sizeof(domain)-1);memcpy(msg+sizeof(domain)-1,p+2,40);
            if(!verifySigned(OTA_PUBLIC,sizeof(OTA_PUBLIC),msg,sizeof(msg),p+43,sn))return fail("SIG");
            const auto running=esp_ota_get_running_partition();part=esp_ota_get_next_update_partition(nullptr);
            if(!running||!part||part==running||part->address==running->address||len>part->size)return fail("PART");
            auto md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
            if(!md||mbedtls_md_setup(&hash,md,0)||mbedtls_md_starts(&hash))return fail("HASH");
            if(esp_ota_begin(part,len,&handle)!=ESP_OK)return fail("ERASE");
            active=true;total=len;offset=0;memcpy(expected,p+10,32);last=millis();return "!O:0";
        }
        if(!active)return fail("STATE");
        if(p[1]==2){
            if(n<7||le32(p+2)!=offset||n-6>total-offset)return fail("OFFSET");
            if(esp_ota_write(handle,p+6,n-6)!=ESP_OK||mbedtls_md_update(&hash,p+6,n-6))return fail("WRITE");
            offset+=n-6;last=millis();return String("!O:")+String(offset);
        }
        if(p[1]==3&&n==2){
            uint8_t actual[32];if(offset!=total||mbedtls_md_finish(&hash,actual)||memcmp(actual,expected,32))return fail("DIGEST");
            const auto target=part;const auto rc=esp_ota_end(handle);active=false;abort();
            if(rc!=ESP_OK||esp_ota_set_boot_partition(target)!=ESP_OK)return "!O:ERR:IMAGE";
            reboot=true;return "!O:BOOT";
        }
        return fail("CMD");
    }
private:
    String fail(const char* why){abort();return String("!O:ERR:")+why;}
};
}
