import { el } from '../ui/dom';
import {
  actionParamName,
  asString,
  commandForSelectWidget,
  commandsEnabled,
  isRecord,
  runWidgetCommand,
  setWidgetStatus,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

interface SelectOption {
  value: string;
  label: string;
}

function parseOptions(widget: WidgetRecord): SelectOption[] {
  if (!Array.isArray(widget.options)) return [];
  const options: SelectOption[] = [];
  for (const item of widget.options) {
    if (!isRecord(item)) continue;
    const value = asString(item.value);
    const label = asString(item.label);
    if (value && label) options.push({ value, label });
  }
  return options;
}

export function renderSelect(widget: WidgetRecord, context: WidgetContext): WidgetHandle {
  const id = widgetId(widget);
  const deviceId = asString(widget.deviceId);
  const action = asString(widget.action);
  const label = asString(widget.label) ?? 'Sélecteur';
  const options = parseOptions(widget);
  const select = el('select', { class: 'widget-select-input' });
  for (const option of options) {
    select.append(el('option', { value: option.value }, [option.label]));
  }
  const status = el('p', { class: 'widget-status', role: 'status', 'aria-live': 'polite' }, []);
  const container = el('div', { class: 'widget widget-select', 'data-widget-id': id }, [
    el('label', { class: 'widget-select-row' }, [
      el('span', { class: 'widget-label' }, [label]),
      select,
    ]),
    status,
  ]);
  if (!deviceId || !action || options.length === 0) {
    select.disabled = true;
    setWidgetStatus(status, 'Sélecteur invalide.', 'error');
    return { element: container };
  }

  const paramName = actionParamName(action);
  const readValue = (): string => {
    const device = context.getState().data.devices[deviceId];
    const value = asString(device?.state[paramName]);
    return options.some((option) => option.value === value) ? (value as string) : options[0].value;
  };
  let busy = false;

  const sync = () => {
    if (busy) return;
    select.value = readValue();
    select.disabled = !commandsEnabled(context.getState());
  };
  sync();
  const unsubscribe = context.subscribe(sync);

  if (context.role === 'lecture') {
    select.disabled = true;
    select.setAttribute('aria-disabled', 'true');
    setWidgetStatus(status, 'Lecture seule', 'idle');
    return { element: container, destroy: unsubscribe };
  }

  select.addEventListener('change', () => {
    if (busy) return;
    const command = commandForSelectWidget(widget, select.value);
    if (!command) {
      sync();
      setWidgetStatus(status, 'Sélecteur invalide.', 'error');
      return;
    }
    busy = true;
    select.disabled = true;
    void runWidgetCommand(context, command, status).then((result) => {
      busy = false;
      if (!result.ok) sync();
      else select.disabled = !commandsEnabled(context.getState());
    });
  });

  return { element: container, destroy: unsubscribe };
}
