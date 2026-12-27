/*
 * HIDROLINK - SEGREDOS DO TRANSMISSOR (modelo)
 * Copie para "secrets.h" (ignorado pelo git) e preencha.
 */
#ifndef SECRETS_H
#define SECRETS_H

// Wi-Fi da rede onde está o Orange Pi
#define WIFI_SSID "sua-rede"
#define WIFI_PASSWORD "sua-senha-wifi"

// Broker MQTT (Mosquitto no Orange Pi). Use o usuário "transmissor"
// criado com mosquitto_passwd (veja o README, seção do servidor).
#define MQTT_SERVER "192.168.0.111"
#define MQTT_PORT 1883
#define MQTT_USER "transmissor"
#define MQTT_PASSWORD "senha-do-transmissor"

// Chave AES-128 do LoRa (AES-GCM): EXATAMENTE 16 caracteres aleatórios, a MESMA
// nas duas placas. Se apagar a flash de uma placa ("Erase All Flash"), apague
// a outra também e troque esta chave nas duas.
#define LORA_AES_KEY "0123456789abcdef"

#endif // SECRETS_H
