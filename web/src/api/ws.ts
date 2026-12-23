import { requestWsTicket, SessionExpiredError } from './auth';
import { ApiError, type WsTicket } from './http';
import type { ServerEvent, ServerSnapshot, StateStore } from '../store/state';

const RECONNECT_DELAYS_MS: readonly number[] = [1000, 2000, 4000, 8000, 16000, 30000];
const MAX_RECONNECT_DELAY_MS = 30000;
const SERVER_SILENCE_TIMEOUT_MS = 30000;

const TOPICS: readonly string[] = [
  'house',
  'status',
  'commands',
  'ui.layout',
  'scenes',
  'groups',
  'macros',
  'actions',
  'cameras',
  'network',
  'presence',
  'modes',
];

function reconnectDelayMs(attempt: number): number {
  const index = Math.min(Math.max(0, attempt), RECONNECT_DELAYS_MS.length - 1);
  const jitter = 0.85 + Math.random() * 0.3;
  return Math.min(MAX_RECONNECT_DELAY_MS, Math.round(RECONNECT_DELAYS_MS[index] * jitter));
}

function isRecordValue(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

function isSnapshotMessage(value: Record<string, unknown>): value is Record<string, unknown> & ServerSnapshot {
  return (
    value.type === 'snapshot' &&
    typeof value.seq === 'number' &&
    Number.isFinite(value.seq) &&
    value.seq >= 0 &&
    isRecordValue(value.data)
  );
}

function toServerEvent(value: Record<string, unknown>): ServerEvent | null {
  if (typeof value.type !== 'string' || typeof value.seq !== 'number') return null;
  if (!Number.isFinite(value.seq)) return null;
  return {
    type: value.type,
    seq: value.seq,
    ts: typeof value.ts === 'string' ? value.ts : undefined,
    topic: typeof value.topic === 'string' ? value.topic : undefined,
    data: isRecordValue(value.data) ? value.data : {},
  };
}

export interface LiveConnectionOptions {
  store: StateStore;
  onSessionExpired?: (message: string) => void;
}

export class LiveConnection {
  private readonly store: StateStore;
  private readonly onSessionExpired?: (message: string) => void;

  private running = false;
  private epoch = 0;
  private socket: WebSocket | null = null;
  private reconnectTimer: ReturnType<typeof setTimeout> | null = null;
  private silenceTimer: ReturnType<typeof setTimeout> | null = null;
  private attempt = 0;
  private ackCounter = 0;
  private ackId: string | null = null;
  private helloSince: number | null = null;
  private authRetry = false;
  private gapReconnectUsed = false;
  private browserListenersAttached = false;

  constructor(options: LiveConnectionOptions) {
    this.store = options.store;
    this.onSessionExpired = options.onSessionExpired;
  }

  start(): void {
    if (this.running) return;
    this.running = true;
    this.epoch += 1;
    this.attempt = 0;
    this.authRetry = false;
    this.gapReconnectUsed = false;
    this.clearReconnectTimer();
    this.attachBrowserListeners();
    this.store.beginConnecting();
    void this.connect(this.epoch);
  }

  stop(): void {
    this.running = false;
    this.epoch += 1;
    this.clearReconnectTimer();
    this.dropSocket(1000, 'client stop');
    this.detachBrowserListeners();
    this.store.reset();
  }

  reconnectNow(): void {
    if (!this.running) return;
    this.epoch += 1;
    this.clearReconnectTimer();
    this.dropSocket(4000, 'retry');
    this.attempt = 0;
    this.store.markReconnecting(0);
    void this.connect(this.epoch);
  }

  private async connect(epoch: number): Promise<void> {
    if (!this.running || epoch !== this.epoch) return;
    this.clearReconnectTimer();
    this.ackId = null;
    this.helloSince = null;

    let ticket: WsTicket;
    try {
      ticket = await requestWsTicket();
    } catch (error) {
      if (!this.running || epoch !== this.epoch) return;
      this.handleTicketError(error);
      return;
    }
    if (!this.running || epoch !== this.epoch || this.socket !== null) return;
    this.clearReconnectTimer();

    let ws: WebSocket;
    try {
      ws = new WebSocket(this.buildUrl(ticket.ticket));
    } catch {
      this.handleSocketFailure();
      return;
    }
    this.socket = ws;
    ws.onopen = () => {
      if (this.socket !== ws || !this.running || epoch !== this.epoch) return;
      this.handleOpen(ws);
    };
    ws.onmessage = (event) => {
      if (this.socket !== ws || !this.running || epoch !== this.epoch) return;
      this.handleMessage(ws, event.data);
    };
    ws.onerror = () => {
      // La fermeture qui suit déclenche la reconnexion.
    };
    ws.onclose = (event) => {
      if (this.socket !== ws || !this.running || epoch !== this.epoch) return;
      this.socket = null;
      this.clearSilenceTimer();
      this.ackId = null;
      this.helloSince = null;
      this.handleClosed(event.code);
    };
  }

  private buildUrl(ticket: string): string {
    const scheme = window.location.protocol === 'https:' ? 'wss:' : 'ws:';
    return `${scheme}//${window.location.host}/api/v1/ws?ticket=${encodeURIComponent(ticket)}`;
  }

  private handleOpen(ws: WebSocket): void {
    const since = this.store.resumeSeq();
    this.helloSince = since;
    const hello: Record<string, unknown> = { type: 'hello', topics: [...TOPICS] };
    if (since !== null) hello.since = since;
    this.ackId = `hello-${++this.ackCounter}`;
    try {
      ws.send(JSON.stringify(hello));
      ws.send(JSON.stringify({ type: 'ping', id: this.ackId }));
    } catch {
      this.dropSocket(4000, 'send-failed');
      this.handleSocketFailure();
      return;
    }
    this.armSilenceTimer(ws);
  }

  private handleMessage(ws: WebSocket, raw: unknown): void {
    if (typeof raw !== 'string') return;
    let parsed: unknown;
    try {
      parsed = JSON.parse(raw) as unknown;
    } catch {
      return;
    }
    if (!isRecordValue(parsed) || typeof parsed.type !== 'string') return;
    this.armSilenceTimer(ws);

    if (parsed.type === 'ping') {
      this.send(ws, { type: 'pong' });
      return;
    }
    if (parsed.type === 'pong') {
      this.handlePong(parsed);
      return;
    }
    if (parsed.type === 'error') {
      if (this.ackId === null) return;
      const data = isRecordValue(parsed.data) ? parsed.data : null;
      const message = data && typeof data.message === 'string' ? data.message : '';
      this.failStop(message ? `Connexion en direct refusée : ${message}` : 'Connexion en direct refusée.');
      return;
    }
    if (isSnapshotMessage(parsed)) {
      const applied = this.store.applySnapshot({
        type: 'snapshot',
        seq: parsed.seq,
        ts: typeof parsed.ts === 'string' ? parsed.ts : undefined,
        topics: Array.isArray(parsed.topics)
          ? parsed.topics.filter((topic): topic is string => typeof topic === 'string')
          : undefined,
        data: parsed.data,
      });
      if (applied) {
        this.attempt = 0;
        this.authRetry = false;
        this.gapReconnectUsed = false;
        this.ackId = null;
        this.helloSince = null;
      }
      return;
    }

    const event = toServerEvent(parsed);
    if (!event) return;
    const result = this.store.applyEvent(event);
    if (result !== 'gap') return;
    if (!this.gapReconnectUsed) {
      this.gapReconnectUsed = true;
      this.dropSocket(4000, 'gap');
      this.store.connectionLost();
      this.scheduleReconnect(0);
      return;
    }
    // Les sujets filtrés peuvent produire des trous de seq normaux.
    // Après une tentative de reprise, accepter la suite pour éviter une boucle.
    this.store.applyEvent(event, { acceptGap: true });
  }

  private handlePong(message: Record<string, unknown>): void {
    if (this.ackId === null || message.id !== this.ackId) return;
    this.ackId = null;
    if (this.helloSince !== null) {
      this.store.markResumed();
      this.attempt = 0;
      this.authRetry = false;
    }
    this.helloSince = null;
  }

  private handleTicketError(error: unknown): void {
    if (error instanceof SessionExpiredError) {
      this.failStop(error.message, true);
      return;
    }
    if (error instanceof ApiError) {
      if (error.status === 403) {
        this.failStop('Accès refusé pour la connexion en direct.');
        return;
      }
      if (error.status === 429) {
        this.store.connectionLost();
        const retryAfterSeconds =
          typeof error.retryAfterSeconds === 'number' && error.retryAfterSeconds > 0
            ? error.retryAfterSeconds
            : 0;
        this.scheduleReconnect(reconnectDelayMs(this.attempt), retryAfterSeconds * 1000);
        return;
      }
      if (error.status >= 500 || error.code === 'network_error' || error.code === 'timeout') {
        this.handleSocketFailure();
        return;
      }
      this.failStop(error.message || 'Connexion en direct impossible.');
      return;
    }
    this.handleSocketFailure();
  }

  private handleSocketFailure(): void {
    if (!this.running) return;
    this.store.connectionLost();
    this.scheduleReconnect(reconnectDelayMs(this.attempt));
  }

  private handleClosed(code: number): void {
    if (!this.running) return;
    if (code === 1000) {
      this.failStop('Connexion fermée par le serveur.');
      return;
    }
    if (code === 4403) {
      this.failStop('Rôle insuffisant pour la connexion en direct.');
      return;
    }
    if (code === 4401) {
      if (!this.authRetry) {
        this.authRetry = true;
        this.store.connectionLost();
        this.scheduleReconnect(0);
      } else {
        this.failStop('Connexion refusée. Réappairez cet appareil ou redemandez un ticket.');
      }
      return;
    }

    this.store.connectionLost();
    if (code === 4429) {
      this.scheduleReconnect(MAX_RECONNECT_DELAY_MS);
      return;
    }
    this.scheduleReconnect(reconnectDelayMs(this.attempt));
  }

  private scheduleReconnect(delayMs: number, minDelayMs = 0): void {
    if (!this.running) return;
    this.clearReconnectTimer();
    this.store.markReconnecting(this.attempt);
    this.attempt += 1;
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      void this.connect(this.epoch);
    }, Math.max(delayMs, minDelayMs));
  }

  private armSilenceTimer(ws: WebSocket): void {
    this.clearSilenceTimer();
    this.silenceTimer = setTimeout(() => {
      this.silenceTimer = null;
      if (this.socket !== ws || !this.running) return;
      this.dropSocket(4000, 'silence');
      this.store.markOfflineNow();
      this.scheduleReconnect(reconnectDelayMs(this.attempt));
    }, SERVER_SILENCE_TIMEOUT_MS);
  }

  private send(ws: WebSocket, message: Record<string, unknown>): void {
    try {
      ws.send(JSON.stringify(message));
    } catch {
      // La fermeture ou l'erreur du WebSocket déclenche la reconnexion.
    }
  }

  private dropSocket(code: number, reason: string): void {
    this.clearSilenceTimer();
    this.ackId = null;
    this.helloSince = null;
    const ws = this.socket;
    this.socket = null;
    if (!ws) return;
    ws.onopen = null;
    ws.onmessage = null;
    ws.onerror = null;
    ws.onclose = null;
    try {
      if (ws.readyState === 0 || ws.readyState === 1) ws.close(code, reason);
    } catch {
      // Socket déjà fermé.
    }
  }

  private failStop(message: string, notifyExpired = false): void {
    this.running = false;
    this.epoch += 1;
    this.clearReconnectTimer();
    this.dropSocket(1000, 'fatal');
    this.detachBrowserListeners();
    this.store.markFatal(message);
    if (notifyExpired) this.onSessionExpired?.(message);
  }

  private attachBrowserListeners(): void {
    if (this.browserListenersAttached) return;
    if (typeof window === 'undefined' || typeof document === 'undefined') return;
    window.addEventListener('offline', this.handleBrowserOffline);
    window.addEventListener('online', this.handleBrowserOnline);
    document.addEventListener('visibilitychange', this.handleVisibilityChange);
    this.browserListenersAttached = true;
  }

  private detachBrowserListeners(): void {
    if (!this.browserListenersAttached) return;
    window.removeEventListener('offline', this.handleBrowserOffline);
    window.removeEventListener('online', this.handleBrowserOnline);
    document.removeEventListener('visibilitychange', this.handleVisibilityChange);
    this.browserListenersAttached = false;
  }

  private readonly handleBrowserOffline = (): void => {
    if (!this.running) return;
    this.dropSocket(4000, 'offline');
    this.store.connectionLost();
    this.scheduleReconnect(reconnectDelayMs(this.attempt));
  };

  private readonly handleBrowserOnline = (): void => {
    if (!this.running) return;
    if (this.store.getState().connection.status === 'online') return;
    this.reconnectNow();
  };

  private readonly handleVisibilityChange = (): void => {
    if (!this.running || document.visibilityState !== 'visible') return;
    if (this.store.getState().connection.status === 'online') return;
    this.reconnectNow();
  };

  private clearReconnectTimer(): void {
    if (this.reconnectTimer !== null) {
      clearTimeout(this.reconnectTimer);
      this.reconnectTimer = null;
    }
  }

  private clearSilenceTimer(): void {
    if (this.silenceTimer !== null) {
      clearTimeout(this.silenceTimer);
      this.silenceTimer = null;
    }
  }
}
