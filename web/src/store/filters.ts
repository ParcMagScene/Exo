import type { LiveData, UnknownRecord } from './state';

export type FilterSource =
  | 'devices'
  | 'actions'
  | 'scenes'
  | 'groups'
  | 'macros'
  | 'cameras';
export type FilterSort = 'name' | 'room' | 'recent';

export interface ListFilters {
  roomId: string;
  type: string;
  state: string;
  q: string;
}

export interface FilterItem {
  id: string;
  name: string;
  type: string;
  roomId: string;
  roomName: string;
  description: string;
  online: boolean | null;
  recent: number;
  stateTokens: string[];
  raw: UnknownRecord;
}

export interface FilterOption {
  value: string;
  label: string;
}

export interface FilterOptions {
  rooms: FilterOption[];
  types: FilterOption[];
  states: FilterOption[];
}

export const EMPTY_FILTERS: ListFilters = { roomId: '', type: '', state: '', q: '' };

const FILTER_SOURCES: readonly FilterSource[] = [
  'devices',
  'actions',
  'scenes',
  'groups',
  'macros',
  'cameras',
];

function isRecord(value: unknown): value is UnknownRecord {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

function asRecord(value: unknown): UnknownRecord {
  return isRecord(value) ? value : {};
}

function asText(value: unknown): string {
  return typeof value === 'string' ? value.trim() : '';
}

function parseTime(value: unknown): number {
  if (typeof value !== 'string' || !value.trim()) return 0;
  const parsed = Date.parse(value);
  return Number.isFinite(parsed) ? parsed : 0;
}

function fold(value: string): string {
  return value
    .normalize('NFD')
    .replace(/[\u0300-\u036f]/g, '')
    .toLowerCase()
    .trim();
}

export function isFilterSource(value: unknown): value is FilterSource {
  return typeof value === 'string' && FILTER_SOURCES.includes(value as FilterSource);
}

export function isFilterSort(value: unknown): value is FilterSort {
  return value === 'name' || value === 'room' || value === 'recent';
}

export function normalizeListFilters(input: unknown): ListFilters {
  const record = asRecord(input);
  return {
    roomId: asText(record.roomId),
    type: asText(record.type),
    state: asText(record.state),
    q: asText(record.q),
  };
}

export class ListFilterStore {
  private current: ListFilters;
  private readonly listeners = new Set<() => void>();

  constructor(initial?: unknown) {
    this.current = normalizeListFilters(initial);
  }

  get(): ListFilters {
    return this.current;
  }

  set(patch: Partial<ListFilters>): void {
    const next = normalizeListFilters({ ...this.current, ...patch });
    if (
      next.roomId === this.current.roomId &&
      next.type === this.current.type &&
      next.state === this.current.state &&
      next.q === this.current.q
    ) {
      return;
    }
    this.current = next;
    for (const listener of [...this.listeners]) listener();
  }

  subscribe(listener: () => void): () => void {
    this.listeners.add(listener);
    return () => {
      this.listeners.delete(listener);
    };
  }
}

function roomName(rooms: UnknownRecord, roomId: string): string {
  if (!roomId) return '';
  const room = asRecord(rooms[roomId]);
  return asText(room.name) || roomId;
}

function targetStateTokens(risk: string, confirmation: boolean): string[] {
  const tokens: string[] = [];
  if (risk) tokens.push(risk);
  tokens.push(confirmation ? 'confirmation' : 'ready');
  return tokens;
}

function buildItems(data: LiveData, source: FilterSource): FilterItem[] {
  const rooms = asRecord(data.rooms);
  const result: FilterItem[] = [];

  if (source === 'devices') {
    for (const raw of Object.values(asRecord(data.devices))) {
      const record = asRecord(raw);
      const id = asText(record.deviceId) || asText(record.id);
      if (!id) continue;
      const roomId = asText(record.roomId);
      result.push({
        id,
        name: asText(record.name) || id,
        type: asText(record.type),
        roomId,
        roomName: roomId ? roomName(rooms, roomId) : '',
        description: '',
        online: typeof record.online === 'boolean' ? record.online : null,
        recent: parseTime(record.lastSeen),
        stateTokens: [],
        raw: record,
      });
    }
    return result;
  }

  if (source === 'cameras') {
    for (const [key, raw] of Object.entries(asRecord(data.cameras))) {
      const record = asRecord(raw);
      const id = asText(record.cameraId) || asText(record.id) || key;
      if (!id) continue;
      const roomId = asText(record.roomId);
      const online = typeof record.online === 'boolean' ? record.online : null;
      result.push({
        id,
        name: asText(record.name) || id,
        type: asText(record.type) || 'camera',
        roomId,
        roomName: roomId ? roomName(rooms, roomId) : '',
        description: '',
        online,
        recent: parseTime(record.lastSnapshotAt),
        stateTokens: online === true ? ['online', 'on'] : online === false ? ['offline', 'off'] : [],
        raw: record,
      });
    }
    return result;
  }

  if (source === 'actions') {
    for (const raw of Object.values(asRecord(data.actions))) {
      const record = asRecord(raw);
      const id = asText(record.actionId) || asText(record.id);
      if (!id) continue;
      const risk = asText(record.riskLevel);
      result.push({
        id,
        name: asText(record.label) || id,
        type: asText(record.targetType) || 'action',
        roomId: '',
        roomName: '',
        description: asText(record.description),
        online: null,
        recent: 0,
        stateTokens: risk ? [risk] : [],
        raw: record,
      });
    }
    return result;
  }

  if (source === 'scenes') {
    for (const [key, raw] of Object.entries(asRecord(data.scenes))) {
      const record = asRecord(raw);
      const id = asText(record.sceneId) || asText(record.id) || key;
      if (!id) continue;
      const risk = asText(record.riskLevel);
      const confirmation = record.requiresConfirmation === true || risk === 'high';
      result.push({
        id,
        name: asText(record.name) || id,
        type: 'scene',
        roomId: '',
        roomName: '',
        description: asText(record.description) || (confirmation ? 'Confirmation requise' : ''),
        online: null,
        recent: parseTime(record.updatedAt ?? record.createdAt),
        stateTokens: targetStateTokens(risk, confirmation),
        raw: record,
      });
    }
    return result;
  }

  const collection = source === 'groups' ? asRecord(data.groups) : asRecord(data.macros);
  const kind = source === 'groups' ? 'group' : 'macro';
  for (const [key, raw] of Object.entries(collection)) {
    const record = asRecord(raw);
    const id = asText(record[`${kind}Id`]) || asText(record.id) || key;
    if (!id) continue;
    const confirmation = record.requiresConfirmation === true;
    result.push({
      id,
      name: asText(record.name) || id,
      type: kind,
      roomId: '',
      roomName: '',
      description: asText(record.description) || (confirmation ? 'Confirmation requise' : ''),
      online: null,
      recent: parseTime(record.updatedAt ?? record.createdAt),
      stateTokens: targetStateTokens('', confirmation),
      raw: record,
    });
  }
  return result;
}

function matchesDeviceState(raw: UnknownRecord, wanted: string): boolean {
  const state = asRecord(raw.state);
  const wantedKey = fold(wanted);
  if (wantedKey === 'on') return state.on === true || state.playing === true;
  if (wantedKey === 'off') {
    return Object.prototype.hasOwnProperty.call(state, 'on') && state.on !== true;
  }
  if (wantedKey === 'online') return raw.online === true;
  if (wantedKey === 'offline') return raw.online === false;
  const key = Object.keys(state).find((name) => fold(name) === wantedKey);
  if (key !== undefined) {
    const value = state[key];
    if (typeof value === 'boolean') return value;
    return fold(String(value)) === wantedKey;
  }
  return fold(typeof state.mode === 'string' ? state.mode : '') === wantedKey;
}

function matchesItemState(item: FilterItem, source: FilterSource, wanted: string): boolean {
  const wantedKey = fold(wanted);
  if (!wantedKey) return true;
  if (source === 'devices') return matchesDeviceState(item.raw, wanted);
  return item.stateTokens.some((token) => fold(token) === wantedKey);
}

function compareNames(a: FilterItem, b: FilterItem): number {
  const left = fold(a.name);
  const right = fold(b.name);
  if (left < right) return -1;
  if (left > right) return 1;
  return a.name.localeCompare(b.name, 'fr');
}

function sortItems(items: FilterItem[], sort: FilterSort): FilterItem[] {
  const sorted = [...items];
  sorted.sort((a, b) => {
    if (sort === 'room') {
      const left = fold(a.roomName);
      const right = fold(b.roomName);
      if (left < right) return -1;
      if (left > right) return 1;
      return compareNames(a, b);
    }
    if (sort === 'recent') {
      if (a.recent !== b.recent) return b.recent - a.recent;
      return compareNames(a, b);
    }
    return compareNames(a, b);
  });
  return sorted;
}

export function filterSourceItems(
  data: LiveData,
  source: FilterSource,
  filters: ListFilters,
  sort: FilterSort = 'name',
): FilterItem[] {
  const normalized = normalizeListFilters(filters);
  const needle = fold(normalized.q);
  const filtered = buildItems(data, source).filter((item) => {
    if (normalized.roomId && item.roomId !== normalized.roomId) return false;
    if (normalized.type && fold(item.type) !== fold(normalized.type)) return false;
    if (normalized.state && !matchesItemState(item, source, normalized.state)) return false;
    if (needle) {
      const haystack = fold(
        [item.name, item.id, item.type, item.roomName, item.description].join(' '),
      );
      if (!haystack.includes(needle)) return false;
    }
    return true;
  });
  return sortItems(filtered, sort);
}

export function filterOptions(data: LiveData, source: FilterSource): FilterOptions {
  const items = buildItems(data, source);
  const roomMap = new Map<string, string>();
  if (source === 'devices' || source === 'cameras') {
    const rooms = asRecord(data.rooms);
    for (const [key, raw] of Object.entries(rooms)) {
      const record = asRecord(raw);
      const id = asText(record.roomId) || key;
      if (id) roomMap.set(id, asText(record.name) || id);
    }
  }
  for (const item of items) {
    if (item.roomId && !roomMap.has(item.roomId)) {
      roomMap.set(item.roomId, item.roomName || item.roomId);
    }
  }
  const rooms = [...roomMap.entries()]
    .map(([value, label]) => ({ value, label }))
    .sort((a, b) => fold(a.label).localeCompare(fold(b.label), 'fr'));

  const types = [...new Set(items.map((item) => item.type).filter(Boolean))]
    .sort((a, b) => fold(a).localeCompare(fold(b), 'fr'))
    .map((value) => ({ value, label: value }));

  let states: FilterOption[] = [];
  if (source === 'devices') {
    states = [
      { value: 'on', label: 'Allumé' },
      { value: 'off', label: 'Éteint' },
      { value: 'online', label: 'En ligne' },
      { value: 'offline', label: 'Hors ligne' },
    ];
  } else if (source === 'cameras') {
    states = [
      { value: 'online', label: 'En ligne' },
      { value: 'offline', label: 'Hors ligne' },
    ];
  }
  return { rooms, types, states };
}
