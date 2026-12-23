export type LayoutWidget = Record<string, unknown>;

export type WidgetType =
  | 'button_action'
  | 'switch'
  | 'slider'
  | 'select'
  | 'scene_button'
  | 'list_filter'
  | 'plan'
  | 'tile_group'
  | 'camera_tile'
  | 'push_to_talk';

export type FieldValue = string | number | boolean;
export type WidgetValues = Record<string, FieldValue>;

export interface WidgetFieldOption {
  value: string;
  label: string;
}

export interface WidgetField {
  name: string;
  label: string;
  kind: 'text' | 'number' | 'select' | 'checkbox' | 'textarea';
  options?: WidgetFieldOption[];
  placeholder?: string;
  min?: number;
  max?: number;
  step?: number;
}

export interface WidgetPaletteEntry {
  type: WidgetType;
  label: string;
  description: string;
  idPrefix: string;
  fields: WidgetField[];
  defaults: WidgetValues;
}

const TARGET_KINDS: WidgetFieldOption[] = [
  { value: 'device', label: 'Appareil' },
  { value: 'group', label: 'Groupe' },
  { value: 'scene', label: 'Scène' },
  { value: 'macro', label: 'Macro' },
  { value: 'action', label: 'Action' },
];

const SIZE_OPTIONS: WidgetFieldOption[] = [
  { value: 'small', label: 'Petit' },
  { value: 'normal', label: 'Normal' },
  { value: 'large', label: 'Grand' },
];

const LIST_SOURCES: WidgetFieldOption[] = [
  { value: 'devices', label: 'Appareils' },
  { value: 'actions', label: 'Actions' },
  { value: 'scenes', label: 'Scènes' },
  { value: 'groups', label: 'Groupes' },
  { value: 'macros', label: 'Macros' },
  { value: 'cameras', label: 'Caméras' },
];

const SORT_OPTIONS: WidgetFieldOption[] = [
  { value: 'name', label: 'Nom' },
  { value: 'room', label: 'Pièce' },
  { value: 'recent', label: 'Récent' },
];

export const WIDGET_PALETTE: WidgetPaletteEntry[] = [
  {
    type: 'button_action',
    label: 'Bouton d’action',
    description: 'Bouton qui commande un appareil, un groupe, une scène, une macro ou une action.',
    idPrefix: 'bouton',
    fields: [
      { name: 'label', label: 'Libellé', kind: 'text', placeholder: 'Lampe salon' },
      { name: 'icon', label: 'Icône (optionnel)', kind: 'text' },
      { name: 'targetKind', label: 'Type de cible', kind: 'select', options: TARGET_KINDS },
      { name: 'targetId', label: 'Identifiant de la cible', kind: 'text', placeholder: 'salon-lampe-01' },
      { name: 'targetAction', label: 'Action', kind: 'text', placeholder: 'toggle' },
      { name: 'requiresConfirmation', label: 'Demander confirmation', kind: 'checkbox' },
      { name: 'size', label: 'Taille', kind: 'select', options: SIZE_OPTIONS },
      { name: 'color', label: 'Couleur (optionnel)', kind: 'text', placeholder: '#3dd6c6' },
    ],
    defaults: {
      label: 'Bouton',
      icon: '',
      targetKind: 'device',
      targetId: '',
      targetAction: 'toggle',
      requiresConfirmation: false,
      size: 'normal',
      color: '',
    },
  },
  {
    type: 'switch',
    label: 'Interrupteur',
    description: 'Interrupteur marche/arrêt pour un appareil.',
    idPrefix: 'interrupteur',
    fields: [
      { name: 'deviceId', label: 'Appareil', kind: 'text', placeholder: 'salon-lampe-01' },
      { name: 'label', label: 'Libellé', kind: 'text', placeholder: 'Lampe salon' },
      { name: 'icon', label: 'Icône (optionnel)', kind: 'text' },
    ],
    defaults: { deviceId: '', label: 'Interrupteur', icon: '' },
  },
  {
    type: 'slider',
    label: 'Curseur',
    description: 'Réglage continu d’une valeur (niveau, position, volume).',
    idPrefix: 'curseur',
    fields: [
      { name: 'deviceId', label: 'Appareil', kind: 'text', placeholder: 'salon-lampe-01' },
      { name: 'label', label: 'Libellé', kind: 'text', placeholder: 'Niveau' },
      { name: 'action', label: 'Action', kind: 'text', placeholder: 'setLevel' },
      { name: 'minimum', label: 'Minimum', kind: 'number', min: 0, max: 1000, step: 1 },
      { name: 'maximum', label: 'Maximum', kind: 'number', min: 0, max: 1000, step: 1 },
      { name: 'step', label: 'Pas', kind: 'number', min: 0, max: 100, step: 1 },
    ],
    defaults: {
      deviceId: '',
      label: 'Curseur',
      action: 'setLevel',
      minimum: 0,
      maximum: 100,
      step: 1,
    },
  },
  {
    type: 'select',
    label: 'Sélecteur',
    description: 'Choix d’une valeur parmi une liste (mode, source).',
    idPrefix: 'selecteur',
    fields: [
      { name: 'deviceId', label: 'Appareil', kind: 'text', placeholder: 'salon-lampe-01' },
      { name: 'label', label: 'Libellé', kind: 'text', placeholder: 'Mode' },
      { name: 'action', label: 'Action', kind: 'text', placeholder: 'setMode' },
      {
        name: 'optionsText',
        label: 'Options (une par ligne, valeur=Libellé)',
        kind: 'textarea',
        placeholder: 'confort=Confort\nnuit=Nuit',
      },
    ],
    defaults: {
      deviceId: '',
      label: 'Sélecteur',
      action: 'setMode',
      optionsText: 'confort=Confort',
    },
  },
  {
    type: 'scene_button',
    label: 'Bouton de scène',
    description: 'Lance une scène.',
    idPrefix: 'scene',
    fields: [
      { name: 'sceneId', label: 'Scène', kind: 'text', placeholder: 'scene-soir' },
      { name: 'label', label: 'Libellé', kind: 'text', placeholder: 'Soirée' },
      { name: 'icon', label: 'Icône (optionnel)', kind: 'text' },
      { name: 'size', label: 'Taille', kind: 'select', options: SIZE_OPTIONS },
    ],
    defaults: { sceneId: '', label: 'Scène', icon: '', size: 'normal' },
  },
  {
    type: 'list_filter',
    label: 'Liste à filtres',
    description: 'Liste d’appareils, scènes, actions, groupes, macros ou caméras avec filtres.',
    idPrefix: 'liste',
    fields: [
      { name: 'source', label: 'Source', kind: 'select', options: LIST_SOURCES },
      { name: 'title', label: 'Titre (optionnel)', kind: 'text', placeholder: 'Appareils' },
      { name: 'allowFilterChange', label: 'Autoriser les filtres', kind: 'checkbox' },
      { name: 'sort', label: 'Tri', kind: 'select', options: SORT_OPTIONS },
      { name: 'roomId', label: 'Filtre pièce (optionnel)', kind: 'text' },
      { name: 'type', label: 'Filtre type (optionnel)', kind: 'text' },
      { name: 'state', label: 'Filtre état (optionnel)', kind: 'text' },
      { name: 'q', label: 'Recherche initiale (optionnel)', kind: 'text' },
    ],
    defaults: {
      source: 'devices',
      title: '',
      allowFilterChange: true,
      sort: 'name',
      roomId: '',
      type: '',
      state: '',
      q: '',
    },
  },
  {
    type: 'plan',
    label: 'Plan',
    description: 'Plan 2D interactif d’un étage.',
    idPrefix: 'plan',
    fields: [
      { name: 'floor', label: 'Étage', kind: 'text', placeholder: '0' },
      { name: 'title', label: 'Titre (optionnel)', kind: 'text', placeholder: 'Rez-de-chaussée' },
      {
        name: 'onDeviceClick',
        label: 'Clic sur un appareil',
        kind: 'select',
        options: [
          { value: 'popup', label: 'Ouvrir la commande' },
          { value: 'layout', label: 'Ouvrir un écran' },
        ],
      },
      { name: 'targetLayoutId', label: 'Écran cible (optionnel)', kind: 'text' },
    ],
    defaults: { floor: '0', title: '', onDeviceClick: 'popup', targetLayoutId: '' },
  },
  {
    type: 'tile_group',
    label: 'Groupe de tuiles',
    description: 'Groupe de boutons d’action affichés en grille.',
    idPrefix: 'tuiles',
    fields: [
      { name: 'title', label: 'Titre (optionnel)', kind: 'text', placeholder: 'Raccourcis' },
      { name: 'columns', label: 'Colonnes', kind: 'number', min: 1, max: 6, step: 1 },
      {
        name: 'itemsText',
        label: 'Boutons (un par ligne, type:id=Libellé)',
        kind: 'textarea',
        placeholder: 'device:salon-lampe-01=Lampe salon\ngroup:salon=Salon',
      },
    ],
    defaults: { title: 'Raccourcis', columns: 2, itemsText: '' },
  },
  {
    type: 'camera_tile',
    label: 'Tuile caméra',
    description: 'Flux ou capture d’une caméra.',
    idPrefix: 'camera',
    fields: [
      { name: 'cameraId', label: 'Caméra', kind: 'text', placeholder: 'camera-salon' },
      { name: 'title', label: 'Titre (optionnel)', kind: 'text' },
      {
        name: 'mode',
        label: 'Mode',
        kind: 'select',
        options: [
          { value: 'stream', label: 'Flux vidéo' },
          { value: 'snapshot', label: 'Capture' },
        ],
      },
    ],
    defaults: { cameraId: '', title: '', mode: 'stream' },
  },
  {
    type: 'push_to_talk',
    label: 'Bouton « Parler »',
    description: 'Bouton de commande vocale.',
    idPrefix: 'parler',
    fields: [{ name: 'label', label: 'Libellé', kind: 'text', placeholder: 'Parler' }],
    defaults: { label: 'Parler' },
  },
];

const PALETTE_BY_TYPE = new Map(WIDGET_PALETTE.map((entry) => [entry.type, entry]));

function isWidgetType(value: unknown): value is WidgetType {
  return typeof value === 'string' && PALETTE_BY_TYPE.has(value as WidgetType);
}

export function paletteEntry(type: WidgetType): WidgetPaletteEntry {
  const entry = PALETTE_BY_TYPE.get(type);
  if (!entry) throw new Error(`Type de widget inconnu : ${type}`);
  return entry;
}

export function widgetTypeLabel(type: string): string {
  const entry = PALETTE_BY_TYPE.get(type as WidgetType);
  return entry ? entry.label : type || 'Widget';
}

export function defaultValues(entry: WidgetPaletteEntry): WidgetValues {
  return { ...entry.defaults };
}

export function createWidgetId(type: WidgetType, usedIds: Iterable<string>): string {
  const used = new Set(usedIds);
  const prefix = paletteEntry(type).idPrefix;
  let index = 1;
  while (used.has(`${prefix}_${index}`)) index += 1;
  return `${prefix}_${index}`;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

function stringValue(value: unknown): string {
  return typeof value === 'string' ? value : '';
}

function isOption(options: WidgetFieldOption[], value: string): boolean {
  return options.some((option) => option.value === value);
}

function text(values: WidgetValues, name: string): string {
  const value = values[name];
  if (typeof value === 'string') return value.trim();
  if (typeof value === 'number' && Number.isFinite(value)) return String(value);
  return '';
}

function numberValue(values: WidgetValues, name: string, fallback: number): number {
  const value = values[name];
  if (typeof value === 'number' && Number.isFinite(value)) return value;
  if (typeof value === 'string' && value.trim() !== '') {
    const parsed = Number(value);
    if (Number.isFinite(parsed)) return parsed;
  }
  return fallback;
}

function boolValue(values: WidgetValues, name: string, fallback = false): boolean {
  const value = values[name];
  return typeof value === 'boolean' ? value : fallback;
}

function normalizeSize(value: string): 'small' | 'normal' | 'large' {
  return value === 'small' || value === 'large' ? value : 'normal';
}

function parseOptions(raw: string): { value: string; label: string }[] {
  const options: { value: string; label: string }[] = [];
  for (const line of raw.split(/\r?\n/)) {
    const trimmed = line.trim();
    if (!trimmed) continue;
    const eq = trimmed.indexOf('=');
    const value = (eq >= 0 ? trimmed.slice(0, eq) : trimmed).trim();
    const label = (eq >= 0 ? trimmed.slice(eq + 1) : trimmed).trim();
    if (value && label) options.push({ value, label });
  }
  return options;
}

function parseTileItems(raw: string): LayoutWidget[] | null {
  const items: LayoutWidget[] = [];
  for (const line of raw.split(/\r?\n/)) {
    const trimmed = line.trim();
    if (!trimmed) continue;
    const eq = trimmed.indexOf('=');
    if (eq < 0) return null;
    const left = trimmed.slice(0, eq).trim();
    const label = trimmed.slice(eq + 1).trim();
    const colon = left.indexOf(':');
    const kind = colon >= 0 ? left.slice(0, colon).trim() : '';
    const targetId = colon >= 0 ? left.slice(colon + 1).trim() : '';
    if (!label || !targetId || !isOption(TARGET_KINDS, kind)) return null;
    items.push({ type: 'button_action', label, target: { kind, id: targetId } });
  }
  return items.length > 0 ? items : null;
}

function serializeTileItems(items: unknown): string {
  if (!Array.isArray(items)) return '';
  return items
    .filter(isRecord)
    .map((item) => {
      const target = isRecord(item.target) ? item.target : {};
      const kind = stringValue(target.kind).trim();
      const targetId = stringValue(target.id).trim();
      const label = stringValue(item.label).trim();
      return kind && targetId && label ? `${kind}:${targetId}=${label}` : '';
    })
    .filter(Boolean)
    .join('\n');
}

export function buildWidget(
  type: WidgetType,
  values: WidgetValues,
  id: string,
): { widget: LayoutWidget | null; errors: Record<string, string> } {
  const errors: Record<string, string> = {};
  const hasErrors = (): boolean => Object.keys(errors).length > 0;
  const fail = () => ({ widget: null, errors });
  const required = (key: string, label: string): string => {
    const value = text(values, key);
    if (!value) errors[key] = `${label} obligatoire.`;
    return value;
  };
  const base: LayoutWidget = { id, type };

  switch (type) {
    case 'button_action': {
      const label = required('label', 'Libellé');
      const kind = text(values, 'targetKind');
      const targetId = required('targetId', 'Identifiant de la cible');
      if (!isOption(TARGET_KINDS, kind)) errors.targetKind = 'Type de cible invalide.';
      if (hasErrors()) return fail();
      const target: LayoutWidget = { kind, id: targetId };
      const action = text(values, 'targetAction');
      if (action) target.action = action;
      const widget: LayoutWidget = {
        ...base,
        label,
        target,
        requiresConfirmation: boolValue(values, 'requiresConfirmation'),
        size: normalizeSize(text(values, 'size')),
      };
      const icon = text(values, 'icon');
      if (icon) widget.icon = icon;
      const color = text(values, 'color');
      if (color) widget.color = color;
      return { widget, errors };
    }
    case 'switch': {
      const deviceId = required('deviceId', 'Appareil');
      const label = required('label', 'Libellé');
      if (hasErrors()) return fail();
      const widget: LayoutWidget = { ...base, deviceId, label };
      const icon = text(values, 'icon');
      if (icon) widget.icon = icon;
      return { widget, errors };
    }
    case 'slider': {
      const deviceId = required('deviceId', 'Appareil');
      const label = required('label', 'Libellé');
      const minimum = numberValue(values, 'minimum', 0);
      const maximum = numberValue(values, 'maximum', 100);
      const step = numberValue(values, 'step', 1);
      if (minimum >= maximum) errors.minimum = 'Le minimum doit être inférieur au maximum.';
      if (step <= 0) errors.step = 'Le pas doit être strictement positif.';
      if (hasErrors()) return fail();
      return {
        widget: {
          ...base,
          deviceId,
          label,
          action: text(values, 'action') || 'setLevel',
          minimum,
          maximum,
          step,
        },
        errors,
      };
    }
    case 'select': {
      const deviceId = required('deviceId', 'Appareil');
      const label = required('label', 'Libellé');
      const action = required('action', 'Action');
      const options = parseOptions(text(values, 'optionsText'));
      if (options.length === 0) {
        errors.optionsText = 'Ajoutez au moins une option (valeur=Libellé).';
      }
      if (hasErrors()) return fail();
      return { widget: { ...base, deviceId, label, action, options }, errors };
    }
    case 'scene_button': {
      const sceneId = required('sceneId', 'Scène');
      const label = required('label', 'Libellé');
      if (hasErrors()) return fail();
      const widget: LayoutWidget = {
        ...base,
        sceneId,
        label,
        size: normalizeSize(text(values, 'size')),
      };
      const icon = text(values, 'icon');
      if (icon) widget.icon = icon;
      return { widget, errors };
    }
    case 'list_filter': {
      const source = text(values, 'source');
      if (!isOption(LIST_SOURCES, source)) errors.source = 'Source de liste invalide.';
      const sort = text(values, 'sort');
      if (!isOption(SORT_OPTIONS, sort)) errors.sort = 'Tri invalide.';
      if (hasErrors()) return fail();
      const widget: LayoutWidget = {
        ...base,
        source,
        allowFilterChange: boolValue(values, 'allowFilterChange', true),
        sort,
      };
      const title = text(values, 'title');
      if (title) widget.title = title;
      const filters: LayoutWidget = {};
      for (const key of ['type', 'roomId', 'state', 'q']) {
        const value = text(values, key);
        if (value) filters[key] = value;
      }
      if (Object.keys(filters).length > 0) widget.filters = filters;
      return { widget, errors };
    }
    case 'plan': {
      const floor = required('floor', 'Étage');
      if (hasErrors()) return fail();
      const widget: LayoutWidget = { ...base, floor, onDeviceClick: 'popup' };
      const title = text(values, 'title');
      if (title) widget.title = title;
      const onDeviceClick = text(values, 'onDeviceClick');
      if (onDeviceClick === 'popup' || onDeviceClick === 'layout') {
        widget.onDeviceClick = onDeviceClick;
      }
      const targetLayoutId = text(values, 'targetLayoutId');
      if (targetLayoutId) widget.targetLayoutId = targetLayoutId;
      return { widget, errors };
    }
    case 'tile_group': {
      const columns = numberValue(values, 'columns', 2);
      if (!Number.isInteger(columns) || columns < 1 || columns > 6) {
        errors.columns = 'Entier de 1 à 6 attendu.';
      }
      const items = parseTileItems(stringValue(values.itemsText));
      if (!items) {
        errors.itemsText = 'Format attendu : type:id=Libellé (une ligne par bouton).';
      } else if (items.length > 50) {
        errors.itemsText = '50 boutons maximum.';
      }
      if (hasErrors() || !items) return fail();
      const widget: LayoutWidget = {
        ...base,
        columns,
        items: items.map((item, index) => ({ id: `${id}_item_${index + 1}`, ...item })),
      };
      const title = text(values, 'title');
      if (title) widget.title = title;
      return { widget, errors };
    }
    case 'camera_tile': {
      const cameraId = required('cameraId', 'Caméra');
      if (hasErrors()) return fail();
      const widget: LayoutWidget = {
        ...base,
        cameraId,
        mode: text(values, 'mode') === 'snapshot' ? 'snapshot' : 'stream',
      };
      const title = text(values, 'title');
      if (title) widget.title = title;
      return { widget, errors };
    }
    case 'push_to_talk': {
      return {
        widget: { ...base, label: text(values, 'label') || 'Parler' },
        errors,
      };
    }
  }
}

export function valuesFromWidget(
  widget: LayoutWidget,
): { type: WidgetType; values: WidgetValues } | null {
  if (!isWidgetType(widget.type)) return null;
  const type = widget.type;
  const values: WidgetValues = defaultValues(paletteEntry(type));
  const copyText = (key: string): void => {
    const raw = widget[key];
    if (typeof raw === 'string') values[key] = raw;
    else if (typeof raw === 'number' && Number.isFinite(raw)) values[key] = String(raw);
  };

  switch (type) {
    case 'button_action': {
      copyText('label');
      copyText('icon');
      const target = isRecord(widget.target) ? widget.target : {};
      values.targetKind = stringValue(target.kind) || 'device';
      values.targetId = stringValue(target.id);
      values.targetAction = stringValue(target.action);
      values.requiresConfirmation = widget.requiresConfirmation === true;
      values.size = normalizeSize(stringValue(widget.size));
      values.color = stringValue(widget.color);
      break;
    }
    case 'switch': {
      copyText('deviceId');
      copyText('label');
      copyText('icon');
      break;
    }
    case 'slider': {
      copyText('deviceId');
      copyText('label');
      copyText('action');
      copyText('minimum');
      copyText('maximum');
      copyText('step');
      break;
    }
    case 'select': {
      copyText('deviceId');
      copyText('label');
      copyText('action');
      const options = Array.isArray(widget.options) ? widget.options.filter(isRecord) : [];
      values.optionsText = options
        .map((option) => {
          const value = stringValue(option.value).trim();
          const label = stringValue(option.label).trim() || value;
          return value ? `${value}=${label}` : '';
        })
        .filter(Boolean)
        .join('\n');
      break;
    }
    case 'scene_button': {
      copyText('sceneId');
      copyText('label');
      copyText('icon');
      copyText('size');
      break;
    }
    case 'list_filter': {
      copyText('source');
      copyText('title');
      values.allowFilterChange = widget.allowFilterChange !== false;
      copyText('sort');
      const filters = isRecord(widget.filters) ? widget.filters : {};
      for (const key of ['roomId', 'type', 'state', 'q']) {
        values[key] = stringValue(filters[key]);
      }
      break;
    }
    case 'plan': {
      copyText('floor');
      copyText('title');
      copyText('onDeviceClick');
      copyText('targetLayoutId');
      break;
    }
    case 'tile_group': {
      copyText('title');
      copyText('columns');
      values.itemsText = serializeTileItems(widget.items);
      break;
    }
    case 'camera_tile': {
      copyText('cameraId');
      copyText('title');
      copyText('mode');
      break;
    }
    case 'push_to_talk': {
      copyText('label');
      break;
    }
  }
  return { type, values };
}

export function validateLayoutWidget(widget: LayoutWidget): Record<string, string> {
  const parsed = valuesFromWidget(widget);
  if (!parsed) return { type: 'Type de widget inconnu.' };
  const id = typeof widget.id === 'string' ? widget.id.trim() : '';
  const errors: Record<string, string> = {};
  if (!id) errors.id = 'Identifiant requis.';
  else if (id.length > 64) errors.id = 'Identifiant trop long (64 caractères maximum).';
  const built = buildWidget(parsed.type, parsed.values, id || 'widget');
  return { ...built.errors, ...errors };
}

export function widgetSummary(widget: LayoutWidget): string {
  const type = typeof widget.type === 'string' ? widget.type : '';
  switch (type) {
    case 'button_action': {
      const label = stringValue(widget.label) || 'Bouton';
      const target = isRecord(widget.target) ? widget.target : {};
      const kind = stringValue(target.kind);
      const id = stringValue(target.id);
      return kind && id ? `${label} → ${kind}:${id}` : label;
    }
    case 'switch':
    case 'slider':
    case 'select':
      return stringValue(widget.label) || widgetTypeLabel(type);
    case 'scene_button': {
      const label = stringValue(widget.label) || 'Scène';
      const sceneId = stringValue(widget.sceneId);
      return sceneId ? `${label} → ${sceneId}` : label;
    }
    case 'list_filter': {
      const title = stringValue(widget.title) || widgetTypeLabel(type);
      const source = stringValue(widget.source);
      return source ? `${title} (${source})` : title;
    }
    case 'plan': {
      const floor = stringValue(widget.floor);
      const title = stringValue(widget.title) || widgetTypeLabel(type);
      return floor ? `${title} · étage ${floor}` : title;
    }
    case 'tile_group': {
      const title = stringValue(widget.title) || widgetTypeLabel(type);
      const count = Array.isArray(widget.items) ? widget.items.length : 0;
      return count > 0 ? `${title} (${count})` : title;
    }
    case 'camera_tile':
      return stringValue(widget.cameraId)
        ? `Caméra ${stringValue(widget.cameraId)}`
        : widgetTypeLabel(type);
    case 'push_to_talk':
      return stringValue(widget.label) || 'Parler';
    default:
      return widgetTypeLabel(type);
  }
}
