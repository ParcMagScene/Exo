import { el } from '../ui/dom';
import {
  EMPTY_FILTERS,
  ListFilterStore,
  filterOptions,
  filterSourceItems,
  isFilterSort,
  isFilterSource,
  type FilterOption,
  type FilterSource,
} from '../store/filters';
import { renderPlanTargetView, type PlanTargetView, type PlanViewHandle } from '../views/plan-view';
import {
  asString,
  isRecord,
  widgetId,
  type WidgetContext,
  type WidgetHandle,
  type WidgetRecord,
} from './common';

const DEFAULT_TITLES: Record<FilterSource, string> = {
  devices: 'Appareils',
  actions: 'Actions',
  scenes: 'Scènes',
  groups: 'Groupes',
  macros: 'Macros',
  cameras: 'Caméras',
};

function targetForItem(source: FilterSource, itemId: string): PlanTargetView | null {
  switch (source) {
    case 'devices':
      return { kind: 'device', deviceId: itemId };
    case 'actions':
      return { kind: 'action', actionId: itemId };
    case 'scenes':
      return { kind: 'scene', sceneId: itemId };
    case 'groups':
      return { kind: 'group', groupId: itemId };
    case 'macros':
      return { kind: 'macro', macroId: itemId };
    case 'cameras':
      return { kind: 'camera', cameraId: itemId };
    default:
      return null;
  }
}

function supportsRooms(source: FilterSource): boolean {
  return source === 'devices' || source === 'cameras';
}

function supportsTypes(source: FilterSource): boolean {
  return source === 'devices' || source === 'actions' || source === 'cameras';
}

function supportsStates(source: FilterSource): boolean {
  return source === 'devices' || source === 'cameras';
}

function createSelect(label: string, allLabel: string): HTMLSelectElement {
  const select = el('select', { class: 'select list-filter-select', 'aria-label': label });
  select.setAttribute('data-all-label', allLabel);
  return select;
}

function fillSelect(
  select: HTMLSelectElement,
  allLabel: string,
  options: FilterOption[],
  selected: string,
): void {
  const choices = [...options];
  if (selected && !choices.some((option) => option.value === selected)) {
    choices.push({ value: selected, label: selected });
  }
  select.replaceChildren(
    el('option', { value: '' }, [allLabel]),
    ...choices.map((option) => el('option', { value: option.value }, [option.label])),
  );
  select.value = selected;
}

export function renderListFilter(widget: WidgetRecord, context: WidgetContext): WidgetHandle {
  const id = widgetId(widget);
  const rawSource = asString(widget.source);
  if (!isFilterSource(rawSource)) {
    return {
      element: el('section', { class: 'widget widget-list-filter', 'data-widget-id': id }, [
        el('p', { class: 'widget-status', role: 'status', 'data-state': 'error' }, [
          'Source de liste invalide.',
        ]),
      ]),
    };
  }
  const source: FilterSource = rawSource;
  const title = asString(widget.title) ?? DEFAULT_TITLES[source];
  const allowFilterChange = widget.allowFilterChange !== false;
  const rawSort = asString(widget.sort);
  const sort = isFilterSort(rawSort) ? rawSort : 'name';
  const filterStore = new ListFilterStore(widget.filters ?? EMPTY_FILTERS);

  const titleNode = el('h3', { class: 'widget-label' }, [title]);
  const countNode = el('span', { class: 'list-filter-count', role: 'status', 'aria-live': 'polite' });
  const header = el('div', { class: 'list-filter-header' }, [titleNode, countNode]);
  const controls = el('div', { class: 'list-filter-controls' });
  const list = el('ul', { class: 'list-filter-items' });
  const panelHost = el('div', { class: 'list-filter-panel-host' });

  let searchInput: HTMLInputElement | null = null;
  let roomSelect: HTMLSelectElement | null = null;
  let typeSelect: HTMLSelectElement | null = null;
  let stateSelect: HTMLSelectElement | null = null;

  if (allowFilterChange) {
    const initial = filterStore.get();
    const field = (label: string, className: string, control: HTMLElement): HTMLElement =>
      el('label', { class: `list-filter-field ${className}` }, [
        el('span', { class: 'list-filter-field-label' }, [label]),
        control,
      ]);
    searchInput = el('input', {
      type: 'search',
      class: 'input list-filter-search',
      placeholder: 'Rechercher…',
      'aria-label': 'Rechercher',
      autocomplete: 'off',
    });
    searchInput.value = initial.q;
    searchInput.addEventListener('input', () => {
      filterStore.set({ q: searchInput?.value ?? '' });
    });
    controls.append(field('Rechercher', 'list-filter-field-search', searchInput));

    if (supportsRooms(source)) {
      roomSelect = createSelect('Pièce', 'Toutes les pièces');
      roomSelect.addEventListener('change', () => {
        filterStore.set({ roomId: roomSelect?.value ?? '' });
      });
      controls.append(field('Pièce', 'list-filter-field-room', roomSelect));
    }
    if (supportsTypes(source)) {
      typeSelect = createSelect('Type', 'Tous les types');
      typeSelect.addEventListener('change', () => {
        filterStore.set({ type: typeSelect?.value ?? '' });
      });
      controls.append(field('Type', 'list-filter-field-type', typeSelect));
    }
    if (supportsStates(source)) {
      stateSelect = createSelect('État', 'Tous les états');
      stateSelect.addEventListener('change', () => {
        filterStore.set({ state: stateSelect?.value ?? '' });
      });
      controls.append(field('État', 'list-filter-field-state', stateSelect));
    }
  }

  const children: HTMLElement[] = [header];
  if (allowFilterChange) children.push(controls);
  children.push(list, panelHost);
  const element = el(
    'section',
    { class: 'widget widget-list-filter', 'data-widget-id': id },
    children,
  );

  let panelHandle: PlanViewHandle | null = null;
  const closePanel = (): void => {
    panelHandle?.destroy();
    panelHandle = null;
    panelHost.replaceChildren();
  };
  const openPanel = (target: PlanTargetView): void => {
    closePanel();
    panelHandle = renderPlanTargetView(target, {
      context,
      onClose: closePanel,
      onOpenTarget: openPanel,
    });
    panelHost.replaceChildren(panelHandle.element);
  };

  const updateSelects = (): void => {
    const options = filterOptions(context.getState().data, source);
    const current = filterStore.get();
    if (roomSelect) fillSelect(roomSelect, 'Toutes les pièces', options.rooms, current.roomId);
    if (typeSelect) fillSelect(typeSelect, 'Tous les types', options.types, current.type);
    if (stateSelect) fillSelect(stateSelect, 'Tous les états', options.states, current.state);
  };

  const renderItems = (): void => {
    const state = context.getState();
    const items = filterSourceItems(state.data, source, filterStore.get(), sort);
    countNode.textContent =
      items.length === 0
        ? 'Aucun résultat'
        : `${items.length} résultat${items.length > 1 ? 's' : ''}`;
    list.replaceChildren();
    if (items.length === 0) {
      list.append(el('li', { class: 'list-filter-empty' }, ['Aucun résultat.']));
      return;
    }
    for (const item of items) {
      const metaParts: string[] = [];
      if (item.type) metaParts.push(item.type);
      if (item.roomName) metaParts.push(item.roomName);
      if (source === 'devices') {
        const rawState = isRecord(item.raw.state) ? item.raw.state : {};
        if (typeof rawState.on === 'boolean') metaParts.push(rawState.on ? 'Allumé' : 'Éteint');
        if (item.online === false) metaParts.push('Hors ligne');
      } else if (item.online !== null) {
        metaParts.push(item.online ? 'En ligne' : 'Hors ligne');
      }
      if (item.description) metaParts.push(item.description);
      const button = el(
        'button',
        {
          type: 'button',
          class: 'list-filter-item',
          'data-item-id': item.id,
          'data-item-source': source,
        },
        [
          el('span', { class: 'list-filter-item-name' }, [item.name]),
          metaParts.length > 0
            ? el('span', { class: 'list-filter-item-meta' }, [metaParts.join(' · ')])
            : null,
        ],
      );
      button.addEventListener('click', () => {
        const target = targetForItem(source, item.id);
        if (target) openPanel(target);
      });
      list.append(el('li', { class: 'list-filter-item-row' }, [button]));
    }
  };

  const refresh = (): void => {
    updateSelects();
    renderItems();
  };
  const unsubscribeFilters = filterStore.subscribe(() => {
    closePanel();
    refresh();
  });
  const unsubscribeContext = context.subscribe(refresh);
  refresh();

  return {
    element,
    destroy: () => {
      closePanel();
      unsubscribeFilters();
      unsubscribeContext();
    },
  };
}
