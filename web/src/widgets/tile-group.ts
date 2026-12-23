import { el } from '../ui/dom';
import { renderButtonAction } from './button-action';
import {
  asFiniteNumber,
  asString,
  createUnknownWidget,
  isRecord,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

export function renderTileGroup(widget: WidgetRecord, context: WidgetContext): WidgetHandle {
  const id = widgetId(widget);
  const title = asString(widget.title);
  const rawColumns = asFiniteNumber(widget.columns) ?? 2;
  const columns = Math.min(6, Math.max(1, Math.round(rawColumns)));
  const items = Array.isArray(widget.items) ? widget.items : [];
  const grid = el('div', { class: 'tile-group-grid' });
  grid.style.setProperty('--tile-columns', String(columns));
  grid.style.setProperty('--tile-columns-mobile', String(Math.min(columns, 2)));

  const handles: WidgetHandle[] = [];
  for (const item of items) {
    if (isRecord(item) && asString(item.type) === 'button_action') {
      const handle = renderButtonAction(item, context);
      handles.push(handle);
      grid.append(handle.element);
    } else {
      const type = isRecord(item) ? (asString(item.type) ?? '') : '';
      const handle = createUnknownWidget(type);
      handles.push(handle);
      grid.append(handle.element);
    }
  }

  const children: (HTMLElement | string)[] = [];
  if (title) children.push(el('h3', { class: 'widget-tile-group-title' }, [title]));
  children.push(grid);
  const container = el('section', { class: 'widget widget-tile-group', 'data-widget-id': id }, children);
  return {
    element: container,
    destroy: () => {
      for (const handle of handles) handle.destroy?.();
    },
  };
}
