export type DeviceType = 'mobile' | 'desktop' | 'panel';
export type Role = 'lecture' | 'pilotage' | 'administration';

export interface InfoResponse {
  coreVersion: string;
  apiVersion: string;
  hostName: string;
  mode: 'normal' | 'maintenance' | 'degraded';
  startedAt: string;
}

export interface PairRequest {
  code: string;
  deviceName: string;
  deviceType: DeviceType;
}

export interface PairResponse {
  tokenId: string;
  token: string;
  deviceName: string;
  deviceType: DeviceType;
  role: Role;
  createdAt: string;
  expiresAt?: string;
}

export interface WsTicket {
  ticket: string;
  expiresIn: number;
}

export class ApiError extends Error {
  readonly status: number;
  readonly code: string;
  readonly details: Record<string, string>;
  readonly retryAfterSeconds?: number;
  readonly requestId?: string;

  constructor(args: {
    status: number;
    code: string;
    message: string;
    details?: Record<string, string>;
    retryAfterSeconds?: number;
    requestId?: string;
  }) {
    super(args.message);
    this.name = 'ApiError';
    this.status = args.status;
    this.code = args.code;
    this.details = args.details ?? {};
    this.retryAfterSeconds = args.retryAfterSeconds;
    this.requestId = args.requestId;
  }
}

interface RequestOptions {
  method?: 'GET' | 'POST';
  token?: string;
  body?: unknown;
  timeoutMs?: number;
}

const API_BASE = '/api/v1';
const DEFAULT_TIMEOUT_MS = 15000;

function fallbackMessage(status: number): string {
  if (status === 401) return 'Authentification refusée.';
  if (status === 403) return 'Accès refusé.';
  if (status === 404) return 'Ressource introuvable.';
  if (status === 413) return 'Requête trop volumineuse.';
  if (status === 422) return 'Requête invalide.';
  if (status === 429) return 'Trop de requêtes. Réessayez plus tard.';
  if (status >= 500) return 'Le serveur EXO a rencontré une erreur.';
  return `Erreur HTTP ${status}.`;
}

function parseErrorDetails(value: unknown): Record<string, string> {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return {};
  const details: Record<string, string> = {};
  for (const [key, item] of Object.entries(value)) {
    if (typeof item === 'string' && item.trim()) details[key] = item;
  }
  return details;
}

function parseErrorBody(raw: unknown): {
  code?: string;
  message?: string;
  details: Record<string, string>;
  requestId?: string;
} {
  if (!raw || typeof raw !== 'object') return { details: {} };
  const body = raw as { error?: unknown; requestId?: unknown };
  const error =
    body.error && typeof body.error === 'object'
      ? (body.error as { code?: unknown; message?: unknown; details?: unknown })
      : {};
  return {
    code: typeof error.code === 'string' && error.code ? error.code : undefined,
    message: typeof error.message === 'string' && error.message ? error.message : undefined,
    details: parseErrorDetails(error.details),
    requestId: typeof body.requestId === 'string' ? body.requestId : undefined,
  };
}

async function parseBody(response: Response): Promise<unknown> {
  const text = await response.text();
  if (!text.trim()) return null;
  try {
    return JSON.parse(text) as unknown;
  } catch {
    return null;
  }
}

async function apiRequest<T>(path: string, options: RequestOptions = {}): Promise<T> {
  const controller = new AbortController();
  const timeoutMs = options.timeoutMs ?? DEFAULT_TIMEOUT_MS;
  const timer = window.setTimeout(() => controller.abort(), timeoutMs);
  const headers: Record<string, string> = { Accept: 'application/json' };
  if (options.token) headers.Authorization = `Bearer ${options.token}`;
  let body: string | undefined;
  if (options.body !== undefined) {
    headers['Content-Type'] = 'application/json';
    body = JSON.stringify(options.body);
  }

  try {
    const response = await fetch(`${API_BASE}${path}`, {
      method: options.method ?? 'GET',
      headers,
      body,
      signal: controller.signal,
      cache: 'no-store',
      credentials: 'omit',
    });
    const raw = response.status === 204 ? null : await parseBody(response);
    if (!response.ok) {
      const parsed = parseErrorBody(raw);
      const retryHeader = response.headers.get('Retry-After');
      const retryValue = retryHeader === null ? Number.NaN : Number(retryHeader);
      const retryAfterSeconds =
        Number.isFinite(retryValue) && retryValue >= 0 ? Math.ceil(retryValue) : undefined;
      throw new ApiError({
        status: response.status,
        code: parsed.code ?? `http_${response.status}`,
        message: parsed.message ?? fallbackMessage(response.status),
        details: parsed.details,
        retryAfterSeconds,
        requestId: parsed.requestId ?? response.headers.get('X-Request-Id') ?? undefined,
      });
    }
    if (raw === null && response.status !== 204) {
      throw new ApiError({
        status: response.status,
        code: 'invalid_response',
        message: 'Réponse du serveur EXO invalide.',
      });
    }
    return raw as T;
  } catch (error) {
    if (error instanceof ApiError) throw error;
    if (error instanceof DOMException && error.name === 'AbortError') {
      throw new ApiError({
        status: 0,
        code: 'timeout',
        message: 'Le serveur EXO ne répond pas. Réessayez.',
      });
    }
    throw new ApiError({
      status: 0,
      code: 'network_error',
      message: 'Impossible de joindre le serveur EXO. Vérifiez la connexion puis réessayez.',
    });
  } finally {
    window.clearTimeout(timer);
  }
}

export function getInfo(token: string): Promise<InfoResponse> {
  return apiRequest<InfoResponse>('/info', { token });
}

export function pairDeviceRequest(payload: PairRequest): Promise<PairResponse> {
  return apiRequest<PairResponse>('/pair', { method: 'POST', body: payload });
}

export function createWsTicket(token: string): Promise<WsTicket> {
  return apiRequest<WsTicket>('/ws-tickets', { method: 'POST', token }).then((response) => {
    if (
      !response ||
      typeof response.ticket !== 'string' ||
      response.ticket.length === 0 ||
      typeof response.expiresIn !== 'number' ||
      !Number.isFinite(response.expiresIn)
    ) {
      throw new ApiError({
        status: 0,
        code: 'invalid_response',
        message: 'Réponse du serveur EXO invalide.',
      });
    }
    return response;
  });
}
