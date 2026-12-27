#!/usr/bin/env python3
"""
HIDROLINK - ALARME SONORO DO ORANGE PI

Escuta os tópicos MQTT do Hidrolink e aciona um buzzer ativo em GPIO quando
houver alerta:
  - Travas (BOIA, ESTAGNADO, TIMEOUT): tocam na hora.
  - Perda do receptor (OFFLINE, já filtrada por 45 s no transmissor): toca na hora.
  - Erro do sensor (SENSOR): só toca se persistir por ATRASO_SENSOR_S.
  - Sem telemetria do transmissor por TX_TIMEOUT_S (transmissor ou broker
    fora do ar): toca com o código SEM_TELEMETRIA.

Silenciar (pelo Dashboard) vale para o código atual e continua valendo enquanto
o alerta oscilar; ele só é rearmado depois que o sistema ficar OK por REARME_S.
Um código diferente (ex.: SENSOR -> BOIA) volta a tocar.
"""

import json
import os
import sys
import threading
import time

import paho.mqtt.client as mqtt


def env_bool(nome, padrao):
    return os.getenv(nome, padrao).strip().lower() in ("1", "true", "yes", "sim")


# ------------------------------------------------------------
#  Configurações (variáveis de ambiente; ver hidrolink-alarme.service)
# ------------------------------------------------------------
MQTT_BROKER = os.getenv("MQTT_BROKER", "localhost")
MQTT_PORT = int(os.getenv("MQTT_PORT", "1883"))
MQTT_USER = os.getenv("MQTT_USER", "alarme")
MQTT_PASS = os.getenv("MQTT_PASS", "")

TOPIC_ALERTA = "hidrolink/alerta"
TOPIC_TELEMETRIA = "hidrolink/telemetria"
TOPIC_CMD_ALARME = "hidrolink/alarme/comando"
TOPIC_STATUS_ALARME = "hidrolink/alarme/status"

# GPIO do buzzer: chip + linha do libgpiod (descubra com `gpioinfo`).
# Padrão: Orange Pi Zero / Zero LTS (H2+/H3), pino físico 3 = PA12 =
# gpiochip0 linha 12. BUZZER_PIN é o nome antigo de BUZZER_LINE.
BUZZER_CHIP = os.getenv("BUZZER_CHIP", "gpiochip0")
BUZZER_LINE = int(os.getenv("BUZZER_LINE") or os.getenv("BUZZER_PIN") or "12")
# Número global do GPIO para o fallback via sysfs (base do chip + linha).
BUZZER_SYSFS_GPIO = int(os.getenv("BUZZER_SYSFS_GPIO", str(BUZZER_LINE)))
# True se nível HIGH aciona o buzzer (padrão com transistor NPN)
BUZZER_ACTIVE_HIGH = env_bool("BUZZER_ACTIVE_HIGH", "true")

TX_TIMEOUT_S = float(os.getenv("TX_TIMEOUT_S", "60"))  # 0 desativa
ATRASO_SENSOR_S = float(os.getenv("ATRASO_SENSOR_S", "30"))
REARME_S = float(os.getenv("REARME_S", "60"))

TRAVAS = {"BOIA", "ESTAGNADO", "TIMEOUT"}
ATRASO_POR_CODIGO = {"SENSOR": ATRASO_SENSOR_S}

# Padrão sonoro: 3 bips rápidos a cada 2 s
PADRAO_BIPS = [(0.00, 0.12), (0.22, 0.34), (0.44, 0.56)]
PERIODO_BIPS = 2.0


# ------------------------------------------------------------
#  Driver de GPIO (libgpiod v2 / libgpiod v1 / sysfs / simulado)
# ------------------------------------------------------------
class BuzzerController:
    def __init__(self, chip, line, sysfs_gpio, active_high=True):
        self.active_high = active_high
        self.driver = "mock"
        self._line = line
        self._v1_line = None
        self._v2_req = None
        self._v2_value = None
        self._sysfs_path = None
        self._estado = None
        erros = []

        try:
            import gpiod

            if hasattr(gpiod, "request_lines"):  # libgpiod 2.x
                from gpiod.line import Direction, Value

                caminho = chip if chip.startswith("/dev/") else f"/dev/{chip}"
                self._v2_value = Value
                self._v2_req = gpiod.request_lines(
                    caminho,
                    consumer="hidrolink_buzzer",
                    config={line: gpiod.LineSettings(direction=Direction.OUTPUT)},
                )
                self.driver = "libgpiod-v2"
            else:  # libgpiod 1.x
                self._v1_line = gpiod.Chip(chip).get_line(line)
                self._v1_line.request(consumer="hidrolink_buzzer", type=gpiod.LINE_REQ_DIR_OUT)
                self.driver = "libgpiod"
            print(f"[BUZZER] Driver {self.driver}: {chip} linha {line}.")
        except Exception as e:
            erros.append(f"libgpiod: {e}")

        if self.driver == "mock":
            try:
                gpio_path = f"/sys/class/gpio/gpio{sysfs_gpio}"
                if not os.path.exists(gpio_path):
                    with open("/sys/class/gpio/export", "w") as f:
                        f.write(str(sysfs_gpio))
                    time.sleep(0.1)
                with open(f"{gpio_path}/direction", "w") as f:
                    f.write("out")
                self._sysfs_path = f"{gpio_path}/value"
                self.driver = "sysfs"
                print(f"[BUZZER] Driver sysfs: {self._sysfs_path}.")
            except Exception as e:
                erros.append(f"sysfs: {e}")

        if self.driver == "mock":
            print("[BUZZER] ATENÇÃO: nenhum GPIO disponível. MODO SIMULADO: o buzzer "
                  "NÃO vai tocar. Erros: " + " | ".join(erros), file=sys.stderr)

        self.set_state(False)

    def set_state(self, on):
        if on == self._estado:
            return
        self._estado = on
        nivel = on if self.active_high else not on
        try:
            if self.driver == "libgpiod-v2":
                V = self._v2_value
                self._v2_req.set_value(self._line, V.ACTIVE if nivel else V.INACTIVE)
            elif self.driver == "libgpiod":
                self._v1_line.set_value(1 if nivel else 0)
            elif self.driver == "sysfs":
                with open(self._sysfs_path, "w") as f:
                    f.write("1" if nivel else "0")
        except Exception as e:
            print(f"[BUZZER] Erro ao escrever no GPIO: {e}", file=sys.stderr)

    def cleanup(self):
        self.set_state(False)
        if self._v1_line is not None:
            self._v1_line.release()
        if self._v2_req is not None:
            self._v2_req.release()


# ------------------------------------------------------------
#  Lógica do alarme (sem I/O: testável isoladamente)
# ------------------------------------------------------------
class LogicaAlarme:
    def __init__(self, agora):
        self.alerta_codigo = "OK"   # Último alerta publicado pelo transmissor
        self.alerta_ativo = False
        self.ultima_telemetria = agora  # Carência de TX_TIMEOUT_S no início
        self.codigo = "OK"
        self.codigo_desde = agora
        self.ok_desde = agora
        self.silenciados = set()

    def receber_alerta(self, codigo, ativo):
        self.alerta_codigo = codigo or "OK"
        self.alerta_ativo = bool(ativo) and self.alerta_codigo != "OK"

    def receber_telemetria(self, agora):
        self.ultima_telemetria = agora

    def silenciar(self):
        if self.codigo != "OK":
            self.silenciados.add(self.codigo)

    def avaliar(self, agora):
        codigo = self.alerta_codigo if self.alerta_ativo else "OK"
        sem_telemetria = TX_TIMEOUT_S > 0 and agora - self.ultima_telemetria > TX_TIMEOUT_S
        if sem_telemetria and codigo not in TRAVAS:
            codigo = "SEM_TELEMETRIA"

        if codigo != self.codigo:
            self.codigo, self.codigo_desde = codigo, agora

        if codigo == "OK":
            if self.ok_desde is None:
                self.ok_desde = agora
            if self.silenciados and agora - self.ok_desde >= REARME_S:
                self.silenciados.clear()
            return {"codigo": "OK", "alarme": False, "silenciado": False, "tocando": False}

        self.ok_desde = None
        confirmado = agora - self.codigo_desde >= ATRASO_POR_CODIGO.get(codigo, 0)
        silenciado = codigo in self.silenciados
        return {
            "codigo": codigo,
            "alarme": confirmado,
            "silenciado": silenciado,
            "tocando": confirmado and not silenciado,
        }


# ------------------------------------------------------------
#  Serviço (MQTT + thread do buzzer)
# ------------------------------------------------------------
class ServicoAlarme:
    def __init__(self, buzzer):
        self.buzzer = buzzer
        self.lock = threading.Lock()
        self.logica = LogicaAlarme(time.monotonic())
        self.rodando = True
        self.teste_ate = 0.0
        self.forcar_status = True
        self.client = None

    def status_payload(self, snap):
        return json.dumps({
            "online": True,
            "tocando": snap["tocando"],
            "silenciado": snap["silenciado"],
            "codigo": snap["codigo"],
            "driver": self.buzzer.driver,
        })

    def thread_monitor(self):
        ultimo = None
        inicio_toque = None
        while self.rodando:
            agora = time.monotonic()
            with self.lock:
                snap = self.logica.avaliar(agora)
                forcar = self.forcar_status
                teste = agora < self.teste_ate

            if snap["tocando"]:
                if inicio_toque is None:
                    inicio_toque = agora
                fase = (agora - inicio_toque) % PERIODO_BIPS
                self.buzzer.set_state(any(a <= fase < b for a, b in PADRAO_BIPS))
            else:
                inicio_toque = None
                self.buzzer.set_state(teste)

            chave = (snap["codigo"], snap["silenciado"], snap["tocando"])
            conectado = self.client is not None and self.client.is_connected()
            if (chave != ultimo or forcar) and conectado:
                info = self.client.publish(TOPIC_STATUS_ALARME, self.status_payload(snap), qos=1, retain=True)
                if info.rc == mqtt.MQTT_ERR_SUCCESS:
                    if chave != ultimo:
                        print(f"[ALARME] codigo={snap['codigo']} tocando={snap['tocando']} "
                              f"silenciado={snap['silenciado']}")
                    ultimo = chave
                    with self.lock:
                        self.forcar_status = False
            time.sleep(0.02)

    def on_connect(self, client, userdata, flags, rc):
        if rc != 0:
            print(f"[MQTT] Conexão recusada (rc={rc}). Confira MQTT_USER/MQTT_PASS e a ACL.",
                  file=sys.stderr)
            return
        print("[MQTT] Conectado ao broker.")
        client.subscribe([(TOPIC_ALERTA, 1), (TOPIC_TELEMETRIA, 0), (TOPIC_CMD_ALARME, 1)])
        with self.lock:
            self.forcar_status = True

    def on_message(self, client, userdata, msg):
        texto = msg.payload.decode("utf-8", errors="ignore").strip()
        agora = time.monotonic()

        if msg.topic == TOPIC_ALERTA:
            try:
                data = json.loads(texto)
                codigo = str(data.get("codigo", "OK"))
                ativo = bool(data.get("ativo", False))
            except (ValueError, AttributeError):
                codigo = texto
                ativo = codigo not in ("OK", "")
            with self.lock:
                self.logica.receber_alerta(codigo, ativo)
            print(f"[ALARME] Alerta do transmissor: codigo={codigo} ativo={ativo}")

        elif msg.topic == TOPIC_TELEMETRIA:
            if not msg.retain:  # Mensagem retida não prova que o TX está vivo
                with self.lock:
                    self.logica.receber_telemetria(agora)

        elif msg.topic == TOPIC_CMD_ALARME:
            cmd = texto.upper()
            if cmd == "SILENCIAR":
                with self.lock:
                    self.logica.avaliar(agora)  # garante o código atual
                    self.logica.silenciar()
                print("[ALARME] Silenciado via Dashboard/MQTT.")
            elif cmd == "TESTAR":
                with self.lock:
                    self.teste_ate = agora + 0.3
                print("[ALARME] Bip de teste.")


def criar_cliente():
    client_id = "hidrolink_alarme_opi"
    try:  # paho-mqtt 2.x
        return mqtt.Client(mqtt.CallbackAPIVersion.VERSION1, client_id=client_id)
    except AttributeError:  # paho-mqtt 1.x
        return mqtt.Client(client_id=client_id)


def main():
    if not MQTT_PASS:
        print("[AVISO] MQTT_PASS vazio: o broker exige autenticação. Configure "
              "/etc/hidrolink/alarme.env (ver README).", file=sys.stderr)

    buzzer = BuzzerController(BUZZER_CHIP, BUZZER_LINE, BUZZER_SYSFS_GPIO, BUZZER_ACTIVE_HIGH)
    servico = ServicoAlarme(buzzer)

    client = criar_cliente()
    client.username_pw_set(MQTT_USER, MQTT_PASS)
    # Se este serviço cair, o Dashboard fica sabendo (status retido offline).
    client.will_set(TOPIC_STATUS_ALARME, json.dumps({
        "online": False, "tocando": False, "silenciado": False, "codigo": "OK", "driver": buzzer.driver,
    }), qos=1, retain=True)
    client.on_connect = servico.on_connect
    client.on_message = servico.on_message
    client.reconnect_delay_set(min_delay=1, max_delay=30)
    servico.client = client

    threading.Thread(target=servico.thread_monitor, daemon=True).start()

    print(f"[INICIO] Conectando ao broker MQTT em {MQTT_BROKER}:{MQTT_PORT} como '{MQTT_USER}'...")
    try:
        client.connect_async(MQTT_BROKER, MQTT_PORT, 60)
        client.loop_forever(retry_first_connection=True)
    except KeyboardInterrupt:
        print("\n[ENCERRAMENTO] Finalizando serviço de alarme...")
    finally:
        servico.rodando = False
        buzzer.cleanup()


if __name__ == "__main__":
    main()
