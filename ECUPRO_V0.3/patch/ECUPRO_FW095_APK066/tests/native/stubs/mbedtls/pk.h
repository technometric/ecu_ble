#pragma once
#include <openssl/evp.h>
#include <openssl/x509.h>
using mbedtls_pk_context=EVP_PKEY*;
inline void mbedtls_pk_init(mbedtls_pk_context* p){*p=nullptr;}
inline void mbedtls_pk_free(mbedtls_pk_context* p){EVP_PKEY_free(*p);*p=nullptr;}
inline int mbedtls_pk_parse_public_key(mbedtls_pk_context* k,const unsigned char* b,size_t n){*k=d2i_PUBKEY(nullptr,&b,n);return *k?0:-1;}
inline int mbedtls_pk_verify(mbedtls_pk_context* k,int,const unsigned char* hash,size_t n,const unsigned char* sig,size_t len){auto c=EVP_PKEY_CTX_new(*k,nullptr);if(!c)return -1;bool ok=EVP_PKEY_verify_init(c)>0&&EVP_PKEY_CTX_set_signature_md(c,EVP_sha256())>0&&EVP_PKEY_verify(c,sig,len,hash,n)>0;EVP_PKEY_CTX_free(c);return ok?0:-1;}
