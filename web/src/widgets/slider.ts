import { el } from '../ui/dom';
import {
  actionParamName,
  asFiniteNumber,
  asString,
  commandForSliderWidget,
  commandsEnabled,
  runWidgetCommand,
  setWidgetStatus,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

export function renderSlider(widget: WidgetRecord, context: WidgetContext): WidgetHandle {
  const id = widgetId(widget);
  const deviceId = asString(widget.deviceId);
  const label = asString(widget.label) ?? 'Curseur';
  const action = asString(widget.action) ?? 'setLevel';
  const rawMin = asFiniteNumber(widget.minimum) ?? 0;
  const rawMax = asFiniteNumber(widget.maximum) ?? 100;
  const minimum = rawMin;
  const maximum = rawMax > rawMin ? rawMax : rawMin + 1;
  const rawStep = asFiniteNumber(widget.step) ?? 1;
  const step = rawStep > 0 ? rawStep : 1;
  const paramName = actionParamName(action);

  const input = el('input', {
    type: 'range',
    class: 'widget-slider-input',
    min: String(minimum),
    max: String(maximum),
    step: String(step),
  });
  const output = el('output', { class: 'widget-slider-value' }, [String(minimum)]);
  const status = el('p', { class: 'widget-status', role: 'status', 'aria-live': 'polite' }, []);
  const container = el('div', { class: 'widget widget-slider', 'data-widget-id': id }, [
    el('div', { class: 'widget-slider-header' }, [
      el('span', { class: 'widget-label' }, [label]),
      output,
    ]),
    input,
    status,
  ]);
  if (!deviceId) {
    input.disabled = true;
    setWidgetStatus(status, 'Appareil invalide.', 'error');
    return { element: container };
  }

  const readValue = (): number => {
    const device = context.getState().data.devices[deviceId];
    const value = asFiniteNumber(device?.state[paramName]);
    if (value === null) return minimum;
    return Math.min(maximum, Math.max(minimum, value));
  };
  let busy = false;
  let interacting = false;

  const sync = () => {
    if (busy || interacting) return;
    const value = readValue();
    input.value = String(value);
    output.textContent = String(value);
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

  // Le déplacement met à jour l'affichage seulement. La commande part une
  // seule fois au relâchement (événement change), sans rafale.
  input.addEventListener('input', () => {
    interacting = true;
    output.textContent = input.value;
  });
  input.addEventListener('change', () => {
    if (busy) return;
    const value = Number(input.value);
    const command = commandForSliderWidget(widget, value);
    if (!command) {
      interacting = false;
      sync();
      setWidgetStatus(status, 'Appareil invalide.', 'error');
      return;
    }
    busy = true;
    interacting = false;
    input.disabled = true;
    void runWidgetCommand(context, command, status).then((result) => {
      busy = false;
      if (result.ok) {
        input.disabled = !commandsEnabled(context.getState());
        output.textContent = String(value);
      } else {
        sync();
      }
    });
  });

  return { element: container, destroy: unsubscribe };
}
