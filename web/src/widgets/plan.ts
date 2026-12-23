import { el } from '../ui/dom';
import { renderPlanTargetView, type PlanTargetView, type PlanViewHandle } from '../views/plan-view';
import {
  asFiniteNumber,
  asString,
  isRecord,
  recordById,
  setWidgetStatus,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

function isDetached(node: HTMLElement): boolean {
  return node.isConnected === false;
}

// Demi-taille des marqueurs d'appareil, alignee sur .plan-item-device.
const DEVICE_HALF_WIDTH = '44px';
const DEVICE_HALF_HEIGHT = '16px';

function asArray(value: unknown): WidgetRecord[] {
  return Array.isArray(value) ? value.filter(isRecord) : [];
}

function positive(value: unknown, fallback: number): number {
  const number = asFiniteNumber(value);
  return number !== null && number > 0 ? number : fallback;
}

function percent(value: number, total: number): string {
  const clamped = Math.max(0, Math.min(100, (value / total) * 100));
  return `${clamped.toFixed(2)}%`;
}

function place(
  node: HTMLElement,
  record: WidgetRecord,
  width: number,
  height: number,
): void {
  const x = asFiniteNumber(record.x) ?? 0;
  const y = asFiniteNumber(record.y) ?? 0;
  const itemWidth = Math.max(0, asFiniteNumber(record.width) ?? 0);
  const itemHeight = Math.max(0, asFiniteNumber(record.height) ?? 0);
  node.style.setProperty('left', percent(x, width));
  node.style.setProperty('top', percent(y, height));
  node.style.setProperty('width', percent(itemWidth, width));
  node.style.setProperty('height', percent(itemHeight, height));
  const rotation = asFiniteNumber(record.rotation);
  if (rotation !== null && rotation !== 0) {
    node.style.setProperty('transform', `rotate(${rotation}deg)`);
  }
}

function placeDevice(
  node: HTMLElement,
  record: WidgetRecord,
  width: number,
  height: number,
): void {
  const x = asFiniteNumber(record.x) ?? 0;
  const y = asFiniteNumber(record.y) ?? 0;
  const itemWidth = Math.max(0, asFiniteNumber(record.width) ?? 0);
  const itemHeight = Math.max(0, asFiniteNumber(record.height) ?? 0);
  node.style.setProperty(
    'left',
    `clamp(${DEVICE_HALF_WIDTH}, ${percent(x + itemWidth / 2, width)}, calc(100% - ${DEVICE_HALF_WIDTH}))`,
  );
  node.style.setProperty(
    'top',
    `clamp(${DEVICE_HALF_HEIGHT}, ${percent(y + itemHeight / 2, height)}, calc(100% - ${DEVICE_HALF_HEIGHT}))`,
  );
  node.style.setProperty('width', percent(itemWidth, width));
  node.style.setProperty('height', percent(itemHeight, height));
  const rotation = asFiniteNumber(record.rotation) ?? 0;
  node.style.setProperty(
    'transform',
    rotation !== 0
      ? `translate(-50%, -50%) rotate(${rotation}deg)`
      : 'translate(-50%, -50%)',
  );
}

export function renderPlanWidget(widget: WidgetRecord, context: WidgetContext): WidgetHandle {
  const id = widgetId(widget);
  const floor = asString(widget.floor);
  if (!floor) {
    const element = el('section', { class: 'widget widget-plan', 'data-widget-id': id }, [
      el('p', { class: 'widget-status', role: 'status', 'data-state': 'error' }, [
        'Widget plan : étage invalide.',
      ]),
    ]);
    return { element };
  }

  const title = asString(widget.title);
  const onDeviceClick = asString(widget.onDeviceClick) === 'layout' ? 'layout' : 'popup';
  const targetLayoutId = asString(widget.targetLayoutId);
  const status = el('p', { class: 'widget-status', role: 'status', 'aria-live': 'polite' });
  const stageHost = el('div', { class: 'plan-stage-host' });
  const panelHost = el('div', { class: 'plan-panel-host' });
  const element = el('section', { class: 'widget widget-plan', 'data-widget-id': id }, [
    title ? el('h3', { class: 'widget-label' }, [title]) : null,
    stageHost,
    status,
    panelHost,
  ]);

  let panelHandle: PlanViewHandle | null = null;
  const closePanel = (): void => {
    panelHandle?.destroy();
    panelHandle = null;
    panelHost.replaceChildren();
  };
  const openPanel = (target: PlanTargetView): void => {
    setWidgetStatus(status, '', 'idle');
    closePanel();
    panelHandle = renderPlanTargetView(target, {
      context,
      onClose: closePanel,
      onOpenTarget: openPanel,
    });
    panelHost.replaceChildren(panelHandle.element);
  };

  const openTargetLayout = (): void => {
    if (!targetLayoutId) {
      setWidgetStatus(status, 'Écran cible manquant.', 'error');
      return;
    }
    const navigate = context.navigate;
    if (!navigate) {
      setWidgetStatus(status, 'Navigation indisponible.', 'error');
      return;
    }
    setWidgetStatus(status, 'Ouverture de l’écran cible…', 'pending');
    void navigate({ kind: 'layout', layoutId: targetLayoutId })
      .then(() => {
        if (!isDetached(status)) setWidgetStatus(status, '', 'idle');
      })
      .catch((error: unknown) => {
        if (isDetached(status)) return;
        const message =
          error instanceof Error && error.message ? error.message : 'Écran cible indisponible.';
        setWidgetStatus(status, `Écran cible indisponible : ${message}`, 'error');
      });
  };

  const onDeviceClickHandler = (deviceId: string): void => {
    if (onDeviceClick === 'layout') {
      openTargetLayout();
      return;
    }
    openPanel({ kind: 'device', deviceId });
  };

  const renderStage = (): void => {
    const data = context.getState().data;
    const floorplans = isRecord(data.floorplans) ? data.floorplans : {};
    const plan = floorplans[floor];
    stageHost.replaceChildren();
    if (!isRecord(plan)) {
      stageHost.append(
        el('p', { class: 'plan-empty' }, [`Plan de l’étage « ${floor} » indisponible.`]),
      );
      return;
    }
    const roomsInPlan = asArray(plan.rooms);
    const itemsInPlan = asArray(plan.items);
    if (roomsInPlan.length === 0 && itemsInPlan.length === 0) {
      stageHost.append(el('p', { class: 'plan-empty' }, ['Plan vide.']));
      return;
    }
    const width = positive(plan.width, 1);
    const height = positive(plan.height, 1);
    const stage = el('div', {
      class: 'plan-stage',
      role: 'group',
      'aria-label': `Plan ${asString(plan.name) ?? floor}`,
    });
    stage.style.setProperty('aspect-ratio', `${width} / ${height}`);

    for (const room of roomsInPlan) {
      const roomId = asString(room.roomId);
      if (!roomId) continue;
      const houseRoom = recordById(data.rooms, roomId);
      const name = asString(room.name) ?? asString(houseRoom?.name) ?? roomId;
      const button = el(
        'button',
        {
          type: 'button',
          class: 'plan-room',
          'data-room-id': roomId,
          title: name,
          'aria-label': `Pièce ${name}`,
        },
        [name],
      );
      place(button, room, width, height);
      button.addEventListener('click', () => {
        openPanel({ kind: 'room', roomId });
      });
      stage.append(button);
    }

    for (const item of itemsInPlan) {
      const itemType = asString(item.type) ?? 'item';
      const deviceId = asString(item.deviceId);
      const name = asString(item.name) ?? deviceId ?? itemType;
      if (itemType === 'device' && deviceId) {
        const button = el(
          'button',
          {
            type: 'button',
            class: 'plan-item plan-item-device',
            'data-device-id': deviceId,
            title: name,
            'aria-label': `Appareil ${name}`,
          },
          [el('span', { class: 'plan-item-label' }, [name])],
        );
        placeDevice(button, item, width, height);
        button.addEventListener('click', () => onDeviceClickHandler(deviceId));
        stage.append(button);
      } else {
        const node = el(
          'div',
          {
            class: `plan-item plan-item-${itemType.replace(/[^a-zA-Z0-9_-]/g, '') || 'static'}`,
            title: name,
            'aria-hidden': 'true',
          },
          [el('span', { class: 'plan-item-label' }, [name])],
        );
        place(node, item, width, height);
        stage.append(node);
      }
    }
    stageHost.append(stage);
  };

  const unsubscribe = context.subscribe(renderStage);
  renderStage();

  return {
    element,
    destroy: () => {
      closePanel();
      unsubscribe();
    },
  };
}

