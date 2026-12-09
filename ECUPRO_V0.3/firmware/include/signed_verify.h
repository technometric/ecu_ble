#pragma once
#include <mbedtls/pk.h>
#include <mbedtls/md.h>
#include <stdint.h>
#include <stddef.h>
inline bool verifySigned(const uint8_t* key,size_t keyLen,const uint8_t* msg,size_t len,const uint8_t* sig,size_t sigLen){
    uint8_t digest[32]; const auto md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if(!md || mbedtls_md(md,msg,len,digest))return false;
    mbedtls_pk_context pk;mbedtls_pk_init(&pk);
    int rc=mbedtls_pk_parse_public_key(&pk,key,keyLen);
    if(!rc)rc=mbedtls_pk_verify(&pk,MBEDTLS_MD_SHA256,digest,sizeof(digest),sig,sigLen);
    mbedtls_pk_free(&pk);return rc==0;
}
