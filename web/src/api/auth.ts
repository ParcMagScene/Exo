import {
  ApiError,
  createWsTicket,
  getInfo,
  pairDeviceRequest,
  type DeviceType,
  type InfoResponse,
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

export async function requestWsTicket(): Promise<WsTicket> {
  if (!currentCredential) throw new SessionExpiredError('Aucun appareil appairé.');
  try {
    return await createWsTicket(currentCredential.token);
  } catch (error) {
    if (error instanceof ApiError && error.status === 401) {
      await clearLocalSession();
      throw new SessionExpiredError();
    }
    throw error;
  }
}

export async function forgetDevice(): Promise<void> {
  await clearCredential();
  currentCredential = null;
}
