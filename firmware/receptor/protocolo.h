/*
 * ============================================================
 *  HIDROLINK - PROTOCOLO LoRa (criptografia autenticada)
 * ============================================================
 *  ATENÇÃO: este arquivo deve ser IDÊNTICO em
 *    firmware/transmissor/protocolo.h  e  firmware/receptor/protocolo.h
 *  Para conferir:
 *    diff firmware/transmissor/protocolo.h firmware/receptor/protocolo.h
 *
 *  Quadro LoRa (binário, até 255 bytes):
 *    [0]        versão do protocolo (PROTOCOLO_VERSAO), autenticada como AAD
 *    [1..12]    nonce = direção(1) + boot do remetente(4) + contador(4)
 *                       + aleatório(3)
 *    [13..]     texto cifrado (AES-128-GCM, mesmo tamanho do texto claro)
 *    [últimos 16] tag de autenticação
 *
 *  O GCM recusa qualquer quadro adulterado, cifrado com outra chave ou
 *  vindo da direção errada (tag inválida). O nonce não se repete enquanto
 *  a NVS das placas for preservada: o boot é incrementado e salvo a cada
 *  reinício e o contador nunca volta dentro de um boot (os 3 bytes
 *  aleatórios são proteção extra). Se apagar a flash ("Erase All Flash"),
 *  troque a LORA_AES_KEY nas duas placas.
 * ============================================================
 */
#ifndef PROTOCOLO_H
#define PROTOCOLO_H

#include <Arduino.h>
#include "config.h"
#include <LoRa.h>
#include "mbedtls/gcm.h"

#define LORA_DIR_TX_PARA_RX 0x01
#define LORA_DIR_RX_PARA_TX 0x02
#define LORA_NONCE_LEN 12
#define LORA_TAG_LEN 16
#define LORA_CABECALHO_LEN (1 + LORA_NONCE_LEN)
#define LORA_QUADRO_MAX 255
#define LORA_TEXTO_MAX (LORA_QUADRO_MAX - LORA_CABECALHO_LEN - LORA_TAG_LEN)

enum ResultadoQuadro {
  QUADRO_OK = 0,
  QUADRO_FORMATO_INVALIDO,    // tamanho ou direção errados
  QUADRO_VERSAO_INCOMPATIVEL, // firmware de outra versão na outra placa
  QUADRO_NAO_AUTENTICADO      // chave diferente, adulterado ou corrompido
};

inline void escreverU32(uint8_t *p, uint32_t v) {
  p[0] = v >> 24;
  p[1] = v >> 16;
  p[2] = v >> 8;
  p[3] = v;
}

inline uint32_t lerU32(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

// Cifra e autentica 'texto'. Retorna o tamanho do quadro (0 em erro).
inline size_t selarQuadro(const String &texto, uint8_t direcao, uint32_t boot,
                          uint32_t contador, uint8_t *quadro,
                          size_t capacidade) {
  size_t n = texto.length();
  size_t total = LORA_CABECALHO_LEN + n + LORA_TAG_LEN;
  if (n > LORA_TEXTO_MAX || total > capacidade)
    return 0;

  uint8_t *nonce = quadro + 1;
  quadro[0] = PROTOCOLO_VERSAO;
  nonce[0] = direcao;
  escreverU32(nonce + 1, boot);
  escreverU32(nonce + 5, contador);
  for (int i = 9; i < LORA_NONCE_LEN; i++)
    nonce[i] = (uint8_t)random(0, 256);

  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES,
                              (const unsigned char *)LORA_AES_KEY, 128);
  if (rc == 0)
    rc = mbedtls_gcm_crypt_and_tag(
        &gcm, MBEDTLS_GCM_ENCRYPT, n, nonce, LORA_NONCE_LEN, quadro, 1,
        (const unsigned char *)texto.c_str(), quadro + LORA_CABECALHO_LEN,
        LORA_TAG_LEN, quadro + LORA_CABECALHO_LEN + n);
  mbedtls_gcm_free(&gcm);
  return rc == 0 ? total : 0;
}

// Verifica e decifra um quadro. Em QUADRO_OK preenche o texto claro e o
// (boot, contador) do remetente, que vêm do nonce (autenticado pela tag).
inline ResultadoQuadro abrirQuadro(const uint8_t *quadro, size_t len,
                                   uint8_t direcaoEsperada, String &texto,
                                   uint32_t &boot, uint32_t &contador) {
  if (len < LORA_CABECALHO_LEN + LORA_TAG_LEN || len > LORA_QUADRO_MAX)
    return QUADRO_FORMATO_INVALIDO;
  if (quadro[0] != PROTOCOLO_VERSAO)
    return QUADRO_VERSAO_INCOMPATIVEL;
  const uint8_t *nonce = quadro + 1;
  if (nonce[0] != direcaoEsperada)
    return QUADRO_FORMATO_INVALIDO;

  size_t n = len - LORA_CABECALHO_LEN - LORA_TAG_LEN;
  char claro[LORA_TEXTO_MAX + 1];

  mbedtls_gcm_context gcm;
  mbedtls_gcm_init(&gcm);
  int rc = mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES,
                              (const unsigned char *)LORA_AES_KEY, 128);
  if (rc == 0)
    rc = mbedtls_gcm_auth_decrypt(&gcm, n, nonce, LORA_NONCE_LEN, quadro, 1,
                                  quadro + LORA_CABECALHO_LEN + n,
                                  LORA_TAG_LEN, quadro + LORA_CABECALHO_LEN,
                                  (unsigned char *)claro);
  mbedtls_gcm_free(&gcm);
  if (rc != 0)
    return QUADRO_NAO_AUTENTICADO;

  claro[n] = '\0';
  texto = String(claro);
  boot = lerU32(nonce + 1);
  contador = lerU32(nonce + 5);
  return QUADRO_OK;
}

inline const char *descreverResultado(ResultadoQuadro r) {
  switch (r) {
  case QUADRO_FORMATO_INVALIDO:
    return "formato inválido";
  case QUADRO_VERSAO_INCOMPATIVEL:
    return "versão de protocolo diferente (grave o firmware atual nas DUAS placas)";
  case QUADRO_NAO_AUTENTICADO:
    return "falha de autenticação (chave diferente ou pacote adulterado)";
  default:
    return "ok";
  }
}

// Lê um quadro recebido pelo rádio (0 se não chegou nada).
inline size_t lerQuadroLoRa(uint8_t *buf, size_t capacidade) {
  if (LoRa.parsePacket() <= 0)
    return 0;
  size_t n = 0;
  while (LoRa.available()) {
    int b = LoRa.read();
    if (n < capacidade)
      buf[n++] = (uint8_t)b;
  }
  return n;
}

inline void enviarQuadroLoRa(const uint8_t *quadro, size_t len) {
  LoRa.beginPacket();
  LoRa.write(quadro, len);
  LoRa.endPacket();
}

// Divide "a,b,c" em campos. Retorna o número TOTAL de campos encontrados
// (preenche no máximo 'maxCampos' posições do vetor).
inline int dividirCSV(const String &s, String campos[], int maxCampos) {
  int n = 0, inicio = 0;
  while (true) {
    int virgula = s.indexOf(',', inicio);
    if (n < maxCampos)
      campos[n] = (virgula < 0) ? s.substring(inicio)
                                : s.substring(inicio, virgula);
    n++;
    if (virgula < 0)
      break;
    inicio = virgula + 1;
  }
  return n;
}

#endif // PROTOCOLO_H
