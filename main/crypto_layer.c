/**
 * @file  crypto_layer.c
 * @brief 数据层加密实现 — 基于 PSA Crypto (mbedtls 4.x / ESP-IDF v6.x)
 *        支持 AES-256-GCM + SM4-GCM
 */
#include "crypto_layer.h"
#include "esp_log.h"
#include <string.h>

#include "psa/crypto.h"

static const char *TAG_CRYPTO = "CRYPTO";

/* PSA 密钥 ID (提前导入, 全局复用, 避免每次加密都 import) */
static psa_key_id_t s_aes_key_id = 0;
static psa_key_id_t s_sm4_key_id = 0;
static bool s_psa_initialized = false;

/* ======================== PSA 初始化 ======================== */

static bool crypto_psa_init(void)
{
    if (s_psa_initialized) return true;

    psa_status_t status = psa_crypto_init();
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "PSA Crypto 初始化失败: %d", (int)status);
        return false;
    }
    s_psa_initialized = true;
    return true;
}

/* ======================== AES-256-GCM ======================== */

static void crypto_aes_ensure_key(void)
{
    if (s_aes_key_id != 0) return;

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);
    psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attr, AES_KEY_LEN * 8);

    psa_status_t status = psa_import_key(&attr,
                                         CRYPTO_AES_KEY, AES_KEY_LEN,
                                         &s_aes_key_id);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "AES 密钥导入失败: %d", (int)status);
    } else {
        ESP_LOGI(TAG_CRYPTO, "AES-256 密钥已导入 (PSA ID=%lu)", s_aes_key_id);
    }
}

bool crypto_aes_encrypt(const uint8_t *plaintext,  size_t  plain_len,
                        const uint8_t *iv,          size_t  iv_len,
                        uint8_t       *ciphertext, size_t *cipher_len,
                        uint8_t       *tag,         size_t  tag_len)
{
    if (!crypto_psa_init()) return false;
    crypto_aes_ensure_key();
    if (s_aes_key_id == 0) return false;

    size_t out_len = 0;
    psa_status_t status = psa_aead_encrypt(
        s_aes_key_id,
        PSA_ALG_GCM,
        iv, iv_len,
        NULL, 0,            /* 无额外 AAD */
        plaintext, plain_len,
        ciphertext, plain_len + tag_len, &out_len);

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "AES GCM 加密失败: %d", (int)status);
        return false;
    }
    /* PSA 输出格式: [ciphertext][tag], 需要拆开 */
    *cipher_len = plain_len;
    memcpy(tag, ciphertext + plain_len, tag_len);
    return true;
}

bool crypto_aes_decrypt(const uint8_t *ciphertext, size_t  cipher_len,
                        const uint8_t *iv,          size_t  iv_len,
                        const uint8_t *tag,         size_t  tag_len,
                        uint8_t       *plaintext,  size_t *plain_len)
{
    if (!crypto_psa_init()) return false;
    crypto_aes_ensure_key();
    if (s_aes_key_id == 0) return false;

    /* PSA 需要把 [ciphertext][tag] 拼在一起输入 */
    uint8_t combined[512];
    if (cipher_len + tag_len > sizeof(combined)) return false;
    memcpy(combined, ciphertext, cipher_len);
    memcpy(combined + cipher_len, tag, tag_len);

    size_t out_len = 0;
    psa_status_t status = psa_aead_decrypt(
        s_aes_key_id,
        PSA_ALG_GCM,
        iv, iv_len,
        NULL, 0,
        combined, cipher_len + tag_len,
        plaintext, cipher_len, &out_len);

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "AES GCM 解密/认证失败: %d", (int)status);
        return false;
    }
    *plain_len = out_len;
    return true;
}

/* ======================== SM4-GCM (国密) ======================== */

#if CRYPTO_USE_SM4

static void crypto_sm4_ensure_key(void)
{
    if (s_sm4_key_id != 0) return;

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attr, PSA_ALG_GCM);
    psa_set_key_type(&attr, PSA_KEY_TYPE_SM4);
    psa_set_key_bits(&attr, SM4_KEY_LEN * 8);

    psa_status_t status = psa_import_key(&attr,
                                         CRYPTO_SM4_KEY, SM4_KEY_LEN,
                                         &s_sm4_key_id);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "SM4 密钥导入失败: %d", (int)status);
    } else {
        ESP_LOGI(TAG_CRYPTO, "SM4 密钥已导入 (PSA ID=%lu)", s_sm4_key_id);
    }
}

bool crypto_sm4_encrypt(const uint8_t *plaintext,  size_t  plain_len,
                        const uint8_t *iv,          size_t  iv_len,
                        uint8_t       *ciphertext, size_t *cipher_len,
                        uint8_t       *tag,         size_t  tag_len)
{
    if (!crypto_psa_init()) return false;
    crypto_sm4_ensure_key();
    if (s_sm4_key_id == 0) return false;

    size_t out_len = 0;
    psa_status_t status = psa_aead_encrypt(
        s_sm4_key_id,
        PSA_ALG_GCM,
        iv, iv_len,
        NULL, 0,
        plaintext, plain_len,
        ciphertext, plain_len + tag_len, &out_len);

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "SM4 GCM 加密失败: %d", (int)status);
        return false;
    }
    *cipher_len = plain_len;
    memcpy(tag, ciphertext + plain_len, tag_len);
    return true;
}

bool crypto_sm4_decrypt(const uint8_t *ciphertext, size_t  cipher_len,
                        const uint8_t *iv,          size_t  iv_len,
                        const uint8_t *tag,         size_t  tag_len,
                        uint8_t       *plaintext,  size_t *plain_len)
{
    if (!crypto_psa_init()) return false;
    crypto_sm4_ensure_key();
    if (s_sm4_key_id == 0) return false;

    uint8_t combined[512];
    if (cipher_len + tag_len > sizeof(combined)) return false;
    memcpy(combined, ciphertext, cipher_len);
    memcpy(combined + cipher_len, tag, tag_len);

    size_t out_len = 0;
    psa_status_t status = psa_aead_decrypt(
        s_sm4_key_id,
        PSA_ALG_GCM,
        iv, iv_len,
        NULL, 0,
        combined, cipher_len + tag_len,
        plaintext, cipher_len, &out_len);

    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG_CRYPTO, "SM4 GCM 解密/认证失败: %d", (int)status);
        return false;
    }
    *plain_len = out_len;
    return true;
}

#else  /* !CRYPTO_USE_SM4 */

bool crypto_sm4_encrypt(const uint8_t *plaintext,  size_t  plain_len,
                        const uint8_t *iv,          size_t  iv_len,
                        uint8_t       *ciphertext, size_t *cipher_len,
                        uint8_t       *tag,         size_t  tag_len)
{
    ESP_LOGW(TAG_CRYPTO, "SM4 未启用 (CRYPTO_USE_SM4=0)");
    return false;
}

bool crypto_sm4_decrypt(const uint8_t *ciphertext, size_t  cipher_len,
                        const uint8_t *iv,          size_t  iv_len,
                        const uint8_t *tag,         size_t  tag_len,
                        uint8_t       *plaintext,  size_t *plain_len)
{
    ESP_LOGW(TAG_CRYPTO, "SM4 未启用 (CRYPTO_USE_SM4=0)");
    return false;
}

#endif /* CRYPTO_USE_SM4 */
