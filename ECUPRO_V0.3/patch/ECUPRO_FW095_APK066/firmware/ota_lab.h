#pragma once
#include <Arduino.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <mbedtls/md.h>
#include <cstring>
#include "ecupro_public_keys.h"
#include "ecupro_version.h"
#include "signed_verify.h"
namespace ota_lab {
static constexpr char domain[]="ECUPRO:OTA:V1:ECUPRO-C3:";
static constexpr char deltaDomain[]="ECUPRO:DELTA:V1:ECUPRO-C3:";
static constexpr uint8_t magic=0xA5;
static constexpr uint32_t maxCopy=65536;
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
static void selfTest(bool ok){esp_ota_img_states_t state;const auto running=esp_ota_get_running_partition();if(running&&esp_ota_get_state_partition(running,&state)==ESP_OK&&state==ESP_OTA_IMG_PENDING_VERIFY){if(ok){if(esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK)esp_ota_mark_app_invalid_rollback_and_reboot();}else esp_ota_mark_app_invalid_rollback_and_reboot();}}
class Transfer {
    const esp_partition_t *part=nullptr,*base=nullptr;
    esp_ota_handle_t handle=0;mbedtls_md_context_t hash;
    bool active=false,armed=false,delta=false;uint32_t last=0,total=0,offset=0,baseLen=0;uint8_t expected[32]={};
    uint8_t buffer[1024];
    bool partitionMatches(const esp_partition_t* p,uint32_t len,const uint8_t* want){
        mbedtls_md_context_t h;mbedtls_md_init(&h);
        auto md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
        bool ok=md&&!mbedtls_md_setup(&h,md,0)&&!mbedtls_md_starts(&h);
        for(uint32_t at=0;ok&&at<len;){size_t n=len-at<sizeof(buffer)?len-at:sizeof(buffer);
            ok=esp_partition_read(p,at,buffer,n)==ESP_OK&&!mbedtls_md_update(&h,buffer,n);at+=n;
            if((at%8192)==0)delay(1);
        }
        uint8_t actual[32];ok=ok&&!mbedtls_md_finish(&h,actual)&&!memcmp(actual,want,32);
        mbedtls_md_free(&h);return ok;
    }
    bool append(const uint8_t* p,size_t n){
        if(n>total-offset||esp_ota_write(handle,p,n)!=ESP_OK||mbedtls_md_update(&hash,p,n))return false;
        offset+=n;return true;
    }
public:
    Transfer(){mbedtls_md_init(&hash);}
    bool maintenance()const{return armed;}
    bool arm(){abort();if(!permitted())return false;armed=true;last=millis();return true;}
    void abort(){if(active)esp_ota_abort(handle);active=false;armed=false;delta=false;part=base=nullptr;offset=total=baseLen=0;mbedtls_md_free(&hash);mbedtls_md_init(&hash);}
    bool expired()const{return armed&&uint32_t(millis()-last)>(active?20000u:120000u);}
    // Remote authorization is the signed DELTA BEGIN itself, not an unsigned ARM command.
    // Bench override never permits remote OTA without rollback configuration and a VALID base.
    String remotePacket(const uint8_t* p,size_t n,bool idle,bool& reboot){
        reboot=false;
        if(armed)return packet(p,n,reboot); // USB bench path / already admitted transaction
        if(n<2||p[0]!=magic||p[1]!=5)return "!O:ERR:ARM";
        if(!idle)return "!O:ERR:DIAG_BUSY";
        if(!rollbackConfigured())return "!O:ERR:ROLLBACK";
        const auto running=esp_ota_get_running_partition();esp_ota_img_states_t state;
        if(!running||esp_ota_get_state_partition(running,&state)!=ESP_OK||state!=ESP_OTA_IMG_VALID)
            return "!O:ERR:BASE_STATE";
        if(!arm())return "!O:ERR:ROLLBACK";
        // packet() validates signature, version and exact base SHA256 before any erase.
        return packet(p,n,reboot);
    }
    String packet(const uint8_t* p,size_t n,bool& reboot){
        reboot=false;if(!armed||n<2||p[0]!=magic)return "!O:ERR:ARM";
        if(p[1]==4){abort();return "!O:ABORT";}
        if(p[1]==1||p[1]==5){
            // Full: 40-byte target metadata. Delta: target + base length + base SHA256 (76 bytes).
            bool isDelta=p[1]==5;size_t meta=isDelta?76:40;
            if(active||n<3+meta+8||n>3+meta+72)return fail("BEGIN");
            uint32_t code=le32(p+2),len=le32(p+6);size_t sn=p[2+meta];
            if(code<=ECUPRO_FW_CODE||!len||sn<8||sn>72||n!=3+meta+sn)return fail("META");
            const char* tag=isDelta?deltaDomain:domain;size_t tagLen=strlen(tag);
            uint8_t msg[sizeof(deltaDomain)+76];memcpy(msg,tag,tagLen);memcpy(msg+tagLen,p+2,meta);
            if(!verifySigned(OTA_PUBLIC,sizeof(OTA_PUBLIC),msg,tagLen+meta,p+3+meta,sn))return fail("SIG");
            const auto running=esp_ota_get_running_partition();part=esp_ota_get_next_update_partition(nullptr);
            if(!running||!part||part==running||part->address==running->address||len>part->size)return fail("PART");
            if(isDelta){
                baseLen=le32(p+42);
                if(!baseLen||baseLen>running->size)return fail("BASE_SIZE");
                // Verify the exact running image BEFORE erasing the inactive slot.
                if(!partitionMatches(running,baseLen,p+46))return fail("BASE_HASH");
                base=running;
            }
            auto md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
            if(!md||mbedtls_md_setup(&hash,md,0)||mbedtls_md_starts(&hash))return fail("HASH");
            if(esp_ota_begin(part,len,&handle)!=ESP_OK)return fail("ERASE");
            active=true;delta=isDelta;total=len;offset=0;memcpy(expected,p+10,32);last=millis();return "!O:0";
        }
        if(!active)return fail("STATE");
        if(p[1]==2){
            if(n<7||le32(p+2)!=offset||n-6>total-offset)return fail("OFFSET");
            if(!append(p+6,n-6))return fail("WRITE");
            last=millis();return String("!O:")+String(offset);
        }
        if(p[1]==6){
            // COPY: output offset, source offset, length. Only running app is readable.
            if(!delta||!base||n!=14||le32(p+2)!=offset)return fail("COPY_CMD");
            uint32_t src=le32(p+6),len=le32(p+10);
            if(!len||len>maxCopy||src>baseLen||len>baseLen-src||len>total-offset)return fail("COPY_RANGE");
            for(uint32_t at=0;at<len;){size_t count=len-at<sizeof(buffer)?len-at:sizeof(buffer);
                if(esp_partition_read(base,src+at,buffer,count)!=ESP_OK||!append(buffer,count))return fail("COPY_IO");
                at+=count;if((at%8192)==0)delay(1);
            }
            last=millis();return String("!O:")+String(offset);
        }
        if(p[1]==3&&n==2){
            uint8_t actual[32];if(offset!=total||mbedtls_md_finish(&hash,actual)||memcmp(actual,expected,32))return fail("DIGEST");
            const auto target=part;const auto rc=esp_ota_end(handle);active=false;
            if(rc!=ESP_OK)return fail("IMAGE");
            if(!partitionMatches(target,total,expected))return fail("READBACK");
            abort();
            if(esp_ota_set_boot_partition(target)!=ESP_OK)return "!O:ERR:BOOT_SELECT";
            reboot=true;return "!O:BOOT";
        }
        return fail("CMD");
    }
private:
    String fail(const char* why){abort();return String("!O:ERR:")+why;}
};
}
