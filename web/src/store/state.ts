export type ConnectionStatus =
  | 'idle'
  | 'connecting'
  | 'online'
  | 'reconnecting'
  | 'offline'
  | 'error';

export interface ConnectionInfo {
  status: ConnectionStatus;
  attempt: number;
  message: string;
  offlineSince: number | null;
  controlsEnabled: boolean;
  stale: boolean;
}

export type UnknownRecord = Record<string, unknown>;

export interface Device {
  deviceId: string;
  name?: string;
  type?: string;
  roomId?: string;
  floor?: string;
  capabilities?: string[];
  state: Record<string, unknown>;
  quality?: string;
  online?: boolean;
  lastSeen?: string;
  [key: string]: unknown;
}

export interface Room {
  roomId: string;
  name?: string;
  floor?: string;
  [key: string]: unknown;
}

export interface Scene {
  sceneId: string;
  name?: string;
  [key: string]: unknown;
}

export interface Layout {
  layoutId: string;
  name?: string;
  revision?: number;
  widgets?: unknown[];
  [key: string]: unknown;
}

export interface LayoutSummary {
  layoutId: string;
  revision: number;
  deleted: boolean;
}

export interface Command {
  commandId: string;
  status?: string;
  target?: string;
  [key: string]: unknown;
}

export interface StatusSnapshot {
  ready: boolean;
  subsystems: unknown[];
  [key: string]: unknown;
}

export interface AssistantState {
  commandId?: string;
  answer?: unknown;
  error?: unknown;
}

export interface LiveData {
  devices: Record<string, Device>;
  rooms: Record<string, Room>;
  scenes: Record<string, Scene>;
  status: StatusSnapshot | null;
  layout: Layout | null;
  layouts: Record<string, LayoutSummary>;
  commands: Record<string, Command>;
  presence: Record<string, boolean>;
  mode: { mode: string; previous?: string } | null;
  actions: Record<string, unknown>;
  groups: Record<string, UnknownRecord>;
  macros: Record<string, UnknownRecord>;
  floorplans: Record<string, UnknownRecord>;
  network: UnknownRecord | null;
  cameras: Record<string, UnknownRecord>;
  cameraSessions: Record<string, UnknownRecord>;
  assistants: Record<string, AssistantState>;
}

export interface StoreState {
  connection: ConnectionInfo;
  seq: number | null;
  data: LiveData;
  lastSnapshotAt: string | null;
  lastEventAt: string | null;
}

export interface ServerSnapshot {
  type: 'snapshot';
  seq: number;
  ts?: string;
  topics?: string[];
  data: Record<string, unknown>;
}

export interface ServerEvent {
  type: string;
  seq: number;
  ts?: string;
  topic?: string;
  data: Record<string, unknown>;
}

export type ApplyEventResult = 'applied' | 'duplicate' | 'gap' | 'ignored';

export type StoreListener = (state: StoreState) => void;

function isRecord(value: unknown): value is UnknownRecord {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

function asString(value: unknown): string | null {
  return typeof value === 'string' && value.length > 0 ? value : null;
}

function asRecord(value: unknown): UnknownRecord | null {
  return isRecord(value) ? value : null;
}

function asRecords(value: unknown): UnknownRecord[] {
  return Array.isArray(value) ? value.filter(isRecord) : [];
}

function normalizeStatus(value: unknown): StatusSnapshot | null {
  const record = asRecord(value);
  if (!record) return null;
  return {
    ...record,
    ready: record.ready === true,
    subsystems: Array.isArray(record.subsystems) ? record.subsystems : [],
  };
}

function normalizeDevice(value: unknown, fallbackId?: string): Device | null {
  const record = asRecord(value);
  if (!record) return null;
  const deviceId = asString(record.deviceId) ?? asString(record.id) ?? fallbackId ?? null;
  if (!deviceId) return null;
  return {
    ...record,
    deviceId,
    state: asRecord(record.state) ?? {},
  } as Device;
}

function normalizeRoom(value: unknown, fallbackId?: string): Room | null {
  const record = asRecord(value);
  if (!record) return null;
  const roomId = asString(record.roomId) ?? asString(record.id) ?? fallbackId ?? null;
  if (!roomId) return null;
  return { ...record, roomId } as Room;
}

function normalizeScene(value: unknown, fallbackId?: string): Scene | null {
  const record = asRecord(value);
  if (!record) return null;
  const sceneId = asString(record.sceneId) ?? asString(record.id) ?? fallbackId ?? null;
  if (!sceneId) return null;
  return { ...record, sceneId } as Scene;
}

function normalizeLayout(value: unknown): Layout | null {
  const record = asRecord(value);
  if (!record) return null;
  const nested = asRecord(record.layout);
  const candidate = nested && asString(nested.layoutId) ? nested : record;
  const layoutId = asString(candidate.layoutId) ?? asString(candidate.id);
  if (!layoutId) return null;
  return {
    ...candidate,
    layoutId,
    widgets: Array.isArray(candidate.widgets) ? candidate.widgets : [],
  } as Layout;
}

function normalizeCommand(value: unknown, fallbackId?: string): Command | null {
  const record = asRecord(value);
  if (!record) return null;
  const commandId = asString(record.commandId) ?? asString(record.id) ?? fallbackId ?? null;
  if (!commandId) return null;
  return { ...record, commandId } as Command;
}

function createEmptyData(): LiveData {
  return {
    devices: {},
    rooms: {},
    scenes: {},
    status: null,
    layout: null,
    layouts: {},
    commands: {},
    presence: {},
    mode: null,
    actions: {},
    groups: {},
    macros: {},
    floorplans: {},
    network: null,
    cameras: {},
    cameraSessions: {},
    assistants: {},
  };
}

function initialConnection(): ConnectionInfo {
  return {
    status: 'idle',
    attempt: 0,
    message: '',
    offlineSince: null,
    controlsEnabled: false,
    stale: false,
  };
}

export class StateStore {
  private state: StoreState = {
    connection: initialConnection(),
    seq: null,
    data: createEmptyData(),
    lastSnapshotAt: null,
    lastEventAt: null,
  };

  private readonly listeners = new Set<StoreListener>();
  private readonly offlineAfterMs: number;
  private offlineTimer: ReturnType<typeof setTimeout> | null = null;

  constructor(options: { offlineAfterMs?: number } = {}) {
    this.offlineAfterMs = options.offlineAfterMs ?? 30000;
  }

  getState(): Readonly<StoreState> {
    return this.state;
  }

  subscribe(listener: StoreListener): () => void {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  }

  /** Dernier seq utilisable pour hello.since, ou null si l'état a été vidé. */
  resumeSeq(): number | null {
    return this.state.seq;
  }

  beginConnecting(): void {
    this.stopOfflineTimer();
    const data = createEmptyData();
    this.state = {
      connection: {
        ...initialConnection(),
        status: 'connecting',
      },
      seq: null,
      data,
      lastSnapshotAt: null,
      lastEventAt: null,
    };
    this.emit();
  }

  markReconnecting(attempt: number): void {
    const connection = this.state.connection;
    if (connection.status === 'idle' || connection.status === 'error') return;
    connection.attempt = attempt;
    if (connection.status !== 'offline') {
      connection.status = 'reconnecting';
      connection.message = 'Reconnexion en cours';
    }
    connection.stale = true;
    connection.controlsEnabled = false;
    this.ensureOfflineTimer();
    this.emit();
  }

  connectionLost(): void {
    const connection = this.state.connection;
    if (connection.status === 'idle' || connection.status === 'error') return;
    if (connection.status === 'offline') return;
    if (connection.offlineSince === null) connection.offlineSince = Date.now();
    connection.status = 'reconnecting';
    connection.message = 'Reconnexion en cours';
    connection.stale = true;
    connection.controlsEnabled = false;
    this.ensureOfflineTimer();
    this.emit();
  }

  markOfflineNow(): void {
    const connection = this.state.connection;
    if (connection.status === 'idle' || connection.status === 'error' || connection.status === 'offline') {
      return;
    }
    this.goOffline();
  }

  markResumed(): void {
    if (this.state.seq === null) return;
    this.stopOfflineTimer();
    const connection = this.state.connection;
    connection.status = 'online';
    connection.attempt = 0;
    connection.message = '';
    connection.offlineSince = null;
    connection.stale = false;
    connection.controlsEnabled = true;
    this.emit();
  }

  applySnapshot(snapshot: ServerSnapshot): boolean {
    if (!Number.isFinite(snapshot.seq) || snapshot.seq < 0) return false;
    const data = this.normalizeSnapshot(snapshot.data);
    this.stopOfflineTimer();
    this.state = {
      connection: {
        status: 'online',
        attempt: 0,
        message: '',
        offlineSince: null,
        controlsEnabled: true,
        stale: false,
      },
      seq: snapshot.seq,
      data,
      lastSnapshotAt: new Date().toISOString(),
      lastEventAt: null,
    };
    this.emit();
    return true;
  }

  applyEvent(event: ServerEvent, options: { acceptGap?: boolean } = {}): ApplyEventResult {
    if (!event || typeof event.type !== 'string' || !Number.isFinite(event.seq)) {
      return 'ignored';
    }
    if (event.type === 'resync.required') {
      // Le serveur envoie toujours le snapshot complet avant resync.required.
      // Le snapshot a déjà remplacé l'état : ne pas demander un second snapshot.
      return 'ignored';
    }
    if (this.state.seq === null) return 'gap';
    if (event.seq <= this.state.seq) return 'duplicate';
    if (event.seq > this.state.seq + 1 && options.acceptGap !== true) return 'gap';

    this.applyEventData(event);
    this.state.seq = event.seq;
    this.state.lastEventAt = new Date().toISOString();
    this.emit();
    return 'applied';
  }

  markFatal(message: string): void {
    this.stopOfflineTimer();
    const data = createEmptyData();
    this.state = {
      connection: {
        status: 'error',
        attempt: 0,
        message,
        offlineSince: null,
        controlsEnabled: false,
        stale: true,
      },
      seq: null,
      data,
      lastSnapshotAt: null,
      lastEventAt: null,
    };
    this.emit();
  }

  reset(): void {
    this.stopOfflineTimer();
    this.state = {
      connection: initialConnection(),
      seq: null,
      data: createEmptyData(),
      lastSnapshotAt: null,
      lastEventAt: null,
    };
    this.emit();
  }

  private clearLiveData(): void {
    this.state.seq = null;
    this.state.data = createEmptyData();
    this.state.lastEventAt = null;
  }

  private goOffline(): void {
    this.stopOfflineTimer();
    const connection = this.state.connection;
    if (connection.offlineSince === null) connection.offlineSince = Date.now();
    connection.status = 'offline';
    connection.message = 'Hors ligne';
    connection.stale = true;
    connection.controlsEnabled = false;
    this.clearLiveData();
    this.emit();
  }

  private ensureOfflineTimer(): void {
    if (this.offlineTimer !== null) return;
    const connection = this.state.connection;
    if (connection.status === 'offline') return;
    if (connection.offlineSince === null) connection.offlineSince = Date.now();
    const remaining = Math.max(
      0,
      connection.offlineSince + this.offlineAfterMs - Date.now(),
    );
    this.offlineTimer = setTimeout(() => {
      this.offlineTimer = null;
      const status = this.state.connection.status;
      if (status === 'online' || status === 'idle' || status === 'error' || status === 'offline') {
        return;
      }
      this.goOffline();
    }, remaining);
  }

  private stopOfflineTimer(): void {
    if (this.offlineTimer !== null) {
      clearTimeout(this.offlineTimer);
      this.offlineTimer = null;
    }
  }

  private emit(): void {
    for (const listener of this.listeners) {
      try {
        listener(this.state);
      } catch {
        // Un abonné défaillant ne doit pas bloquer le magasin d'état.
      }
    }
  }

  private normalizeSnapshot(raw: UnknownRecord): LiveData {
    const data = createEmptyData();

    const house = asRecord(raw.house);
    if (house) {
      for (const item of asRecords(house.devices)) {
        const device = normalizeDevice(item);
        if (device) data.devices[device.deviceId] = device;
      }
      for (const item of asRecords(house.rooms)) {
        const room = normalizeRoom(item);
        if (room) data.rooms[room.roomId] = room;
      }
      for (const item of asRecords(house.scenes)) {
        const scene = normalizeScene(item);
        if (scene) data.scenes[scene.sceneId] = scene;
      }
    }

    for (const [topic, value] of Object.entries(raw)) {
      if (topic === 'house') continue;
      if (topic === 'status') {
        data.status = normalizeStatus(value);
      } else if (topic === 'ui.layout') {
        const layout = normalizeLayout(value);
        if (layout) {
          data.layout = layout;
          data.layouts[layout.layoutId] = {
            layoutId: layout.layoutId,
            revision: typeof layout.revision === 'number' ? layout.revision : 1,
            deleted: false,
          };
        }
      } else if (topic.startsWith('device:')) {
        const deviceId = topic.slice('device:'.length);
        const incoming = normalizeDevice(value, deviceId);
        if (incoming) {
          const existing = data.devices[deviceId];
          data.devices[deviceId] = {
            ...(existing ?? { deviceId, state: {} }),
            ...incoming,
            state: existing && !asRecord(asRecord(value)?.state) ? existing.state : incoming.state,
          } as Device;
        }
      } else if (topic.startsWith('command:')) {
        const commandId = topic.slice('command:'.length);
        const command = normalizeCommand(value, commandId);
        if (command) data.commands[command.commandId] = command;
      } else if (topic === 'commands') {
        const record = asRecord(value);
        if (record) {
          for (const item of asRecords(record.items)) {
            const command = normalizeCommand(item);
            if (command) data.commands[command.commandId] = command;
          }
        }
      } else if (topic.startsWith('floorplan:')) {
        const floor = topic.slice('floorplan:'.length);
        const record = asRecord(value);
        if (record) data.floorplans[floor] = { ...record };
      } else if (topic === 'network') {
        data.network = asRecord(value);
      } else if (topic === 'cameras') {
        const record = asRecord(value);
        for (const item of asRecords(record?.items)) {
          const cameraId = asString(item.cameraId) ?? asString(item.id);
          if (cameraId) data.cameras[cameraId] = { ...item };
        }
      } else if (topic.startsWith('camera:')) {
        const cameraId = topic.slice('camera:'.length);
        const record = asRecord(value);
        if (record) {
          data.cameras[cameraId] = {
            ...(data.cameras[cameraId] ?? {}),
            ...record,
          };
        }
      } else if (topic === 'groups' || topic === 'macros') {
        const record = asRecord(value);
        const target = topic === 'groups' ? data.groups : data.macros;
        const idKey = topic === 'groups' ? 'groupId' : 'macroId';
        for (const item of asRecords(record?.items)) {
          const id = asString(item[idKey]) ?? asString(item.id);
          if (id) target[id] = { ...item };
        }
      } else if (topic === 'actions') {
        const record = asRecord(value);
        for (const item of asRecords(record?.items)) {
          const id = asString(item.actionId) ?? asString(item.id);
          if (id) data.actions[id] = { ...item };
        }
      }
    }
    return data;
  }

  private applyEventData(event: ServerEvent): void {
    const data = event.data;
    const topic = event.topic ?? '';
    const state = this.state.data;

    switch (event.type) {
      case 'state.changed': {
        const deviceId = topic.startsWith('device:')
          ? topic.slice('device:'.length)
          : asString(data.deviceId);
        if (!deviceId) return;
        const deviceState: Record<string, unknown> = {};
        for (const [key, value] of Object.entries(data)) {
          if (key !== 'quality' && key !== 'online') deviceState[key] = value;
        }
        const existing = state.devices[deviceId];
        const device: Device = {
          ...(existing ?? { deviceId, state: {} }),
          deviceId,
          state: deviceState,
        };
        if (typeof data.quality === 'string') device.quality = data.quality;
        if (typeof data.online === 'boolean') device.online = data.online;
        state.devices[deviceId] = device;
        return;
      }
      case 'device.updated': {
        const deviceId = asString(data.deviceId) ?? (topic.startsWith('device:') ? topic.slice(7) : null);
        if (!deviceId) return;
        const patch = { ...data };
        delete patch.state;
        const existing = state.devices[deviceId];
        state.devices[deviceId] = {
          ...(existing ?? { deviceId, state: {} }),
          ...patch,
          deviceId,
          state: existing?.state ?? {},
        } as Device;
        return;
      }
      case 'device.added': {
        const device = normalizeDevice(data);
        if (device) state.devices[device.deviceId] = device;
        return;
      }
      case 'device.removed': {
        const deviceId = asString(data.deviceId);
        if (deviceId) delete state.devices[deviceId];
        return;
      }
      case 'room.updated': {
        const room = normalizeRoom(data);
        if (room) state.rooms[room.roomId] = room;
        return;
      }
      case 'scene.updated': {
        const scene = normalizeScene(data);
        if (scene) state.scenes[scene.sceneId] = scene;
        return;
      }
      case 'presence.changed': {
        const roomId = asString(data.roomId);
        if (roomId) state.presence[roomId] = data.present === true;
        return;
      }
      case 'mode.changed': {
        const mode = asString(data.mode);
        if (!mode) return;
        const previous = asString(data.previous);
        state.mode = previous ? { mode, previous } : { mode };
        return;
      }
      case 'command.updated': {
        const commandId =
          asString(data.commandId) ?? (topic.startsWith('command:') ? topic.slice('command:'.length) : null);
        const command = normalizeCommand(data, commandId ?? undefined);
        if (command) state.commands[command.commandId] = command;
        return;
      }
      case 'actions.updated': {
        const actionId = asString(data.actionId);
        if (!actionId) return;
        state.actions[actionId] = data.definition ?? data;
        return;
      }
      case 'groups.updated': {
        const groupId = asString(data.groupId) ?? asString(data.id);
        if (groupId) state.groups[groupId] = { ...data };
        return;
      }
      case 'macros.updated': {
        const macroId = asString(data.macroId) ?? asString(data.id);
        if (macroId) state.macros[macroId] = { ...data };
        return;
      }
      case 'floorplan.updated':
      case 'floorplan.item.changed':
      case 'floorplan.item.removed': {
        const floor = topic.startsWith('floorplan:') ? topic.slice('floorplan:'.length) : null;
        if (!floor) return;
        const floorplan = state.floorplans[floor] ?? {};
        if (event.type === 'floorplan.updated') {
          state.floorplans[floor] = { ...floorplan, ...data };
          return;
        }
        const existingItems = asRecord(floorplan.items);
        const items: UnknownRecord = existingItems ? { ...existingItems } : {};
        if (event.type === 'floorplan.item.changed') {
          const item = asRecord(data.item);
          const itemId =
            asString(item?.itemId) ??
            asString(item?.id) ??
            asString(data.itemId) ??
            asString(data.changedItemId);
          if (item && itemId) items[itemId] = { ...item };
          state.floorplans[floor] = { ...floorplan, items };
          return;
        }
        const itemId = asString(data.itemId);
        if (itemId) delete items[itemId];
        state.floorplans[floor] = { ...floorplan, items };
        return;
      }
      case 'network.updated': {
        state.network = { ...data };
        return;
      }
      case 'camera.state.changed': {
        const cameraId = topic.startsWith('camera:')
          ? topic.slice('camera:'.length)
          : asString(data.cameraId);
        if (!cameraId) return;
        state.cameras[cameraId] = {
          ...(state.cameras[cameraId] ?? {}),
          ...data,
        };
        return;
      }
      case 'camera.session.ending': {
        const cameraId = topic.startsWith('camera:')
          ? topic.slice('camera:'.length)
          : asString(data.cameraId);
        if (!cameraId) return;
        state.cameraSessions[cameraId] = { ...data };
        return;
      }
      case 'ui.layout': {
        const layout = normalizeLayout(data);
        if (!layout) return;
        state.layout = layout;
        state.layouts[layout.layoutId] = {
          layoutId: layout.layoutId,
          revision: typeof layout.revision === 'number' ? layout.revision : 1,
          deleted: false,
        };
        return;
      }
      case 'ui.layouts.updated': {
        const layoutId = asString(data.layoutId);
        if (!layoutId) return;
        const revision = typeof data.revision === 'number' ? data.revision : 1;
        const deleted = data.deleted === true;
        state.layouts[layoutId] = { layoutId, revision, deleted };
        if (deleted && state.layout?.layoutId === layoutId) {
          // L'écran courant devient invalide : ne pas garder un écran supprimé.
          state.layout = null;
        }
        return;
      }
      case 'assistant.started':
      case 'assistant.final':
      case 'assistant.error': {
        const conversationId = topic.startsWith('assistant:')
          ? topic.slice('assistant:'.length)
          : asString(data.conversationId);
        if (!conversationId) return;
        const current = state.assistants[conversationId] ?? {};
        if (event.type === 'assistant.started') {
          const commandId = asString(data.commandId);
          state.assistants[conversationId] = commandId ? { ...current, commandId } : current;
        } else if (event.type === 'assistant.final') {
          state.assistants[conversationId] = { ...current, answer: data, error: undefined };
        } else {
          state.assistants[conversationId] = { ...current, error: data };
        }
        return;
      }
      case 'status.changed': {
        const status = normalizeStatus(data);
        if (status) state.status = status;
        return;
      }
      default:
        return;
    }
  }
}

export function createStateStore(options?: { offlineAfterMs?: number }): StateStore {
  return new StateStore(options);
}
