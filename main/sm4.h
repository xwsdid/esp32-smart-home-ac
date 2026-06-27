/**
 * @file  sm4.h
 * @brief 纯软件 SM4-GCM 加密/解密
 *
 * mbedtls 4.x 不含 SM4, 此模块独立实现 SM4 块密码 + GCM 模式
 */
#ifndef SM4_H
#define SM4_H
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define SM4_BLOCK_SIZE  16
#define SM4_KEY_SIZE    16

/**
 * @brief SM4-GCM 加密
 * @param key        16 字节密钥
 * @param plaintext  明文
 * @param plain_len  明文长度
 * @param iv         12 字节 nonce
 * @param ciphertext 输出密文 (长度 = plain_len)
 * @param tag        输出 16 字节认证标签
 */
void sm4_gcm_encrypt(const uint8_t *key,
                     const uint8_t *plaintext, size_t plain_len,
                     const uint8_t *iv,
                     uint8_t *ciphertext,
                     uint8_t *tag);

/**
 * @brief SM4-GCM 解密 + 认证
 * @return true 认证通过, false 失败
 */
bool sm4_gcm_decrypt(const uint8_t *key,
                     const uint8_t *ciphertext, size_t cipher_len,
                     const uint8_t *iv,
                     const uint8_t *tag,
                     uint8_t *plaintext);

#endif
