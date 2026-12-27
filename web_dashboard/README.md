# Hidrolink — Web Dashboard

Painel supervisório em **Vite + React + TypeScript + Tailwind v4**. Conecta direto ao broker Mosquitto por WebSocket (`ws://<host>:9001`), usando o usuário MQTT digitado na tela de login.

## Desenvolvimento

```bash
npm ci
npm run dev       # http://localhost:5173
npm run lint      # oxlint
npm run build     # tsc + build de produção em dist/
```

O painel conecta no broker do **mesmo host** em que foi aberto (`window.location.hostname`, porta 9001). Em desenvolvimento, isso exige um Mosquitto local ou abrir o Vite com `--host` acessível de um broker na mesma máquina.

## Produção

O serviço `dashboard` do `server/docker-compose.yml` é um Nginx que serve `dist/` como arquivos estáticos. Ele **não compila** o projeto: rode `npm run build` e copie `dist/` para `/opt/hidrolink/web_dashboard/dist` no Orange Pi (passo a passo no README principal). O `Dockerfile` desta pasta é uma alternativa para gerar uma imagem já com o build, mas não é usado pelo compose.

## Login e permissões

- Usuário padrão: **`dashboard`**. A ACL do Mosquitto permite ler `hidrolink/telemetria`, `hidrolink/status` e `hidrolink/alarme/status` e escrever em `hidrolink/comando` e `hidrolink/alarme/comando`.
- "Lembrar neste dispositivo" guarda usuário e senha no `localStorage`; sem a opção, ficam só até fechar a aba (`sessionStorage`).
- Usuário ou senha recusados pelo broker fazem o painel voltar para a tela de login com a mensagem de erro.
- A conexão é `ws://`, sem TLS: use só na rede local.

## Comportamento

- **Idade dos dados:** a telemetria é considerada desatualizada após 30 s sem mensagem (3 ciclos de 10 s) ou quando o transmissor publica `offline` em `hidrolink/status` (LWT).
- **Modo de operação:** o destaque dos botões AUTO/ON/OFF segue o campo `modo` da telemetria, ou seja, o modo confirmado pelo transmissor, e não o último clique. Um comando sem confirmação em 15 s mostra erro.
- **Parâmetros nos textos:** limites e tempos (25%, 95%, 5 min, 30 min...) estão no topo de `src/App.tsx` e precisam acompanhar `firmware/*/config.h`.
