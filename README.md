# Hidrolink — Central IoT, Monitoramento de Nível e Automação via LoRa/Wi-Fi

O **Hidrolink** é um sistema embarcado de automação para controle de bombas de água e monitoramento do nível de reservatórios. A bomba é comandada por rádio LoRa ponto-a-ponto (funciona sem Wi-Fi e sem internet), e um Gateway híbrido (LoRa + Wi-Fi) envia a telemetria para um Servidor Local (Orange Pi), que hospeda o broker MQTT, o Dashboard web e o alarme sonoro — sem depender de nuvens públicas.

---

## 🚀 Destaques do Sistema

- 📡 **Gateway Híbrido (LoRa + Wi-Fi)**: o transmissor na caixa d'água mede o nível, comanda a bomba via LoRa e, em paralelo, publica a telemetria via Wi-Fi/MQTT. Se o Wi-Fi ou o servidor caírem, o controle da bomba por LoRa continua.
- 🔒 **Infraestrutura 100% local**: Orange Pi com Docker (Mosquitto MQTT e Dashboard) e o serviço de alarme sonoro. Nenhuma porta precisa ser exposta para a internet.
- 📱 **Web Dashboard**: interface React servida localmente, com login MQTT, nível em tempo real, idade dos dados, modo de operação confirmado pelo transmissor, alertas e comandos manuais.
- ⚡ **Automação por Histerese**: liga a bomba quando o nível cai para 25% e desliga em 95%.
- 🔐 **Segurança**:
  - Pacotes LoRa cifrados **e autenticados** com AES-128-GCM: qualquer pacote adulterado, forjado sem a chave ou refletido de volta é descartado.
  - Anti-replay por contador `(boot, sequência)`. Ele continua válido quando o transmissor reinicia, e o receptor o guarda na flash para continuar recusando pacotes antigos depois de reiniciar.
  - O ACK do receptor também é autenticado e ecoa o contador do pacote, então ACKs antigos ou repetidos são descartados.
  - MQTT com autenticação obrigatória e ACL: cada componente (transmissor, alarme, dashboard) tem usuário próprio e só acessa os tópicos de que precisa.
  - Limitações conhecidas no fim deste documento.
- 🛡️ **Safety Engine v3 (no receptor)**:
  1. **Boia eletrônica de nível máximo**: desliga a bomba em qualquer modo, inclusive no FORÇAR ON. Se ela acionar sem o ultrassônico confirmar nível cheio (ou com o sensor em erro), a bomba também fica **travada**.
  2. **Nível estagnado**: bomba ligada por 5 minutos sem o nível subir 2% → desliga e **trava** (poço seco, bomba sem escorva, vazamento).
  3. **Perda de sinal LoRa**: sem pacotes do transmissor por 45 s, o receptor desliga a bomba. Do outro lado, o transmissor sem ACK por 45 s publica o alerta `OFFLINE` e o buzzer toca.
  4. **Tempo máximo contínuo**: 30 minutos ligada → desliga e **trava**.
  5. **Anti-cycling**: pausa mínima de 1 minuto entre desligar e religar o motor. Vale no modo AUTO, no FORÇAR ON e logo após o boot do receptor.
  6. **Erro de sensor**: leitura sem eco, fora da faixa ou dentro da zona cega do ultrassônico desliga a bomba até o sensor voltar.
  - **Travas são persistentes**: só o RESET pelo Dashboard as libera. Elas não se apagam com erro de sensor, perda de LoRa ou reinício do receptor (ficam salvas na memória flash).
- 🔊 **Alarme sonoro local no Orange Pi**: buzzer ativo para travas, receptor offline, erro de sensor persistente e falta de telemetria. Pode ser silenciado pelo Dashboard.
- 📺 **Displays OLED 0.96"** nas duas placas: nível, volume, modo, alertas e qualidade do link.

---

## 🛠️ Lista de Materiais

| Item | Quantidade | Função / Localização |
|---|---|---|
| **Orange Pi** (Zero, 3B ou superior) | 1 unidade | Servidor local (Docker com Mosquitto e Dashboard; serviço de alarme sonoro) |
| Placa LILYGO TTGO LoRa32 **T3 V1.6.1** | 2 unidades | 1 Transmissor Gateway (caixa d'água) / 1 Receptor (casa de máquinas) |
| Sensor ultrassônico waterproof **JSN-SR04T** | 1 unidade | Transmissor (medição da altura da lâmina d'água) |
| **Boia de nível com contato NF** (normalmente fechado; abre com a água) | 1 unidade | Transmissor (instalada acima da linha de 95% e abaixo do transbordo) |
| **Buzzer Ativo 5V + Transistor NPN (BC547) + Resistor 1kΩ** | 1 kit | Orange Pi (alerta sonoro local) |
| Módulo Relé Optoacoplado 5V ou Contatora | 1 unidade | Receptor (acionamento de potência da bomba) |
| Fonte 5V / 2A (USB) | 3 unidades | Alimentação das duas placas ESP32 e do Orange Pi |

> A boia precisa ser **NF** com a configuração padrão (`BOIA_ACIONADA_EM_HIGH true`): assim um fio rompido também é lido como "acionada" (fail-safe). Se usar uma boia NA, troque para `false` em `config.h`, ciente de que um fio rompido deixa de ser detectado. Muitas boias de bulbo/reed viram NF ou NA conforme a posição de montagem.

---

## 🔌 Esquemas de Ligação

### 1. Transmissor Gateway (Caixa D'Água)
| Componente | Pino do Componente | TTGO LoRa32 (ESP32) |
|---|---|---|
| **JSN-SR04T** | VCC / GND | 5V / GND |
| **JSN-SR04T** | TRIG / ECHO | GPIO 25 / GPIO 34 |
| **Boia (NF)** | Fio 1 / Fio 2 | **GPIO 32** / **GND** (pull-up interno ativado) |

> O ESP32 trabalha em 3,3 V. Se o seu módulo JSN-SR04T entregar 5 V no ECHO, use um divisor resistivo (ex.: 1 kΩ em série + 2 kΩ para o GND) antes do GPIO 34.

### 2. Receptor (Casa de Máquinas)
| Módulo Relé / Contatora | TTGO LoRa32 |
|---|---|
| **IN / Signal** | **GPIO 13** |

> ⚠️ **Não use GPIO 16 ou 17**: na T3 v1.6.1 (chip ESP32-PICO-D4) eles são ligados à flash interna. Os pinos ficam centralizados em `config.h` (`PINO_RELE_BOMBA`).

> ⚠️ **SEGURANÇA ELÉTRICA:** use o GPIO 13 para acionar um módulo relé optoacoplado que, por sua vez, energiza a bobina (A1/A2) de uma **Contatora AC**. Isso isola a placa dos surtos indutivos do motor.

### 3. Orange Pi (Alarme Sonoro - Buzzer Ativo)
Guia completo, com o esquema e como descobrir o GPIO certo no seu modelo: [`server/alarme/README.md`](server/alarme/README.md).
- **Pino físico 3** (PA12 no Orange Pi Zero = `gpiochip0` linha 12) → Resistor 1kΩ → Base do NPN (BC547)
- **Coletor** → Negativo do buzzer; **Positivo do buzzer** → 5V (pino 2 ou 4)
- **Emissor** → GND (pino 6)

---

## 📏 Instalação do Sensor e Calibração

O JSN-SR04T **não mede abaixo de ~20–25 cm** (zona cega). Se a água chegar mais perto do sensor que isso, as leituras viram lixo e o sistema nunca "vê" a caixa cheia.

1. Instale o sensor de forma que, com a caixa **cheia**, a lâmina d'água fique a **pelo menos 25 cm** da face do sensor (use um tubo/suporte acima da tampa, se preciso).
2. Meça com uma trena e ajuste em `config.h`:
   - `TANQUE_ALTURA_CM`: do sensor até o **fundo** da caixa (0%).
   - `TANQUE_DIST_MIN_CM`: do sensor até a lâmina d'água com a caixa **cheia** (100%). O firmware não compila se esse valor for menor que `SENSOR_ZONA_CEGA_CM`.
   - `TANQUE_VOLUME_LITROS`: volume útil entre 0% e 100%.
3. Leituras abaixo de `SENSOR_ZONA_CEGA_CM` são tratadas como erro de sensor (bomba desligada).
4. **Tempo máximo da bomba**: `TEMPO_MAX_BOMBA_LIGADA_MIN` precisa ser maior que o tempo real para encher de 25% a 95%. Exemplo: 70% de 1000 L = 700 L; com uma bomba de 30 L/min ≈ 23 min. Meça a vazão real e deixe folga, senão todo enchimento termina na trava `TIMEOUT`.
5. Instale a boia **acima** do nível de 95% e abaixo do transbordo.

---

## 🐳 Servidor Local (Orange Pi)

O projeto traz um ambiente Docker pré-configurado em `server/`. Os exemplos abaixo assumem o repositório em `/opt/hidrolink` (caminho também usado pelo serviço de alarme).

1. Instale o Docker e o Docker Compose no Orange Pi e clone o repositório:
   ```bash
   sudo git clone <URL-DO-REPOSITORIO> /opt/hidrolink
   cd /opt/hidrolink/server
   ```
2. **Crie os usuários do MQTT** (o broker recusa conexões anônimas). Cada comando pede a senha; o arquivo fica em `server/mosquitto/auth/passwd`, fora do git:
   ```bash
   docker compose run --rm mosquitto mosquitto_passwd -c /mosquitto/auth/passwd transmissor
   docker compose run --rm mosquitto mosquitto_passwd /mosquitto/auth/passwd alarme
   docker compose run --rm mosquitto mosquitto_passwd /mosquitto/auth/passwd dashboard
   docker compose run --rm mosquitto mosquitto_passwd /mosquitto/auth/passwd admin
   ```
   (`-c` cria o arquivo; use-o só no primeiro.) As permissões de cada usuário estão em [`server/mosquitto/config/acl`](server/mosquitto/config/acl). Para trocar uma senha depois, rode o mesmo comando sem `-c` e `docker compose restart mosquitto`.
3. Gere o build do Dashboard (próxima seção) e suba os serviços:
   ```bash
   docker compose up -d
   ```

O `docker-compose.yml` também define um **PostgreSQL**, reservado para histórico futuro. Como nenhum componente grava nele ainda, ele **não sobe por padrão** (profile `historico`) e não publica porta na rede. Para habilitar:
```bash
cp .env.example .env   # e troque POSTGRES_PASSWORD
docker compose --profile historico up -d
```
> Se você usou uma versão anterior deste projeto, o Postgres antigo pode ainda estar rodando com a senha padrão e a porta 5432 aberta. Como ele não guarda dados, remova o container e o volume: `docker rm -f hidrolink-db && docker volume rm server_postgres_data`. A senha só é aplicada quando o volume é criado.

---

## 💻 Web Dashboard (Painel Supervisório)

Painel em Vite + React + Tailwind v4, conectado ao broker por WebSocket (porta 9001). O serviço `dashboard` do compose é um Nginx que **só serve os arquivos estáticos** de `web_dashboard/dist` — ele não compila o React. Gere o build antes:

```bash
# Na sua máquina de desenvolvimento (Node 20.19+):
cd web_dashboard
npm ci
npm run build
rsync -a dist/ usuario@IP_DO_ORANGE_PI:/opt/hidrolink/web_dashboard/dist/
```
(Também dá para rodar `npm ci && npm run build` direto no Orange Pi, se ele tiver Node e memória suficientes.)

Abra `http://IP_DO_ORANGE_PI:5173` e entre com o usuário **`dashboard`** e a senha criada no passo 2. O painel mostra:
- **Nível, volume, boia e relé da bomba.** O relé aparece como "DESCONHECIDO" quando o receptor não responde.
- **Há quanto tempo chegou a última telemetria.** Com dados velhos, aparece o aviso "Dados desatualizados" e os valores ficam esmaecidos.
- **O modo AUTO / FORÇAR ON / FORÇAR OFF confirmado pelo transmissor.** Depois de um comando, o botão fica "aguardando confirmação" até a telemetria refletir o novo modo; se isso não acontecer em 15 s, aparece um erro.
- **Banners de trava e alarme**, com os botões de RESET e silenciar.

> Detalhes de desenvolvimento em [`web_dashboard/README.md`](web_dashboard/README.md). Os textos do painel repetem alguns parâmetros do firmware (25%, 95%, 5 min, 30 min) no topo de `web_dashboard/src/App.tsx`: se mudar `config.h`, atualize lá também.

---

## ⚙️ Configuração do Firmware (`config.h` e `secrets.h`)

- **`config.h`** (calibração, proteções, pinos) e **`protocolo.h`** (quadro LoRa e criptografia) são **idênticos** em `firmware/transmissor/` e `firmware/receptor/` (a Arduino IDE só compila arquivos da pasta do sketch). Depois de editar um, copie para o outro e confira:
  ```bash
  diff firmware/transmissor/config.h firmware/receptor/config.h
  diff firmware/transmissor/protocolo.h firmware/receptor/protocolo.h
  ```
- **`secrets.h`** guarda credenciais e a chave AES e é ignorado pelo git. Crie a partir dos modelos:
  ```bash
  cp firmware/transmissor/secrets.example.h firmware/transmissor/secrets.h
  cp firmware/receptor/secrets.example.h firmware/receptor/secrets.h
  ```
  1. **Transmissor:** Wi-Fi (`WIFI_SSID`, `WIFI_PASSWORD`), IP do Orange Pi (`MQTT_SERVER`), usuário MQTT **`transmissor`** (`MQTT_USER`, `MQTT_PASSWORD`) e `LORA_AES_KEY`.
  2. **Receptor:** a **mesma** `LORA_AES_KEY`.
  3. A chave precisa ter **exatamente 16 caracteres**; o firmware não compila se não tiver.

---

## 📦 Como Compilar e Gravar (Arduino IDE)

1. **Bibliotecas**:
   - `LoRa` (Sandeep Mistry)
   - `Adafruit SSD1306` e `Adafruit GFX Library`
   - `PubSubClient` (Nick O'Leary) **versão 2.8 ou superior**
   - `WiFi`, `Preferences` e `mbedtls` já vêm no pacote do ESP32
2. **Placa**:
   - Adicione o pacote `esp32` no Gerenciador de Placas.
   - Selecione **`ESP32 Pico Kit`** (ou `ESP32 Dev Module`).
   - Com o `ESP32 Dev Module`, o **Flash Mode** precisa estar em **`DIO`**, para evitar Crash Loop.
3. **Gravação** — grave **sempre as duas placas** com a mesma versão do repositório. Transmissor e receptor precisam usar o mesmo formato de pacote (`PROTOCOLO_VERSAO`); com versões diferentes, o receptor descarta os pacotes e desliga a bomba por perda de sinal.
   - `firmware/transmissor/transmissor.ino` → placa da caixa d'água.
   - `firmware/receptor/receptor.ino` → placa da bomba.

> As placas guardam dados na NVS (flash):
> - O transmissor salva o contador de boot e o modo de operação.
> - O receptor salva a trava ativa, o seu próprio contador de boot e o último contador aceito do transmissor (anti-replay).
>
> A gravação normal pela Arduino IDE preserva esses dados. Se precisar usar **"Erase All Flash"**, apague **as duas placas** e **troque a `LORA_AES_KEY`** nos dois `secrets.h`:
> - Sem apagar o receptor, ele rejeita como replay os pacotes do transmissor que recomeçaram do zero.
> - Sem trocar a chave, os contadores recomeçados reutilizariam nonces do AES-GCM.
>
> Apagar o receptor também apaga a trava salva.

---

## 📡 Tópicos MQTT

| Tópico | Quem publica | Retido | Conteúdo |
|---|---|---|---|
| `hidrolink/telemetria` | Transmissor | não | JSON a cada ~10 s (exemplo abaixo) |
| `hidrolink/alerta` | Transmissor | sim | `{"codigo":"ESTAGNADO","ativo":true,"nivel":20.0,"boia":false}` |
| `hidrolink/status` | Transmissor (LWT) | sim | `online` / `offline` |
| `hidrolink/comando` | Dashboard | não | `AUTO`, `ON`, `OFF` ou `RESET` |
| `hidrolink/alarme/comando` | Dashboard | não | `SILENCIAR` ou `TESTAR` |
| `hidrolink/alarme/status` | Serviço de alarme (LWT) | sim | `{"online":true,"tocando":false,"silenciado":false,"codigo":"OK","driver":"libgpiod"}` |

Exemplo de telemetria:
```json
{"distancia":62.4,"nivel":73.0,"litros":730,"bateria":4.12,"erro":false,"lora_offline":false,
 "falhas_ack":0,"boia":false,"bomba":true,"alerta":"OK","modo":"AUTO"}
```
- `bomba` e `alerta` são `null` enquanto o estado do receptor é desconhecido (logo após o boot ou com o receptor offline).
- `modo` é o modo em vigor no transmissor, salvo na flash: um FORÇAR OFF de manutenção continua valendo após um reinício.

### Códigos de alerta

| Código | Origem | Tipo | Como sai |
|---|---|---|---|
| `BOIA` | Receptor | Trava | RESET (com a boia já normal) |
| `ESTAGNADO` | Receptor | Trava | RESET |
| `TIMEOUT` | Receptor | Trava (tempo máximo) | RESET |
| `SENSOR` | Receptor | Transitório | Sozinho, quando o sensor volta (o buzzer só toca após 30 s) |
| `OFFLINE` | Transmissor | Transitório (sem ACK por 45 s) | Sozinho, quando o receptor volta a responder |
| `SEM_TELEMETRIA` | Serviço de alarme | Transitório (sem telemetria por 60 s) | Sozinho, quando a telemetria volta |

---

## ⚠️ Troubleshooting (Solução de Problemas)

1. **Tela OLED desligada e Serial Monitor exibindo "sopa de letras":**
   Sinal clássico de *Crash Loop* de hardware no boot. Verifique os pinos. Na **LILYGO T3 V1.6.1** não há pino de reset no OLED (`OLED_RST` = `-1`), o reset do LoRa é no **pino 23** e os GPIO 16/17 não podem ser usados.

2. **Transmissor não conecta no MQTT (`rc=4` ou `rc=5` no Serial):**
   Usuário/senha errados ou usuário sem permissão na ACL. Confira `MQTT_USER`/`MQTT_PASSWORD` no `secrets.h` do transmissor e se o usuário `transmissor` foi criado no `passwd`. Para outros erros, verifique se o Orange Pi e o transmissor estão na mesma rede (ou com rota liberada na porta 1883) e se o Wi-Fi alcança o topo do reservatório. O LoRa continua controlando a bomba enquanto isso.

3. **"Pacote rejeitado: versão de protocolo diferente" no Serial:** as placas estão com firmwares de versões diferentes. Grave as duas.

4. **Receptor rejeita tudo como "Possível ataque Replay" depois de apagar a flash do transmissor:** apague também a flash do receptor e troque a `LORA_AES_KEY` nas duas placas (ver a nota da seção de gravação).

5. **"Pacote rejeitado: falha de autenticação" no Serial:** as duas placas estão com chaves diferentes (`LORA_AES_KEY`) ou há interferência ou um pacote forjado. Confira os dois `secrets.h`.

6. **A trava volta logo depois do RESET:** a causa ainda está presente (ex.: boia ainda acionada). Resolva a causa e resete de novo.

7. **Dashboard volta para a tela de login:** usuário/senha do MQTT inválidos ou o usuário não tem as permissões do bloco `user dashboard` na ACL.

8. **Como ver as mensagens MQTT:**
   ```bash
   docker exec -it hidrolink-mosquitto mosquitto_sub -h localhost -u admin -P 'SENHA_ADMIN' -t "hidrolink/#" -v
   ```
   E para enviar um comando de teste:
   ```bash
   docker exec -it hidrolink-mosquitto mosquitto_pub -h localhost -u admin -P 'SENHA_ADMIN' -t hidrolink/comando -m AUTO
   ```

---

## 🔭 Limitações Conhecidas e Próximos Passos

- **Janela de replay após reiniciar o receptor:** o receptor grava o último contador aceito a cada 6 pacotes (`RX_SALVAR_SEQ_A_CADA`). Logo depois de reiniciar, ele ainda aceitaria uma vez um pacote gravado no último minuto antes do reinício.
- **Chave LoRa em texto:** a `LORA_AES_KEY` são 16 caracteres digitados. Use uma sequência aleatória (não uma palavra) para aproveitar os 128 bits.
- **MQTT e WebSocket sem TLS:** usuário e senha trafegam em texto claro na rede local. Mantenha o Orange Pi numa rede confiável e sem portas expostas para a internet.
- **PostgreSQL** está no compose (profile `historico`), mas ainda não armazena histórico.
- **Notificações push** (ntfy.sh/Telegram) ainda não foram implementadas.
- Os textos do Dashboard espelham parâmetros de `config.h` manualmente (ver seção do Dashboard).
