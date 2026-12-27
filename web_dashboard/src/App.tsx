import { useCallback, useEffect, useRef, useState } from 'react';
import type { FormEvent } from 'react';
import mqtt from 'mqtt';
import type { MqttClient } from 'mqtt';
import {
  Droplets,
  Battery,
  Activity,
  ShieldAlert,
  Waves,
  Power,
  Bell,
  BellOff,
  RotateCcw,
  TriangleAlert,
  CircleCheck,
  CircleHelp,
  LoaderCircle,
  LogIn,
  LogOut,
  WifiOff,
  Clock,
} from 'lucide-react';

// ------------------------------------------------------------
//  Parâmetros espelhados de firmware/*/config.h — mantenha iguais
//  aos valores gravados nas placas (usados só nos textos da tela).
// ------------------------------------------------------------
const NIVEL_LIGAR_PCT = 25;
const NIVEL_DESLIGAR_PCT = 95;
const TEMPO_SEM_VARIACAO_MIN = 5;
const NIVEL_VARIACAO_MIN_PCT = 2;
const TEMPO_MAX_BOMBA_LIGADA_MIN = 30;
const TEMPO_MIN_PAUSA_BOMBA_MIN = 1;
const TIMEOUT_LORA_S = 45;
const INTERVALO_ENVIO_TX_S = 10;

// Telemetria é considerada desatualizada após 3 ciclos sem mensagem.
const TELEMETRIA_VELHA_MS = 3 * INTERVALO_ENVIO_TX_S * 1000;
// Tempo máximo esperando o transmissor confirmar um comando.
const CONFIRMACAO_TIMEOUT_MS = 15_000;
const CHAVE_CREDENCIAIS = 'hidrolink.mqtt';

const TOPICO = {
  telemetria: 'hidrolink/telemetria',
  status: 'hidrolink/status',
  comando: 'hidrolink/comando',
  alarmeStatus: 'hidrolink/alarme/status',
  alarmeComando: 'hidrolink/alarme/comando',
} as const;

type Modo = 'AUTO' | 'ON' | 'OFF';
const TRAVAS = new Set(['BOIA', 'ESTAGNADO', 'TIMEOUT']);

interface Telemetry {
  distancia: number;
  nivel: number;
  litros: number;
  bateria: number;
  erro: boolean;
  loraOffline: boolean; // Sem ACK do receptor há mais de 45 s
  falhasAck: number;
  boia: boolean;
  bomba: boolean | null; // null = estado do receptor desconhecido
  alerta: string | null; // OK | BOIA | ESTAGNADO | TIMEOUT | SENSOR | OFFLINE | null
  modo: Modo | null; // Modo confirmado pelo transmissor
}

interface AlarmeStatus {
  online: boolean;
  tocando: boolean;
  silenciado: boolean;
  codigo: string;
  driver: string | null;
}

interface Credenciais {
  username: string;
  password: string;
}

const DESCRICAO_ALERTA: Record<string, { titulo: string; texto: string }> = {
  BOIA: {
    titulo: 'TRAVA: boia acionada sem confirmação do ultrassônico',
    texto: `A água chegou à boia do topo antes de o ultrassônico indicar ${NIVEL_DESLIGAR_PCT}% (ou com o sensor em erro). Bomba desligada e travada para evitar transbordo. Confira o sensor antes de resetar.`,
  },
  ESTAGNADO: {
    titulo: 'TRAVA: nível estagnado com a bomba ligada',
    texto: `A bomba ficou ${TEMPO_SEM_VARIACAO_MIN} min ligada sem o nível subir ${NIVEL_VARIACAO_MIN_PCT}% (poço seco, bomba sem escorva ou vazamento).`,
  },
  TIMEOUT: {
    titulo: `TRAVA: tempo máximo de bomba ligada (${TEMPO_MAX_BOMBA_LIGADA_MIN} min)`,
    texto: `A bomba operou ${TEMPO_MAX_BOMBA_LIGADA_MIN} min seguidos e foi desligada por proteção.`,
  },
  OFFLINE: {
    titulo: 'Sem comunicação com o receptor da bomba',
    texto: `O transmissor não recebe resposta do receptor há mais de ${TIMEOUT_LORA_S} s. O estado real da bomba é desconhecido; se o receptor também não estiver recebendo, ele desliga a bomba sozinho.`,
  },
  SENSOR: {
    titulo: 'Erro no sensor ultrassônico',
    texto: 'Sem leitura válida (sem eco, fora da faixa ou dentro da zona cega). A bomba fica desligada até o sensor voltar.',
  },
  SEM_TELEMETRIA: {
    titulo: 'Alarme: sem telemetria do transmissor',
    texto: 'O serviço de alarme parou de receber dados do transmissor (transmissor desligado, sem Wi-Fi ou broker fora do ar).',
  },
};

const ROTULO_MODO: Record<Modo, string> = {
  AUTO: 'Automático (histerese)',
  ON: 'Manual: FORÇAR ON',
  OFF: 'Manual: FORÇAR OFF',
};

// ------------------------------------------------------------
//  Utilitários
// ------------------------------------------------------------
function lerCredenciais(): Credenciais | null {
  const bruto = localStorage.getItem(CHAVE_CREDENCIAIS) ?? sessionStorage.getItem(CHAVE_CREDENCIAIS);
  if (!bruto) return null;
  try {
    const c = JSON.parse(bruto);
    if (typeof c.username === 'string' && typeof c.password === 'string') return c;
  } catch {
    // valor corrompido: trata como deslogado
  }
  return null;
}

function salvarCredenciais(c: Credenciais, lembrar: boolean) {
  apagarCredenciais();
  (lembrar ? localStorage : sessionStorage).setItem(CHAVE_CREDENCIAIS, JSON.stringify(c));
}

function apagarCredenciais() {
  localStorage.removeItem(CHAVE_CREDENCIAIS);
  sessionStorage.removeItem(CHAVE_CREDENCIAIS);
}

function boolOuNull(v: unknown): boolean | null {
  return v === true ? true : v === false ? false : null;
}

function numero(v: unknown): number {
  return typeof v === 'number' && Number.isFinite(v) ? v : 0;
}

function parseTelemetria(data: Record<string, unknown>): Telemetry {
  const modo = data.modo === 'AUTO' || data.modo === 'ON' || data.modo === 'OFF' ? data.modo : null;
  return {
    distancia: numero(data.distancia),
    nivel: numero(data.nivel),
    litros: numero(data.litros),
    bateria: numero(data.bateria),
    erro: data.erro === true,
    loraOffline: data.lora_offline === true,
    falhasAck: numero(data.falhas_ack),
    boia: data.boia === true,
    bomba: boolOuNull(data.bomba),
    alerta: typeof data.alerta === 'string' ? data.alerta : null,
    modo,
  };
}

function parseAlarme(s: Record<string, unknown>): AlarmeStatus {
  return {
    online: s.online !== false,
    tocando: s.tocando === true,
    silenciado: s.silenciado === true,
    codigo: typeof s.codigo === 'string' ? s.codigo : 'OK',
    driver: typeof s.driver === 'string' ? s.driver : null,
  };
}

// CONNACK recusado: 4/5 (MQTT 3.1.1) ou 134/135 (MQTT 5)
function erroDeAutenticacao(err: Error): boolean {
  const code = (err as Error & { code?: number }).code;
  return code === 4 || code === 5 || code === 134 || code === 135;
}

function formatarIdade(ms: number): string {
  const s = Math.max(0, Math.round(ms / 1000));
  if (s < 60) return `${s}s`;
  const m = Math.floor(s / 60);
  return m < 60 ? `${m}min ${s % 60}s` : `${Math.floor(m / 60)}h ${m % 60}min`;
}

// ------------------------------------------------------------
//  App: login (credenciais MQTT) -> painel
// ------------------------------------------------------------
function App() {
  const [credenciais, setCredenciais] = useState<Credenciais | null>(lerCredenciais);
  const [erroLogin, setErroLogin] = useState<string | null>(null);

  const entrar = useCallback((c: Credenciais, lembrar: boolean) => {
    salvarCredenciais(c, lembrar);
    setErroLogin(null);
    setCredenciais(c);
  }, []);

  const sair = useCallback((erro?: string) => {
    apagarCredenciais();
    setErroLogin(erro ?? null);
    setCredenciais(null);
  }, []);

  if (!credenciais) return <TelaLogin erro={erroLogin} onEntrar={entrar} />;
  return <Painel credenciais={credenciais} onSair={sair} />;
}

function TelaLogin({ erro, onEntrar }: { erro: string | null; onEntrar: (c: Credenciais, lembrar: boolean) => void }) {
  const [username, setUsername] = useState('dashboard');
  const [password, setPassword] = useState('');
  const [lembrar, setLembrar] = useState(true);

  const enviar = (e: FormEvent) => {
    e.preventDefault();
    if (username.trim() && password) onEntrar({ username: username.trim(), password }, lembrar);
  };

  return (
    <div className="min-h-screen bg-slate-950 text-slate-100 flex items-center justify-center px-4 font-sans">
      <form onSubmit={enviar} className="w-full max-w-sm bg-slate-900/60 border border-slate-800 rounded-3xl p-8 shadow-2xl space-y-5">
        <div className="text-center">
          <h1 className="text-3xl font-extrabold tracking-tight bg-gradient-to-r from-blue-400 to-cyan-300 bg-clip-text text-transparent flex items-center justify-center gap-2">
            <Waves className="w-8 h-8 text-blue-400" />
            Hidrolink Central
          </h1>
          <p className="text-sm text-slate-400 mt-2">Entre com o usuário MQTT do painel.</p>
        </div>

        {erro && (
          <div className="bg-red-500/10 border border-red-500/40 text-red-300 text-sm rounded-xl p-3">{erro}</div>
        )}

        <label className="block text-sm">
          <span className="text-slate-400">Usuário</span>
          <input
            value={username}
            onChange={(e) => setUsername(e.target.value)}
            autoComplete="username"
            className="mt-1 w-full bg-slate-800 border border-slate-700 rounded-xl px-3 py-2.5 text-slate-100 focus:outline-none focus:border-blue-500"
          />
        </label>

        <label className="block text-sm">
          <span className="text-slate-400">Senha</span>
          <input
            type="password"
            value={password}
            onChange={(e) => setPassword(e.target.value)}
            autoComplete="current-password"
            autoFocus
            className="mt-1 w-full bg-slate-800 border border-slate-700 rounded-xl px-3 py-2.5 text-slate-100 focus:outline-none focus:border-blue-500"
          />
        </label>

        <label className="flex items-center gap-2 text-sm text-slate-400 cursor-pointer">
          <input type="checkbox" checked={lembrar} onChange={(e) => setLembrar(e.target.checked)} />
          Lembrar neste dispositivo
        </label>

        <button
          type="submit"
          className="w-full flex items-center justify-center gap-2 bg-blue-600 hover:bg-blue-500 text-white font-semibold px-4 py-3 rounded-2xl transition cursor-pointer"
        >
          <LogIn className="w-5 h-5" />
          Entrar
        </button>

        <p className="text-xs text-slate-500">
          A conexão com o broker não é criptografada (ws://). Use o painel apenas na rede local.
        </p>
      </form>
    </div>
  );
}

// ------------------------------------------------------------
//  Painel principal
// ------------------------------------------------------------
function Painel({ credenciais, onSair }: { credenciais: Credenciais; onSair: (erro?: string) => void }) {
  const clientRef = useRef<MqttClient | null>(null);
  const [isConnected, setIsConnected] = useState(false);
  const [telemetry, setTelemetry] = useState<Telemetry | null>(null);
  const [ultimaTelemetriaEm, setUltimaTelemetriaEm] = useState<number | null>(null);
  const [txStatus, setTxStatus] = useState<'online' | 'offline' | null>(null);
  const [alarmeStatus, setAlarmeStatus] = useState<AlarmeStatus | null>(null);
  const [agora, setAgora] = useState(() => Date.now());
  const [comandoPendente, setComandoPendente] = useState<{ modo: Modo; desde: number } | null>(null);
  const [resetDesde, setResetDesde] = useState<number | null>(null);
  const [feedbackMsg, setFeedbackMsg] = useState<string | null>(null);
  const feedbackTimer = useRef<number | undefined>(undefined);

  // Relógio para idade da telemetria e timeouts de confirmação
  useEffect(() => {
    const id = window.setInterval(() => setAgora(Date.now()), 1000);
    return () => window.clearInterval(id);
  }, []);

  useEffect(() => () => window.clearTimeout(feedbackTimer.current), []);

  // Conexão MQTT via WebSocket (autenticada)
  useEffect(() => {
    const mqttClient = mqtt.connect(`ws://${window.location.hostname}:9001`, {
      clientId: `dashboard_${Math.random().toString(16).slice(2, 10)}`,
      username: credenciais.username,
      password: credenciais.password,
      reconnectPeriod: 3000,
      connectTimeout: 10_000,
    });
    clientRef.current = mqttClient;

    mqttClient.on('connect', () => {
      setIsConnected(true);
      mqttClient.subscribe([TOPICO.telemetria, TOPICO.status, TOPICO.alarmeStatus], { qos: 1 });
    });

    mqttClient.on('error', (err) => {
      if (erroDeAutenticacao(err)) {
        mqttClient.end(true);
        onSair('Usuário ou senha do MQTT inválidos (ou usuário sem permissão na ACL).');
      } else {
        console.error('Erro MQTT', err);
      }
    });

    mqttClient.on('close', () => setIsConnected(false));

    mqttClient.on('message', (topic, message, packet) => {
      const texto = message.toString();
      try {
        if (topic === TOPICO.telemetria) {
          setTelemetry(parseTelemetria(JSON.parse(texto)));
          // Mensagem retida não diz quando foi medida: não conta como "agora".
          if (!packet.retain) setUltimaTelemetriaEm(Date.now());
        } else if (topic === TOPICO.status) {
          setTxStatus(texto === 'online' ? 'online' : texto === 'offline' ? 'offline' : null);
        } else if (topic === TOPICO.alarmeStatus) {
          setAlarmeStatus(parseAlarme(JSON.parse(texto)));
        }
      } catch (e) {
        console.error('Erro ao fazer parse de mensagem MQTT', e);
      }
    });

    return () => {
      clientRef.current = null;
      mqttClient.end(true);
    };
  }, [credenciais, onSair]);

  const exibirFeedback = (msg: string) => {
    setFeedbackMsg(msg);
    window.clearTimeout(feedbackTimer.current);
    feedbackTimer.current = window.setTimeout(() => setFeedbackMsg(null), 3500);
  };

  const publicar = (topico: string, payload: string): boolean => {
    const c = clientRef.current;
    if (!c || !isConnected) {
      exibirFeedback('Sem conexão com o servidor MQTT.');
      return false;
    }
    c.publish(topico, payload, { qos: 1 });
    return true;
  };

  const enviarModo = (modo: Modo) => {
    if (publicar(TOPICO.comando, modo)) {
      setComandoPendente({ modo, desde: Date.now() });
      exibirFeedback(`Comando ${modo} enviado. Aguardando confirmação do transmissor...`);
    }
  };

  const enviarReset = () => {
    if (publicar(TOPICO.comando, 'RESET')) {
      setResetDesde(Date.now());
      exibirFeedback('RESET enviado. Aguardando o receptor liberar a trava...');
    }
  };

  const silenciarAlarme = () => {
    if (publicar(TOPICO.alarmeComando, 'SILENCIAR')) exibirFeedback('Comando de silenciar enviado ao alarme.');
  };

  // ---------------- Estado derivado ----------------
  const idade = ultimaTelemetriaEm === null ? null : agora - ultimaTelemetriaEm;
  const dadosAtuais = telemetry !== null && idade !== null && idade < TELEMETRIA_VELHA_MS && txStatus !== 'offline';
  const modoAtual = telemetry?.modo ?? null;
  const alerta = telemetry?.alerta ?? null;
  const hasTrava = alerta !== null && TRAVAS.has(alerta);

  const confirmouModo =
    comandoPendente !== null &&
    modoAtual === comandoPendente.modo &&
    ultimaTelemetriaEm !== null &&
    ultimaTelemetriaEm >= comandoPendente.desde;
  const modoExpirou = comandoPendente !== null && agora - comandoPendente.desde > CONFIRMACAO_TIMEOUT_MS;
  const aguardandoModo = comandoPendente !== null && !confirmouModo && !modoExpirou;
  const modoFalhou = comandoPendente !== null && !confirmouModo && modoExpirou;

  const resetExpirou = resetDesde !== null && agora - resetDesde > CONFIRMACAO_TIMEOUT_MS;
  const aguardandoReset = resetDesde !== null && hasTrava && !resetExpirou;
  const resetFalhou = resetDesde !== null && hasTrava && resetExpirou;

  const codigoBanner = hasTrava ? alerta : alarmeStatus?.tocando ? alarmeStatus.codigo : null;
  const descricaoBanner = codigoBanner ? DESCRICAO_ALERTA[codigoBanner] : undefined;

  let txTexto: string;
  let txCor: string;
  if (txStatus === 'offline') {
    txTexto = 'Transmissor offline';
    txCor = 'bg-red-500';
  } else if (telemetry === null || idade === null) {
    txTexto = 'Aguardando dados do transmissor...';
    txCor = 'bg-slate-500';
  } else if (!dadosAtuais) {
    txTexto = `Transmissor sem dados há ${formatarIdade(idade)}`;
    txCor = 'bg-amber-500';
  } else {
    txTexto = `Transmissor online · ${formatarIdade(idade)} atrás`;
    txCor = 'bg-emerald-500';
  }

  // Cores dinâmicas para o nível de água
  const getWaterColor = (nivel: number) => {
    if (nivel <= NIVEL_LIGAR_PCT) return 'from-red-500 to-rose-600';
    if (nivel <= 50) return 'from-yellow-400 to-orange-500';
    return 'from-cyan-400 to-blue-600';
  };

  const nivel = telemetry?.nivel ?? 0;

  const botoesModo: { modo: Modo; titulo: string; sub: string; ativo: string; icone: string; texto: string }[] = [
    {
      modo: 'AUTO',
      titulo: 'AUTO',
      sub: `${NIVEL_LIGAR_PCT}% a ${NIVEL_DESLIGAR_PCT}%`,
      ativo: 'bg-blue-600/20 border-blue-500 shadow-[0_0_20px_rgba(59,130,246,0.3)]',
      icone: 'text-blue-400',
      texto: 'text-blue-100',
    },
    {
      modo: 'ON',
      titulo: 'FORÇAR ON',
      sub: 'Liga manual',
      ativo: 'bg-emerald-600/20 border-emerald-500 shadow-[0_0_20px_rgba(16,185,129,0.3)]',
      icone: 'text-emerald-400',
      texto: 'text-emerald-100',
    },
    {
      modo: 'OFF',
      titulo: 'FORÇAR OFF',
      sub: 'Desliga total',
      ativo: 'bg-red-600/20 border-red-500 shadow-[0_0_20px_rgba(239,68,68,0.3)]',
      icone: 'text-red-400',
      texto: 'text-red-100',
    },
  ];

  return (
    <div className="min-h-screen bg-slate-950 text-slate-100 flex flex-col items-center py-8 px-4 font-sans selection:bg-blue-500/30">

      {/* Toast Feedback */}
      {feedbackMsg && (
        <div className="fixed top-5 z-50 bg-blue-600 text-white font-medium px-5 py-3 rounded-2xl shadow-2xl flex items-center gap-3 border border-blue-400">
          <Activity className="w-5 h-5" />
          <span>{feedbackMsg}</span>
        </div>
      )}

      {/* Header */}
      <header className="mb-8 text-center w-full max-w-5xl relative">
        <button
          onClick={() => onSair()}
          className="absolute right-0 top-0 flex items-center gap-1.5 text-xs text-slate-400 hover:text-slate-200 cursor-pointer"
          title={`Conectado como ${credenciais.username}`}
        >
          <LogOut className="w-4 h-4" />
          Sair
        </button>
        <h1 className="text-4xl md:text-5xl font-extrabold tracking-tight bg-gradient-to-r from-blue-400 to-cyan-300 bg-clip-text text-transparent flex items-center justify-center gap-3">
          <Waves className="w-10 h-10 text-blue-400" />
          Hidrolink Central
        </h1>
        <div className="mt-3 flex flex-wrap items-center justify-center gap-x-6 gap-y-2 text-sm text-slate-400 font-medium">
          <span className="flex items-center gap-2">
            <span className={`inline-flex rounded-full h-3 w-3 ${isConnected ? 'bg-emerald-500' : 'bg-red-500'}`}></span>
            {isConnected ? 'Servidor MQTT conectado' : 'Reconectando ao servidor...'}
          </span>
          <span className="flex items-center gap-2">
            <span className={`inline-flex rounded-full h-3 w-3 ${txCor}`}></span>
            {txTexto}
          </span>
        </div>
      </header>

      {/* BANNER DE TRAVA / ALARME SONORO */}
      {codigoBanner && (
        <div className="w-full max-w-5xl mb-6 bg-red-950/80 border-2 border-red-500/60 rounded-3xl p-6 shadow-2xl backdrop-blur-xl flex flex-col md:flex-row items-center justify-between gap-4">
          <div className="flex items-center gap-4">
            <div className="p-3 bg-red-600/30 rounded-2xl text-red-400 animate-pulse">
              <ShieldAlert className="w-8 h-8" />
            </div>
            <div>
              <h3 className="text-lg font-bold text-red-200">
                {descricaoBanner?.titulo ?? `Alerta: ${codigoBanner}`}
              </h3>
              {descricaoBanner && <p className="text-sm text-red-300/80">{descricaoBanner.texto}</p>}
              {alarmeStatus?.tocando && <p className="text-xs text-red-300/70 mt-1">Buzzer do Orange Pi tocando.</p>}
              {resetFalhou && (
                <p className="text-sm text-amber-300 mt-2">
                  A trava continua ativa após o RESET. Se a boia ainda estiver acionada, a trava volta na hora.
                </p>
              )}
            </div>
          </div>

          <div className="flex items-center gap-3 w-full md:w-auto">
            {alarmeStatus?.tocando && (
              <button
                onClick={silenciarAlarme}
                className="flex-1 md:flex-none flex items-center justify-center gap-2 bg-amber-600 hover:bg-amber-500 text-white font-semibold px-4 py-3 rounded-2xl transition shadow-lg cursor-pointer"
              >
                <BellOff className="w-5 h-5" />
                Silenciar Alarme
              </button>
            )}

            {hasTrava && (
              <button
                onClick={enviarReset}
                disabled={aguardandoReset}
                className="flex-1 md:flex-none flex items-center justify-center gap-2 bg-red-600 hover:bg-red-500 disabled:opacity-60 text-white font-bold px-5 py-3 rounded-2xl transition shadow-lg hover:shadow-red-500/40 cursor-pointer"
              >
                {aguardandoReset ? <LoaderCircle className="w-5 h-5 animate-spin" /> : <RotateCcw className="w-5 h-5" />}
                Resetar Trava
              </button>
            )}
          </div>
        </div>
      )}

      {/* BANNER: RECEPTOR SEM COMUNICAÇÃO */}
      {alerta === 'OFFLINE' && (
        <div className="w-full max-w-5xl mb-6 bg-amber-950/60 border border-amber-500/50 rounded-3xl p-5 flex items-center gap-4">
          <WifiOff className="w-7 h-7 text-amber-400 shrink-0" />
          <div>
            <h3 className="font-bold text-amber-200">{DESCRICAO_ALERTA.OFFLINE.titulo}</h3>
            <p className="text-sm text-amber-300/80">{DESCRICAO_ALERTA.OFFLINE.texto}</p>
          </div>
        </div>
      )}

      {/* BANNER: DADOS DESATUALIZADOS */}
      {telemetry !== null && !dadosAtuais && (
        <div className="w-full max-w-5xl mb-6 bg-slate-800/80 border border-amber-500/40 rounded-3xl p-5 flex items-center gap-4">
          <Clock className="w-7 h-7 text-amber-400 shrink-0" />
          <div>
            <h3 className="font-bold text-amber-200">Dados desatualizados</h3>
            <p className="text-sm text-slate-300">
              {txStatus === 'offline'
                ? 'O transmissor desconectou do servidor MQTT.'
                : `Nenhuma telemetria do transmissor há ${idade === null ? 'tempo desconhecido' : formatarIdade(idade)}.`}{' '}
              Os valores abaixo são a última leitura recebida.
            </p>
          </div>
        </div>
      )}

      {/* AVISOS DO SERVIÇO DE ALARME */}
      {alarmeStatus && (!alarmeStatus.online || alarmeStatus.driver === 'mock') && (
        <div className="w-full max-w-5xl mb-6 bg-slate-800/80 border border-red-500/40 rounded-3xl p-5 flex items-center gap-4">
          <BellOff className="w-7 h-7 text-red-400 shrink-0" />
          <p className="text-sm text-slate-200">
            {!alarmeStatus.online
              ? 'O serviço de alarme do Orange Pi está offline: o buzzer não vai tocar.'
              : 'O serviço de alarme está em modo simulado (GPIO não inicializado): o buzzer não vai tocar. Confira BUZZER_CHIP/BUZZER_LINE.'}
          </p>
        </div>
      )}

      <main className="w-full max-w-5xl grid grid-cols-1 lg:grid-cols-2 gap-8">

        {/* Painel do Reservatório */}
        <div
          className={`bg-slate-900/50 backdrop-blur-xl border border-slate-800 rounded-3xl p-8 shadow-2xl flex flex-col items-center relative overflow-hidden transition-opacity ${
            dadosAtuais ? '' : 'opacity-50'
          }`}
        >
          <div className="absolute top-0 inset-x-0 h-px bg-gradient-to-r from-transparent via-blue-500/50 to-transparent"></div>

          <h2 className="text-xl font-bold text-slate-200 mb-6 w-full text-center tracking-wide">
            Reservatório Principal
          </h2>

          {/* Tanque Visual */}
          <div className="relative w-48 h-64 md:w-56 md:h-72 bg-slate-800/80 rounded-b-3xl rounded-t-sm border-4 border-slate-700 shadow-inner overflow-hidden mb-6">
            <div className="absolute inset-0 bg-gradient-to-b from-white/5 to-transparent z-10 pointer-events-none"></div>

            {/* Água Animada */}
            <div
              className={`absolute bottom-0 w-full bg-gradient-to-t ${getWaterColor(nivel)} transition-all duration-1000 ease-out shadow-[0_0_30px_rgba(56,189,248,0.4)]`}
              style={{ height: `${nivel}%` }}
            >
              <div className="absolute top-0 w-full h-2 bg-white/30 backdrop-blur-sm"></div>
            </div>

            {/* Texto Centralizado na Água */}
            <div className="absolute inset-0 flex flex-col items-center justify-center z-20 drop-shadow-lg">
              <span className="text-5xl font-black text-white mix-blend-overlay">
                {telemetry ? `${nivel.toFixed(0)}%` : '--'}
              </span>
            </div>
          </div>

          {/* Cards de Métricas */}
          <div className="grid grid-cols-2 gap-4 w-full mb-4">
            <div className="bg-slate-800/60 p-4 rounded-2xl flex items-center gap-4">
              <div className="bg-blue-500/20 p-3 rounded-xl text-blue-400"><Droplets /></div>
              <div>
                <p className="text-sm text-slate-400 font-medium">Volume</p>
                <p className="text-xl font-bold text-slate-100">{telemetry ? `${telemetry.litros.toFixed(0)} L` : '--'}</p>
              </div>
            </div>

            <div className="bg-slate-800/60 p-4 rounded-2xl flex items-center gap-4">
              <div className="bg-emerald-500/20 p-3 rounded-xl text-emerald-400"><Battery /></div>
              <div>
                <p className="text-sm text-slate-400 font-medium">Bateria TX</p>
                <p className="text-xl font-bold text-slate-100">{telemetry ? `${telemetry.bateria.toFixed(1)}V` : '--'}</p>
              </div>
            </div>
          </div>

          {/* Status da Boia e da Bomba */}
          <div className="grid grid-cols-2 gap-4 w-full">
            <div className={`p-4 rounded-2xl border flex items-center gap-3 ${
              telemetry?.boia
                ? 'bg-red-500/20 border-red-500 text-red-300'
                : 'bg-slate-800/40 border-slate-700/60 text-slate-300'
            }`}>
              <TriangleAlert className={`w-5 h-5 ${telemetry?.boia ? 'text-red-400' : 'text-slate-400'}`} />
              <div className="text-left">
                <p className="text-xs text-slate-400 font-medium">Boia de nível máximo</p>
                <p className="text-sm font-bold">{telemetry ? (telemetry.boia ? 'ACIONADA' : 'Normal (livre)') : '--'}</p>
              </div>
            </div>

            <div className={`p-4 rounded-2xl border flex items-center gap-3 ${
              telemetry?.bomba === true
                ? 'bg-emerald-500/20 border-emerald-500 text-emerald-300'
                : telemetry && telemetry.bomba === null
                  ? 'bg-amber-500/10 border-amber-500/50 text-amber-300'
                  : 'bg-slate-800/40 border-slate-700/60 text-slate-300'
            }`}>
              {telemetry && telemetry.bomba === null ? (
                <CircleHelp className="w-5 h-5 text-amber-400" />
              ) : (
                <Power className={`w-5 h-5 ${telemetry?.bomba ? 'text-emerald-400' : 'text-slate-400'}`} />
              )}
              <div className="text-left">
                <p className="text-xs text-slate-400 font-medium">Relé da Bomba</p>
                <p className="text-sm font-bold">
                  {!telemetry ? '--' : telemetry.bomba === null ? 'DESCONHECIDO' : telemetry.bomba ? 'LIGADA' : 'DESLIGADA'}
                </p>
              </div>
            </div>
          </div>

          {/* Alerta de Erro de Sensor */}
          {telemetry?.erro && (
            <div className="mt-4 w-full bg-red-500/10 border border-red-500/30 rounded-xl p-4 flex items-center gap-3 text-red-400">
              <ShieldAlert className="w-6 h-6 shrink-0" />
              <span className="font-semibold text-sm">{DESCRICAO_ALERTA.SENSOR.texto}</span>
            </div>
          )}
        </div>

        {/* Painel de Controle e Segurança */}
        <div className="flex flex-col gap-6">
          <div className="bg-slate-900/50 backdrop-blur-xl border border-slate-800 rounded-3xl p-8 shadow-2xl relative overflow-hidden">
            <div className="absolute top-0 inset-x-0 h-px bg-gradient-to-r from-transparent via-purple-500/50 to-transparent"></div>

            <h2 className="text-xl font-bold text-slate-200 mb-2 flex items-center gap-2">
              <Activity className="w-5 h-5 text-purple-400" />
              Controle da Bomba d'Água
            </h2>
            <p className="text-sm text-slate-400 mb-6">
              A boia desliga a bomba em qualquer modo. FORÇAR ON ignora o limite de {NIVEL_DESLIGAR_PCT}%, mas respeita a
              pausa anti-ciclo de {TEMPO_MIN_PAUSA_BOMBA_MIN} min e as proteções de nível estagnado e tempo máximo. Travas
              só são liberadas por RESET. O modo fica salvo no transmissor.
            </p>

            <div className="grid grid-cols-1 md:grid-cols-3 gap-4 mb-3">
              {botoesModo.map((b) => {
                const ativo = modoAtual === b.modo;
                const pendente = aguardandoModo && comandoPendente?.modo === b.modo;
                return (
                  <button
                    key={b.modo}
                    onClick={() => enviarModo(b.modo)}
                    className={`flex flex-col items-center justify-center p-5 rounded-2xl border-2 transition-all duration-300 cursor-pointer ${
                      ativo ? b.ativo : pendente ? 'bg-slate-800 border-dashed border-slate-500' : 'bg-slate-800 border-transparent hover:bg-slate-700'
                    }`}
                  >
                    {pendente ? (
                      <LoaderCircle className="w-7 h-7 mb-2 text-slate-300 animate-spin" />
                    ) : (
                      <Power className={`w-7 h-7 mb-2 ${ativo ? b.icone : 'text-slate-400'}`} />
                    )}
                    <span className={`font-bold ${ativo ? b.texto : 'text-slate-300'}`}>{b.titulo}</span>
                    <span className="text-xs text-slate-500 mt-1 text-center">{b.sub}</span>
                  </button>
                );
              })}
            </div>

            <div className="min-h-6 mb-3 text-sm">
              {aguardandoModo && <span className="text-slate-400">Aguardando o transmissor confirmar o modo {comandoPendente?.modo}...</span>}
              {modoFalhou && (
                <span className="text-red-400">
                  O transmissor não confirmou o comando {comandoPendente?.modo}. Verifique se ele está online.
                </span>
              )}
              {!aguardandoModo && !modoFalhou && modoAtual === null && telemetry === null && (
                <span className="text-slate-500">Modo atual será exibido quando chegar a primeira telemetria.</span>
              )}
            </div>

            {/* Linha de Ações de Proteção e Alarme */}
            <div className="pt-4 border-t border-slate-800/80 flex flex-wrap gap-3">
              <button
                onClick={enviarReset}
                className="flex items-center gap-2 bg-slate-800 hover:bg-slate-700 text-slate-200 border border-slate-700 text-sm font-semibold px-4 py-2.5 rounded-xl transition cursor-pointer"
                title="Libera a trava de segurança no receptor (se a causa já tiver sido resolvida)"
              >
                <RotateCcw className="w-4 h-4 text-amber-400" />
                Resetar Travas
              </button>

              <button
                onClick={silenciarAlarme}
                className="flex items-center gap-2 bg-slate-800 hover:bg-slate-700 text-slate-200 border border-slate-700 text-sm font-semibold px-4 py-2.5 rounded-xl transition cursor-pointer"
                title="Silencia o buzzer do Orange Pi para o alerta atual"
              >
                <BellOff className="w-4 h-4 text-cyan-400" />
                Silenciar Buzzer
              </button>
            </div>
          </div>

          {/* Status e Diagnóstico do Sistema */}
          <div className="bg-slate-900/30 border border-slate-800 rounded-3xl p-6">
            <h3 className="text-sm font-semibold text-slate-400 uppercase tracking-wider mb-4 flex items-center justify-between">
              <span>Diagnóstico & Segurança</span>
              <span className="text-xs text-slate-500 font-mono">Safety Engine v3</span>
            </h3>
            <div className="space-y-3 text-sm">
              <div className="flex justify-between items-center">
                <span className="text-slate-500">Distância lida</span>
                <span className="text-slate-300 font-mono">{telemetry ? `${telemetry.distancia.toFixed(1)} cm` : '--'}</span>
              </div>
              <div className="flex justify-between items-center">
                <span className="text-slate-500">Modo (confirmado pelo TX)</span>
                <span className="text-slate-300 font-mono">{modoAtual ? ROTULO_MODO[modoAtual] : '--'}</span>
              </div>
              <div className="flex justify-between items-center">
                <span className="text-slate-500">Código de alerta RX</span>
                <span className={`font-mono font-bold ${alerta === 'OK' ? 'text-emerald-400' : alerta === null ? 'text-slate-500' : 'text-red-400'}`}>
                  {alerta ?? 'desconhecido'}
                </span>
              </div>
              <div className="flex justify-between items-center">
                <span className="text-slate-500">Pacotes seguidos sem ACK</span>
                <span className={`font-mono ${telemetry && telemetry.falhasAck > 0 ? 'text-amber-400' : 'text-slate-300'}`}>
                  {telemetry ? telemetry.falhasAck : '--'}
                </span>
              </div>
              <div className="flex justify-between items-center">
                <span className="text-slate-500">Última telemetria</span>
                <span className="text-slate-300 font-mono">{idade === null ? '--' : `${formatarIdade(idade)} atrás`}</span>
              </div>
              <div className="flex justify-between items-center">
                <span className="text-slate-500">Alarme sonoro (Orange Pi)</span>
                <span className="text-slate-300 font-mono flex items-center gap-1.5">
                  {!alarmeStatus ? (
                    <span className="text-slate-500">sem status</span>
                  ) : !alarmeStatus.online ? (
                    <span className="text-red-400">Serviço offline</span>
                  ) : alarmeStatus.tocando ? (
                    <span className="text-red-400 font-bold flex items-center gap-1">
                      <Bell className="w-3.5 h-3.5 animate-bounce" /> Tocando ({alarmeStatus.codigo})
                    </span>
                  ) : alarmeStatus.silenciado ? (
                    <span className="text-amber-400 flex items-center gap-1">
                      <BellOff className="w-3.5 h-3.5" /> Silenciado ({alarmeStatus.codigo})
                    </span>
                  ) : (
                    <span className="text-emerald-400 flex items-center gap-1">
                      <CircleCheck className="w-3.5 h-3.5" /> Normal
                    </span>
                  )}
                </span>
              </div>
            </div>
          </div>
        </div>

      </main>
    </div>
  );
}

export default App;
