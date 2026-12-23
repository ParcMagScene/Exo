import type { CommandAck, CommandError, Role } from '../api/http';
import type { StoreState } from '../store/state';
import { el } from '../ui/dom';

export type WidgetRecord = Record<string, unknown>;

export interface CommandOutcome {
  status: string;
  error?: CommandError;
  results?: WidgetRecord[];
}

export type WidgetCommand =
  | {
      kind: 'device';
      deviceId: string;
      action: string;
      params?: WidgetRecord;
      confirm?: boolean;
    }
  | { kind: 'scene'; sceneId: string; params?: WidgetRecord; confirm?: boolean }
  | { kind: 'group'; groupId: string; params?: WidgetRecord; confirm?: boolean }
  | { kind: 'macro'; macroId: string; params?: WidgetRecord; confirm?: boolean };

export type WidgetNavigation = { kind: 'layout'; layoutId: string };

export interface WidgetContext {
  role: Role;
  getState(): Readonly<StoreState>;
  subscribe(listener: () => void): () => void;
  execute(command: WidgetCommand): Promise<CommandAck>;
  waitForCommand(commandId: string): Promise<CommandOutcome>;
  navigate?(target: WidgetNavigation): Promise<void>;
}

export interface WidgetHandle {
  element: HTMLElement;
  destroy?: () => void;
}

export type StatusState = 'idle' | 'pending' | 'ok' | 'error';

export function isRecord(value: unknown): value is WidgetRecord {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

export function recordById(value: unknown, id: string): WidgetRecord | null {
  if (!isRecord(value) || !Object.prototype.hasOwnProperty.call(value, id)) return null;
  const raw = value[id];
  return isRecord(raw) ? raw : null;
}

export function asString(value: unknown): string | null {
  return typeof value === 'string' && value.trim().length > 0 ? value.trim() : null;
}

export function asFiniteNumber(value: unknown): number | null {
  return typeof value === 'number' && Number.isFinite(value) ? value : null;
}

export function widgetId(widget: WidgetRecord): string {
  return asString(widget.id) ?? 'widget';
}

export function parseButtonSize(widget: WidgetRecord): 'small' | 'normal' | 'large' {
  const size = asString(widget.size);
  return size === 'small' || size === 'large' ? size : 'normal';
}

export function commandsEnabled(state: Readonly<StoreState>): boolean {
  return state.connection?.controlsEnabled !== false;
}

function isRiskyScene(scene: unknown): boolean {
  return isRecord(scene) && (scene.requiresConfirmation === true || scene.riskLevel === 'high');
}

export function sceneRequiresConfirmation(
  context: WidgetContext,
  sceneId: string | null,
): boolean {
  if (!sceneId) return false;
  return isRiskyScene(context.getState().data.scenes[sceneId]);
}

export function buttonRequiresConfirmation(
  widget: WidgetRecord,
  context: WidgetContext,
): boolean {
  if (widget.requiresConfirmation === true) return true;
  const target = isRecord(widget.target) ? widget.target : null;
  const kind = target ? asString(target.kind) : null;
  const id = target ? asString(target.id) : null;
  if (!kind || !id) return false;
  const data = context.getState().data;
  if (kind === 'scene') return isRiskyScene(data.scenes[id]);
  if (kind === 'group') return data.groups[id]?.requiresConfirmation === true;
  if (kind === 'macro') return data.macros[id]?.requiresConfirmation === true;
  return false;
}

export function actionParamName(action: string): string {
  switch (action) {
    case 'setLevel':
      return 'level';
    case 'setPosition':
      return 'position';
    case 'setVolume':
      return 'volume';
    case 'setTemperature':
      return 'temperature';
    case 'setMode':
      return 'mode';
    case 'setColor':
      return 'color';
    case 'setSource':
      return 'source';
    case 'setMute':
      return 'mute';
    default:
      return 'value';
  }
}

export function commandForButtonWidget(widget: WidgetRecord): WidgetCommand | null {
  const target = isRecord(widget.target) ? widget.target : null;
  if (!target) return null;
  const kind = asString(target.kind);
  const id = asString(target.id);
  if (!kind || !id) return null;
  const action = asString(target.action);
  const params = isRecord(target.params) ? target.params : undefined;
  const confirm = widget.requiresConfirmation === true;
  switch (kind) {
    case 'device':
      return { kind: 'device', deviceId: id, action: action ?? 'toggle', params, confirm };
    case 'scene':
      return { kind: 'scene', sceneId: id, params, confirm };
    case 'group':
      return { kind: 'group', groupId: id, params, confirm };
    case 'macro':
      return { kind: 'macro', macroId: id, params, confirm };
    default:
      return null;
  }
}

export function commandForSwitchWidget(
  widget: WidgetRecord,
  desiredOn: boolean,
): WidgetCommand | null {
  const deviceId = asString(widget.deviceId);
  if (!deviceId) return null;
  return { kind: 'device', deviceId, action: desiredOn ? 'on' : 'off' };
}

export function commandForSliderWidget(
  widget: WidgetRecord,
  value: number,
): WidgetCommand | null {
  const deviceId = asString(widget.deviceId);
  if (!deviceId || !Number.isFinite(value)) return null;
  const action = asString(widget.action) ?? 'setLevel';
  return {
    kind: 'device',
    deviceId,
    action,
    params: { [actionParamName(action)]: value },
  };
}

export function commandForSelectWidget(
  widget: WidgetRecord,
  value: string,
): WidgetCommand | null {
  const deviceId = asString(widget.deviceId);
  const action = asString(widget.action);
  if (!deviceId || !action || !value) return null;
  return {
    kind: 'device',
    deviceId,
    action,
    params: { [actionParamName(action)]: value },
  };
}

export function commandForSceneWidget(widget: WidgetRecord): WidgetCommand | null {
  const sceneId = asString(widget.sceneId);
  if (!sceneId) return null;
  return { kind: 'scene', sceneId };
}

export function unknownWidgetMessage(type: string): string {
  const label = type.trim() ? type.trim() : 'sans type';
  return `Widget inconnu « ${label} » ignoré.`;
}

export function createUnknownWidget(type: string): WidgetHandle {
  return {
    element: el('div', { class: 'widget widget-unknown', role: 'status' }, [
      unknownWidgetMessage(type),
    ]),
  };
}

export function setWidgetStatus(
  node: HTMLElement,
  message: string,
  state: StatusState = 'idle',
): void {
  node.textContent = message;
  node.setAttribute('data-state', state);
}

export function formatCommandOutcome(outcome: CommandOutcome): {
  message: string;
  state: StatusState;
} {
  if (outcome.status === 'done') return { message: 'Commande terminée.', state: 'ok' };
  if (outcome.status === 'partial') {
    const results = outcome.results ?? [];
    const failed = results.filter((item) => asString(item.status) !== 'done');
    if (failed.length === 0) {
      return { message: 'Commande terminée partiellement.', state: 'ok' };
    }
    const names = failed
      .map((item) => asString(item.target))
      .filter((item): item is string => item !== null)
      .slice(0, 3)
      .join(', ');
    const suffix = names ? ` (${names})` : '';
    return {
      message: `Échec partiel : ${failed.length}/${results.length}${suffix}.`,
      state: 'error',
    };
  }
  if (outcome.status === 'timeout') {
    return {
      message: outcome.error?.message ?? 'Délai dépassé.',
      state: 'error',
    };
  }
  return {
    message: outcome.error?.message ? `Échec : ${outcome.error.message}` : 'Échec de la commande.',
    state: 'error',
  };
}

const TERMINAL_STATUSES = new Set(['done', 'partial', 'failed', 'timeout']);

function isDetached(node: HTMLElement): boolean {
  return node.isConnected === false;
}

function outcomeFromAck(ack: CommandAck): CommandOutcome | null {
  if (!ack.status || !TERMINAL_STATUSES.has(ack.status)) return null;
  const results = Array.isArray(ack.results) ? ack.results.filter(isRecord) : undefined;
  return { status: ack.status, error: ack.error, results };
}

export async function runWidgetCommand(
  context: WidgetContext,
  command: WidgetCommand,
  status: HTMLElement,
): Promise<{ ok: boolean }> {
  if (context.role === 'lecture') {
    setWidgetStatus(status, 'Rôle lecture : commande désactivée.', 'error');
    return { ok: false };
  }
  if (!commandsEnabled(context.getState())) {
    setWidgetStatus(status, 'Hors ligne : commande désactivée.', 'idle');
    return { ok: false };
  }
  setWidgetStatus(status, 'Envoi…', 'pending');
  try {
    const ack = await context.execute(command);
    if (isDetached(status)) return { ok: false };
    let outcome = outcomeFromAck(ack);
    if (!outcome) {
      setWidgetStatus(status, 'En attente de l’événement…', 'pending');
      outcome = await context.waitForCommand(ack.commandId);
      if (isDetached(status)) return { ok: false };
    }
    const formatted = formatCommandOutcome(outcome);
    setWidgetStatus(status, formatted.message, formatted.state);
    return { ok: formatted.state !== 'error' };
  } catch (error) {
    if (isDetached(status)) return { ok: false };
    const message =
      error instanceof Error && error.message ? error.message : 'Commande impossible.';
    setWidgetStatus(status, `Échec : ${message}`, 'error');
    return { ok: false };
  }
}

export interface CommandButtonOptions {
  id: string;
  label: string;
  command: WidgetCommand | null;
  requiresConfirmation: () => boolean;
  size: 'small' | 'normal' | 'large';
  className: string;
  color?: string | null;
  context: WidgetContext;
}

export function renderCommandButton(options: CommandButtonOptions): WidgetHandle {
  const { context, command } = options;
  const status = el('p', { class: 'widget-status', role: 'status', 'aria-live': 'polite' }, []);
  const button = el(
    'button',
    {
      type: 'button',
      class: `widget-button widget-button-${options.size} ${options.className}`,
    },
    [options.label],
  );
  if (options.color && /^#[0-9a-fA-F]{3,8}$/.test(options.color)) {
    button.style.backgroundColor = options.color;
  }
  const container = el(
    'div',
    { class: 'widget widget-command', 'data-widget-id': options.id },
    [button, status],
  );
  if (context.role === 'lecture') {
    button.disabled = true;
    button.setAttribute('aria-disabled', 'true');
    setWidgetStatus(status, 'Lecture seule', 'idle');
    return { element: container };
  }
  if (!command) {
    button.disabled = true;
    setWidgetStatus(status, 'Cible invalide.', 'error');
    return { element: container };
  }

  let busy = false;
  let confirmOpen = false;
  let confirmMounted = false;
  const confirmButton = el('button', { type: 'button', class: 'btn btn-danger' }, ['Confirmer']);
  const cancelButton = el('button', { type: 'button', class: 'btn btn-secondary' }, ['Annuler']);
  const confirmBox = el('div', { class: 'widget-confirm', role: 'group' }, [
    el('p', {}, [`Confirmer « ${options.label} » ?`]),
    el('div', { class: 'confirm-actions' }, [confirmButton, cancelButton]),
  ]);
  confirmBox.hidden = true;

  const setConfirmVisible = (visible: boolean) => {
    if (visible && !confirmMounted) {
      container.append(confirmBox);
      confirmMounted = true;
    }
    confirmBox.hidden = !visible;
    confirmOpen = visible;
  };

  const syncDisabled = () => {
    if (busy) return;
    const offline = !commandsEnabled(context.getState());
    if (confirmOpen) confirmButton.disabled = offline;
    else button.disabled = offline;
  };

  const run = async (confirmed: boolean) => {
    if (busy) return;
    busy = true;
    button.disabled = true;
    confirmButton.disabled = true;
    cancelButton.disabled = true;
    await runWidgetCommand(context, confirmed ? { ...command, confirm: true } : command, status);
    confirmButton.disabled = false;
    cancelButton.disabled = false;
    setConfirmVisible(false);
    busy = false;
    syncDisabled();
  };

  button.addEventListener('click', () => {
    if (busy) return;
    if (options.requiresConfirmation()) {
      setConfirmVisible(true);
      button.disabled = true;
      confirmButton.disabled = !commandsEnabled(context.getState());
      confirmButton.focus();
      return;
    }
    void run(false);
  });
  cancelButton.addEventListener('click', () => {
    if (busy || !confirmOpen) return;
    setConfirmVisible(false);
    button.disabled = !commandsEnabled(context.getState());
    button.focus();
  });
  confirmButton.addEventListener('click', () => {
    if (!busy) void run(true);
  });

  const unsubscribe = context.subscribe(syncDisabled);
  syncDisabled();
  return { element: container, destroy: unsubscribe };
}
