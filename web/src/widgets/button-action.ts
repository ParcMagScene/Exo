import {
  asString,
  commandForButtonWidget,
  renderCommandButton,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

export function renderButtonAction(
  widget: WidgetRecord,
  context: WidgetContext,
): WidgetHandle {
  const rawSize = asString(widget.size);
  const size = rawSize === 'small' || rawSize === 'large' ? rawSize : 'normal';
  return renderCommandButton({
    id: widgetId(widget),
    label: asString(widget.label) ?? 'Action',
    command: commandForButtonWidget(widget),
    requiresConfirmation: widget.requiresConfirmation === true,
    size,
    className: 'widget-button-action',
    color: asString(widget.color),
    context,
  });
}
