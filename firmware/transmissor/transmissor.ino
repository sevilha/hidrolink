/*
 * ============================================================
 *  HIDROLINK - TRANSMISSOR (Instalado na Caixa D'Água)
 *  Placa: LILYGO TTGO LoRa32 (SX1276 - 915MHz) com OLED
 *  Sensor: JSN-SR04T (ultrassônico waterproof)
 * ============================================================
 */

#include "config.h"
#include "protocolo.h"
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <LoRa.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <SPI.h>
#include <WiFi.h>
#include <Wire.h>

Adafruit_SSD1306 display(128, 64, &Wire, OLED_RST);
Preferences prefs;

// Anti-replay e nonce: 'bootId' é incrementado e salvo na NVS a cada
// reinício; o contador de pacotes recomeça em cada boot. Os dois vão no nonce
// do quadro GCM (ver protocolo.h). O RX exige (boot, seq) sempre crescente,
// então um TX reiniciado continua sendo aceito.
uint32_t bootId = 0;
uint32_t contadorPacotes = 0;

WiFiClient espClient;
PubSubClient mqttClient(espClient);
unsigned long lastSendTime = 0;
unsigned long ultimaTentativaMqttMs = 0;

// Modo de operação recebido via MQTT (MODO_AUTO / MODO_LIGAR / MODO_DESLIGAR).
// Salvo na NVS: um FORÇAR OFF de manutenção continua valendo após reinício.
int modo_manual = MODO_AUTO;

// RESET de alertas travados (boia / nível estagnado / timeout).
// Fica pendente e é reenviado em todo pacote até o RX confirmar com ACK.
bool resetPendente = false;

// Boia eletrônica (estado já filtrado por debounce)
bool boiaAcionada = false;
bool boiaLeituraAnterior = false;
unsigned long boiaMudancaMs = 0;
bool forcarEnvio = false; // Envia imediatamente (boia mudou / comando novo)

// Estado reportado pelo Receptor no ACK
bool rxConhecido = false;    // false até o 1º ACK e enquanto OFFLINE
bool bombaLigadaRX = false;  // Só é válido se rxConhecido
String alertaAtual = "";     // "" = desconhecido | OK | BOIA | ESTAGNADO |
                             // TIMEOUT | SENSOR | OFFLINE
String alertaPublicado = ""; // Último alerta publicado no MQTT
unsigned long ultimoAckMs = 0;
uint32_t falhasAck = 0;      // Pacotes seguidos sem ACK

const char *nomeModo(int modo) {
  switch (modo) {
  case MODO_LIGAR:
    return "ON";
  case MODO_DESLIGAR:
    return "OFF";
  default:
    return "AUTO";
  }
}

const char *jsonBool(bool v) { return v ? "true" : "false"; }

// Callback para mensagens recebidas do MQTT
void mqttCallback(char *topic, byte *payload, unsigned int length) {
  String msg = "";
  for (unsigned int i = 0; i < length; i++) {
    msg += (char)payload[i];
  }
  msg.trim();

  if (String(topic) != MQTT_TOPIC_COMANDO)
    return;

  Serial.println("[MQTT] Comando recebido: " + msg);

  if (msg == "RESET") {
    resetPendente = true;
    forcarEnvio = true;
    return;
  }

  int novoModo;
  if (msg == "AUTO")
    novoModo = MODO_AUTO;
  else if (msg == "ON")
    novoModo = MODO_LIGAR;
  else if (msg == "OFF")
    novoModo = MODO_DESLIGAR;
  else {
    Serial.println("[MQTT] Comando desconhecido ignorado.");
    return;
  }

  if (novoModo != modo_manual) {
    modo_manual = novoModo;
    prefs.putUChar("modo", (uint8_t)modo_manual);
  }
  // Repassa ao RX e confirma no MQTT (campo "modo" da telemetria) na hora.
  forcarEnvio = true;
}

// ------------------------------------------------------------
//  Boia Eletrônica de Fallback (leitura + debounce não bloqueante)
// ------------------------------------------------------------
bool lerBoiaBruta() {
#if BOIA_HABILITADA
  int v = digitalRead(PINO_BOIA);
  return BOIA_ACIONADA_EM_HIGH ? (v == HIGH) : (v == LOW);
#else
  return false;
#endif
}

void atualizarBoia() {
  bool leitura = lerBoiaBruta();
  if (leitura != boiaLeituraAnterior) {
    boiaLeituraAnterior = leitura;
    boiaMudancaMs = millis();
  } else if (leitura != boiaAcionada &&
             millis() - boiaMudancaMs >= BOIA_DEBOUNCE_MS) {
    boiaAcionada = leitura;
    forcarEnvio = true; // Avisa o RX sem esperar o próximo ciclo de 10s
    Serial.println(boiaAcionada ? "[BOIA] ACIONADA (nivel maximo fisico)!"
                                : "[BOIA] Normalizada.");
  }
}

// ------------------------------------------------------------
//  Publicação do alerta (retido) para o alarme sonoro no Orange Pi
// ------------------------------------------------------------
void publicarAlertaSeMudou(float nivelPct) {
  // Enquanto o estado do RX é desconhecido (boot sem ACK ainda), não publica:
  // evita sobrescrever um alerta retido real com "OK".
  if (!mqttClient.connected() || alertaAtual.length() == 0 ||
      alertaAtual == alertaPublicado)
    return;

  bool ativo = (alertaAtual != "OK");
  String payload = "{\"codigo\":\"" + alertaAtual + "\",\"ativo\":" +
                   jsonBool(ativo) + ",\"nivel\":" + String(nivelPct, 1) +
                   ",\"boia\":" + jsonBool(boiaAcionada) + "}";

  if (mqttClient.publish(MQTT_TOPIC_ALERTA, payload.c_str(), true)) {
    alertaPublicado = alertaAtual;
    Serial.println("[MQTT] Alerta publicado: " + payload);
  }
}

// ------------------------------------------------------------
//  Leitura filtrada do sensor ultrassônico JSN-SR04T (Mediana de 3)
// ------------------------------------------------------------
float lerDistanciaCM() {
#if MODO_MOCK // Forçando simulação do nível da água
  // Simula o nível da água enchendo e esvaziando
  static float mockDist = TANQUE_ALTURA_CM; // Começa vazia
  static float step = -5.0; // Desce 5cm por leitura (caixa enchendo)

  mockDist += step;
  if (mockDist <= TANQUE_DIST_MIN_CM) {
    mockDist = TANQUE_DIST_MIN_CM;
    step = 2.0; // Começa a esvaziar mais devagar
  } else if (mockDist >= TANQUE_ALTURA_CM) {
    mockDist = TANQUE_ALTURA_CM;
    step = -5.0; // Começa a encher
  }
  return mockDist;
#else
  float leituras[3];
  for (int i = 0; i < 3; i++) {
    digitalWrite(PINO_TRIG, LOW);
    delayMicroseconds(2);
    digitalWrite(PINO_TRIG, HIGH);
    delayMicroseconds(10);
    digitalWrite(PINO_TRIG, LOW);

    long duracao = pulseIn(PINO_ECHO, HIGH, 30000UL); // Timeout de 30ms (~5m)
    leituras[i] = (duracao == 0) ? -1.0 : (duracao * 0.0343) / 2.0;

    Serial.print("[Sensor] Leitura "); Serial.print(i);
    Serial.print(": duracao="); Serial.print(duracao);
    Serial.print(" us -> dist="); Serial.print(leituras[i]); Serial.println(" cm");

    delay(60);
  }

  // Ordenação simples das 3 amostras para seleção da mediana
  for (int i = 0; i < 2; i++) {
    for (int j = i + 1; j < 3; j++) {
      if (leituras[j] < leituras[i]) {
        float t = leituras[i];
        leituras[i] = leituras[j];
        leituras[j] = t;
      }
    }
  }

  return leituras[1];
#endif
}

// ------------------------------------------------------------
//  Leitura da Tensão da Bateria 18650 (Divisor interno pino 35)
// ------------------------------------------------------------
float lerBateriaV() {
  int leitura = analogRead(PINO_BAT_ADC);
  // Fator de ajuste para divisor de tensão de 100K/100K da placa TTGO
  float tensao = (leitura / 4095.0) * 2.0 * 3.3 * 1.1;
  return tensao;
}

// ------------------------------------------------------------
//  Atualização de Display OLED Local no Transmissor
// ------------------------------------------------------------
void atualizarOLED(float distancia, float nivelPct, float litros,
                   bool erroSensor) {
  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);

  display.setTextSize(1);
  display.setCursor(0, 0);
  display.print("HIDROLINK - TX ");
  display.println(nomeModo(modo_manual));
  display.drawLine(0, 10, 128, 10, SSD1306_WHITE);

  if (erroSensor) {
    display.setTextSize(1);
    display.setCursor(0, 20);
    display.println("[ERRO] SENSOR FALHOU");
    display.setCursor(0, 32);
    display.print("Leitura: ");
    display.print(distancia, 1);
    display.println(" cm");
  } else {
    display.setTextSize(2);
    display.setCursor(0, 16);
    display.print(nivelPct, 0);
    display.println(" %");

    display.setTextSize(1);
    display.setCursor(0, 38);
    display.print("Dist: ");
    display.print(distancia, 1);
    display.println(" cm");

    display.setCursor(0, 48);
    display.print("Vol: ");
    display.print(litros, 0);
    display.println(" L");
  }

  display.setCursor(0, 56);
  if (alertaAtual.length() > 0 && alertaAtual != "OK") {
    display.print("ALERTA: ");
    display.print(alertaAtual);
  } else if (falhasAck > 0) {
    display.print("Sem ACK do RX (");
    display.print(falhasAck);
    display.print(")");
  } else {
    display.print("Pkt #");
    display.print(contadorPacotes);
    if (boiaAcionada)
      display.print(" BOIA!");
  }

  display.display();
}

void setupWiFi() {
  delay(10);
  Serial.println();
  Serial.print("[WiFi] Conectando a ");
  Serial.println(WIFI_SSID);

  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);

  int tentativas = 0;
  while (WiFi.status() != WL_CONNECTED && tentativas < 20) {
    delay(500);
    Serial.print(".");
    tentativas++;
  }

  if (WiFi.status() == WL_CONNECTED) {
    Serial.println("\n[WiFi] Conectado!");
    Serial.print("[WiFi] IP: ");
    Serial.println(WiFi.localIP());
  } else {
    Serial.println("\n[WiFi] Falha ao conectar (Timeout). O LoRa segue operando.");
  }
}

// Tenta reconectar ao broker no máximo a cada MQTT_RECONEXAO_MS. Cada
// tentativa bloqueia por alguns segundos se o broker estiver fora do ar,
// por isso o intervalo: o ciclo LoRa não pode ficar refém do MQTT.
void reconnectMQTT() {
  if (WiFi.status() != WL_CONNECTED || mqttClient.connected())
    return;

  unsigned long agora = millis();
  if (ultimaTentativaMqttMs != 0 &&
      agora - ultimaTentativaMqttMs < MQTT_RECONEXAO_MS)
    return;
  ultimaTentativaMqttMs = agora;

  Serial.print("[MQTT] Tentando conexao com broker... ");
  // LWT: se o TX cair, o broker publica "offline" (retido) em hidrolink/status
  if (mqttClient.connect(MQTT_CLIENT_ID, MQTT_USER, MQTT_PASSWORD,
                         MQTT_TOPIC_STATUS, 1, true, "offline")) {
    Serial.println("Conectado!");
    mqttClient.publish(MQTT_TOPIC_STATUS, "online", true);
    mqttClient.subscribe(MQTT_TOPIC_COMANDO, 1); // Assina comandos do Dashboard
    alertaPublicado = ""; // Republica o alerta retido atual
  } else {
    Serial.print("Falha, rc=");
    Serial.print(mqttClient.state());
    Serial.println(" (rc=4/5: usuário/senha ou ACL do Mosquitto)");
  }
}

// Valida o ACK do RX (quadro GCM, texto "ACK,<boot TX>,<seq TX>,<bomba>,<alerta>").
// Só aceita ACK autenticado que ecoa o pacote recém-enviado (descarta replays).
bool processarAck(const uint8_t *quadro, size_t len, bool enviouReset) {
  String dec;
  uint32_t rxBoot, rxSeq;
  ResultadoQuadro r =
      abrirQuadro(quadro, len, LORA_DIR_RX_PARA_TX, dec, rxBoot, rxSeq);
  if (r != QUADRO_OK) {
    Serial.printf("[TX] Resposta LoRa rejeitada: %s.\n", descreverResultado(r));
    return false;
  }

  String c[5];
  if (dividirCSV(dec, c, 5) != 5 || c[0] != "ACK")
    return false;
  if (strtoul(c[1].c_str(), NULL, 10) != bootId ||
      strtoul(c[2].c_str(), NULL, 10) != contadorPacotes) {
    Serial.println("[TX] ACK ignorado (não corresponde ao pacote atual).");
    return false;
  }

  bombaLigadaRX = c[3].toInt() == 1;
  alertaAtual = c[4];
  rxConhecido = true;
  ultimoAckMs = millis();
  falhasAck = 0;
  if (enviouReset)
    resetPendente = false; // RX processou o RESET antes de responder
  Serial.println("[TX] ACK recebido do RX: " + dec);
  return true;
}

void setup() {
  Serial.begin(115200);
  delay(500);

  // Contador de boot (anti-replay) e modo de operação persistidos na NVS
  prefs.begin("hidrolink", false);
  bootId = prefs.getUInt("boot", 0) + 1;
  prefs.putUInt("boot", bootId);
  modo_manual = prefs.getUChar("modo", MODO_AUTO);
  if (modo_manual > MODO_DESLIGAR)
    modo_manual = MODO_AUTO;
  Serial.printf("[TX] Boot #%lu, modo %s.\n", (unsigned long)bootId,
                nomeModo(modo_manual));

  pinMode(PINO_TRIG, OUTPUT);
  pinMode(PINO_ECHO, INPUT);

#if BOIA_HABILITADA
  pinMode(PINO_BOIA, INPUT_PULLUP);
  boiaAcionada = boiaLeituraAnterior = lerBoiaBruta();
  Serial.println(boiaAcionada ? "[BOIA] Iniciou ACIONADA." : "[BOIA] OK.");
#endif

  // Inicialização do Display OLED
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
    display.println("Iniciando Gateway...");
    display.display();
  }

  // Inicialização do Rádio LoRa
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
  LoRa.setTxPower(LORA_TX_POWER_DBM);

  setupWiFi();
  mqttClient.setServer(MQTT_SERVER, MQTT_PORT);
  mqttClient.setCallback(mqttCallback);
  mqttClient.setBufferSize(512); // Telemetria JSON ~200 bytes + tópico
  mqttClient.setSocketTimeout(3);

  ultimoAckMs = millis(); // Referência para detectar RX OFFLINE
  Serial.println("[HIDROLINK] - TX (Gateway) pronto.");
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    reconnectMQTT();
    mqttClient.loop();
  }

  atualizarBoia();

  unsigned long currentMillis = millis();

  if (forcarEnvio || currentMillis - lastSendTime >= INTERVALO_ENVIO_TX_MS ||
      lastSendTime == 0) {
    lastSendTime = currentMillis;
    forcarEnvio = false;

    float distancia = lerDistanciaCM();
    // Leitura negativa (sem eco), dentro da zona cega ou além do fundo = erro
    bool erroSensor = (distancia < SENSOR_ZONA_CEGA_CM ||
                       distancia > (TANQUE_ALTURA_CM + 50.0));

    float nivelPct = 0.0;
    float litros = 0.0;

    if (!erroSensor) {
      float alturaUtil = TANQUE_ALTURA_CM - TANQUE_DIST_MIN_CM;
      float nivelAgua = (TANQUE_ALTURA_CM - distancia);
      nivelPct = constrain((nivelAgua / alturaUtil) * 100.0, 0.0, 100.0);
      litros = (nivelPct / 100.0) * TANQUE_VOLUME_LITROS;
    }

    if (boiaAcionada && (erroSensor || nivelPct < NIVEL_DESLIGAR_PCT)) {
      Serial.printf("[BOIA] Divergencia: boia acionada com ultrassonico em "
                    "%.1f%% (< %.1f%%)\n",
                    nivelPct, NIVEL_DESLIGAR_PCT);
    }

    float bateria = lerBateriaV();
    contadorPacotes++;
    bool enviouReset = resetPendente;

    // Texto do pacote (ver PROTOCOLO_VERSAO em config.h); boot e seq vão no
    // nonce do quadro: "distancia,nivel,litros,bateria,erro,modo,boia,reset"
    String pacote = String(distancia, 1) + "," + String(nivelPct, 1) + "," +
                    String(litros, 0) + "," + String(bateria, 2) + "," +
                    String(erroSensor ? 1 : 0) + "," + String(modo_manual) +
                    "," + String(boiaAcionada ? 1 : 0) + "," +
                    String(enviouReset ? 1 : 0);

    // Envio via LoRa (Para o Receptor na bomba), cifrado e autenticado
    uint8_t quadro[LORA_QUADRO_MAX];
    size_t tamanho = selarQuadro(pacote, LORA_DIR_TX_PARA_RX, bootId,
                                 contadorPacotes, quadro, sizeof quadro);
    if (tamanho > 0) {
      enviarQuadroLoRa(quadro, tamanho);
      Serial.println("[TX Envio #" + String(contadorPacotes) + "]: " + pacote);
    } else {
      Serial.println("[TX ERRO] Falha ao cifrar o pacote.");
    }

    // Espera pelo ACK do RX referente a ESTE pacote
    unsigned long tempoEspera = millis();
    bool ackRecebido = false;
    while (tamanho > 0 && millis() - tempoEspera < ACK_TIMEOUT_MS) {
      uint8_t resposta[LORA_QUADRO_MAX];
      size_t n = lerQuadroLoRa(resposta, sizeof resposta);
      if (n > 0 && processarAck(resposta, n, enviouReset)) {
        ackRecebido = true;
        break;
      }
      delay(10);
    }

    if (!ackRecebido) {
      falhasAck++;
      Serial.printf("[TX ERRO] ACK não recebido (%lu seguidos).\n",
                    (unsigned long)falhasAck);
      // Sem ACK pelo mesmo tempo que o RX usa para desligar a bomba: o estado
      // real do RX passa a ser desconhecido e o alarme precisa saber.
      if (millis() - ultimoAckMs > TIMEOUT_LORA_DESLIGA_MS &&
          alertaAtual != "OFFLINE") {
        alertaAtual = "OFFLINE";
        rxConhecido = false;
        Serial.println("[TX] Sem ACK há mais de 45s: receptor OFFLINE.");
      }
    }
    bool loraOffline = (alertaAtual == "OFFLINE");

    // Envio via MQTT (Para o Orange Pi: Dashboard e alarme) se conectado
    if (mqttClient.connected()) {
      String alertaJson = "null"; // null = estado do RX ainda desconhecido
      if (alertaAtual.length() > 0)
        alertaJson = "\"" + alertaAtual + "\"";

      String payloadMQTT =
          "{\"distancia\":" + String(distancia, 1) +
          ",\"nivel\":" + String(nivelPct, 1) +
          ",\"litros\":" + String(litros, 0) +
          ",\"bateria\":" + String(bateria, 2) +
          ",\"erro\":" + jsonBool(erroSensor) +
          ",\"lora_offline\":" + jsonBool(loraOffline) +
          ",\"falhas_ack\":" + String(falhasAck) +
          ",\"boia\":" + jsonBool(boiaAcionada) +
          ",\"bomba\":" + (rxConhecido ? jsonBool(bombaLigadaRX) : "null") +
          ",\"alerta\":" + alertaJson +
          ",\"modo\":\"" + nomeModo(modo_manual) + "\"}";

      if (mqttClient.publish(MQTT_TOPIC_TELEMETRY, payloadMQTT.c_str())) {
        Serial.println("[MQTT] Telemetria publicada.");
      } else {
        Serial.println("[MQTT] Falha ao publicar telemetria.");
      }
    }
    publicarAlertaSeMudou(nivelPct);

    atualizarOLED(distancia, nivelPct, litros, erroSensor);
  }
}
