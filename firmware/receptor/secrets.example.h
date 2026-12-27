/*
 * HIDROLINK - SEGREDOS DO RECEPTOR (modelo)
 * Copie para "secrets.h" (ignorado pelo git) e preencha.
 */
#ifndef SECRETS_H
#define SECRETS_H

// Chave AES-128 do LoRa (AES-GCM): EXATAMENTE 16 caracteres aleatórios, a MESMA
// nas duas placas. Se apagar a flash de uma placa ("Erase All Flash"), apague
// a outra também e troque esta chave nas duas.
#define LORA_AES_KEY "0123456789abcdef"

#endif // SECRETS_H
