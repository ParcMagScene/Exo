import {
  createLayout as apiCreateLayout,
  deleteLayout as apiDeleteLayout,
  duplicateLayout as apiDuplicateLayout,
  listLayouts as apiListLayouts,
  updateLayout as apiUpdateLayout,
} from '../api/auth';
import type { LayoutPayload, LayoutResponse, Role } from '../api/http';
import { validateLayoutWidget, type LayoutWidget } from './widget-palette';

export type LayoutDevice = 'mobile' | 'desktop' | 'panel' | 'any';

export interface LayoutDraft {
  layoutId?: string;
  revision?: number;
  name: string;
  description: string;
  device: LayoutDevice;
  role: '' | Role;
  mode: string;
  isDefault: boolean;
  widgets: LayoutWidget[];
}

export interface LayoutValidation {
  ok: boolean;
  errors: Record<string, string>;
}

export interface LayoutEditorApi {
  list(): Promise<LayoutResponse[]>;
  create(draft: LayoutDraft): Promise<LayoutResponse>;
  update(draft: LayoutDraft): Promise<LayoutResponse>;
  remove(layoutId: string): Promise<void>;
  duplicate(layoutId: string, name: string): Promise<LayoutResponse>;
}

const DEVICES: LayoutDevice[] = ['mobile', 'desktop', 'panel', 'any'];
const ROLES: Role[] = ['lecture', 'pilotage', 'administration'];

function isRecord(value: unknown): value is Record<string, unknown> {
  return !!value && typeof value === 'object' && !Array.isArray(value);
}

export function emptyLayoutDraft(): LayoutDraft {
  return {
    name: '',
    description: '',
    device: 'any',
    role: '',
    mode: '',
    isDefault: false,
    widgets: [],
  };
}

export function draftFromLayout(layout: LayoutResponse): LayoutDraft {
  const device =
    typeof layout.device === 'string' && DEVICES.includes(layout.device as LayoutDevice)
      ? (layout.device as LayoutDevice)
      : 'any';
  const role =
    typeof layout.role === 'string' && ROLES.includes(layout.role as Role)
      ? (layout.role as Role)
      : '';
  const widgets = Array.isArray(layout.widgets)
    ? layout.widgets.filter(isRecord).map((widget) => ({ ...widget }))
    : [];
  return {
    layoutId: layout.layoutId,
    revision: typeof layout.revision === 'number' ? layout.revision : undefined,
    name: typeof layout.name === 'string' ? layout.name : '',
    description: typeof layout.description === 'string' ? layout.description : '',
    device,
    role,
    mode: typeof layout.mode === 'string' ? layout.mode : '',
    isDefault: layout.isDefault === true,
    widgets,
  };
}

export function buildLayoutPayload(
  draft: LayoutDraft,
  options: { includeRevision?: boolean } = {},
): LayoutPayload {
  const payload: LayoutPayload = {
    name: draft.name.trim(),
    description: draft.description.trim(),
    device: draft.device,
    widgets: draft.widgets,
    isDefault: draft.isDefault,
  };
  if (draft.role) payload.role = draft.role;
  const mode = draft.mode.trim();
  // En mise à jour, le mode vide est envoyé pour effacer l'ancienne valeur.
  if (mode || options.includeRevision) payload.mode = mode;
  if (options.includeRevision && draft.revision !== undefined) {
    payload.revision = draft.revision;
  }
  return payload;
}

export function validateLayoutDraft(draft: LayoutDraft): LayoutValidation {
  const errors: Record<string, string> = {};
  const name = draft.name.trim();
  if (!name) errors.name = 'Le nom de l’écran est obligatoire.';
  else if (name.length > 80) errors.name = 'Nom trop long (80 caractères maximum).';
  if (!DEVICES.includes(draft.device)) errors.device = 'Appareil invalide.';
  if (draft.role && !ROLES.includes(draft.role)) errors.role = 'Rôle invalide.';
  if (draft.description.trim().length > 1000) {
    errors.description = 'Description trop longue (1000 caractères maximum).';
  }
  if (draft.mode.trim().length > 32) errors.mode = 'Mode trop long (32 caractères maximum).';
  if (
    draft.layoutId &&
    !(typeof draft.revision === 'number' && Number.isInteger(draft.revision) && draft.revision >= 1)
  ) {
    errors.revision = 'Révision de l’écran requise pour la mise à jour.';
  }
  if (draft.widgets.length > 50) errors.widgets = '50 widgets maximum par écran.';

  const seenIds = new Set<string>();
  const checkIds = (widget: LayoutWidget, path: string): void => {
    const id = typeof widget.id === 'string' ? widget.id.trim() : '';
    if (!id) errors[`${path}.id`] = 'Identifiant de widget requis.';
    else if (id.length > 64) errors[`${path}.id`] = 'Identifiant trop long (64 caractères maximum).';
    else if (seenIds.has(id)) errors[`${path}.id`] = 'Identifiant de widget en double.';
    else seenIds.add(id);
    if (widget.type === 'tile_group' && Array.isArray(widget.items)) {
      widget.items.forEach((item, index) => {
        if (isRecord(item)) checkIds(item, `${path}.items[${index}]`);
      });
    }
  };

  draft.widgets.forEach((widget, index) => {
    const path = `widgets[${index}]`;
    checkIds(widget, path);
    for (const [field, message] of Object.entries(validateLayoutWidget(widget))) {
      if (field !== 'id') errors[`${path}.${field}`] = message;
    }
  });

  return { ok: Object.keys(errors).length === 0, errors };
}

export function createLayoutEditorApi(): LayoutEditorApi {
  return {
    list: () => apiListLayouts(),
    create: (draft) => apiCreateLayout(buildLayoutPayload(draft)),
    update: (draft) => {
      if (!draft.layoutId) return Promise.reject(new Error('Écran sans identifiant.'));
      return apiUpdateLayout(
        draft.layoutId,
        buildLayoutPayload(draft, { includeRevision: true }),
      );
    },
    remove: (layoutId) => apiDeleteLayout(layoutId),
    duplicate: (layoutId, name) => apiDuplicateLayout(layoutId, name),
  };
}
