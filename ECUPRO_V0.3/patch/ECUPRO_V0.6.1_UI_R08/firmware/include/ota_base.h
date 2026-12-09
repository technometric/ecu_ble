#pragma once
// Foundation only: not wired to R08 BLE callbacks. Public key is provisioned by caller.
#include <Arduino.h>
#include <esp_ota_ops.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <cstring>
namespace ecupro_ota {
class Transfer {
    const esp_partition_t* part=nullptr; esp_ota_handle_t handle=0;
    size_t total=0, offset=0; bool active=false;
    uint8_t expected[32]={}; mbedtls_md_context_t hash;
public:
    Transfer(){mbedtls_md_init(&hash);} ~Transfer(){abort();}
    bool begin(size_t length,const uint8_t digest[32],const uint8_t* sig,size_t sigLen,const uint8_t* publicDer,size_t publicLen){
        abort(); if(!length||!sig||!publicDer||!digest)return false;
        // Signature is over the SHA256 of the exact application image.
        mbedtls_pk_context pk;mbedtls_pk_init(&pk);
        int rc=mbedtls_pk_parse_public_key(&pk,publicDer,publicLen);
        if(!rc)rc=mbedtls_pk_verify(&pk,MBEDTLS_MD_SHA256,digest,32,sig,sigLen);
        mbedtls_pk_free(&pk);if(rc)return false;
        part=esp_ota_get_next_update_partition(nullptr);
        if(!part||part==esp_ota_get_running_partition()||length>part->size)return false;
        if(mbedtls_md_setup(&hash,mbedtls_md_info_from_type(MBEDTLS_MD_SHA256),0)||mbedtls_md_starts(&hash)){abort();return false;}
        if(esp_ota_begin(part,length,&handle)!=ESP_OK){abort();return false;}
        active=true;total=length;offset=0;memcpy(expected,digest,32);return true;
    }
    bool write(size_t at,const uint8_t* bytes,size_t n){
        if(!active||at!=offset||!bytes||!n||n>total-offset)return false;
        if(esp_ota_write(handle,bytes,n)!=ESP_OK||mbedtls_md_update(&hash,bytes,n)){abort();return false;}
        offset+=n;return true;
    }
    size_t received()const{return offset;}
    bool finish(){
        if(!active||offset!=total){abort();return false;}
        uint8_t actual[32];if(mbedtls_md_finish(&hash,actual)||memcmp(actual,expected,32)){abort();return false;}
        const auto p=part;auto rc=esp_ota_end(handle);active=false;abort();
        return rc==ESP_OK&&esp_ota_set_boot_partition(p)==ESP_OK;
    }
    void abort(){if(active)esp_ota_abort(handle);active=false;part=nullptr;total=offset=0;mbedtls_md_free(&hash);mbedtls_md_init(&hash);}
};
}
