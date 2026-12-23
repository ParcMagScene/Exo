import {
  asString,
  buttonRequiresConfirmation,
  commandForButtonWidget,
  parseButtonSize,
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
  return renderCommandButton({
    id: widgetId(widget),
    label: asString(widget.label) ?? 'Action',
    command: commandForButtonWidget(widget),
    requiresConfirmation: () => buttonRequiresConfirmation(widget, context),
    size: parseButtonSize(widget),
    className: 'widget-button-action',
    color: asString(widget.color),
    context,
  });
}
