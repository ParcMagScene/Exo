import type { DeviceType, Role } from './http';

export class VaultError extends Error {
  constructor(message: string) {
    super(message);
    this.name = 'VaultError';
  }
}

export interface DeviceProfile {
  tokenId: string;
  deviceName: string;
  deviceType: DeviceType;
  role: Role;
  createdAt: string;
  expiresAt?: string;
}

export interface Credential {
  token: string;
  profile: DeviceProfile;
}

const DB_NAME = 'exo-pwa-vault';
const DB_VERSION = 1;
const STORE_NAME = 'vault';
const KEY_ID = 'vault-key';
const CREDENTIAL_ID = 'credentials';
const ADDITIONAL_DATA = new TextEncoder().encode('exo-pwa-credentials-v1');

function openDb(): Promise<IDBDatabase> {
  if (!('indexedDB' in globalThis)) {
    return Promise.reject(new VaultError('Le stockage local du navigateur est indisponible.'));
  }
  return new Promise((resolve, reject) => {
    const request = indexedDB.open(DB_NAME, DB_VERSION);
    request.onupgradeneeded = () => {
      if (!request.result.objectStoreNames.contains(STORE_NAME)) {
        request.result.createObjectStore(STORE_NAME);
      }
    };
    request.onsuccess = () => resolve(request.result);
    request.onerror = () =>
      reject(new VaultError('Le stockage local du navigateur est inaccessible.'));
    request.onblocked = () =>
      reject(new VaultError('Le stockage local du navigateur est bloqué.'));
  });
}

function transactionDone(tx: IDBTransaction): Promise<void> {
  return new Promise((resolve, reject) => {
    tx.oncomplete = () => resolve();
    tx.onerror = () => reject(new VaultError('Écriture du coffre impossible.'));
    tx.onabort = () => reject(new VaultError('Écriture du coffre interrompue.'));
  });
}

function requestResult<T>(request: IDBRequest<T>): Promise<T> {
  return new Promise((resolve, reject) => {
    request.onsuccess = () => resolve(request.result);
    request.onerror = () => reject(new VaultError('Lecture du coffre impossible.'));
  });
}

function requireCrypto(): SubtleCrypto {
  if (!globalThis.isSecureContext || !globalThis.crypto?.subtle) {
    throw new VaultError(
      'Le chiffrement du navigateur exige HTTPS ou localhost. Le jeton n’est jamais stocké en clair.',
    );
  }
  return globalThis.crypto.subtle;
}

export function assertVaultAvailable(): void {
  if (!('indexedDB' in globalThis)) {
    throw new VaultError('Le stockage local du navigateur est indisponible.');
  }
  requireCrypto();
}

async function getOrCreateKey(db: IDBDatabase, subtle: SubtleCrypto): Promise<CryptoKey> {
  const readTx = db.transaction(STORE_NAME, 'readonly');
  const existing = await requestResult(
    readTx.objectStore(STORE_NAME).get(KEY_ID) as IDBRequest<CryptoKey | undefined>,
  );
  if (existing instanceof CryptoKey) return existing;

  const key = await subtle.generateKey({ name: 'AES-GCM', length: 256 }, false, [
    'encrypt',
    'decrypt',
  ]);
  const writeTx = db.transaction(STORE_NAME, 'readwrite');
  writeTx.objectStore(STORE_NAME).put(key, KEY_ID);
  await transactionDone(writeTx);
  return key;
}

export async function saveCredential(credential: Credential): Promise<void> {
  const subtle = requireCrypto();
  const db = await openDb();
  try {
    const key = await getOrCreateKey(db, subtle);
    const iv = globalThis.crypto.getRandomValues(new Uint8Array(12));
    const plain = new TextEncoder().encode(JSON.stringify(credential));
    const cipher = await subtle.encrypt(
      { name: 'AES-GCM', iv, additionalData: ADDITIONAL_DATA },
      key,
      plain,
    );
    const tx = db.transaction(STORE_NAME, 'readwrite');
    tx.objectStore(STORE_NAME).put({ iv, cipher }, CREDENTIAL_ID);
    await transactionDone(tx);
  } catch (error) {
    if (error instanceof VaultError) throw error;
    throw new VaultError('Le jeton n’a pas pu être enregistré dans le coffre du navigateur.');
  } finally {
    db.close();
  }
}

function isCredential(value: unknown): value is Credential {
  if (!value || typeof value !== 'object') return false;
  const candidate = value as Partial<Credential>;
  const profile = candidate.profile as Partial<DeviceProfile> | undefined;
  return (
    typeof candidate.token === 'string' &&
    candidate.token.length > 0 &&
    !!profile &&
    typeof profile.tokenId === 'string' &&
    typeof profile.deviceName === 'string' &&
    (profile.deviceType === 'mobile' ||
      profile.deviceType === 'desktop' ||
      profile.deviceType === 'panel') &&
    (profile.role === 'lecture' ||
      profile.role === 'pilotage' ||
      profile.role === 'administration') &&
    typeof profile.createdAt === 'string'
  );
}

async function removeStoredCredential(db: IDBDatabase): Promise<void> {
  const tx = db.transaction(STORE_NAME, 'readwrite');
  tx.objectStore(STORE_NAME).delete(CREDENTIAL_ID);
  await transactionDone(tx);
}

export async function loadCredential(): Promise<Credential | null> {
  const subtle = requireCrypto();
  const db = await openDb();
  try {
    const readTx = db.transaction(STORE_NAME, 'readonly');
    const store = readTx.objectStore(STORE_NAME);
    const [record, keyRecord] = await Promise.all([
      requestResult(store.get(CREDENTIAL_ID) as IDBRequest<unknown>),
      requestResult(store.get(KEY_ID) as IDBRequest<unknown>),
    ]);
    if (record === undefined) return null;
    const stored = record as { iv?: unknown; cipher?: unknown };
    if (
      !(stored.iv instanceof Uint8Array) ||
      !(stored.cipher instanceof ArrayBuffer) ||
      !(keyRecord instanceof CryptoKey)
    ) {
      await removeStoredCredential(db);
      return null;
    }
    try {
      const plain = await subtle.decrypt(
        { name: 'AES-GCM', iv: stored.iv.slice(), additionalData: ADDITIONAL_DATA },
        keyRecord,
        stored.cipher,
      );
      const parsed: unknown = JSON.parse(new TextDecoder().decode(plain));
      if (!isCredential(parsed)) throw new Error('invalid credential');
      return parsed;
    } catch {
      await removeStoredCredential(db);
      return null;
    }
  } finally {
    db.close();
  }
}

export async function clearCredential(): Promise<void> {
  const db = await openDb();
  try {
    const tx = db.transaction(STORE_NAME, 'readwrite');
    const store = tx.objectStore(STORE_NAME);
    store.delete(CREDENTIAL_ID);
    store.delete(KEY_ID);
    await transactionDone(tx);
  } finally {
    db.close();
  }
}
