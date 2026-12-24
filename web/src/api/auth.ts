import {
  ApiError,
  createCameraStreamRequest,
  createCommandRequest,
  createGroupRequest,
  createLayoutRequest,
  createMacroRequest,
  createWsTicket,
  deleteCameraStreamRequest,
  deleteGroupRequest,
  deleteLayoutRequest,
  deleteMacroRequest,
  duplicateLayoutRequest,
  getInfo,
  getLayoutRequest,
  listAuditRequest,
  listCamerasRequest,
  listGroupsRequest,
  listLayoutsRequest,
  listMacrosRequest,
  listTokensRequest,
  pairDeviceRequest,
  revokeTokenRequest,
  runGroupRequest,
  runMacroRequest,
  runSceneRequest,
  updateGroupRequest,
  updateLayoutRequest,
  updateMacroRequest,
  type AuditListResponse,
  type AuditQuery,
  type Camera,
  type CommandAck,
  type CommandOptions,
  type DeviceCommandBody,
  type DeviceType,
  type GroupPayload,
  type GroupResponse,
  type InfoResponse,
  type LayoutPayload,
  type MacroPayload,
  type MacroResponse,
  type LayoutResponse,
  type StreamSession,
  type TargetRunOptions,
  type TokenListResponse,
  type WsTicket,
} from './http';
import {
  assertVaultAvailable,
  clearCredential,
  loadCredential,
  saveCredential,
  type Credential,
  type DeviceProfile,
} from './vault';

export class SessionExpiredError extends Error {
  constructor(message = 'Jeton révoqué ou expiré. Appairez à nouveau cet appareil.') {
    super(message);
    this.name = 'SessionExpiredError';
  }
}

export interface Session {
  profile: DeviceProfile;
  info: InfoResponse | null;
  checkedAt: string;
}

let currentCredential: Credential | null = null;

async function clearLocalSession(): Promise<void> {
  currentCredential = null;
  try {
    await clearCredential();
  } catch {
    // Le jeton reste chiffré localement mais inutilisable ; le prochain démarrage réessaie.
  }
}

async function fetchSession(credential: Credential): Promise<Session> {
  const info = await getInfo(credential.token);
  return { profile: credential.profile, info, checkedAt: new Date().toISOString() };
}

export async function pairDevice(
  code: string,
  deviceName: string,
  deviceType: DeviceType,
): Promise<Session> {
  assertVaultAvailable();
  const response = await pairDeviceRequest({ code, deviceName, deviceType });
  const profile: DeviceProfile = {
    tokenId: response.tokenId,
    deviceName: response.deviceName,
    deviceType: response.deviceType,
    role: response.role,
    createdAt: response.createdAt,
    expiresAt: response.expiresAt,
  };
  const credential: Credential = { token: response.token, profile };
  await saveCredential(credential);
  currentCredential = credential;
  try {
    return await fetchSession(credential);
  } catch (error) {
    if (error instanceof ApiError && error.status === 401) {
      await clearLocalSession();
      throw new SessionExpiredError('Jeton refusé après appairage. Recommencez l’appairage.');
    }
    return { profile, info: null, checkedAt: new Date().toISOString() };
  }
}

export async function restoreSession(): Promise<Session | null> {
  const credential = await loadCredential();
  if (!credential) {
    currentCredential = null;
    return null;
  }
  currentCredential = credential;
  try {
    return await fetchSession(credential);
  } catch (error) {
    if (error instanceof ApiError && error.status === 401) {
      await clearLocalSession();
      throw new SessionExpiredError();
    }
    throw error;
  }
}

export async function refreshSession(): Promise<Session> {
  if (!currentCredential) throw new SessionExpiredError('Aucun appareil appairé.');
  try {
    return await fetchSession(currentCredential);
  } catch (error) {
    if (error instanceof ApiError && error.status === 401) {
      await clearLocalSession();
      throw new SessionExpiredError();
    }
    throw error;
  }
}

async function withCredential<T>(call: (token: string) => Promise<T>): Promise<T> {
  if (!currentCredential) throw new SessionExpiredError('Aucun appareil appairé.');
  try {
    return await call(currentCredential.token);
  } catch (error) {
    if (error instanceof ApiError && error.status === 401) {
      await clearLocalSession();
      throw new SessionExpiredError();
    }
    throw error;
  }
}

export function requestWsTicket(): Promise<WsTicket> {
  return withCredential((token) => createWsTicket(token));
}

export function listCameras(): Promise<Camera[]> {
  return withCredential((token) => listCamerasRequest(token));
}

export function fetchLayout(layoutId: string): Promise<LayoutResponse> {
  return withCredential((token) => getLayoutRequest(token, layoutId));
}

export function listLayouts(): Promise<LayoutResponse[]> {
  return withCredential((token) => listLayoutsRequest(token));
}

export function createLayout(payload: LayoutPayload): Promise<LayoutResponse> {
  return withCredential((token) => createLayoutRequest(token, payload, newIdempotencyKey()));
}

export function updateLayout(layoutId: string, payload: LayoutPayload): Promise<LayoutResponse> {
  return withCredential((token) => updateLayoutRequest(token, layoutId, payload));
}

export function deleteLayout(layoutId: string): Promise<void> {
  return withCredential((token) => deleteLayoutRequest(token, layoutId));
}

export function duplicateLayout(layoutId: string, name: string): Promise<LayoutResponse> {
  return withCredential((token) => duplicateLayoutRequest(token, layoutId, name, newIdempotencyKey()));
}

export function listGroups(): Promise<GroupResponse[]> {
  return withCredential((token) => listGroupsRequest(token));
}

export function createGroup(payload: GroupPayload): Promise<GroupResponse> {
  return withCredential((token) => createGroupRequest(token, payload, newIdempotencyKey()));
}

export function updateGroup(groupId: string, payload: GroupPayload): Promise<GroupResponse> {
  return withCredential((token) => updateGroupRequest(token, groupId, payload));
}

export function deleteGroup(groupId: string): Promise<void> {
  return withCredential((token) => deleteGroupRequest(token, groupId));
}

export function listMacros(): Promise<MacroResponse[]> {
  return withCredential((token) => listMacrosRequest(token));
}

export function createMacro(payload: MacroPayload): Promise<MacroResponse> {
  return withCredential((token) => createMacroRequest(token, payload, newIdempotencyKey()));
}

export function updateMacro(macroId: string, payload: MacroPayload): Promise<MacroResponse> {
  return withCredential((token) => updateMacroRequest(token, macroId, payload));
}

export function deleteMacro(macroId: string): Promise<void> {
  return withCredential((token) => deleteMacroRequest(token, macroId));
}

export function listTokens(page = 1, limit = 25): Promise<TokenListResponse> {
  return withCredential((token) => listTokensRequest(token, page, limit));
}

export function revokeToken(tokenId: string): Promise<void> {
  return withCredential((token) => revokeTokenRequest(token, tokenId));
}

export function listAudit(query: AuditQuery = {}): Promise<AuditListResponse> {
  return withCredential((token) => listAuditRequest(token, query));
}

export function openCameraStream(cameraId: string): Promise<StreamSession> {
  return withCredential((token) => createCameraStreamRequest(token, cameraId));
}

export function closeCameraStream(cameraId: string, sessionId: string): Promise<void> {
  return withCredential((token) => deleteCameraStreamRequest(token, cameraId, sessionId));
}

function newIdempotencyKey(): string {
  if (typeof crypto !== 'undefined' && typeof crypto.randomUUID === 'function') {
    return crypto.randomUUID();
  }
  return `cmd-${Date.now()}-${Math.random().toString(16).slice(2)}`;
}

function commandOptions(options: CommandOptions = {}): CommandOptions {
  return {
    idempotencyKey: options.idempotencyKey ?? newIdempotencyKey(),
    confirm: options.confirm === true,
  };
}

export function sendDeviceCommand(
  body: DeviceCommandBody,
  options: CommandOptions = {},
): Promise<CommandAck> {
  return withCredential((token) => createCommandRequest(token, body, commandOptions(options)));
}

export function runScene(sceneId: string, options: TargetRunOptions = {}): Promise<CommandAck> {
  return withCredential((token) => runSceneRequest(token, sceneId, commandOptions(options)));
}

export function runGroup(groupId: string, options: TargetRunOptions = {}): Promise<CommandAck> {
  return withCredential((token) => runGroupRequest(token, groupId, commandOptions(options)));
}

export function runMacro(macroId: string, options: TargetRunOptions = {}): Promise<CommandAck> {
  return withCredential((token) => runMacroRequest(token, macroId, commandOptions(options)));
}

export async function forgetDevice(): Promise<void> {
  await clearCredential();
  currentCredential = null;
}
