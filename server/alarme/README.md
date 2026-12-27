# Módulo de Alarme Sonoro no Orange Pi (Buzzer Ativo)

Este serviço roda como daemon no Orange Pi, escuta o MQTT do Hidrolink e dispara um **buzzer ativo de 5V** quando há um alerta que precisa de atenção.

## 🔔 Quando o buzzer toca

| Código | Situação | Quando começa a tocar |
|---|---|---|
| `BOIA`, `ESTAGNADO`, `TIMEOUT` | Trava de segurança no receptor | Na hora |
| `OFFLINE` | Transmissor sem resposta do receptor há > 45 s | Na hora (o atraso de 45 s já acontece no transmissor) |
| `SENSOR` | Erro no sensor ultrassônico | Só se persistir por `ATRASO_SENSOR_S` (30 s) |
| `SEM_TELEMETRIA` | Nenhuma telemetria por `TX_TIMEOUT_S` (60 s): transmissor desligado, sem Wi-Fi ou broker fora do ar | Na hora |

**Silenciar** (botão no Dashboard) vale para o código atual e continua valendo enquanto o alerta oscilar (ex.: sensor falhando de vez em quando). O silêncio só é rearmado depois que o sistema ficar OK por `REARME_S` (60 s). Um código **diferente** (ex.: `SENSOR` → `BOIA`) volta a tocar.

Se o serviço cair, o broker publica `{"online": false, ...}` em `hidrolink/alarme/status` (LWT) e o Dashboard avisa que o buzzer não vai tocar. O mesmo aviso aparece se o serviço subir sem GPIO (modo simulado).

---

## 🔌 Esquema Elétrico

Os GPIOs do Orange Pi trabalham em 3,3 V com pouca corrente, então um **transistor NPN** chaveia o buzzer de 5 V.

### Componentes
- **1x Buzzer Ativo 5V** (contínuo)
- **1x Transistor NPN** (BC547, BC337 ou 2N2222)
- **1x Resistor de 1kΩ** (1/4W)
- **1x Diodo 1N4148 ou 1N4007** (opcional; só faz diferença se o buzzer for eletromagnético)

### Diagrama de Ligação

```text
   +5V (pino 2 ou 4 do Orange Pi)
     │
     ├──────────────┐
     │              │
   [+] Buzzer     ──┴── Diodo (opcional): CATODO no +5V,
     │ Ativo 5V    ─▲─  ANODO no coletor (em paralelo
   [-]              │   com o buzzer, nunca para o GND)
     │              │
     ├──────────────┘
     │
   Coletor
     │
    ┌┴┐
    │ │ NPN (BC547)
GPIO ──[1kΩ]── Base
(pino físico 3)  │
    └┬┘
   Emissor
     │
   GND (pino 6 do Orange Pi)
```

1. **+5V** do Orange Pi → **(+)** do buzzer.
2. **(−)** do buzzer → **coletor** do transistor.
3. **GPIO** → resistor de 1kΩ → **base** do transistor.
4. **Emissor** → **GND**.
5. (Opcional) Diodo **em paralelo com o buzzer**: catodo (faixa) no +5V, anodo no coletor.

---

## 🧭 Qual GPIO usar (`BUZZER_CHIP` / `BUZZER_LINE`)

O serviço usa o **libgpiod**, que endereça cada pino por **chip + linha** (não pelo número do pino físico).

| Placa | Pino físico | Nome | `BUZZER_CHIP` | `BUZZER_LINE` |
|---|---|---|---|---|
| Orange Pi Zero / Zero LTS (H2+/H3) — **padrão** | 3 | PA12 | `gpiochip0` | `12` |
| Outros modelos | — | veja abaixo | — | — |

> "GPIO 2 = pino 3" é numeração do **Raspberry Pi** e não vale para o Orange Pi.

Para descobrir em outro modelo:
1. Veja no pinout oficial da sua placa o nome do pino (ex.: `PA12`, `GPIO1_A0`).
2. **Allwinner** (Zero, PC, One...): letra da porta × 32 + número. Portas `PA`–`PG` ficam no `gpiochip0`, com linha = (índice da letra × 32) + número (PA12 → 12; PG7 → 6×32+7 = 199). A porta `PL` fica no `gpiochip1`.
3. **Rockchip** (3B, 5...): `GPIOx_Yn` → chip `gpiochipx`, linha = (Y × 8) + n, com Y = A:0, B:1, C:2, D:3.
4. Confira com `gpioinfo` (lista chips e linhas; a linha escolhida deve aparecer como `unused`).

O pino físico 3 do Orange Pi Zero também é o SDA do I2C0: não habilite o overlay `i2c0` em `/boot/armbianEnv.txt` ou escolha outro pino livre e ajuste `BUZZER_LINE`.

**Teste rápido do buzzer** (com o serviço parado):
```bash
# libgpiod 1.x
sudo gpioset --mode=time --sec=1 gpiochip0 12=1
# libgpiod 2.x (segura o pino até Ctrl+C)
sudo gpioset -c gpiochip0 12=1
```

Se o libgpiod não estiver disponível, o serviço tenta o sysfs (`/sys/class/gpio`) usando `BUZZER_SYSFS_GPIO`. Esse é o número global do pino (base do chip + linha; por padrão, igual a `BUZZER_LINE`). Em kernels recentes a base costuma ser 512 ou mais: confira em `/sys/class/gpio/gpiochip*/base`.

---

## 🚀 Instalação e Execução

O serviço espera o repositório em `/opt/hidrolink` (veja o README principal).

### 1. Dependências (pacotes do sistema)
```bash
sudo apt update
sudo apt install -y python3 python3-paho-mqtt python3-libgpiod gpiod
```
Pacotes do apt evitam o erro `externally-managed-environment` do `pip` no Debian 12/Armbian. O código funciona com `paho-mqtt` 1.6 e 2.x e com libgpiod 1.x e 2.x. Para um venv próprio, use `pip install -r requirements.txt` e aponte o `ExecStart` do serviço para o Python do venv.

### 2. Credenciais do MQTT
O usuário `alarme` precisa ter sido criado no Mosquitto (README principal, seção do servidor).
```bash
sudo mkdir -p /etc/hidrolink
sudo cp /opt/hidrolink/server/alarme/alarme.env.example /etc/hidrolink/alarme.env
sudo nano /etc/hidrolink/alarme.env      # coloque a senha do usuário "alarme"
sudo chmod 600 /etc/hidrolink/alarme.env
```

### 3. GPIO
Edite `BUZZER_CHIP` e `BUZZER_LINE` em `hidrolink-alarme.service` se a sua placa não for o Orange Pi Zero (tabela acima).

### 4. Testar manualmente
```bash
cd /opt/hidrolink/server/alarme
sudo bash -c 'set -a; . /etc/hidrolink/alarme.env; set +a; BUZZER_CHIP=gpiochip0 BUZZER_LINE=12 exec python3 alarme_buzzer.py'
```
A primeira linha do log mostra o driver em uso. "MODO SIMULADO" significa que o GPIO não foi aberto e o buzzer não vai tocar.

### 5. Instalar como serviço (systemd)
```bash
sudo cp /opt/hidrolink/server/alarme/hidrolink-alarme.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now hidrolink-alarme
sudo systemctl status hidrolink-alarme
sudo journalctl -u hidrolink-alarme -f     # logs
```

### 6. Bip de teste via MQTT
```bash
docker exec -it hidrolink-mosquitto mosquitto_pub -h localhost -u admin -P 'SENHA_ADMIN' -t hidrolink/alarme/comando -m TESTAR
```

---

## ⚙️ Variáveis de Ambiente

| Variável | Padrão | Descrição |
|---|---|---|
| `MQTT_BROKER` / `MQTT_PORT` | `localhost` / `1883` | Broker MQTT |
| `MQTT_USER` / `MQTT_PASS` | `alarme` / vazio | Credenciais (em `/etc/hidrolink/alarme.env`) |
| `BUZZER_CHIP` | `gpiochip0` | Chip do libgpiod |
| `BUZZER_LINE` | `12` | Linha do libgpiod (`BUZZER_PIN` é aceito como nome antigo) |
| `BUZZER_SYSFS_GPIO` | = `BUZZER_LINE` | Número global para o fallback via sysfs |
| `BUZZER_ACTIVE_HIGH` | `true` | `true` se nível alto liga o buzzer (NPN) |
| `TX_TIMEOUT_S` | `60` | Alarme `SEM_TELEMETRIA` após X s sem telemetria (`0` desativa) |
| `ATRASO_SENSOR_S` | `30` | Tempo que `SENSOR` precisa persistir para tocar |
| `REARME_S` | `60` | Tempo em OK para rearmar o silêncio |

## 📡 Tópicos MQTT Utilizados

| Tópico | Direção | Descrição |
|---|---|---|
| `hidrolink/alerta` | Subscrição | JSON retido do transmissor: `{"codigo":"BOIA","ativo":true,...}` |
| `hidrolink/telemetria` | Subscrição | Usado só como "sinal de vida" do transmissor |
| `hidrolink/alarme/comando` | Subscrição | `SILENCIAR` ou `TESTAR` |
| `hidrolink/alarme/status` | Publicação (retido + LWT) | `{"online":true,"tocando":false,"silenciado":false,"codigo":"OK","driver":"libgpiod"}` |
