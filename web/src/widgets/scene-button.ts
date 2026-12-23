import {
  asString,
  commandForSceneWidget,
  renderCommandButton,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

export function renderSceneButton(
  widget: WidgetRecord,
  context: WidgetContext,
): WidgetHandle {
  const rawSize = asString(widget.size);
  const size = rawSize === 'small' || rawSize === 'large' ? rawSize : 'normal';
  const sceneId = asString(widget.sceneId);
  const scene = sceneId ? context.getState().data.scenes[sceneId] : undefined;
  return renderCommandButton({
    id: widgetId(widget),
    label: asString(widget.label) ?? 'Scène',
    command: commandForSceneWidget(widget),
    requiresConfirmation: scene?.requiresConfirmation === true,
    size,
    className: 'widget-button-scene',
    context,
  });
}
