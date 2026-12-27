/*
 * ============================================================
 *  HIDROLINK - CONFIGURAÇÕES GLOBAIS DO SISTEMA
 * ============================================================
 *  ATENÇÃO: este arquivo (e o protocolo.h) deve ser IDÊNTICO em
 *    firmware/transmissor/  e  firmware/receptor/
 *  (a Arduino IDE só compila arquivos da pasta do sketch, por isso
 *  existem duas cópias). Depois de editar um, copie para o outro e
 *  confira com:
 *    diff firmware/transmissor/config.h firmware/receptor/config.h
 * ============================================================
 */
#ifndef CONFIG_H
#define CONFIG_H

// ------------------------------------------------------------
//  1. Caixa D'Água / Reservatório e Sensor Ultrassônico
// ------------------------------------------------------------
// Meça na instalação real, com uma trena, a partir da face do sensor:
#define TANQUE_ALTURA_CM 150   // Sensor -> FUNDO da caixa (caixa vazia = 0%)
#define TANQUE_DIST_MIN_CM 30  // Sensor -> lâmina d'água com a caixa CHEIA (100%)
#define TANQUE_VOLUME_LITROS 1000 // Capacidade útil em litros (entre 0% e 100%)

// Zona cega do sensor: abaixo desta distância a leitura não é confiável.
// JSN-SR04T: ~20-25 cm (confira o datasheet da sua versão). Leituras menores
// que isso são tratadas como ERRO DE SENSOR (bomba desligada por segurança).
#define SENSOR_ZONA_CEGA_CM 25

static_assert(TANQUE_DIST_MIN_CM >= SENSOR_ZONA_CEGA_CM,
              "TANQUE_DIST_MIN_CM dentro da zona cega do sensor: instale o "
              "sensor mais alto (caixa cheia a >= SENSOR_ZONA_CEGA_CM).");
static_assert(TANQUE_ALTURA_CM > TANQUE_DIST_MIN_CM,
              "TANQUE_ALTURA_CM precisa ser maior que TANQUE_DIST_MIN_CM.");

// ------------------------------------------------------------
//  2. Parâmetros de Automação da Bomba (Histerese)
// ------------------------------------------------------------
#define NIVEL_LIGAR_PCT 25.0    // Liga a bomba quando o nível for <= 25%
#define NIVEL_DESLIGAR_PCT 95.0 // Desliga a bomba quando o nível for >= 95%

// Modos de operação enviados pelo Dashboard (TX -> RX no pacote LoRa)
#define MODO_AUTO 0     // Histerese automática
#define MODO_LIGAR 1    // FORÇAR ON (respeita proteções e anti-ciclo)
#define MODO_DESLIGAR 2 // FORÇAR OFF

// ------------------------------------------------------------
//  2.1. MOCK DE DADOS (Para testes sem sensor físico)
// ------------------------------------------------------------
#define MODO_MOCK false // Usando sensor real

// ------------------------------------------------------------
//  3. Mecanismos de Proteção (Safety Engine - executada no RECEPTOR)
// ------------------------------------------------------------
#define TIMEOUT_LORA_DESLIGA_MS                                                \
  45000UL // Sem pacote do TX por 45s -> RX desliga a bomba. O TX também usa
          // este valor: sem ACK por 45s -> alerta OFFLINE.
#define TEMPO_MAX_BOMBA_LIGADA_MIN                                             \
  30 // Tempo máximo (min) da bomba ligada continuamente -> trava TIMEOUT.
     // Precisa ser MAIOR que o tempo real para encher de NIVEL_LIGAR_PCT a
     // NIVEL_DESLIGAR_PCT. Ex.: 70% de 1000 L = 700 L; com bomba de 30 L/min
     // = ~23 min. Meça a vazão real da sua bomba e ajuste com folga.
#define TEMPO_MIN_PAUSA_BOMBA_MS                                               \
  60000UL // Pausa mínima de 1 min entre desligar e religar (anti-cycling),
          // vale para o modo AUTO e para o FORÇAR ON.
#define TEMPO_SEM_VARIACAO_MIN                                                 \
  5 // Bomba ligada por X min sem o nível subir -> desliga e trava (alerta)
#define NIVEL_VARIACAO_MIN_PCT                                                 \
  2.0 // Subida mínima (%) que conta como "nível mudou" (filtra ruído do sensor)

// ------------------------------------------------------------
//  3.1. Boia Eletrônica de Fallback (ligada no Transmissor)
// ------------------------------------------------------------
// Instalar ACIMA da linha de NIVEL_DESLIGAR_PCT e abaixo do transbordo.
// - Boia acionada => bomba SEMPRE desligada (corte físico, em qualquer modo).
// - Se ela acionar sem o ultrassônico indicar NIVEL_DESLIGAR_PCT (ou com o
//   sensor em erro), a bomba também fica TRAVADA até um RESET pelo Dashboard.
#define BOIA_HABILITADA true // 'false' para operar sem a boia instalada
#define PINO_BOIA 32         // Contato seco entre o pino e o GND (INPUT_PULLUP)
#define BOIA_ACIONADA_EM_HIGH                                                  \
  true // true = boia com contato NF (normalmente fechado: abre com a água ->
       // HIGH). Recomendado: fio rompido também é lido como "acionada"
       // (fail-safe). false = contato NA.
#define BOIA_DEBOUNCE_MS 2000 // Estado precisa ficar estável por 2s (ondas)

// ------------------------------------------------------------
//  4. Rádio LoRa (915MHz - Brasil) e Protocolo
// ------------------------------------------------------------
#define LORA_FREQUENCIA 915E6
#define LORA_SYNC_WORD 0xA5 // Identificador da rede
#define LORA_SPREADING_FACTOR 9 // Equilíbrio alcance vs tempo no ar
#define LORA_BANDWIDTH 125E3
#define LORA_TX_POWER_DBM 20 // Mesma potência nos dois lados (link simétrico)
#define INTERVALO_ENVIO_TX_MS                                                  \
  10000 // Intervalo de medição e envio no Transmissor (10s)
#define ACK_TIMEOUT_MS 2000 // Tempo que o TX espera pelo ACK do RX

// Versão do protocolo LoRa (quadro AES-GCM descrito em protocolo.h). TX e RX
// precisam usar a MESMA versão: sempre grave as duas placas ao atualizar.
//   Texto do pacote TX: "dist,nivel,litros,bateria,erro,modo,boia,reset"
//                       (boot e seq do TX vão no nonce)
//   Texto do ACK RX:    "ACK,<boot TX>,<seq TX>,<bomba 0/1>,<alerta>"
#define PROTOCOLO_VERSAO 3

// O RX salva na NVS o último (boot, seq) aceito a cada N pacotes, para recusar
// replays mesmo depois de reiniciar. Janela máxima de replay após reinício do
// RX: N pacotes (6 x 10s = 1 min).
#define RX_SALVAR_SEQ_A_CADA 6

// ------------------------------------------------------------
//  5. Pinagem Hardware - LILYGO TTGO LoRa32 T3 v1.6.1 (ESP32-PICO-D4)
// ------------------------------------------------------------
// No ESP32-PICO-D4 os GPIO 6-11, 16 e 17 são ligados à flash interna:
// NÃO use esses pinos para periféricos.

// Pinos do LoRa (SPI)
#define LORA_SCK 5
#define LORA_MISO 19
#define LORA_MOSI 27
#define LORA_CS 18
#define LORA_RST 23 // Na T3 v1.6.1 o LoRa Reset é no 23
#define LORA_DIO0 26

// Pinos do OLED (I2C)
#define OLED_SDA 21
#define OLED_SCL 22
#define OLED_RST -1 // A T3 v1.6.1 NÃO possui pino de reset no OLED.

// Pinos do Sensor Ultrassônico e Bateria (No Transmissor)
#define PINO_TRIG 25
#define PINO_ECHO 34 // GPIO 34 é somente entrada (ok para o ECHO)
#define PINO_BAT_ADC 35

// Pinos de Acionamento da Bomba (No Receptor)
#define PINO_RELE_BOMBA 13 // Saída para controle da bomba (Relé / Contatora)
#define RELE_LOGICA_INVERSA                                                    \
  false // Setar 'true' se o módulo relé acionar em LOW (lógica invertida comum
        // em módulos optoacoplados)

// ------------------------------------------------------------
//  6. Conectividade Wi-Fi e MQTT (somente Transmissor/Gateway)
// ------------------------------------------------------------
#define MQTT_TOPIC_TELEMETRY "hidrolink/telemetria" // JSON a cada envio
#define MQTT_TOPIC_ALERTA "hidrolink/alerta"   // Retido; consumido pelo alarme
#define MQTT_TOPIC_COMANDO "hidrolink/comando" // AUTO | ON | OFF | RESET
#define MQTT_TOPIC_STATUS "hidrolink/status"   // Retido: online | offline (LWT)
#define MQTT_CLIENT_ID "Hidrolink_Transmissor"
#define MQTT_RECONEXAO_MS 5000 // Intervalo entre tentativas de reconexão

// ------------------------------------------------------------
//  7. Segredos (não versionados: copie secrets.example.h -> secrets.h)
// ------------------------------------------------------------
#include "secrets.h"

static_assert(sizeof(LORA_AES_KEY) == 17,
              "LORA_AES_KEY precisa ter exatamente 16 caracteres.");

#endif // CONFIG_H
