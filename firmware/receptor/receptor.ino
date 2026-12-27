/*
 * ============================================================
 *  HIDROLINK - RECEPTOR E CONTROLADOR DE BOMBA D'ÁGUA
 *  Placa: LILYGO TTGO LoRa32 (SX1276 - 915MHz) com OLED
 *  Atuador: Módulo Relé / Contatora no PINO_RELE_BOMBA
 * ============================================================
 */

#include "config.h"
#include "protocolo.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <LoRa.h>
#include <Preferences.h>
#include <SPI.h>
#include <Wire.h>

Adafruit_SSD1306 display(128, 64, &Wire, OLED_RST);
Preferences prefs;

// ------------------------------------------------------------
//  Estado da Bomba e Travas de Segurança
// ------------------------------------------------------------
// Estado operacional (o que a automação está fazendo agora).
enum EstadoBomba { BOMBA_DESLIGADA, BOMBA_LIGADA, PAUSA_ANTI_CICLO };

// Trava de segurança: só é liberada por RESET no Dashboard. Fica separada
// do estado operacional para que erro de sensor, perda de LoRa ou reinício
// do receptor NÃO apaguem a trava (ela também é salva na NVS).
enum Trava { TRAVA_NENHUMA, TRAVA_BOIA, TRAVA_ESTAGNADO, TRAVA_TEMPO_MAX };

EstadoBomba g_estadoBomba = BOMBA_DESLIGADA;
Trava g_trava = TRAVA_NENHUMA;

// Dados de Telemetria Recebidos do Transmissor
float g_distancia = 0.0;
float g_nivelPct = 0.0;
float g_litros = 0.0;
float g_bateria = 0.0;
bool g_erroSensor = false;
int g_modoManual = MODO_AUTO;
bool g_boiaAcionada = false;
int g_rssi = 0;
float g_snr = 0.0;

// Anti-replay: último (boot, seq) aceito do TX. O TX incrementa 'boot' a cada
// reinício (salvo na NVS dele), então um TX reiniciado continua sendo aceito.
// O par também é salvo na NVS a cada RX_SALVAR_SEQ_A_CADA pacotes, para que um
// reinício do RX não reabra a porta para replays de pacotes antigos.
uint32_t g_boot = 0;
uint32_t g_seq = 0;
bool g_temReferencia = false; // Já existe um (boot, seq) de referência
uint32_t g_seqSalvo = 0;      // Último seq gravado na NVS

// Nonce dos ACKs: boot do próprio RX (salvo na NVS) + contador de ACKs
uint32_t g_rxBoot = 0;
uint32_t g_ackSeq = 0;

// Temporizadores de Controle e Segurança
unsigned long g_ultimoPacoteMs = 0;
unsigned long g_inicioBombaLigadaMs = 0;
unsigned long g_ultimoDesligamentoMs = 0; // 0 = boot: aplica pausa anti-ciclo ao ligar
float g_ultimoNivelRef = 0.0;
unsigned long g_ultimoCheckVariacaoMs = 0;
bool g_primeiroPacote = false;
bool g_bombaRelatadaOn = false;

const char *codigoTrava(Trava t) {
  switch (t) {
  case TRAVA_BOIA:
    return "BOIA";
  case TRAVA_ESTAGNADO:
    return "ESTAGNADO";
  case TRAVA_TEMPO_MAX:
    return "TIMEOUT";
  default:
    return "";
  }
}

bool linkLoRaAtivo() {
  return g_primeiroPacote &&
         (millis() - g_ultimoPacoteMs <= TIMEOUT_LORA_DESLIGA_MS);
}

// Código de alerta enviado ao TX no ACK (prioridade: trava > sensor > OK).
// "OFFLINE" não é enviado aqui: se o RX está respondendo, o link está ativo.
// Quem detecta a perda de comunicação é o TX (sem ACK por 45s).
String codigoAlerta() {
  if (g_trava != TRAVA_NENHUMA)
    return codigoTrava(g_trava);
  if (g_erroSensor)
    return "SENSOR";
  return "OK";
}

// ------------------------------------------------------------
//  Acionamento Físico do Relé com suporte a Lógica Invertida
// ------------------------------------------------------------
void acionarRele(bool ligar) {
  g_bombaRelatadaOn = ligar;
  bool sinalPino = RELE_LOGICA_INVERSA ? !ligar : ligar;
  digitalWrite(PINO_RELE_BOMBA, sinalPino ? HIGH : LOW);
}

void desligarBomba(unsigned long agora) {
  if (g_bombaRelatadaOn) {
    acionarRele(false);
    g_ultimoDesligamentoMs = agora;
  }
  g_estadoBomba = BOMBA_DESLIGADA;
}

// Liga a bomba respeitando a pausa anti-ciclo (vale para AUTO e FORÇAR ON).
void ligarBomba(unsigned long agora, const char *motivo) {
  if (agora - g_ultimoDesligamentoMs < TEMPO_MIN_PAUSA_BOMBA_MS) {
    if (g_estadoBomba != PAUSA_ANTI_CICLO)
      Serial.println("[ANTI-CICLO] Aguardando pausa mínima antes de ligar a bomba.");
    g_estadoBomba = PAUSA_ANTI_CICLO;
    return;
  }
  acionarRele(true);
  g_inicioBombaLigadaMs = agora;
  g_ultimoNivelRef = g_nivelPct;
  g_ultimoCheckVariacaoMs = agora;
  g_estadoBomba = BOMBA_LIGADA;
  Serial.println(motivo);
}

void salvarTrava() { prefs.putUChar("trava", (uint8_t)g_trava); }

// Desliga a bomba e trava. Mantém a PRIMEIRA causa até o RESET.
void travar(Trava t, unsigned long agora, const char *motivo) {
  desligarBomba(agora);
  if (g_trava == TRAVA_NENHUMA) {
    g_trava = t;
    salvarTrava();
    Serial.printf("[ALERTA CRÍTICO] %s. Bomba DESLIGADA e TRAVADA até RESET "
                  "pelo Dashboard!\n",
                  motivo);
  }
}

// ------------------------------------------------------------
//  Desenho da Barra Visual do Nível d'Água no OLED
// ------------------------------------------------------------
void desenharBarraNivel(float pct) {
  int x = 100, y = 14, w = 22, h = 46;
  display.drawRect(x, y, w, h, SSD1306_WHITE);
  int alturaPreench = (int)((pct / 100.0) * (h - 4));
  alturaPreench = constrain(alturaPreench, 0, h - 4);

  if (alturaPreench > 0) {
    display.fillRect(x + 2, y + (h - 2) - alturaPreench, w - 4, alturaPreench,
                     SSD1306_WHITE);
  }
}

// ------------------------------------------------------------
//  Atualização da Tela OLED do Receptor
// ------------------------------------------------------------
void atualizarTela(bool online) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  // Cabeçalho
  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("HIDROLINK ");
  display.println(online ? "[ON]" : "[OFF]");
  display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

  if (!g_primeiroPacote) {
    display.setCursor(0, 25);
    display.println("Aguardando conexao");
    display.println("com transmissor...");
    if (g_trava != TRAVA_NENHUMA) {
      display.print("TRAVA: ");
      display.println(codigoTrava(g_trava));
    }
    display.display();
    return;
  }

  // Linha de Status da Bomba (máx. 14 caracteres após "Bomba: ")
  display.setTextSize(1);
  display.setCursor(0, 14);
  display.print("Bomba: ");

  if (!online) {
    display.println("[! OFFLINE !]");
  } else if (g_trava == TRAVA_BOIA) {
    display.println("[! BOIA !]");
  } else if (g_trava == TRAVA_ESTAGNADO) {
    display.println("[!ESTAGNADO!]");
  } else if (g_trava == TRAVA_TEMPO_MAX) {
    display.println("[!TEMPO MAX!]");
  } else if (g_erroSensor) {
    display.println("[! SENSOR !]");
  } else if (g_boiaAcionada) {
    display.println("[ BOIA CHEIA ]");
  } else {
    switch (g_estadoBomba) {
    case BOMBA_LIGADA:
      display.println("[ LIGADA ]");
      break;
    case PAUSA_ANTI_CICLO:
      display.println("[ PAUSA ]");
      break;
    default:
      display.println("[ DESLIGADA ]");
      break;
    }
  }

  // Nível e Volume
  display.setTextSize(2);
  display.setCursor(0, 26);
  display.print(g_nivelPct, 0);
  display.print("%");

  display.setTextSize(1);
  display.setCursor(0, 44);
  display.print("Vol: ");
  display.print(g_litros, 0);
  display.println(" L");

  // Rodapé: Sinal RSSI e Bateria do Transmissor
  display.setCursor(0, 56);
  display.print("RSSI:");
  display.print(g_rssi);
  display.print(" Bat:");
  display.print(g_bateria, 1);
  display.print("V");

  desenharBarraNivel(g_nivelPct);
  display.display();
}

// Protótipo de controle da bomba
void executarControleBomba();

// ------------------------------------------------------------
//  Processamento do Pacote Telemetria Recebido via LoRa
// ------------------------------------------------------------
#define CAMPOS_PACOTE 8

// Grava (boot, seq) num único valor de 64 bits (escrita atômica na NVS).
void salvarReferenciaAntiReplay(bool bootMudou) {
  if (!bootMudou && g_seq - g_seqSalvo < RX_SALVAR_SEQ_A_CADA)
    return;
  prefs.putULong64("ult_ref", ((uint64_t)g_boot << 32) | g_seq);
  g_seqSalvo = g_seq;
}

void processarQuadro(const uint8_t *quadro, size_t len) {
  String pacote;
  uint32_t boot, seq;
  ResultadoQuadro r =
      abrirQuadro(quadro, len, LORA_DIR_TX_PARA_RX, pacote, boot, seq);
  if (r != QUADRO_OK) {
    Serial.printf("[SEGURANÇA] Pacote rejeitado: %s.\n", descreverResultado(r));
    return;
  }

  // Texto TX: "distancia,nivel,litros,bateria,erro,modo,boia,reset"
  // (boot e seq vêm do nonce, autenticado pela tag GCM)
  String c[CAMPOS_PACOTE];
  if (dividirCSV(pacote, c, CAMPOS_PACOTE) != CAMPOS_PACOTE) {
    Serial.println("[RX] Pacote com campos inesperados. Grave o firmware "
                   "atual nas DUAS placas.");
    return;
  }

  // 1. CHECAGEM DE SEGURANÇA ANTI-REPLAY: (boot, seq) estritamente crescente
  if (g_temReferencia && (boot < g_boot || (boot == g_boot && seq <= g_seq))) {
    Serial.printf("[SEGURANÇA] Pacote rejeitado! Contador antigo (boot %lu seq "
                  "%lu <= boot %lu seq %lu). Possível ataque Replay!\n",
                  (unsigned long)boot, (unsigned long)seq,
                  (unsigned long)g_boot, (unsigned long)g_seq);
    return;
  }
  bool bootMudou = !g_temReferencia || boot != g_boot;
  if (g_temReferencia && boot != g_boot) {
    Serial.printf("[RX] Transmissor reiniciou (boot %lu -> %lu).\n",
                  (unsigned long)g_boot, (unsigned long)boot);
  }
  g_boot = boot;
  g_seq = seq;
  g_temReferencia = true;
  salvarReferenciaAntiReplay(bootMudou);

  g_distancia = c[0].toFloat();
  g_nivelPct = c[1].toFloat();
  g_litros = c[2].toFloat();
  g_bateria = c[3].toFloat();
  g_erroSensor = c[4].toInt() == 1;
  g_modoManual = c[5].toInt();
  g_boiaAcionada = c[6].toInt() == 1;
  bool comandoReset = c[7].toInt() == 1;

  g_rssi = LoRa.packetRssi();
  g_snr = LoRa.packetSnr();
  g_ultimoPacoteMs = millis();
  g_primeiroPacote = true;

  Serial.printf("[RX Recebido #%lu]: Dist=%.1fcm Nivel=%.1f%% Vol=%.0fL "
                "Bat=%.2fV Modo=%d Boia=%d Reset=%d RSSI=%d\n",
                (unsigned long)seq, g_distancia, g_nivelPct, g_litros,
                g_bateria, g_modoManual, g_boiaAcionada ? 1 : 0,
                comandoReset ? 1 : 0, g_rssi);

  // Tratamento do comando de RESET enviado pelo Dashboard/TX
  if (comandoReset && g_trava != TRAVA_NENHUMA) {
    Serial.printf("[RESET] Trava %s liberada via Dashboard.\n",
                  codigoTrava(g_trava));
    g_trava = TRAVA_NENHUMA;
    salvarTrava();
  }

  // Executa controle de bomba antes de responder o ACK para devolver o estado real
  executarControleBomba();

  // ACK autenticado que ecoa o (boot, seq) do pacote, para o TX descartar ACKs
  // atrasados ou repetidos: "ACK,<boot TX>,<seq TX>,<bomba 0/1>,<alerta>"
  String ackPayload = "ACK," + String(boot) + "," + String(seq) + "," +
                      String(g_bombaRelatadaOn ? 1 : 0) + "," + codigoAlerta();
  uint8_t ack[LORA_QUADRO_MAX];
  size_t n = selarQuadro(ackPayload, LORA_DIR_RX_PARA_TX, g_rxBoot, ++g_ackSeq,
                         ack, sizeof ack);
  if (n == 0) {
    Serial.println("[RX ERRO] Falha ao cifrar o ACK.");
    return;
  }
  enviarQuadroLoRa(ack, n);
  Serial.println("[RX] ACK enviado ao TX: " + ackPayload);
}

// ------------------------------------------------------------
//  Lógica de Automação e Máquina de Estados da Bomba
// ------------------------------------------------------------
// Ordem de prioridade (a primeira condição que se aplica decide):
//   1. Sem pacote LoRa há > 45s     -> desliga (transitório)
//   2. Boia acionada                -> desliga SEMPRE; trava se o ultrassônico
//                                      não confirma nível cheio
//   3. Erro do sensor ultrassônico  -> desliga (transitório)
//   4. Trava ativa                  -> desliga até RESET
//   5. Bomba ligada: nível estagnado / tempo máximo -> trava
//   6. FORÇAR OFF / FORÇAR ON (ON respeita anti-ciclo)
//   7. Histerese automática
// Os passos 1 e 3 nunca apagam uma trava: ela continua valendo quando o
// sinal ou o sensor voltam.
void executarControleBomba() {
  if (!g_primeiroPacote)
    return;

  unsigned long agora = millis();

  // 1. PERDA DE SINAL LORA
  if (agora - g_ultimoPacoteMs > TIMEOUT_LORA_DESLIGA_MS) {
    if (g_bombaRelatadaOn)
      Serial.println("[SEGURANÇA] Perda de comunicação LoRa (>45s). Bomba DESLIGADA!");
    desligarBomba(agora);
    return;
  }

  // 2. BOIA ELETRÔNICA (corte físico em qualquer modo)
  if (g_boiaAcionada) {
    if (g_bombaRelatadaOn)
      Serial.println("[SEGURANÇA] Boia acionada. Bomba DESLIGADA!");
    desligarBomba(agora);
    if (g_erroSensor || g_nivelPct < NIVEL_DESLIGAR_PCT)
      travar(TRAVA_BOIA, agora,
             "Boia acionada sem o ultrassônico confirmar nível cheio");
    return;
  }

  // 3. ERRO DO SENSOR ULTRASSÔNICO
  if (g_erroSensor) {
    if (g_bombaRelatadaOn)
      Serial.println("[SEGURANÇA] Erro no sensor ultrassônico. Bomba DESLIGADA!");
    desligarBomba(agora);
    return;
  }

  // 4. TRAVA ATIVA (BOIA / ESTAGNADO / TEMPO MÁXIMO): só RESET libera
  if (g_trava != TRAVA_NENHUMA) {
    desligarBomba(agora);
    return;
  }

  // 5. PROTEÇÕES COM A BOMBA LIGADA
  if (g_estadoBomba == BOMBA_LIGADA) {
    // 5.1. Nível estagnado (bomba ligada por X min sem subida mínima de nível)
    if (agora - g_ultimoCheckVariacaoMs >= (TEMPO_SEM_VARIACAO_MIN * 60000UL)) {
      float subida = g_nivelPct - g_ultimoNivelRef;
      if (subida < NIVEL_VARIACAO_MIN_PCT) {
        Serial.printf("[SEGURANÇA] Nível subiu só %.1f%% em %d min (mínimo "
                      "%.1f%%).\n",
                      subida, TEMPO_SEM_VARIACAO_MIN, NIVEL_VARIACAO_MIN_PCT);
        travar(TRAVA_ESTAGNADO, agora, "Nível estagnado com a bomba ligada");
        return;
      }
      // Nível subiu normalmente: avança janela de checagem
      g_ultimoNivelRef = g_nivelPct;
      g_ultimoCheckVariacaoMs = agora;
    }

    // 5.2. Tempo máximo absoluto de bomba ligada
    if (agora - g_inicioBombaLigadaMs >= (TEMPO_MAX_BOMBA_LIGADA_MIN * 60000UL)) {
      travar(TRAVA_TEMPO_MAX, agora, "Tempo máximo de bomba ligada excedido");
      return;
    }
  }

  // 6. MODO MANUAL (Comando via Dashboard/MQTT)
  if (g_modoManual == MODO_DESLIGAR) {
    if (g_bombaRelatadaOn)
      Serial.println("[MANUAL] Bomba DESLIGADA via Dashboard (FORÇAR OFF).");
    desligarBomba(agora);
    return;
  }
  if (g_modoManual == MODO_LIGAR) {
    if (g_estadoBomba != BOMBA_LIGADA)
      ligarBomba(agora, "[MANUAL] Bomba LIGADA via Dashboard (FORÇAR ON).");
    return;
  }

  // 7. LÓGICA DE HISTERESE AUTOMÁTICA
  if (g_nivelPct >= NIVEL_DESLIGAR_PCT) {
    if (g_bombaRelatadaOn)
      Serial.printf("[AUTOMAÇÃO] Nível atingido (%.1f%% >= %.1f%%). Bomba DESLIGADA!\n",
                    g_nivelPct, NIVEL_DESLIGAR_PCT);
    desligarBomba(agora);
  } else if (g_nivelPct <= NIVEL_LIGAR_PCT) {
    if (g_estadoBomba != BOMBA_LIGADA)
      ligarBomba(agora, "[AUTOMAÇÃO] Nível baixo. Bomba LIGADA!");
  } else if (g_estadoBomba == PAUSA_ANTI_CICLO) {
    // Nível voltou para a faixa intermediária: cancela o pedido de ligar.
    g_estadoBomba = BOMBA_DESLIGADA;
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);

  // Inicializa Pino do Relé
  pinMode(PINO_RELE_BOMBA, OUTPUT);
  acionarRele(false); // Garante bomba desligada ao ligar o ESP32

  // Restaura trava de segurança salva (sobrevive a reinícios do receptor)
  prefs.begin("hidrolink", false);
  uint8_t travaSalva = prefs.getUChar("trava", TRAVA_NENHUMA);
  g_trava = (travaSalva <= TRAVA_TEMPO_MAX) ? (Trava)travaSalva : TRAVA_NENHUMA;
  if (g_trava != TRAVA_NENHUMA) {
    Serial.printf("[TRAVA] Trava %s restaurada da memória. Use RESET no "
                  "Dashboard para liberar.\n",
                  codigoTrava(g_trava));
  }

  // Boot do RX (nonce dos ACKs) e referência anti-replay salva
  g_rxBoot = prefs.getUInt("rx_boot", 0) + 1;
  prefs.putUInt("rx_boot", g_rxBoot);
  uint64_t ref = prefs.getULong64("ult_ref", 0);
  if (ref != 0) {
    g_boot = (uint32_t)(ref >> 32);
    g_seq = g_seqSalvo = (uint32_t)ref;
    g_temReferencia = true;
    Serial.printf("[RX] Referência anti-replay restaurada (boot %lu seq %lu).\n",
                  (unsigned long)g_boot, (unsigned long)g_seq);
  }

  // Inicialização do Display OLED (Igual ao Transmissor)
  if (OLED_RST > 0) {
    pinMode(OLED_RST, OUTPUT);
    digitalWrite(OLED_RST, LOW);
    delay(20);
    digitalWrite(OLED_RST, HIGH);
  }
  Wire.begin(OLED_SDA, OLED_SCL);
  if (!display.begin(SSD1306_SWITCHCAPVCC, 0x3C)) {
    Serial.println("[ERRO] Falha ao inicializar o Display OLED SSD1306!");
  } else {
    Serial.println("[OLED] Display OLED iniciado com sucesso.");
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(0, 20);
    display.println("Iniciando Receptor...");
    display.display();
  }

  // Inicialização do Rádio LoRa (Igual ao Transmissor)
  SPI.begin(LORA_SCK, LORA_MISO, LORA_MOSI, LORA_CS);
  LoRa.setPins(LORA_CS, LORA_RST, LORA_DIO0);

  if (!LoRa.begin(LORA_FREQUENCIA)) {
    Serial.println("[ERRO] Falha ao inicializar modem LoRa!");
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(0, 20);
    display.println("Falha LoRa!");
    display.display();
    while (1) {
      Serial.println("[LORA] Travado: Modem LoRa nao respondeu. Verifique pinos SPI/RST/CS.");
      delay(2000);
    }
  }

  LoRa.setSyncWord(LORA_SYNC_WORD);
  LoRa.setSpreadingFactor(LORA_SPREADING_FACTOR);
  LoRa.setSignalBandwidth(LORA_BANDWIDTH);
  LoRa.setTxPower(LORA_TX_POWER_DBM); // ACK com a mesma potência do TX

  Serial.println("[HIDROLINK RX] Receptor e Controlador de Bomba Pronto.");
}

void loop() {
  // Leitura de pacotes LoRa recebidos (quadro binário AES-GCM)
  uint8_t quadro[LORA_QUADRO_MAX];
  size_t tamanho = lerQuadroLoRa(quadro, sizeof quadro);
  bool recebeuPacote = tamanho > 0;
  if (recebeuPacote)
    processarQuadro(quadro, tamanho);

  // Executa máquina de automação da bomba
  executarControleBomba();

  // Atualiza tela OLED a cada 2 segundos OU se recebeu um pacote novo
  static unsigned long ultimaAtualizacaoTela = 0;
  if (recebeuPacote || millis() - ultimaAtualizacaoTela >= 2000) {
    ultimaAtualizacaoTela = millis();
    atualizarTela(linkLoRaAtivo());
  }

  delay(200);
}
