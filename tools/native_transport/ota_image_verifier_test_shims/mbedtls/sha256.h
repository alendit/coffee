#ifndef COFFEE_TEST_MBEDTLS_SHA256_H
#define COFFEE_TEST_MBEDTLS_SHA256_H

#include <openssl/evp.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    EVP_MD_CTX *context;
} mbedtls_sha256_context;

static inline void mbedtls_sha256_init(mbedtls_sha256_context *context) {
    context->context = NULL;
}

static inline int mbedtls_sha256_starts(mbedtls_sha256_context *context,
                                        int is224) {
    if (context->context == NULL) context->context = EVP_MD_CTX_new();
    if (context->context == NULL) return -1;
    return EVP_DigestInit_ex(context->context,
                             is224 ? EVP_sha224() : EVP_sha256(), NULL) == 1 ?
        0 : -1;
}

static inline int mbedtls_sha256_update(mbedtls_sha256_context *context,
                                        const uint8_t *input, size_t length) {
    return EVP_DigestUpdate(context->context, input, length) == 1 ? 0 : -1;
}

static inline int mbedtls_sha256_finish(mbedtls_sha256_context *context,
                                        uint8_t output[32]) {
    unsigned int length = 0;
    return EVP_DigestFinal_ex(context->context, output, &length) == 1 &&
           length == 32 ? 0 : -1;
}

static inline void mbedtls_sha256_free(mbedtls_sha256_context *context) {
    EVP_MD_CTX_free(context->context);
    context->context = NULL;
}

#endif
