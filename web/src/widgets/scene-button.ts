import {
  asString,
  commandForSceneWidget,
  parseButtonSize,
  renderCommandButton,
  sceneRequiresConfirmation,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

export function renderSceneButton(
  widget: WidgetRecord,
  context: WidgetContext,
): WidgetHandle {
  const sceneId = asString(widget.sceneId);
  return renderCommandButton({
    id: widgetId(widget),
    label: asString(widget.label) ?? 'Scène',
    command: commandForSceneWidget(widget),
    requiresConfirmation: () => sceneRequiresConfirmation(context, sceneId),
    size: parseButtonSize(widget),
    className: 'widget-button-scene',
    context,
  });
}
