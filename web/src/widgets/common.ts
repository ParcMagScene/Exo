import type { Role } from '../api/http';
import type { StoreState } from '../store/state';
import { el } from '../ui/dom';

export type WidgetRecord = Record<string, unknown>;

export interface CommandAck {
  commandId: string;
  status?: string;
  results?: unknown[];
  [key: string]: unknown;
}

export interface CommandError {
  code?: string;
  message?: string;
}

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

export interface WidgetContext {
  role: Role;
  getState(): Readonly<StoreState>;
  subscribe(listener: () => void): () => void;
  execute(command: WidgetCommand): Promise<CommandAck>;
  waitForCommand(commandId: string): Promise<CommandOutcome>;
}

export interface WidgetHandle {
  element: HTMLElement;
  destroy?: () => void;
}

export type StatusState = 'idle' | 'pending' | 'ok' | 'error';

export function isRecord(value: unknown): value is WidgetRecord {
  return !!value && typeof value === 'object' && !Array.isArray(value);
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

export async function runWidgetCommand(
  context: WidgetContext,
  command: WidgetCommand,
  status: HTMLElement,
): Promise<{ ok: boolean }> {
  if (context.role === 'lecture') {
    setWidgetStatus(status, 'Rôle lecture : commande désactivée.', 'error');
    return { ok: false };
  }
  setWidgetStatus(status, 'Envoi…', 'pending');
  try {
    const ack = await context.execute(command);
    setWidgetStatus(status, 'En attente de l’événement…', 'pending');
    const outcome = await context.waitForCommand(ack.commandId);
    const formatted = formatCommandOutcome(outcome);
    setWidgetStatus(status, formatted.message, formatted.state);
    return { ok: formatted.state !== 'error' };
  } catch (error) {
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
  requiresConfirmation: boolean;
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
  const confirmButton = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
    'Confirmer',
  ]);
  const cancelButton = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
    'Annuler',
  ]);
  const confirmBox = el('div', { class: 'widget-confirm', role: 'group' }, [
    el('p', {}, [`Confirmer « ${options.label} » ?`]),
    el('div', { class: 'confirm-actions' }, [confirmButton, cancelButton]),
  ]);
  confirmBox.hidden = true;

  const run = async (confirmed: boolean) => {
    if (busy) return;
    busy = true;
    button.disabled = true;
    confirmButton.disabled = true;
    cancelButton.disabled = true;
    await runWidgetCommand(context, confirmed ? { ...command, confirm: true } : command, status);
    confirmBox.hidden = true;
    confirmButton.disabled = false;
    cancelButton.disabled = false;
    button.disabled = false;
    busy = false;
  };

  if (options.requiresConfirmation) {
    container.append(confirmBox);
    button.addEventListener('click', () => {
      if (busy) return;
      button.disabled = true;
      confirmBox.hidden = false;
      confirmButton.focus();
    });
    cancelButton.addEventListener('click', () => {
      if (busy) return;
      confirmBox.hidden = true;
      button.disabled = false;
      button.focus();
    });
    confirmButton.addEventListener('click', () => {
      void run(true);
    });
  } else {
    button.addEventListener('click', () => {
      void run(false);
    });
  }
  return { element: container };
}
