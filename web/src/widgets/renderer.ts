import { el } from '../ui/dom';
import { renderButtonAction } from './button-action';
import {
  createUnknownWidget,
  isRecord,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';
import { renderListFilter } from './list-filter';
import { renderPlanWidget } from './plan';
import { renderSceneButton } from './scene-button';
import { renderSelect } from './select';
import { renderSlider } from './slider';
import { renderSwitch } from './switch';
import { renderTileGroup } from './tile-group';

export type { CommandOutcome, WidgetContext, WidgetCommand, WidgetHandle } from './common';

type WidgetRenderer = (widget: WidgetRecord, context: WidgetContext) => WidgetHandle;

const RENDERERS = new Map<string, WidgetRenderer>([
  ['button_action', renderButtonAction],
  ['switch', renderSwitch],
  ['slider', renderSlider],
  ['select', renderSelect],
  ['scene_button', renderSceneButton],
  ['tile_group', renderTileGroup],
  ['plan', renderPlanWidget],
  ['list_filter', renderListFilter],
]);

export const SUPPORTED_WIDGET_TYPES = [...RENDERERS.keys()];

export function renderWidget(widget: unknown, context: WidgetContext): WidgetHandle {
  if (!isRecord(widget)) return createUnknownWidget('');
  const type = typeof widget.type === 'string' ? widget.type : '';
  const renderer = RENDERERS.get(type);
  if (!renderer) return createUnknownWidget(type);
  return renderer(widget, context);
}

export function renderLayoutWidgets(layout: unknown, context: WidgetContext): WidgetHandle {
  const widgets =
    isRecord(layout) && Array.isArray(layout.widgets) ? layout.widgets : [];
  const container = el('div', { class: 'widget-grid' });
  const handles: WidgetHandle[] = [];
  for (const widget of widgets) {
    const handle = renderWidget(widget, context);
    handles.push(handle);
    container.append(handle.element);
  }
  return {
    element: container,
    destroy: () => {
      for (const handle of handles) handle.destroy?.();
    },
  };
}
