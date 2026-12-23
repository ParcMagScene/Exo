import { el } from '../ui/dom';
import {
  asString,
  buttonRequiresConfirmation,
  isRecord,
  renderCommandButton,
  sceneRequiresConfirmation,
  type WidgetCommand,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from '../widgets/common';

export type PlanTargetView =
  | { kind: 'device'; deviceId: string }
  | { kind: 'room'; roomId: string }
  | { kind: 'scene'; sceneId: string }
  | { kind: 'group'; groupId: string }
  | { kind: 'macro'; macroId: string }
  | { kind: 'action'; actionId: string }
  | { kind: 'camera'; cameraId: string };

export interface PlanViewOptions {
  context: WidgetContext;
  onClose: () => void;
  onOpenTarget?: (target: PlanTargetView) => void;
}

export interface PlanViewHandle {
  element: HTMLElement;
  destroy: () => void;
}

interface CapabilityAction {
  action: string;
  label: string;
}

const CAPABILITY_ACTIONS: Record<string, CapabilityAction> = {
  on: { action: 'on', label: 'Allumer' },
  off: { action: 'off', label: 'Éteindre' },
  toggle: { action: 'toggle', label: 'Basculer' },
  on_off: { action: 'toggle', label: 'Basculer' },
  open: { action: 'open', label: 'Ouvrir' },
  close: { action: 'close', label: 'Fermer' },
  stop: { action: 'stop', label: 'Arrêter' },
};

function asRecordMap(value: unknown): Record<string, WidgetRecord> {
  if (!isRecord(value)) return {};
  const result: Record<string, WidgetRecord> = {};
  for (const [key, raw] of Object.entries(value)) {
    if (isRecord(raw)) result[key] = raw;
  }
  return result;
}

function deviceActions(device: WidgetRecord): CapabilityAction[] {
  const capabilities = Array.isArray(device.capabilities)
    ? device.capabilities.filter((item): item is string => typeof item === 'string')
    : [];
  const result: CapabilityAction[] = [];
  const seen = new Set<string>();
  for (const raw of capabilities) {
    const mapped = CAPABILITY_ACTIONS[raw.trim()];
    if (!mapped || seen.has(mapped.action)) continue;
    seen.add(mapped.action);
    result.push(mapped);
  }
  return result;
}

export function deviceStateSummary(device: WidgetRecord): string {
  const state = isRecord(device.state) ? device.state : {};
  if (typeof state.playing === 'boolean') return state.playing ? 'Lecture' : 'Arrêté';
  if (typeof state.on === 'boolean') return state.on ? 'Allumé' : 'Éteint';
  if (typeof state.position === 'number' && Number.isFinite(state.position)) {
    return `Position ${Math.round(state.position)} %`;
  }
  if (typeof state.level === 'number' && Number.isFinite(state.level)) {
    return `Niveau ${Math.round(state.level)} %`;
  }
  if (typeof state.mode === 'string' && state.mode.trim()) return `Mode ${state.mode.trim()}`;
  return '';
}

function wrapPanel(
  title: string,
  body: HTMLElement,
  kind: string,
  onClose: () => void,
  handles: WidgetHandle[],
  extraDestroy?: () => void,
): PlanViewHandle {
  const closeButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Fermer',
  ]);
  closeButton.addEventListener('click', onClose);
  const element = el('section', { class: `plan-view plan-view-${kind}`, role: 'region', 'aria-label': title }, [
    el('div', { class: 'plan-view-header' }, [
      el('h3', { class: 'plan-view-title' }, [title]),
      closeButton,
    ]),
    body,
  ]);
  let destroyed = false;
  return {
    element,
    destroy: () => {
      if (destroyed) return;
      destroyed = true;
      extraDestroy?.();
      for (const handle of handles) handle.destroy?.();
    },
  };
}

function renderDevicePanel(
  deviceId: string,
  context: WidgetContext,
  onClose: () => void,
): PlanViewHandle {
  const state = context.getState();
  const data = state.data;
  const devices = asRecordMap(data.devices);
  const rooms = asRecordMap(data.rooms);
  const device = devices[deviceId] ?? null;
  const title = asString(device?.name) ?? deviceId;
  const body = el('div', { class: 'plan-view-body' });
  const handles: WidgetHandle[] = [];

  if (!device) {
    body.append(el('p', { class: 'plan-view-note' }, ['Appareil introuvable.']));
  } else {
    const roomId = asString(device.roomId);
    const roomLabel = roomId ? asString(rooms[roomId]?.name) ?? roomId : '';
    const subtitleParts: string[] = [];
    if (roomLabel) subtitleParts.push(roomLabel);
    if (device.online === false) subtitleParts.push('Hors ligne');
    else if (device.online === true) subtitleParts.push('En ligne');
    if (subtitleParts.length > 0) {
      body.append(el('p', { class: 'plan-view-subtitle' }, [subtitleParts.join(' · ')]));
    }
    const summary = deviceStateSummary(device);
    if (summary) body.append(el('p', { class: 'plan-view-state' }, [summary]));

    const actions = deviceActions(device);
    if (actions.length === 0) {
      body.append(el('p', { class: 'plan-view-note' }, ['Aucune commande disponible.']));
    } else {
      const commands = el('div', { class: 'plan-view-commands' });
      for (const action of actions) {
        const handle = renderCommandButton({
          id: `plan-${deviceId}-${action.action}`,
          label: action.label,
          command: { kind: 'device', deviceId, action: action.action },
          requiresConfirmation: () => false,
          size: 'normal',
          className: 'widget-button-action',
          context,
        });
        handles.push(handle);
        commands.append(handle.element);
      }
      body.append(commands);
    }
  }
  return wrapPanel(title, body, 'device', onClose, handles);
}

function renderRoomPanel(
  roomId: string,
  options: PlanViewOptions,
): PlanViewHandle {
  const { context, onClose, onOpenTarget } = options;
  const data = context.getState().data;
  const rooms = asRecordMap(data.rooms);
  const title = asString(rooms[roomId]?.name) ?? roomId;
  const body = el('div', { class: 'plan-view-body' });
  const count = el('p', { class: 'plan-view-subtitle' });
  const list = el('div', { class: 'plan-view-list' });
  body.append(count, list);

  const renderList = (): void => {
    const devices = asRecordMap(context.getState().data.devices);
    const items = Object.values(devices)
      .filter((device) => asString(device.roomId) === roomId)
      .sort((a, b) =>
        (asString(a.name) ?? asString(a.deviceId) ?? '').localeCompare(
          asString(b.name) ?? asString(b.deviceId) ?? '',
          'fr',
        ),
      );
    count.textContent = `${items.length} appareil${items.length > 1 ? 's' : ''}`;
    list.replaceChildren();
    if (items.length === 0) {
      list.append(el('p', { class: 'plan-view-note' }, ['Aucun appareil dans cette pièce.']));
      return;
    }
    for (const device of items) {
      const deviceId = asString(device.deviceId) ?? asString(device.id);
      if (!deviceId) continue;
      const name = asString(device.name) ?? deviceId;
      const summary = deviceStateSummary(device);
      const metaParts: string[] = [];
      if (device.online === false) metaParts.push('Hors ligne');
      if (summary) metaParts.push(summary);
      const button = el('button', { type: 'button', class: 'plan-view-row', 'data-device-id': deviceId }, [
        el('span', { class: 'list-filter-item-name' }, [name]),
        metaParts.length > 0
          ? el('span', { class: 'list-filter-item-meta' }, [metaParts.join(' · ')])
          : null,
      ]);
      button.addEventListener('click', () => onOpenTarget?.({ kind: 'device', deviceId }));
      list.append(button);
    }
  };

  renderList();
  const unsubscribe = context.subscribe(renderList);
  return wrapPanel(title, body, 'room', onClose, [], unsubscribe);
}

function renderTargetPanel(
  kind: 'scene' | 'group' | 'macro',
  id: string,
  context: WidgetContext,
  onClose: () => void,
): PlanViewHandle {
  const data = context.getState().data;
  const collection =
    kind === 'scene'
      ? asRecordMap(data.scenes)
      : kind === 'group'
        ? asRecordMap(data.groups)
        : asRecordMap(data.macros);
  const record = collection[id] ?? null;
  const title = asString(record?.name) ?? id;
  const body = el('div', { class: 'plan-view-body' });
  const handles: WidgetHandle[] = [];
  const labels = {
    scene: { missing: 'Scène introuvable.', launch: 'Lancer la scène', command: 'scene' },
    group: { missing: 'Groupe introuvable.', launch: 'Lancer le groupe', command: 'group' },
    macro: { missing: 'Macro introuvable.', launch: 'Lancer la macro', command: 'macro' },
  } as const;
  const info = labels[kind];

  if (!record) {
    body.append(el('p', { class: 'plan-view-note' }, [info.missing]));
  } else {
    const description = asString(record.description);
    if (description) body.append(el('p', { class: 'plan-view-description' }, [description]));
    const command: WidgetCommand =
      kind === 'scene'
        ? { kind: 'scene', sceneId: id }
        : kind === 'group'
          ? { kind: 'group', groupId: id }
          : { kind: 'macro', macroId: id };
    const handle = renderCommandButton({
      id: `plan-${kind}-${id}`,
      label: info.launch,
      command,
      requiresConfirmation: () =>
        kind === 'scene'
          ? sceneRequiresConfirmation(context, id)
          : buttonRequiresConfirmation({ target: { kind, id } }, context),
      size: 'normal',
      className: kind === 'scene' ? 'widget-button-scene' : 'widget-button-action',
      context,
    });
    handles.push(handle);
    body.append(handle.element);
  }
  return wrapPanel(title, body, kind, onClose, handles);
}

function renderActionPanel(
  actionId: string,
  context: WidgetContext,
  onClose: () => void,
): PlanViewHandle {
  const actions = asRecordMap(context.getState().data.actions);
  const action = actions[actionId] ?? null;
  const title = asString(action?.label) ?? actionId;
  const body = el('div', { class: 'plan-view-body' });
  if (!action) {
    body.append(el('p', { class: 'plan-view-note' }, ['Action introuvable.']));
  } else {
    const description = asString(action.description);
    if (description) body.append(el('p', { class: 'plan-view-description' }, [description]));
    const risk = asString(action.riskLevel);
    if (risk) body.append(el('p', { class: 'plan-view-subtitle' }, [`Risque : ${risk}`]));
    const roles = Array.isArray(action.roles)
      ? action.roles.filter((role): role is string => typeof role === 'string')
      : [];
    if (roles.length > 0) {
      body.append(el('p', { class: 'plan-view-subtitle' }, [`Rôles : ${roles.join(', ')}`]));
    }
    body.append(
      el('p', { class: 'plan-view-note' }, ['Action disponible dans les commandes de l’appareil.']),
    );
  }
  return wrapPanel(title, body, 'action', onClose, []);
}

function renderCameraPanel(
  cameraId: string,
  context: WidgetContext,
  onClose: () => void,
): PlanViewHandle {
  const cameras = asRecordMap(context.getState().data.cameras);
  const camera = cameras[cameraId] ?? null;
  const title = asString(camera?.name) ?? cameraId;
  const body = el('div', { class: 'plan-view-body' });
  if (!camera) {
    body.append(el('p', { class: 'plan-view-note' }, ['Caméra introuvable.']));
  } else {
    const parts: string[] = [];
    if (camera.online === true) parts.push('En ligne');
    else if (camera.online === false) parts.push('Hors ligne');
    if (camera.private === true) parts.push('Caméra privée');
    if (parts.length > 0) {
      body.append(el('p', { class: 'plan-view-subtitle' }, [parts.join(' · ')]));
    }
    body.append(el('p', { class: 'plan-view-note' }, ['Flux vidéo disponible dans la carte Caméras.']));
  }
  return wrapPanel(title, body, 'camera', onClose, []);
}

export function renderPlanTargetView(
  target: PlanTargetView,
  options: PlanViewOptions,
): PlanViewHandle {
  switch (target.kind) {
    case 'device':
      return renderDevicePanel(target.deviceId, options.context, options.onClose);
    case 'room':
      return renderRoomPanel(target.roomId, options);
    case 'scene':
      return renderTargetPanel('scene', target.sceneId, options.context, options.onClose);
    case 'group':
      return renderTargetPanel('group', target.groupId, options.context, options.onClose);
    case 'macro':
      return renderTargetPanel('macro', target.macroId, options.context, options.onClose);
    case 'action':
      return renderActionPanel(target.actionId, options.context, options.onClose);
    case 'camera':
      return renderCameraPanel(target.cameraId, options.context, options.onClose);
  }
}
