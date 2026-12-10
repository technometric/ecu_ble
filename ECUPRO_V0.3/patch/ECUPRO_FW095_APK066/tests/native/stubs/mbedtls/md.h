#pragma once
#include <openssl/evp.h>
#define MBEDTLS_MD_SHA256 1
using mbedtls_md_context_t=EVP_MD_CTX*;
inline const EVP_MD* mbedtls_md_info_from_type(int){return EVP_sha256();}
inline void mbedtls_md_init(mbedtls_md_context_t* c){*c=nullptr;}
inline void mbedtls_md_free(mbedtls_md_context_t* c){EVP_MD_CTX_free(*c);*c=nullptr;}
inline int mbedtls_md_setup(mbedtls_md_context_t* c,const EVP_MD*,int){*c=EVP_MD_CTX_new();return *c?0:-1;}
inline int mbedtls_md_starts(mbedtls_md_context_t* c){return EVP_DigestInit_ex(*c,EVP_sha256(),nullptr)==1?0:-1;}
inline int mbedtls_md_update(mbedtls_md_context_t* c,const unsigned char* p,size_t n){return EVP_DigestUpdate(*c,p,n)==1?0:-1;}
inline int mbedtls_md_finish(mbedtls_md_context_t* c,unsigned char* p){return EVP_DigestFinal_ex(*c,p,nullptr)==1?0:-1;}
inline int mbedtls_md(const EVP_MD* md,const unsigned char* p,size_t n,unsigned char* o){return EVP_Digest(p,n,o,nullptr,md,nullptr)==1?0:-1;}
