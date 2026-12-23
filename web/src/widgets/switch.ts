import { el } from '../ui/dom';
import {
  asString,
  commandForSwitchWidget,
  commandsEnabled,
  runWidgetCommand,
  setWidgetStatus,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

export function renderSwitch(widget: WidgetRecord, context: WidgetContext): WidgetHandle {
  const id = widgetId(widget);
  const deviceId = asString(widget.deviceId);
  const label = asString(widget.label) ?? 'Interrupteur';
  const input = el('input', { type: 'checkbox', class: 'widget-switch-input', role: 'switch' });
  const status = el('p', { class: 'widget-status', role: 'status', 'aria-live': 'polite' }, []);
  const container = el('div', { class: 'widget widget-switch', 'data-widget-id': id }, [
    el('label', { class: 'widget-switch-row' }, [
      el('span', { class: 'widget-label' }, [label]),
      input,
    ]),
    status,
  ]);
  if (!deviceId) {
    input.disabled = true;
    setWidgetStatus(status, 'Appareil invalide.', 'error');
    return { element: container };
  }

  const readOn = (): boolean => {
    const device = context.getState().data.devices[deviceId];
    return device?.state.on === true;
  };
  let busy = false;

  const sync = () => {
    if (busy) return;
    input.checked = readOn();
    input.disabled = !commandsEnabled(context.getState());
  };
  sync();
  const unsubscribe = context.subscribe(sync);

  if (context.role === 'lecture') {
    input.disabled = true;
    input.setAttribute('aria-disabled', 'true');
    setWidgetStatus(status, 'Lecture seule', 'idle');
    return { element: container, destroy: unsubscribe };
  }

  input.addEventListener('change', () => {
    if (busy) return;
    const command = commandForSwitchWidget(widget, input.checked);
    if (!command) {
      sync();
      setWidgetStatus(status, 'Appareil invalide.', 'error');
      return;
    }
    busy = true;
    input.disabled = true;
    void runWidgetCommand(context, command, status).then((result) => {
      busy = false;
      if (!result.ok) sync();
      else input.disabled = !commandsEnabled(context.getState());
    });
  });

  return { element: container, destroy: unsubscribe };
}
