import { createGroup, deleteGroup, listGroups, runGroup, updateGroup } from '../api/auth';
import type {
  CommandAck,
  GroupPayload,
  GroupResponse,
  TargetRunOptions,
} from '../api/http';
import { el } from '../ui/dom';
import { createAdminHeader, createFeedback, plural } from './admin-ui';

export interface GroupsAdminApi {
  list(): Promise<GroupResponse[]>;
  create(payload: GroupPayload): Promise<GroupResponse>;
  update(groupId: string, payload: GroupPayload): Promise<GroupResponse>;
  remove(groupId: string): Promise<void>;
  run(groupId: string, options?: TargetRunOptions): Promise<CommandAck>;
}

export interface GroupsViewOptions {
  onClose: () => void;
  onSessionExpired?: (message: string) => void;
  api?: GroupsAdminApi;
}

export interface GroupsViewHandle {
  element: HTMLElement;
  destroy: () => void;
}

interface ItemRow {
  element: HTMLElement;
  deviceInput: HTMLInputElement;
  actionInput: HTMLInputElement;
}

export function createGroupsView(options: GroupsViewOptions): GroupsViewHandle {
  const api: GroupsAdminApi = options.api ?? {
    list: () => listGroups(),
    create: (payload) => createGroup(payload),
    update: (groupId, payload) => updateGroup(groupId, payload),
    remove: (groupId) => deleteGroup(groupId),
    run: (groupId, runOptions) => runGroup(groupId, runOptions),
  };
  const feedback = createFeedback(options.onSessionExpired);
  let destroyed = false;
  let loading = false;
  let busy = false;
  let groups: GroupResponse[] = [];
  let editingId: string | null = null;
  let pendingDeleteId: string | null = null;
  let pendingRunId: string | null = null;
  let itemRows: ItemRow[] = [];

  const groupsList = el('div', { class: 'admin-layout-list', 'aria-live': 'polite' });
  const formTitle = el('h3', {}, ['Nouveau groupe']);
  const nameInput = el('input', {
    id: 'group-name',
    type: 'text',
    class: 'input',
    autocomplete: 'off',
    maxlength: '80',
    placeholder: 'Lumières salon',
  });
  nameInput.setAttribute('data-group-field', 'name');
  const descriptionInput = el('textarea', {
    id: 'group-description',
    class: 'input admin-textarea',
    rows: '2',
    placeholder: 'Allume les lampes du salon',
  });
  descriptionInput.setAttribute('data-group-field', 'description');
  const confirmInput = el('input', { id: 'group-confirm', type: 'checkbox' });
  confirmInput.setAttribute('data-group-field', 'requiresConfirmation');
  const confirmLabel = el('label', { class: 'admin-check-label', for: 'group-confirm' }, [
    confirmInput,
    ' Confirmation obligatoire avant exécution',
  ]);
  const itemsHost = el('div', { class: 'admin-group-items' });

  function field(labelText: string, forId: string, control: HTMLElement): HTMLElement {
    return el('div', { class: 'admin-field' }, [
      el('label', { class: 'admin-field-label', for: forId }, [labelText]),
      control,
    ]);
  }

  function showListMessage(message: string): void {
    groupsList.replaceChildren(el('p', { class: 'admin-empty' }, [message]));
  }

  function renderItemRows(): void {
    if (itemRows.length === 0) {
      itemsHost.replaceChildren(
        el('p', { class: 'admin-empty' }, ['Aucun appareil. Ajoutez au moins un appareil.']),
      );
      return;
    }
    itemsHost.replaceChildren(...itemRows.map((row) => row.element));
  }

  function addItemRow(deviceId = '', action = ''): void {
    const deviceInput = el('input', {
      type: 'text',
      class: 'input',
      autocomplete: 'off',
      'aria-label': 'Appareil',
      placeholder: 'salon-lampe-01',
    });
    deviceInput.setAttribute('data-group-field', 'itemDevice');
    deviceInput.value = deviceId;
    const actionInput = el('input', {
      type: 'text',
      class: 'input',
      autocomplete: 'off',
      'aria-label': 'Action',
      placeholder: 'on',
    });
    actionInput.setAttribute('data-group-field', 'itemAction');
    actionInput.value = action;
    const removeButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
      'Retirer',
    ]);
    removeButton.setAttribute('data-action', 'remove-group-item');
    const row: ItemRow = {
      element: el('div', { class: 'admin-item-row' }, [deviceInput, actionInput, removeButton]),
      deviceInput,
      actionInput,
    };
    removeButton.addEventListener('click', () => {
      if (busy) return;
      itemRows = itemRows.filter((candidate) => candidate !== row);
      renderItemRows();
    });
    itemRows.push(row);
    renderItemRows();
  }

  const addItemButton = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
    'Ajouter un appareil',
  ]);
  addItemButton.setAttribute('data-action', 'add-group-item');
  addItemButton.addEventListener('click', () => {
    if (busy) return;
    addItemRow();
  });

  const saveButton = el('button', { type: 'button', class: 'btn btn-primary' }, ['Enregistrer']);
  saveButton.setAttribute('data-action', 'save-group');
  const cancelButton = el('button', { type: 'button', class: 'btn btn-secondary' }, ['Annuler']);
  cancelButton.setAttribute('data-action', 'cancel-group');

  const form = el('section', { class: 'admin-section admin-form', 'aria-label': 'Édition du groupe' }, [
    formTitle,
    el('div', { class: 'admin-form-grid' }, [
      field('Nom du groupe', 'group-name', nameInput),
      field('Description', 'group-description', descriptionInput),
      el('div', { class: 'admin-field admin-field-check' }, [confirmLabel]),
    ]),
    el('div', { class: 'admin-form-widgets' }, [
      el('h4', {}, ['Appareils du groupe']),
      el('p', { class: 'admin-help' }, [
        'Pour chaque appareil, indiquez son identifiant et l’action à exécuter (on, off, toggle, read…).',
      ]),
      itemsHost,
      addItemButton,
    ]),
    el('div', { class: 'admin-form-actions' }, [saveButton, cancelButton]),
  ]);
  form.hidden = true;

  function renderGroup(group: GroupResponse): HTMLElement {
    const name = group.name.trim() || group.groupId;
    const actions = el('div', { class: 'admin-layout-actions' });
    const meta = [
      plural(group.items.length, 'appareil', 'appareils'),
      group.requiresConfirmation ? 'Confirmation requise' : 'Sans confirmation',
    ];
    if (group.description) meta.unshift(group.description);

    if (pendingRunId === group.groupId) {
      const confirm = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
        'Confirmer l’exécution',
      ]);
      confirm.setAttribute('data-action', 'confirm-run-group');
      confirm.setAttribute('data-group-id', group.groupId);
      confirm.disabled = busy;
      confirm.addEventListener('click', () => void execute(group, true));
      const cancel = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Annuler',
      ]);
      cancel.setAttribute('data-action', 'cancel-run-group');
      cancel.setAttribute('data-group-id', group.groupId);
      cancel.disabled = busy;
      cancel.addEventListener('click', () => {
        pendingRunId = null;
        renderList();
      });
      actions.append(confirm, cancel);
    } else if (pendingDeleteId === group.groupId) {
      const confirm = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
        'Confirmer la suppression',
      ]);
      confirm.setAttribute('data-action', 'confirm-delete-group');
      confirm.setAttribute('data-group-id', group.groupId);
      confirm.disabled = busy;
      confirm.addEventListener('click', () => void remove(group));
      const cancel = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Annuler',
      ]);
      cancel.setAttribute('data-action', 'cancel-delete-group');
      cancel.setAttribute('data-group-id', group.groupId);
      cancel.disabled = busy;
      cancel.addEventListener('click', () => {
        pendingDeleteId = null;
        renderList();
      });
      actions.append(confirm, cancel);
    } else {
      const run = el('button', { type: 'button', class: 'btn btn-primary btn-small' }, [
        'Exécuter',
      ]);
      run.setAttribute('data-action', 'run-group');
      run.setAttribute('data-group-id', group.groupId);
      run.disabled = busy;
      run.addEventListener('click', () => {
        if (busy) return;
        if (group.requiresConfirmation) {
          pendingRunId = group.groupId;
          pendingDeleteId = null;
          renderList();
          return;
        }
        void execute(group, false);
      });
      const edit = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Modifier',
      ]);
      edit.setAttribute('data-action', 'edit-group');
      edit.setAttribute('data-group-id', group.groupId);
      edit.disabled = busy;
      edit.addEventListener('click', () => openForm(group));
      const removeButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
        'Supprimer',
      ]);
      removeButton.setAttribute('data-action', 'delete-group');
      removeButton.setAttribute('data-group-id', group.groupId);
      removeButton.disabled = busy;
      removeButton.addEventListener('click', () => {
        if (busy) return;
        pendingDeleteId = group.groupId;
        pendingRunId = null;
        renderList();
      });
      actions.append(run, edit, removeButton);
    }

    return el('article', { class: 'admin-layout-item', 'data-group-id': group.groupId }, [
      el('div', { class: 'admin-layout-info' }, [
        el('strong', { class: 'admin-layout-name' }, [name]),
        ...meta.map((line) => el('span', { class: 'admin-layout-meta' }, [line])),
      ]),
      actions,
    ]);
  }

  function renderList(): void {
    if (groups.length === 0) {
      showListMessage('Aucun groupe enregistré. Créez le premier groupe.');
      return;
    }
    groupsList.replaceChildren(...groups.map(renderGroup));
  }

  async function loadGroups(showStatus = true): Promise<boolean> {
    if (loading) return false;
    loading = true;
    if (showStatus) feedback.setStatus('Chargement des groupes…', 'pending');
    try {
      const result = await api.list();
      if (destroyed) return false;
      groups = result;
      renderList();
      if (showStatus) {
        feedback.setStatus(
          `${plural(result.length, 'groupe chargé', 'groupes chargés')}.`,
          'idle',
        );
      }
      return true;
    } catch (error) {
      if (!destroyed) {
        feedback.handleError(error);
        if (groups.length === 0) showListMessage('Liste des groupes indisponible.');
      }
      return false;
    } finally {
      loading = false;
    }
  }

  function openForm(group?: GroupResponse): void {
    editingId = group ? group.groupId : null;
    pendingDeleteId = null;
    pendingRunId = null;
    form.hidden = false;
    formTitle.textContent = group ? `Modifier « ${group.name} »` : 'Nouveau groupe';
    nameInput.value = group?.name ?? '';
    descriptionInput.value = group?.description ?? '';
    confirmInput.checked = group?.requiresConfirmation === true;
    itemRows = [];
    itemsHost.replaceChildren();
    for (const item of group?.items ?? []) addItemRow(item.deviceId, item.action);
    if (!group) addItemRow();
    feedback.setErrors([]);
    renderList();
  }

  function closeForm(): void {
    editingId = null;
    itemRows = [];
    form.hidden = true;
    feedback.setErrors([]);
  }

  async function save(): Promise<void> {
    if (busy) return;
    feedback.setErrors([]);
    const errors: string[] = [];
    const name = nameInput.value.trim();
    if (!name) errors.push('Le nom du groupe est obligatoire.');
    else if (name.length > 80) errors.push('Nom trop long (80 caractères maximum).');
    const items = itemRows.map((row) => ({
      deviceId: row.deviceInput.value.trim(),
      action: row.actionInput.value.trim(),
    }));
    if (items.length < 1) errors.push('Ajoutez au moins un appareil.');
    if (items.length > 50) errors.push('50 appareils maximum par groupe.');
    items.forEach((item, index) => {
      if (!item.deviceId) errors.push(`Appareil ${index + 1} : identifiant requis.`);
      if (!item.action) errors.push(`Appareil ${index + 1} : action requise.`);
      else if (item.action.length > 64) {
        errors.push(`Appareil ${index + 1} : action trop longue (64 caractères maximum).`);
      }
    });
    if (errors.length > 0) {
      feedback.setErrors(errors);
      feedback.setStatus('Corrigez les erreurs avant d’enregistrer.', 'error');
      return;
    }
    const description = descriptionInput.value.trim();
    const payload: GroupPayload = {
      name,
      ...(description ? { description } : {}),
      requiresConfirmation: confirmInput.checked,
      items,
    };
    busy = true;
    renderList();
    feedback.setStatus('Enregistrement…', 'pending');
    try {
      const saved = editingId
        ? await api.update(editingId, payload)
        : await api.create(payload);
      if (destroyed) return;
      closeForm();
      const reloaded = await loadGroups(false);
      if (!destroyed && reloaded) {
        feedback.setStatus(`Groupe « ${saved.name} » enregistré.`, 'ok');
      }
    } catch (error) {
      if (!destroyed) feedback.handleError(error);
    } finally {
      busy = false;
      if (!destroyed) renderList();
    }
  }

  async function remove(group: GroupResponse): Promise<void> {
    if (busy) return;
    busy = true;
    feedback.setErrors([]);
    feedback.setStatus('Suppression…', 'pending');
    renderList();
    try {
      await api.remove(group.groupId);
      if (destroyed) return;
      pendingDeleteId = null;
      const reloaded = await loadGroups(false);
      if (!destroyed && reloaded) {
        feedback.setStatus(`Groupe « ${group.name} » supprimé.`, 'ok');
      }
    } catch (error) {
      if (!destroyed) {
        pendingDeleteId = null;
        feedback.handleError(error);
      }
    } finally {
      busy = false;
      if (!destroyed) renderList();
    }
  }

  async function execute(group: GroupResponse, confirmed: boolean): Promise<void> {
    if (busy) return;
    busy = true;
    feedback.setErrors([]);
    feedback.setStatus('Exécution…', 'pending');
    renderList();
    try {
      const runOptions: TargetRunOptions = {};
      if (confirmed) runOptions.confirm = true;
      const ack = await api.run(group.groupId, runOptions);
      if (destroyed) return;
      pendingRunId = null;
      feedback.setStatus(`Groupe « ${group.name} » exécuté (commande ${ack.commandId}).`, 'ok');
    } catch (error) {
      if (!destroyed) {
        pendingRunId = null;
        feedback.handleError(error);
      }
    } finally {
      busy = false;
      if (!destroyed) renderList();
    }
  }

  saveButton.addEventListener('click', () => void save());
  cancelButton.addEventListener('click', () => {
    if (busy) return;
    closeForm();
    renderList();
  });

  const refreshButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Actualiser',
  ]);
  refreshButton.setAttribute('data-action', 'refresh-groups');
  refreshButton.addEventListener('click', () => {
    if (busy) return;
    pendingDeleteId = null;
    pendingRunId = null;
    void loadGroups();
  });
  const newButton = el('button', { type: 'button', class: 'btn btn-primary btn-small' }, [
    'Nouveau groupe',
  ]);
  newButton.setAttribute('data-action', 'new-group');
  newButton.addEventListener('click', () => {
    if (busy) return;
    openForm();
  });

  const listSection = el('section', { class: 'admin-section', 'aria-label': 'Groupes existants' }, [
    el('div', { class: 'admin-section-header' }, [
      el('h3', {}, ['Groupes existants']),
      el('div', { class: 'admin-section-actions' }, [refreshButton, newButton]),
    ]),
    groupsList,
  ]);

  const root = el('section', { class: 'admin-editor', 'aria-label': 'Groupes' }, [
    createAdminHeader(
      'Groupes',
      'Créer, modifier et exécuter des groupes d’appareils. Un groupe à risque exige une confirmation.',
      'close-groups',
      options.onClose,
    ),
    feedback.status,
    feedback.errorsBox,
    listSection,
    form,
  ]);

  showListMessage('Chargement des groupes…');
  void loadGroups();

  return {
    element: root,
    destroy: () => {
      destroyed = true;
    },
  };
}
