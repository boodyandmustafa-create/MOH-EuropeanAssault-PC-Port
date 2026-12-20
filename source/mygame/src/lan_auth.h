#pragma once
#include <bcrypt.h>

/* Both endpoints authenticate their role and both nonces. No password is
 * sent. A password is an admission check, not transport encryption. */
enum { HELLO_BYTES=40, PROOF_BYTES=32 };
static int lan_hello(char *hello,char role,const char *name)
{
    memset(hello,0,HELLO_BYTES);
    memcpy(hello,LAN_PREFIX,7);
    hello[7]=role;
    strncpy(hello+8,name,15);
    return !BCryptGenRandom(NULL,(PUCHAR)hello+24,16,BCRYPT_USE_SYSTEM_PREFERRED_RNG);
}
static int lan_proof(char *out,const char *first,const char *second,const char *password)
{
    BCRYPT_ALG_HANDLE alg=NULL;
    unsigned char salt[HELLO_BYTES*2];
    memcpy(salt,first,HELLO_BYTES);
    memcpy(salt+HELLO_BYTES,second,HELLO_BYTES);
    if (!password || !*password) password="Open LAN";
    if (BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,NULL,BCRYPT_ALG_HANDLE_HMAC_FLAG))
        return 0;
    NTSTATUS result=BCryptDeriveKeyPBKDF2(alg,(PUCHAR)password,(ULONG)strlen(password),
        salt,sizeof salt,100000,(PUCHAR)out,PROOF_BYTES,0);
    BCryptCloseAlgorithmProvider(alg,0);
    return result==0;
}
static int lan_verify(const char *proof,const char *first,const char *second,const char *password)
{
    char expected[PROOF_BYTES];
    if (!lan_proof(expected,first,second,password)) return 0;
    unsigned diff=0;
    for (int i=0;i<PROOF_BYTES;i++) diff|=(unsigned char)(expected[i]^proof[i]);
    SecureZeroMemory(expected,sizeof expected);
    return !diff;
}
