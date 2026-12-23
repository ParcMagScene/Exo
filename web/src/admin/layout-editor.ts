import { SessionExpiredError } from '../api/auth';
import { ApiError, type LayoutResponse } from '../api/http';
import { el } from '../ui/dom';
import {
  createLayoutEditorApi,
  draftFromLayout,
  emptyLayoutDraft,
  validateLayoutDraft,
  type LayoutDevice,
  type LayoutDraft,
  type LayoutEditorApi,
} from './layout-api';
import {
  WIDGET_PALETTE,
  buildWidget,
  createWidgetId,
  defaultValues,
  paletteEntry,
  valuesFromWidget,
  widgetSummary,
  widgetTypeLabel,
  type LayoutWidget,
  type WidgetField,
  type WidgetPaletteEntry,
  type WidgetType,
  type WidgetValues,
} from './widget-palette';

export interface LayoutEditorOptions {
  onClose: () => void;
  onSessionExpired?: (message: string) => void;
  api?: LayoutEditorApi;
}

export interface LayoutEditorHandle {
  element: HTMLElement;
  destroy: () => void;
}

interface EditingWidget {
  id: string;
  type: WidgetType;
  values: WidgetValues;
}

const DEVICE_LABELS: Record<LayoutDevice, string> = {
  any: 'Tous les appareils',
  mobile: 'Téléphone / tablette',
  desktop: 'Ordinateur',
  panel: 'Platine',
};

const ROLE_LABELS: Record<string, string> = {
  lecture: 'Lecture',
  pilotage: 'Pilotage',
  administration: 'Administration',
};

const COPY_SUFFIX = ' (copie)';

function duplicateName(name: string): string {
  const trimmed = name.trim();
  if (trimmed.length + COPY_SUFFIX.length <= 80) return `${trimmed}${COPY_SUFFIX}`;
  return `${trimmed.slice(0, 80 - COPY_SUFFIX.length).trimEnd()}${COPY_SUFFIX}`;
}

export function createLayoutEditor(options: LayoutEditorOptions): LayoutEditorHandle {
  const api = options.api ?? createLayoutEditorApi();
  let destroyed = false;
  let layouts: LayoutResponse[] = [];
  let draft: LayoutDraft | null = null;
  let editingWidgets: EditingWidget[] = [];
  let pendingDeleteId: string | null = null;
  let saving = false;
  let actionBusy = false;
  let loadSeq = 0;

  const status = el('p', { class: 'admin-status', role: 'status', 'aria-live': 'polite' });
  const errorsBox = el('div', { class: 'alert alert-error admin-errors', role: 'alert' });
  errorsBox.hidden = true;

  function setStatus(message: string, state: 'idle' | 'ok' | 'pending' | 'error' = 'idle'): void {
    status.textContent = message;
    status.setAttribute('data-state', state);
  }

  function setErrors(messages: string[]): void {
    errorsBox.replaceChildren();
    if (messages.length === 0) {
      errorsBox.hidden = true;
      return;
    }
    errorsBox.append(
      el('ul', { class: 'admin-error-list' }, messages.map((message) => el('li', {}, [message]))),
    );
    errorsBox.hidden = false;
  }

  function handleError(error: unknown): void {
    if (error instanceof SessionExpiredError && options.onSessionExpired) {
      options.onSessionExpired(error.message);
      return;
    }
    const messages: string[] = [];
    if (error instanceof ApiError) {
      messages.push(error.message, ...Object.values(error.details));
    } else if (error instanceof Error && error.message) {
      messages.push(error.message);
    } else {
      messages.push('Erreur inattendue.');
    }
    setErrors(messages);
    setStatus('Échec de l’opération.', 'error');
  }

  // ── Liste des écrans ────────────────────────────────────

  const layoutList = el('div', { class: 'admin-layout-list', 'aria-live': 'polite' });
  const refreshButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Actualiser',
  ]);
  const newButton = el('button', { type: 'button', class: 'btn btn-primary' }, ['Nouvel écran']);
  newButton.setAttribute('data-action', 'new-layout');

  const listSection = el('section', { class: 'admin-section', 'aria-label': 'Écrans existants' }, [
    el('div', { class: 'admin-section-header' }, [
      el('h3', {}, ['Écrans existants']),
      el('div', { class: 'admin-section-actions' }, [refreshButton, newButton]),
    ]),
    layoutList,
  ]);

  function showListMessage(message: string): void {
    layoutList.replaceChildren(el('p', { class: 'admin-empty' }, [message]));
  }

  function layoutName(layout: LayoutResponse): string {
    return typeof layout.name === 'string' && layout.name.trim() ? layout.name.trim() : layout.layoutId;
  }

  function layoutMeta(layout: LayoutResponse): string {
    const parts: string[] = [];
    const device = typeof layout.device === 'string' ? layout.device : 'any';
    parts.push(DEVICE_LABELS[device as LayoutDevice] ?? device);
    const role = typeof layout.role === 'string' ? layout.role : '';
    parts.push(role ? `Rôle ${ROLE_LABELS[role] ?? role}` : 'Tous les rôles');
    const mode = typeof layout.mode === 'string' ? layout.mode : '';
    if (mode) parts.push(`Mode ${mode}`);
    const revision = typeof layout.revision === 'number' ? layout.revision : 1;
    parts.push(`Révision ${revision}`);
    if (layout.isDefault === true) parts.push('Par défaut');
    if (layout.locked === true) parts.push('Verrouillé');
    return parts.join(' · ');
  }

  function renderLayoutList(): void {
    if (layouts.length === 0) {
      showListMessage('Aucun écran enregistré. Créez le premier écran.');
      return;
    }
    layoutList.replaceChildren();
    for (const layout of layouts) {
      const layoutId = layout.layoutId;
      const name = layoutName(layout);
      const actions = el('div', { class: 'admin-layout-actions' });

      if (pendingDeleteId === layoutId) {
        const confirm = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
          'Confirmer la suppression',
        ]);
        confirm.setAttribute('data-action', 'confirm-delete');
        confirm.setAttribute('data-layout-id', layoutId);
        confirm.addEventListener('click', () => void removeLayout(layoutId));
        const cancel = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
          'Annuler',
        ]);
        cancel.setAttribute('data-action', 'cancel-delete');
        cancel.setAttribute('data-layout-id', layoutId);
        cancel.addEventListener('click', () => {
          pendingDeleteId = null;
          renderLayoutList();
        });
        actions.append(confirm, cancel);
      } else {
        const edit = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
          'Modifier',
        ]);
        edit.setAttribute('data-action', 'edit-layout');
        edit.setAttribute('data-layout-id', layoutId);
        edit.addEventListener('click', () => {
          setErrors([]);
          setStatus('');
          openDraft(draftFromLayout(layout));
        });

        const duplicate = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
          'Dupliquer',
        ]);
        duplicate.setAttribute('data-action', 'duplicate-layout');
        duplicate.setAttribute('data-layout-id', layoutId);
        duplicate.addEventListener('click', () => void duplicateLayout(layoutId, name));

        const remove = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
          'Supprimer',
        ]);
        remove.setAttribute('data-action', 'delete-layout');
        remove.setAttribute('data-layout-id', layoutId);
        if (layout.isDefault === true) {
          remove.disabled = true;
          remove.setAttribute('title', 'L’écran par défaut ne peut pas être supprimé.');
        } else {
          remove.addEventListener('click', () => {
            pendingDeleteId = layoutId;
            renderLayoutList();
          });
        }
        actions.append(edit, duplicate, remove);
      }

      layoutList.append(
        el('article', { class: 'admin-layout-item', 'data-layout-id': layoutId }, [
          el('div', { class: 'admin-layout-info' }, [
            el('strong', { class: 'admin-layout-name' }, [name]),
            el('span', { class: 'admin-layout-meta' }, [layoutMeta(layout)]),
          ]),
          actions,
        ]),
      );
    }
  }

  function upsertLayout(layout: LayoutResponse): void {
    const index = layouts.findIndex((item) => item.layoutId === layout.layoutId);
    layouts =
      index >= 0
        ? layouts.map((item, position) => (position === index ? layout : item))
        : [...layouts, layout];
    renderLayoutList();
  }

  async function loadLayouts(showErrors = true): Promise<void> {
    const seq = ++loadSeq;
    if (showErrors) setStatus('Chargement des écrans…', 'pending');
    try {
      const items = await api.list();
      if (destroyed || seq !== loadSeq) return;
      layouts = items;
      renderLayoutList();
      if (showErrors) {
        const plural = items.length > 1 ? 's' : '';
        setStatus(`${items.length} écran${plural} chargé${plural}.`, 'idle');
      }
    } catch (error) {
      if (destroyed || seq !== loadSeq) return;
      if (!showErrors) return;
      handleError(error);
      if (layouts.length === 0) showListMessage('Liste des écrans indisponible.');
    }
  }

  async function duplicateLayout(layoutId: string, name: string): Promise<void> {
    if (actionBusy) return;
    actionBusy = true;
    setErrors([]);
    setStatus('Duplication…', 'pending');
    const copyName = duplicateName(name);
    try {
      const copy = await api.duplicate(layoutId, copyName);
      if (destroyed) return;
      upsertLayout(copy);
      setStatus(`Écran « ${layoutName(copy)} » dupliqué.`, 'ok');
    } catch (error) {
      if (!destroyed) handleError(error);
    } finally {
      actionBusy = false;
    }
  }

  async function removeLayout(layoutId: string): Promise<void> {
    if (actionBusy) return;
    actionBusy = true;
    setErrors([]);
    setStatus('Suppression…', 'pending');
    try {
      await api.remove(layoutId);
      if (destroyed) return;
      pendingDeleteId = null;
      if (draft?.layoutId === layoutId) closeDraft();
      layouts = layouts.filter((item) => item.layoutId !== layoutId);
      renderLayoutList();
      setStatus('Écran supprimé.', 'ok');
    } catch (error) {
      if (!destroyed) handleError(error);
    } finally {
      actionBusy = false;
    }
  }

  // ── Formulaire d'écran ──────────────────────────────────

  const formTitle = el('h3', {}, ['Nouvel écran']);
  const nameInput = el('input', {
    id: 'layout-name',
    type: 'text',
    class: 'input',
    autocomplete: 'off',
    maxlength: '80',
    placeholder: 'Platine entrée',
  });
  nameInput.setAttribute('data-layout-field', 'name');
  nameInput.addEventListener('input', () => {
    if (draft?.layoutId) {
      formTitle.textContent = `Modifier « ${nameInput.value.trim() || 'Écran'} »`;
    }
  });
  const descriptionInput = el('textarea', {
    id: 'layout-description',
    class: 'input admin-textarea',
    rows: '2',
    maxlength: '1000',
    placeholder: 'Écran de la platine d’entrée',
  });
  descriptionInput.setAttribute('data-layout-field', 'description');
  const deviceSelect = el('select', { id: 'layout-device', class: 'select' }, [
    el('option', { value: 'any' }, ['Tous les appareils']),
    el('option', { value: 'mobile' }, ['Téléphone / tablette']),
    el('option', { value: 'desktop' }, ['Ordinateur']),
    el('option', { value: 'panel' }, ['Platine']),
  ]);
  deviceSelect.setAttribute('data-layout-field', 'device');
  const roleAnyOption = el('option', { value: '' }, ['Tous les rôles']);
  roleAnyOption.title = 'Le rôle d’un écran existant ne peut pas être retiré.';
  const roleSelect = el('select', { id: 'layout-role', class: 'select' }, [
    roleAnyOption,
    el('option', { value: 'lecture' }, ['Lecture']),
    el('option', { value: 'pilotage' }, ['Pilotage']),
    el('option', { value: 'administration' }, ['Administration']),
  ]);
  roleSelect.setAttribute('data-layout-field', 'role');
  const modeInput = el('input', {
    id: 'layout-mode',
    type: 'text',
    class: 'input',
    autocomplete: 'off',
    maxlength: '32',
    placeholder: 'normal, nuit… (optionnel)',
  });
  modeInput.setAttribute('data-layout-field', 'mode');
  const defaultInput = el('input', { id: 'layout-default', type: 'checkbox' });
  defaultInput.setAttribute('data-layout-field', 'isDefault');
  const defaultLabel = el('label', { class: 'admin-check-label', for: 'layout-default' }, [
    defaultInput,
    ' Définir comme écran par défaut',
  ]);

  function fieldShell(labelText: string, forId: string, control: HTMLElement): HTMLElement {
    return el('div', { class: 'admin-field' }, [
      el('label', { class: 'admin-field-label', for: forId }, [labelText]),
      control,
    ]);
  }

  function syncFormFields(): void {
    if (!draft) return;
    nameInput.value = draft.name;
    descriptionInput.value = draft.description;
    deviceSelect.value = draft.device;
    roleSelect.value = draft.role;
    roleAnyOption.disabled = Boolean(draft.layoutId && draft.role);
    modeInput.value = draft.mode;
    (defaultInput as HTMLInputElement).checked = draft.isDefault;
    formTitle.textContent = draft.layoutId ? `Modifier « ${draft.name.trim() || 'Écran'} »` : 'Nouvel écran';
  }

  function syncDraftFromForm(): void {
    if (!draft) return;
    draft.name = nameInput.value;
    draft.description = descriptionInput.value;
    draft.device = (deviceSelect.value || 'any') as LayoutDevice;
    draft.role = roleSelect.value as LayoutDraft['role'];
    draft.mode = modeInput.value;
    draft.isDefault = (defaultInput as HTMLInputElement).checked;
  }

  const paletteHost = el('div', { class: 'admin-palette' });
  for (const entry of WIDGET_PALETTE) {
    const button = el(
      'button',
      { type: 'button', class: 'admin-palette-button', title: entry.description },
      [`+ ${entry.label}`],
    );
    button.setAttribute('data-widget-type', entry.type);
    button.addEventListener('click', () => addWidget(entry));
    paletteHost.append(button);
  }

  const widgetsHost = el('div', { class: 'admin-widgets' });
  const saveButton = el('button', { type: 'button', class: 'btn btn-primary' }, ['Enregistrer']);
  saveButton.setAttribute('data-action', 'save-layout');
  const cancelButton = el('button', { type: 'button', class: 'btn btn-secondary' }, ['Annuler']);
  cancelButton.setAttribute('data-action', 'cancel-layout');

  const form = el('section', { class: 'admin-section admin-form', 'aria-label': 'Édition de l’écran' }, [
    formTitle,
    el('div', { class: 'admin-form-grid' }, [
      fieldShell('Nom de l’écran', 'layout-name', nameInput),
      fieldShell('Description', 'layout-description', descriptionInput),
      fieldShell('Appareil', 'layout-device', deviceSelect),
      fieldShell('Rôle', 'layout-role', roleSelect),
      fieldShell('Mode (optionnel)', 'layout-mode', modeInput),
      el('div', { class: 'admin-field admin-field-check' }, [defaultLabel]),
    ]),
    el('div', { class: 'admin-form-widgets' }, [
      el('h4', {}, ['Widgets de l’écran']),
      el('p', { class: 'admin-help' }, ['Ajoutez des widgets avec la palette, puis réglez leurs champs.']),
      paletteHost,
      widgetsHost,
    ]),
    el('div', { class: 'admin-form-actions' }, [saveButton, cancelButton]),
  ]);
  form.hidden = true;

  // ── Widgets ─────────────────────────────────────────────

  function openDraft(next: LayoutDraft): void {
    draft = next;
    editingWidgets = [];
    pendingDeleteId = null;
    const used = new Set<string>();
    for (const widget of next.widgets) {
      if (typeof widget.id === 'string' && widget.id.trim()) used.add(widget.id.trim());
    }
    for (const widget of next.widgets) {
      const parsed = valuesFromWidget(widget);
      if (!parsed) continue;
      const rawId = typeof widget.id === 'string' ? widget.id.trim() : '';
      const id =
        rawId && !editingWidgets.some((item) => item.id === rawId)
          ? rawId
          : createWidgetId(parsed.type, used);
      used.add(id);
      editingWidgets.push({ id, type: parsed.type, values: parsed.values });
    }
    syncFormFields();
    setErrors([]);
    renderWidgets();
    form.hidden = false;
    renderLayoutList();
  }

  function closeDraft(): void {
    draft = null;
    editingWidgets = [];
    form.hidden = true;
    widgetsHost.replaceChildren();
    setErrors([]);
    setStatus('');
  }

  function addWidget(entry: WidgetPaletteEntry): void {
    if (!draft) return;
    const used = new Set(editingWidgets.map((item) => item.id));
    const id = createWidgetId(entry.type, used);
    editingWidgets.push({ id, type: entry.type, values: defaultValues(entry) });
    setStatus(`Widget « ${entry.label} » ajouté.`, 'idle');
    renderWidgets();
  }

  function createControl(field: WidgetField, id: string, widget: EditingWidget): HTMLElement {
    const current = widget.values[field.name];
    if (field.kind === 'select') {
      const select = el('select', { id, class: 'select' });
      select.setAttribute('data-widget-field', field.name);
      for (const option of field.options ?? []) {
        select.append(el('option', { value: option.value }, [option.label]));
      }
      select.value = String(current ?? '');
      select.addEventListener('change', () => {
        widget.values[field.name] = select.value;
      });
      return select;
    }
    if (field.kind === 'checkbox') {
      const input = el('input', { id, type: 'checkbox' });
      input.setAttribute('data-widget-field', field.name);
      (input as HTMLInputElement).checked = current === true;
      input.addEventListener('change', () => {
        widget.values[field.name] = (input as HTMLInputElement).checked;
      });
      return input;
    }
    if (field.kind === 'textarea') {
      const textarea = el('textarea', {
        id,
        class: 'input admin-textarea',
        rows: '2',
        placeholder: field.placeholder ?? '',
      });
      textarea.setAttribute('data-widget-field', field.name);
      textarea.value = String(current ?? '');
      textarea.addEventListener('input', () => {
        widget.values[field.name] = textarea.value;
      });
      return textarea;
    }
    const input = el('input', {
      id,
      type: field.kind === 'number' ? 'number' : 'text',
      class: 'input',
      autocomplete: 'off',
      placeholder: field.placeholder ?? '',
    });
    if (field.kind === 'number') {
      if (field.min !== undefined) input.setAttribute('min', String(field.min));
      if (field.max !== undefined) input.setAttribute('max', String(field.max));
      if (field.step !== undefined) input.setAttribute('step', String(field.step));
    }
    input.setAttribute('data-widget-field', field.name);
    input.value = String(current ?? '');
    input.addEventListener('input', () => {
      if (field.kind !== 'number') {
        widget.values[field.name] = input.value;
        return;
      }
      const raw = input.value.trim();
      const parsed = raw === '' ? Number.NaN : Number(raw);
      widget.values[field.name] = Number.isFinite(parsed) ? parsed : raw;
    });
    return input;
  }

  function renderWidgets(): void {
    widgetsHost.replaceChildren();
    if (editingWidgets.length === 0) {
      widgetsHost.append(
        el('p', { class: 'admin-empty' }, ['Aucun widget. Ajoutez-en avec la palette ci-dessus.']),
      );
      return;
    }
    editingWidgets.forEach((widget, index) => {
      const entry = paletteEntry(widget.type);
      const build = buildWidget(widget.type, widget.values, widget.id);
      const summary = build.widget ? widgetSummary(build.widget) : 'Champs à compléter';

      const upButton = el('button', {
        type: 'button',
        class: 'btn btn-ghost btn-small',
        'aria-label': `Monter ${entry.label}`,
      }, ['↑']);
      upButton.setAttribute('data-action', 'move-up');
      upButton.disabled = index === 0;
      upButton.addEventListener('click', () => moveWidget(index, index - 1));

      const downButton = el('button', {
        type: 'button',
        class: 'btn btn-ghost btn-small',
        'aria-label': `Descendre ${entry.label}`,
      }, ['↓']);
      downButton.setAttribute('data-action', 'move-down');
      downButton.disabled = index === editingWidgets.length - 1;
      downButton.addEventListener('click', () => moveWidget(index, index + 1));

      const removeButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
        'Supprimer',
      ]);
      removeButton.setAttribute('data-action', 'remove-widget');
      removeButton.addEventListener('click', () => {
        editingWidgets.splice(index, 1);
        renderWidgets();
      });

      const fields = entry.fields.map((field) => {
        const id = `widget-${widget.id}-${field.name}`;
        const control = createControl(field, id, widget);
        if (field.kind === 'checkbox') {
          return el('div', { class: 'admin-field admin-field-check' }, [
            el('label', { class: 'admin-check-label', for: id }, [control, ` ${field.label}`]),
          ]);
        }
        return fieldShell(field.label, id, control);
      });

      widgetsHost.append(
        el('article', {
          class: 'admin-widget',
          'data-widget-id': widget.id,
          'data-widget-type': widget.type,
        }, [
          el('div', { class: 'admin-widget-header' }, [
            el('div', { class: 'admin-widget-title' }, [
              el('strong', {}, [entry.label]),
              el('span', { class: 'admin-widget-id' }, [widget.id]),
              el('span', { class: 'admin-widget-summary' }, [summary]),
            ]),
            el('div', { class: 'admin-widget-actions' }, [upButton, downButton, removeButton]),
          ]),
          el('div', { class: 'admin-widget-fields' }, fields),
        ]),
      );
    });
  }

  function moveWidget(from: number, to: number): void {
    if (to < 0 || to >= editingWidgets.length) return;
    const [item] = editingWidgets.splice(from, 1);
    editingWidgets.splice(to, 0, item);
    renderWidgets();
  }

  // ── Enregistrement ──────────────────────────────────────

  async function saveDraft(): Promise<void> {
    if (!draft || saving) return;
    syncDraftFromForm();
    const widgets: LayoutWidget[] = [];
    const messages: string[] = [];
    editingWidgets.forEach((widget, index) => {
      const result = buildWidget(widget.type, widget.values, widget.id);
      if (result.widget) {
        widgets.push(result.widget);
      } else {
        for (const message of Object.values(result.errors)) {
          messages.push(`Widget ${index + 1} (${widgetTypeLabel(widget.type)}) : ${message}`);
        }
      }
    });
    if (messages.length > 0) {
      setErrors(messages);
      setStatus('Corrigez les erreurs avant d’enregistrer.', 'error');
      return;
    }
    const candidate: LayoutDraft = { ...draft, widgets };
    const validation = validateLayoutDraft(candidate);
    if (!validation.ok) {
      setErrors(Object.values(validation.errors));
      setStatus('Corrigez les erreurs avant d’enregistrer.', 'error');
      return;
    }
    setErrors([]);
    saving = true;
    saveButton.disabled = true;
    setStatus('Enregistrement…', 'pending');
    try {
      const saved = draft.layoutId ? await api.update(candidate) : await api.create(candidate);
      if (destroyed) return;
      upsertLayout(saved);
      const revision =
        typeof saved.revision === 'number' ? saved.revision : candidate.revision ?? 1;
      const savedName =
        typeof saved.name === 'string' && saved.name.trim()
          ? saved.name.trim()
          : candidate.name.trim();
      setStatus(`Écran « ${savedName} » enregistré (révision ${revision}).`, 'ok');
      openDraft(draftFromLayout(saved));
    } catch (error) {
      if (!destroyed) handleError(error);
    } finally {
      saving = false;
      saveButton.disabled = false;
    }
  }

  saveButton.addEventListener('click', () => void saveDraft());
  cancelButton.addEventListener('click', closeDraft);
  newButton.addEventListener('click', () => {
    setErrors([]);
    setStatus('');
    openDraft(emptyLayoutDraft());
  });
  refreshButton.addEventListener('click', () => void loadLayouts());

  const closeButton = el('button', { type: 'button', class: 'btn btn-ghost' }, ['Retour']);
  closeButton.setAttribute('data-action', 'close-editor');
  closeButton.addEventListener('click', () => options.onClose());

  const root = el('section', { class: 'admin-editor', 'aria-label': 'Éditeur d’écrans' }, [
    el('div', { class: 'admin-editor-header' }, [
      el('div', {}, [
        el('p', { class: 'eyebrow' }, ['Administration']),
        el('h2', {}, ['Éditeur d’écrans']),
        el('p', { class: 'subtitle' }, [
          'Créer et modifier les écrans configurables affichés sur les clients EXO.',
        ]),
      ]),
      closeButton,
    ]),
    status,
    errorsBox,
    listSection,
    form,
  ]);

  showListMessage('Chargement des écrans…');
  void loadLayouts();

  return {
    element: root,
    destroy: () => {
      destroyed = true;
    },
  };
}
