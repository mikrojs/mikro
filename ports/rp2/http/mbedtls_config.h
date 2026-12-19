/* mbedTLS for fetch on the Pico 2 W: a TLS 1.2 client with ECDHE key exchange,
 * AES-GCM and ChaCha20-Poly1305, as the ESP32 firmware's sdkconfig.defaults
 * picks. Included through the SDK's pico_mbedtls_config.h. */
#pragma once

/* ── Platform ──────────────────────────────────────────────────── */
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_DEPRECATED_REMOVED
/* No entropy module: mik__http_entropy (mik_http_rp2.cpp) seeds CTR_DRBG from
 * pico_rand, which mixes in the RP2350's TRNG. */
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
/* No MBEDTLS_HAVE_TIME_DATE: certificate dates are not checked, as with
 * ESP-IDF's default, and the clock is unset until SNTP runs. */

/* ── Symmetric crypto and hashes ───────────────────────────────── */
#define MBEDTLS_AES_C
/* Tables in flash rather than generated into 8 KB of RAM. */
#define MBEDTLS_AES_ROM_TABLES
#define MBEDTLS_AES_FEWER_TABLES
#define MBEDTLS_GCM_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_CTR_DRBG_C
#define MBEDTLS_MD_C
/* Only to parse roots that sign themselves with SHA-1 (DigiCert Global Root
 * CA and others); the default X.509 profile still rejects SHA-1 in a chain. */
#define MBEDTLS_SHA1_C
/* Software SHA-256: the RP2350's SHA block holds one hash at a time, and a
 * TLS handshake keeps several open (MBEDTLS_SHA256_ALT would deadlock). */
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA256_SMALLER
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_SHA512_SMALLER

/* ── Public key ────────────────────────────────────────────────── */
#define MBEDTLS_BIGNUM_C
/* 4096-bit RSA keys at most. */
#define MBEDTLS_MPI_MAX_SIZE 512
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM
/* Smallest precomputation: less heap per scalar multiplication. */
#define MBEDTLS_ECP_WINDOW_SIZE 2
#define MBEDTLS_ECP_FIXED_POINT_OPTIM 0
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_OID_C
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C

/* ── X.509 ─────────────────────────────────────────────────────── */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
/* Roots stay DER in flash; the handshake parses only the one it needs. */
#define MBEDTLS_X509_TRUSTED_CERTIFICATE_CALLBACK

/* ── TLS ───────────────────────────────────────────────────────── */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
/* A server may send 16 KB records whatever the client asks for. Requests
 * are small; larger bodies split across more records. */
#define MBEDTLS_SSL_IN_CONTENT_LEN 16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN 2048
