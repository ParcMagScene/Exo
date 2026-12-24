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

export interface DeviceToken {
  tokenId: string;
  deviceName: string;
  deviceType: DeviceType;
  role: Role;
  createdAt: string;
  lastUsedAt?: string;
  expiresAt?: string;
  enabled: boolean;
}

export interface TokenListResponse {
  items: DeviceToken[];
  page: number;
  limit: number;
  total: number;
  nextPage?: number;
}

export type AuditResult = 'ok' | 'failed';

export interface AuditEntry {
  auditId: string;
  ts: string;
  tokenId: string;
  deviceName: string;
  role: Role;
  action: string;
  target: string;
  result: AuditResult;
  requestId?: string;
  errorCode?: string;
}

export interface AuditQuery {
  from?: string;
  to?: string;
  tokenId?: string;
  target?: string;
  result?: AuditResult;
  page?: number;
  limit?: number;
}

export interface AuditListResponse {
  items: AuditEntry[];
  page: number;
  limit: number;
  total: number;
  nextPage?: number;
}

export interface Camera {
  cameraId: string;
  name: string;
  roomId?: string;
  online: boolean;
  private: boolean;
  capabilities?: string[];
  lastSnapshotAt?: string;
  streamAvailable: boolean;
}

export interface StreamSession {
  sessionId: string;
  cameraId: string;
  playUrl: string;
  protocol: 'webrtc';
  expiresAt: string;
  createdAt: string;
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
  method?: 'GET' | 'POST' | 'PATCH' | 'DELETE';
  token?: string;
  body?: unknown;
  timeoutMs?: number;
  idempotencyKey?: string;
  confirm?: boolean;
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

function invalidResponseError(): ApiError {
  return new ApiError({
    status: 0,
    code: 'invalid_response',
    message: 'Réponse du serveur EXO invalide.',
  });
}

const STREAM_ID_PATTERN = /^stream_[A-Za-z0-9_-]+$/;
const STREAM_PATH_PATTERN = /^\/webrtc\/stream_[A-Za-z0-9_-]+$/;

function isValidStreamUrl(value: string): boolean {
  try {
    const url = new URL(value);
    return (url.protocol === 'https:' || url.protocol === 'http:') && STREAM_PATH_PATTERN.test(url.pathname);
  } catch {
    return false;
  }
}

function isCamera(value: unknown): value is Camera {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const camera = value as Partial<Camera>;
  return (
    typeof camera.cameraId === 'string' &&
    camera.cameraId.length > 0 &&
    typeof camera.name === 'string' &&
    typeof camera.online === 'boolean' &&
    typeof camera.private === 'boolean' &&
    typeof camera.streamAvailable === 'boolean'
  );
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
  if (options.idempotencyKey) headers['Idempotency-Key'] = options.idempotencyKey;
  if (options.confirm) headers['X-Confirm'] = 'true';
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

export interface LayoutResponse {
  layoutId: string;
  name?: string;
  revision?: number;
  widgets?: unknown[];
  [key: string]: unknown;
}

export type LayoutWidgetPayload = Record<string, unknown>;

export interface LayoutPayload {
  name: string;
  description?: string;
  device?: DeviceType | 'any';
  role?: Role;
  mode?: string;
  widgets: LayoutWidgetPayload[];
  isDefault?: boolean;
  locked?: boolean;
  revision?: number;
}

function parseLayoutResponse(raw: unknown): LayoutResponse {
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) {
    throw invalidResponseError();
  }
  const record = raw as Record<string, unknown>;
  const nested =
    record.layout && typeof record.layout === 'object' && !Array.isArray(record.layout)
      ? (record.layout as Record<string, unknown>)
      : record;
  const id = typeof nested.layoutId === 'string' ? nested.layoutId.trim() : '';
  if (!id) throw invalidResponseError();
  if (nested.widgets !== undefined && !Array.isArray(nested.widgets)) {
    throw invalidResponseError();
  }
  const widgets = Array.isArray(nested.widgets) ? nested.widgets : [];
  return { ...nested, layoutId: id, widgets } as LayoutResponse;
}

export function getLayoutRequest(token: string, layoutId: string): Promise<LayoutResponse> {
  const query = `layoutId=${encodeURIComponent(layoutId)}`;
  return apiRequest<unknown>(`/ui/layout?${query}`, { token }).then(parseLayoutResponse);
}

export function listLayoutsRequest(token: string): Promise<LayoutResponse[]> {
  return apiRequest<{ items?: unknown }>('/ui/layouts', { token }).then((response) => {
    if (!response || !Array.isArray(response.items)) throw invalidResponseError();
    return response.items.map(parseLayoutResponse);
  });
}

export function createLayoutRequest(
  token: string,
  body: LayoutPayload,
  idempotencyKey?: string,
): Promise<LayoutResponse> {
  return apiRequest<unknown>('/ui/layouts', {
    method: 'POST',
    token,
    body,
    idempotencyKey,
  }).then(parseLayoutResponse);
}

export function updateLayoutRequest(
  token: string,
  layoutId: string,
  body: LayoutPayload,
): Promise<LayoutResponse> {
  return apiRequest<unknown>(`/ui/layouts/${encodeURIComponent(layoutId)}`, {
    method: 'PATCH',
    token,
    body,
  }).then(parseLayoutResponse);
}

export function deleteLayoutRequest(token: string, layoutId: string): Promise<void> {
  return apiRequest<null>(`/ui/layouts/${encodeURIComponent(layoutId)}`, {
    method: 'DELETE',
    token,
  }).then(() => undefined);
}

export function duplicateLayoutRequest(
  token: string,
  layoutId: string,
  name: string,
  idempotencyKey?: string,
): Promise<LayoutResponse> {
  return apiRequest<unknown>(`/ui/layouts/${encodeURIComponent(layoutId)}/duplicate`, {
    method: 'POST',
    token,
    body: { name },
    idempotencyKey,
  }).then(parseLayoutResponse);
}

export function pairDeviceRequest(payload: PairRequest): Promise<PairResponse> {
  return apiRequest<PairResponse>('/pair', { method: 'POST', body: payload });
}

export interface GroupItemPayload {
  deviceId: string;
  action: string;
}

export interface GroupPayload {
  name: string;
  description?: string;
  requiresConfirmation?: boolean;
  items: GroupItemPayload[];
}

export interface GroupResponse {
  groupId: string;
  name: string;
  description?: string;
  requiresConfirmation: boolean;
  items: GroupItemPayload[];
  createdAt?: string;
  updatedAt?: string;
}

export interface MacroStepPayload {
  deviceId?: string;
  groupId?: string;
  sceneId?: string;
  action?: string;
  delayMs: number;
  waitForCompletion?: boolean;
}

export interface MacroPayload {
  name: string;
  description?: string;
  requiresConfirmation?: boolean;
  stopOnError?: boolean;
  steps: MacroStepPayload[];
}

export interface MacroResponse {
  macroId: string;
  name: string;
  description?: string;
  requiresConfirmation: boolean;
  stopOnError: boolean;
  steps: MacroStepPayload[];
  createdAt?: string;
  updatedAt?: string;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

function parseGroupResponse(raw: unknown): GroupResponse {
  if (!isRecord(raw)) throw invalidResponseError();
  const groupId = typeof raw.groupId === 'string' ? raw.groupId.trim() : '';
  if (!groupId) throw invalidResponseError();
  const items = Array.isArray(raw.items)
    ? raw.items.filter(isRecord).map((item) => ({
        deviceId: typeof item.deviceId === 'string' ? item.deviceId : '',
        action: typeof item.action === 'string' ? item.action : '',
      }))
    : [];
  return {
    groupId,
    name: typeof raw.name === 'string' && raw.name.trim() ? raw.name.trim() : groupId,
    ...(typeof raw.description === 'string' && raw.description
      ? { description: raw.description }
      : {}),
    requiresConfirmation: raw.requiresConfirmation === true,
    items,
    ...(typeof raw.createdAt === 'string' ? { createdAt: raw.createdAt } : {}),
    ...(typeof raw.updatedAt === 'string' ? { updatedAt: raw.updatedAt } : {}),
  };
}

function parseMacroResponse(raw: unknown): MacroResponse {
  if (!isRecord(raw)) throw invalidResponseError();
  const macroId = typeof raw.macroId === 'string' ? raw.macroId.trim() : '';
  if (!macroId) throw invalidResponseError();
  const steps: MacroStepPayload[] = Array.isArray(raw.steps)
    ? raw.steps.filter(isRecord).map((step) => ({
        ...(typeof step.deviceId === 'string' ? { deviceId: step.deviceId } : {}),
        ...(typeof step.groupId === 'string' ? { groupId: step.groupId } : {}),
        ...(typeof step.sceneId === 'string' ? { sceneId: step.sceneId } : {}),
        ...(typeof step.action === 'string' ? { action: step.action } : {}),
        delayMs:
          typeof step.delayMs === 'number' && Number.isFinite(step.delayMs) ? step.delayMs : 0,
        waitForCompletion: step.waitForCompletion !== false,
      }))
    : [];
  return {
    macroId,
    name: typeof raw.name === 'string' && raw.name.trim() ? raw.name.trim() : macroId,
    ...(typeof raw.description === 'string' && raw.description
      ? { description: raw.description }
      : {}),
    requiresConfirmation: raw.requiresConfirmation === true,
    stopOnError: raw.stopOnError !== false,
    steps,
    ...(typeof raw.createdAt === 'string' ? { createdAt: raw.createdAt } : {}),
    ...(typeof raw.updatedAt === 'string' ? { updatedAt: raw.updatedAt } : {}),
  };
}

export function listGroupsRequest(token: string): Promise<GroupResponse[]> {
  return apiRequest<unknown>('/groups', { token }).then((response) => {
    if (!isRecord(response) || !Array.isArray(response.items)) {
      throw invalidResponseError();
    }
    return response.items.map(parseGroupResponse);
  });
}

export function createGroupRequest(
  token: string,
  body: GroupPayload,
  idempotencyKey?: string,
): Promise<GroupResponse> {
  return apiRequest<unknown>('/groups', {
    method: 'POST',
    token,
    body,
    idempotencyKey,
  }).then(parseGroupResponse);
}

export function updateGroupRequest(
  token: string,
  groupId: string,
  body: GroupPayload,
): Promise<GroupResponse> {
  return apiRequest<unknown>(`/groups/${encodeURIComponent(groupId)}`, {
    method: 'PATCH',
    token,
    body,
  }).then(parseGroupResponse);
}

export function deleteGroupRequest(token: string, groupId: string): Promise<void> {
  return apiRequest<null>(`/groups/${encodeURIComponent(groupId)}`, {
    method: 'DELETE',
    token,
  }).then(() => undefined);
}

export function listMacrosRequest(token: string): Promise<MacroResponse[]> {
  return apiRequest<unknown>('/macros', { token }).then((response) => {
    if (!isRecord(response) || !Array.isArray(response.items)) {
      throw invalidResponseError();
    }
    return response.items.map(parseMacroResponse);
  });
}

export function createMacroRequest(
  token: string,
  body: MacroPayload,
  idempotencyKey?: string,
): Promise<MacroResponse> {
  return apiRequest<unknown>('/macros', {
    method: 'POST',
    token,
    body,
    idempotencyKey,
  }).then(parseMacroResponse);
}

export function updateMacroRequest(
  token: string,
  macroId: string,
  body: MacroPayload,
): Promise<MacroResponse> {
  return apiRequest<unknown>(`/macros/${encodeURIComponent(macroId)}`, {
    method: 'PATCH',
    token,
    body,
  }).then(parseMacroResponse);
}

export function deleteMacroRequest(token: string, macroId: string): Promise<void> {
  return apiRequest<null>(`/macros/${encodeURIComponent(macroId)}`, {
    method: 'DELETE',
    token,
  }).then(() => undefined);
}

function isRoleValue(value: unknown): value is Role {
  return value === 'lecture' || value === 'pilotage' || value === 'administration';
}

function isDeviceTypeValue(value: unknown): value is DeviceType {
  return value === 'mobile' || value === 'desktop' || value === 'panel';
}

interface ListPageParts {
  items: unknown[];
  page: number;
  limit: number;
  total: number;
  nextPage?: number;
}

function parseListPage(raw: unknown): ListPageParts {
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) throw invalidResponseError();
  const record = raw as Record<string, unknown>;
  if (!Array.isArray(record.items)) throw invalidResponseError();
  const page = record.page;
  const limit = record.limit;
  const total = record.total;
  if (
    typeof page !== 'number' || !Number.isInteger(page) || page < 1 ||
    typeof limit !== 'number' || !Number.isInteger(limit) || limit < 1 ||
    typeof total !== 'number' || !Number.isInteger(total) || total < 0
  ) {
    throw invalidResponseError();
  }
  const nextPage = record.nextPage;
  if (
    nextPage !== undefined &&
    (typeof nextPage !== 'number' || !Number.isInteger(nextPage) || nextPage < 2)
  ) {
    throw invalidResponseError();
  }
  const parts: ListPageParts = { items: record.items, page, limit, total };
  if (typeof nextPage === 'number') parts.nextPage = nextPage;
  return parts;
}

function isDeviceToken(value: unknown): value is DeviceToken {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const token = value as Record<string, unknown>;
  return (
    typeof token.tokenId === 'string' && token.tokenId.length > 0 &&
    typeof token.deviceName === 'string' &&
    isDeviceTypeValue(token.deviceType) &&
    isRoleValue(token.role) &&
    typeof token.createdAt === 'string' &&
    (token.lastUsedAt === undefined || typeof token.lastUsedAt === 'string') &&
    (token.expiresAt === undefined || typeof token.expiresAt === 'string') &&
    typeof token.enabled === 'boolean'
  );
}

function parseTokenList(raw: unknown): TokenListResponse {
  const parts = parseListPage(raw);
  return {
    items: parts.items.filter(isDeviceToken),
    page: parts.page,
    limit: parts.limit,
    total: parts.total,
    ...(parts.nextPage !== undefined ? { nextPage: parts.nextPage } : {}),
  };
}

function isAuditEntry(value: unknown): value is AuditEntry {
  if (!value || typeof value !== 'object' || Array.isArray(value)) return false;
  const entry = value as Record<string, unknown>;
  return (
    typeof entry.auditId === 'string' && entry.auditId.length > 0 &&
    typeof entry.ts === 'string' &&
    typeof entry.tokenId === 'string' &&
    typeof entry.deviceName === 'string' &&
    isRoleValue(entry.role) &&
    typeof entry.action === 'string' &&
    typeof entry.target === 'string' &&
    (entry.result === 'ok' || entry.result === 'failed') &&
    (entry.requestId === undefined || typeof entry.requestId === 'string') &&
    (entry.errorCode === undefined || typeof entry.errorCode === 'string')
  );
}

function parseAuditList(raw: unknown): AuditListResponse {
  const parts = parseListPage(raw);
  return {
    items: parts.items.filter(isAuditEntry),
    page: parts.page,
    limit: parts.limit,
    total: parts.total,
    ...(parts.nextPage !== undefined ? { nextPage: parts.nextPage } : {}),
  };
}

export function listTokensRequest(
  token: string,
  page = 1,
  limit = 25,
): Promise<TokenListResponse> {
  const params = new URLSearchParams({ page: String(page), limit: String(limit) });
  return apiRequest<unknown>(`/tokens?${params.toString()}`, { token }).then(parseTokenList);
}

export function revokeTokenRequest(token: string, tokenId: string): Promise<void> {
  return apiRequest<null>(`/tokens/${encodeURIComponent(tokenId)}`, {
    method: 'DELETE',
    token,
  }).then(() => undefined);
}

export function listAuditRequest(
  token: string,
  query: AuditQuery = {},
): Promise<AuditListResponse> {
  const params = new URLSearchParams();
  if (query.from) params.set('from', query.from);
  if (query.to) params.set('to', query.to);
  if (query.tokenId) params.set('tokenId', query.tokenId);
  if (query.target) params.set('target', query.target);
  if (query.result) params.set('result', query.result);
  if (query.page !== undefined) params.set('page', String(query.page));
  if (query.limit !== undefined) params.set('limit', String(query.limit));
  const suffix = params.toString();
  return apiRequest<unknown>(suffix ? `/audit?${suffix}` : '/audit', { token }).then(
    parseAuditList,
  );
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
      throw invalidResponseError();
    }
    return response;
  });
}

export function listCamerasRequest(token: string): Promise<Camera[]> {
  return apiRequest<{ items?: unknown }>('/cameras', { token }).then((response) => {
    if (!response || !Array.isArray(response.items)) throw invalidResponseError();
    return response.items.filter(isCamera);
  });
}

export function createCameraStreamRequest(
  token: string,
  cameraId: string,
): Promise<StreamSession> {
  return apiRequest<StreamSession>(
    `/cameras/${encodeURIComponent(cameraId)}/stream`,
    { method: 'POST', token },
  ).then((response) => {
    if (
      !response ||
      typeof response.sessionId !== 'string' ||
      !STREAM_ID_PATTERN.test(response.sessionId) ||
      typeof response.cameraId !== 'string' ||
      response.cameraId.length === 0 ||
      typeof response.playUrl !== 'string' ||
      !isValidStreamUrl(response.playUrl) ||
      response.protocol !== 'webrtc' ||
      typeof response.createdAt !== 'string' ||
      typeof response.expiresAt !== 'string'
    ) {
      throw invalidResponseError();
    }
    return response;
  });
}

export function deleteCameraStreamRequest(
  token: string,
  cameraId: string,
  sessionId: string,
): Promise<void> {
  return apiRequest<null>(
    `/cameras/${encodeURIComponent(cameraId)}/stream/${encodeURIComponent(sessionId)}`,
    { method: 'DELETE', token },
  ).then(() => undefined);
}

export interface CommandError {
  code?: string;
  message?: string;
}

export interface CommandAck {
  commandId: string;
  status?: string;
  target?: string;
  results?: unknown[];
  error?: CommandError;
}

export interface CommandOptions {
  idempotencyKey?: string;
  confirm?: boolean;
}

export interface DeviceCommandBody {
  deviceId: string;
  action: string;
  params?: Record<string, unknown>;
  timeoutMs?: number;
}

export interface TargetRunOptions extends CommandOptions {
  params?: Record<string, unknown>;
}

function parseCommandAck(raw: unknown): CommandAck {
  if (!raw || typeof raw !== 'object' || Array.isArray(raw)) {
    throw invalidResponseError();
  }
  const ack = raw as Partial<CommandAck>;
  if (typeof ack.commandId !== 'string' || ack.commandId.length === 0) {
    throw invalidResponseError();
  }
  return ack as CommandAck;
}

export function createCommandRequest(
  token: string,
  body: DeviceCommandBody,
  options: CommandOptions = {},
): Promise<CommandAck> {
  return apiRequest<unknown>('/commands', {
    method: 'POST',
    token,
    body,
    idempotencyKey: options.idempotencyKey,
    confirm: options.confirm,
  }).then(parseCommandAck);
}

function runTargetRequest(
  token: string,
  path: string,
  options: TargetRunOptions = {},
): Promise<CommandAck> {
  return apiRequest<unknown>(path, {
    method: 'POST',
    token,
    body: options.params ? { params: options.params } : undefined,
    idempotencyKey: options.idempotencyKey,
    confirm: options.confirm,
  }).then(parseCommandAck);
}

export function runSceneRequest(
  token: string,
  sceneId: string,
  options: TargetRunOptions = {},
): Promise<CommandAck> {
  return runTargetRequest(token, `/scenes/${encodeURIComponent(sceneId)}/run`, options);
}

export function runGroupRequest(
  token: string,
  groupId: string,
  options: TargetRunOptions = {},
): Promise<CommandAck> {
  return runTargetRequest(token, `/groups/${encodeURIComponent(groupId)}/run`, options);
}

export function runMacroRequest(
  token: string,
  macroId: string,
  options: TargetRunOptions = {},
): Promise<CommandAck> {
  return runTargetRequest(token, `/macros/${encodeURIComponent(macroId)}/run`, options);
}
