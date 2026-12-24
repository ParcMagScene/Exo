import { createMacro, deleteMacro, listMacros, runMacro, updateMacro } from '../api/auth';
import type {
  CommandAck,
  MacroPayload,
  MacroResponse,
  MacroStepPayload,
  TargetRunOptions,
} from '../api/http';
import { el } from '../ui/dom';
import { createAdminHeader, createFeedback, plural } from './admin-ui';

export interface MacrosAdminApi {
  list(): Promise<MacroResponse[]>;
  create(payload: MacroPayload): Promise<MacroResponse>;
  update(macroId: string, payload: MacroPayload): Promise<MacroResponse>;
  remove(macroId: string): Promise<void>;
  run(macroId: string, options?: TargetRunOptions): Promise<CommandAck>;
}

export interface MacrosViewOptions {
  onClose: () => void;
  onSessionExpired?: (message: string) => void;
  api?: MacrosAdminApi;
}

export interface MacrosViewHandle {
  element: HTMLElement;
  destroy: () => void;
}

type StepKind = 'device' | 'group' | 'scene';

interface StepRow {
  element: HTMLElement;
  kind: HTMLSelectElement;
  target: HTMLInputElement;
  action: HTMLInputElement;
  actionField: HTMLElement;
  delay: HTMLInputElement;
  wait: HTMLInputElement;
}

const TARGET_PLACEHOLDERS: Record<StepKind, string> = {
  device: 'salon-lampe-01',
  group: 'grp_lumieres_salon',
  scene: 'scene-soir',
};

function stepKindOf(step: MacroStepPayload): StepKind {
  if (step.groupId) return 'group';
  if (step.sceneId) return 'scene';
  return 'device';
}

function stepTargetOf(step: MacroStepPayload): string {
  const kind = stepKindOf(step);
  if (kind === 'group') return step.groupId ?? '';
  if (kind === 'scene') return step.sceneId ?? '';
  return step.deviceId ?? '';
}

export function createMacrosView(options: MacrosViewOptions): MacrosViewHandle {
  const api: MacrosAdminApi = options.api ?? {
    list: () => listMacros(),
    create: (payload) => createMacro(payload),
    update: (macroId, payload) => updateMacro(macroId, payload),
    remove: (macroId) => deleteMacro(macroId),
    run: (macroId, runOptions) => runMacro(macroId, runOptions),
  };
  const feedback = createFeedback(options.onSessionExpired);
  let destroyed = false;
  let loading = false;
  let busy = false;
  let macros: MacroResponse[] = [];
  let editingId: string | null = null;
  let pendingDeleteId: string | null = null;
  let pendingRunId: string | null = null;
  let stepRows: StepRow[] = [];

  const macrosList = el('div', { class: 'admin-layout-list', 'aria-live': 'polite' });
  const formTitle = el('h3', {}, ['Nouvelle macro']);
  const nameInput = el('input', {
    id: 'macro-name',
    type: 'text',
    class: 'input',
    autocomplete: 'off',
    maxlength: '80',
    placeholder: 'Nuit',
  });
  nameInput.setAttribute('data-macro-field', 'name');
  const descriptionInput = el('textarea', {
    id: 'macro-description',
    class: 'input admin-textarea',
    rows: '2',
    placeholder: 'Éteint le salon et verrouille l’entrée',
  });
  descriptionInput.setAttribute('data-macro-field', 'description');
  const stopInput = el('input', { id: 'macro-stop', type: 'checkbox' });
  stopInput.setAttribute('data-macro-field', 'stopOnError');
  const stopLabel = el('label', { class: 'admin-check-label', for: 'macro-stop' }, [
    stopInput,
    ' Arrêter la macro à la première erreur',
  ]);
  const confirmInput = el('input', { id: 'macro-confirm', type: 'checkbox' });
  confirmInput.setAttribute('data-macro-field', 'requiresConfirmation');
  const confirmLabel = el('label', { class: 'admin-check-label', for: 'macro-confirm' }, [
    confirmInput,
    ' Confirmation obligatoire avant exécution',
  ]);
  const stepsHost = el('div', { class: 'admin-macro-steps' });

  function field(labelText: string, forId: string, control: HTMLElement): HTMLElement {
    return el('div', { class: 'admin-field' }, [
      el('label', { class: 'admin-field-label', for: forId }, [labelText]),
      control,
    ]);
  }

  function showListMessage(message: string): void {
    macrosList.replaceChildren(el('p', { class: 'admin-empty' }, [message]));
  }

  function renderStepRows(): void {
    if (stepRows.length === 0) {
      stepsHost.replaceChildren(
        el('p', { class: 'admin-empty' }, ['Aucune étape. Ajoutez au moins une étape.']),
      );
      return;
    }
    stepsHost.replaceChildren(...stepRows.map((row) => row.element));
  }

  function addStepRow(step?: MacroStepPayload): void {
    const kind = el('select', { class: 'select', 'aria-label': 'Type de cible' }, [
      el('option', { value: 'device' }, ['Appareil']),
      el('option', { value: 'group' }, ['Groupe']),
      el('option', { value: 'scene' }, ['Scène']),
    ]);
    kind.setAttribute('data-macro-field', 'stepKind');
    const target = el('input', {
      type: 'text',
      class: 'input',
      autocomplete: 'off',
      'aria-label': 'Cible',
    });
    target.setAttribute('data-macro-field', 'stepTarget');
    const action = el('input', {
      type: 'text',
      class: 'input',
      autocomplete: 'off',
      'aria-label': 'Action',
      placeholder: 'off',
    });
    action.setAttribute('data-macro-field', 'stepAction');
    const actionField = field('Action', '', action);
    const delay = el('input', {
      type: 'number',
      class: 'input',
      min: '0',
      max: '3600000',
      step: '100',
      'aria-label': 'Délai en millisecondes',
    });
    delay.setAttribute('data-macro-field', 'stepDelay');
    const delayField = field('Délai (ms)', '', delay);
    const wait = el('input', { type: 'checkbox', 'aria-label': 'Attendre la fin' });
    wait.setAttribute('data-macro-field', 'stepWait');
    const waitField = el('div', { class: 'admin-field admin-field-check' }, [
      el('label', { class: 'admin-check-label' }, [wait, ' Attendre la fin']),
    ]);
    const removeButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
      'Retirer',
    ]);
    removeButton.setAttribute('data-action', 'remove-macro-step');

    const resolvedKind = step ? stepKindOf(step) : 'device';
    kind.value = resolvedKind;
    target.value = step ? stepTargetOf(step) : '';
    target.setAttribute('placeholder', TARGET_PLACEHOLDERS[resolvedKind]);
    action.value = step?.action ?? '';
    delay.value = String(step?.delayMs ?? 0);
    wait.checked = step?.waitForCompletion !== false;
    actionField.hidden = resolvedKind !== 'device';

    kind.addEventListener('change', () => {
      const nextKind: StepKind =
        kind.value === 'group' || kind.value === 'scene' ? kind.value : 'device';
      actionField.hidden = nextKind !== 'device';
      target.setAttribute('placeholder', TARGET_PLACEHOLDERS[nextKind]);
    });

    const row: StepRow = {
      element: el('div', { class: 'admin-step-row' }, [
        kind,
        target,
        actionField,
        delayField,
        waitField,
        removeButton,
      ]),
      kind,
      target,
      action,
      actionField,
      delay,
      wait,
    };
    removeButton.addEventListener('click', () => {
      if (busy) return;
      stepRows = stepRows.filter((candidate) => candidate !== row);
      renderStepRows();
    });
    stepRows.push(row);
    renderStepRows();
  }

  const addStepButton = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
    'Ajouter une étape',
  ]);
  addStepButton.setAttribute('data-action', 'add-macro-step');
  addStepButton.addEventListener('click', () => {
    if (busy) return;
    addStepRow();
  });

  const saveButton = el('button', { type: 'button', class: 'btn btn-primary' }, ['Enregistrer']);
  saveButton.setAttribute('data-action', 'save-macro');
  const cancelButton = el('button', { type: 'button', class: 'btn btn-secondary' }, ['Annuler']);
  cancelButton.setAttribute('data-action', 'cancel-macro');

  const form = el('section', { class: 'admin-section admin-form', 'aria-label': 'Édition de la macro' }, [
    formTitle,
    el('div', { class: 'admin-form-grid' }, [
      field('Nom de la macro', 'macro-name', nameInput),
      field('Description', 'macro-description', descriptionInput),
      el('div', { class: 'admin-field admin-field-check' }, [stopLabel]),
      el('div', { class: 'admin-field admin-field-check' }, [confirmLabel]),
    ]),
    el('div', { class: 'admin-form-widgets' }, [
      el('h4', {}, ['Étapes de la macro']),
      el('p', { class: 'admin-help' }, [
        'Chaque étape cible un appareil, un groupe ou une scène. Le délai s’applique avant l’étape, en millisecondes.',
      ]),
      stepsHost,
      addStepButton,
    ]),
    el('div', { class: 'admin-form-actions' }, [saveButton, cancelButton]),
  ]);
  form.hidden = true;

  function renderMacro(macro: MacroResponse): HTMLElement {
    const name = macro.name.trim() || macro.macroId;
    const actions = el('div', { class: 'admin-layout-actions' });
    const meta = [
      plural(macro.steps.length, 'étape', 'étapes'),
      macro.requiresConfirmation ? 'Confirmation requise' : 'Sans confirmation',
      macro.stopOnError ? 'Arrêt sur erreur' : 'Continue sur erreur',
    ];
    if (macro.description) meta.unshift(macro.description);

    if (pendingRunId === macro.macroId) {
      const confirm = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
        'Confirmer l’exécution',
      ]);
      confirm.setAttribute('data-action', 'confirm-run-macro');
      confirm.setAttribute('data-macro-id', macro.macroId);
      confirm.disabled = busy;
      confirm.addEventListener('click', () => void execute(macro, true));
      const cancel = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Annuler',
      ]);
      cancel.setAttribute('data-action', 'cancel-run-macro');
      cancel.setAttribute('data-macro-id', macro.macroId);
      cancel.disabled = busy;
      cancel.addEventListener('click', () => {
        pendingRunId = null;
        renderList();
      });
      actions.append(confirm, cancel);
    } else if (pendingDeleteId === macro.macroId) {
      const confirm = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
        'Confirmer la suppression',
      ]);
      confirm.setAttribute('data-action', 'confirm-delete-macro');
      confirm.setAttribute('data-macro-id', macro.macroId);
      confirm.disabled = busy;
      confirm.addEventListener('click', () => void remove(macro));
      const cancel = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Annuler',
      ]);
      cancel.setAttribute('data-action', 'cancel-delete-macro');
      cancel.setAttribute('data-macro-id', macro.macroId);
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
      run.setAttribute('data-action', 'run-macro');
      run.setAttribute('data-macro-id', macro.macroId);
      run.disabled = busy;
      run.addEventListener('click', () => {
        if (busy) return;
        if (macro.requiresConfirmation) {
          pendingRunId = macro.macroId;
          pendingDeleteId = null;
          renderList();
          return;
        }
        void execute(macro, false);
      });
      const edit = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Modifier',
      ]);
      edit.setAttribute('data-action', 'edit-macro');
      edit.setAttribute('data-macro-id', macro.macroId);
      edit.disabled = busy;
      edit.addEventListener('click', () => openForm(macro));
      const removeButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
        'Supprimer',
      ]);
      removeButton.setAttribute('data-action', 'delete-macro');
      removeButton.setAttribute('data-macro-id', macro.macroId);
      removeButton.disabled = busy;
      removeButton.addEventListener('click', () => {
        if (busy) return;
        pendingDeleteId = macro.macroId;
        pendingRunId = null;
        renderList();
      });
      actions.append(run, edit, removeButton);
    }

    return el('article', { class: 'admin-layout-item', 'data-macro-id': macro.macroId }, [
      el('div', { class: 'admin-layout-info' }, [
        el('strong', { class: 'admin-layout-name' }, [name]),
        ...meta.map((line) => el('span', { class: 'admin-layout-meta' }, [line])),
      ]),
      actions,
    ]);
  }

  function renderList(): void {
    if (macros.length === 0) {
      showListMessage('Aucune macro enregistrée. Créez la première macro.');
      return;
    }
    macrosList.replaceChildren(...macros.map(renderMacro));
  }

  async function loadMacros(showStatus = true): Promise<boolean> {
    if (loading) return false;
    loading = true;
    if (showStatus) feedback.setStatus('Chargement des macros…', 'pending');
    try {
      const result = await api.list();
      if (destroyed) return false;
      macros = result;
      renderList();
      if (showStatus) {
        feedback.setStatus(
          `${plural(result.length, 'macro chargée', 'macros chargées')}.`,
          'idle',
        );
      }
      return true;
    } catch (error) {
      if (!destroyed) {
        feedback.handleError(error);
        if (macros.length === 0) showListMessage('Liste des macros indisponible.');
      }
      return false;
    } finally {
      loading = false;
    }
  }

  function openForm(macro?: MacroResponse): void {
    editingId = macro ? macro.macroId : null;
    pendingDeleteId = null;
    pendingRunId = null;
    form.hidden = false;
    formTitle.textContent = macro ? `Modifier « ${macro.name} »` : 'Nouvelle macro';
    nameInput.value = macro?.name ?? '';
    descriptionInput.value = macro?.description ?? '';
    stopInput.checked = macro ? macro.stopOnError : true;
    confirmInput.checked = macro?.requiresConfirmation === true;
    stepRows = [];
    stepsHost.replaceChildren();
    for (const step of macro?.steps ?? []) addStepRow(step);
    if (!macro) addStepRow();
    feedback.setErrors([]);
    renderList();
  }

  function closeForm(): void {
    editingId = null;
    stepRows = [];
    form.hidden = true;
    feedback.setErrors([]);
  }

  async function save(): Promise<void> {
    if (busy) return;
    feedback.setErrors([]);
    const errors: string[] = [];
    const name = nameInput.value.trim();
    if (!name) errors.push('Le nom de la macro est obligatoire.');
    else if (name.length > 80) errors.push('Nom trop long (80 caractères maximum).');
    if (stepRows.length < 1) errors.push('Ajoutez au moins une étape.');
    if (stepRows.length > 50) errors.push('50 étapes maximum par macro.');
    const steps: MacroStepPayload[] = [];
    stepRows.forEach((row, index) => {
      const label = `Étape ${index + 1}`;
      const kind: StepKind =
        row.kind.value === 'group' || row.kind.value === 'scene' ? row.kind.value : 'device';
      const target = row.target.value.trim();
      if (!target) errors.push(`${label} : cible requise.`);
      const action = row.action.value.trim();
      if (kind === 'device') {
        if (!action) errors.push(`${label} : action requise.`);
        else if (action.length > 64) {
          errors.push(`${label} : action trop longue (64 caractères maximum).`);
        }
      }
      const rawDelay = row.delay.value.trim();
      const delayMs = Number(rawDelay);
      const delayValid =
        rawDelay !== '' && Number.isFinite(delayMs) && Number.isInteger(delayMs) &&
        delayMs >= 0 && delayMs <= 3600000;
      if (!delayValid) {
        errors.push(`${label} : délai entier entre 0 et 3600000 ms attendu.`);
      }
      if (!target || (kind === 'device' && !action) || !delayValid) return;
      const step: MacroStepPayload = {
        delayMs,
        waitForCompletion: row.wait.checked,
      };
      if (kind === 'device') {
        step.deviceId = target;
        step.action = action;
      } else if (kind === 'group') {
        step.groupId = target;
      } else {
        step.sceneId = target;
      }
      steps.push(step);
    });
    if (errors.length > 0) {
      feedback.setErrors(errors);
      feedback.setStatus('Corrigez les erreurs avant d’enregistrer.', 'error');
      return;
    }
    const description = descriptionInput.value.trim();
    const payload: MacroPayload = {
      name,
      ...(description ? { description } : {}),
      requiresConfirmation: confirmInput.checked,
      stopOnError: stopInput.checked,
      steps,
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
      const reloaded = await loadMacros(false);
      if (!destroyed && reloaded) {
        feedback.setStatus(`Macro « ${saved.name} » enregistrée.`, 'ok');
      }
    } catch (error) {
      if (!destroyed) feedback.handleError(error);
    } finally {
      busy = false;
      if (!destroyed) renderList();
    }
  }

  async function remove(macro: MacroResponse): Promise<void> {
    if (busy) return;
    busy = true;
    feedback.setErrors([]);
    feedback.setStatus('Suppression…', 'pending');
    renderList();
    try {
      await api.remove(macro.macroId);
      if (destroyed) return;
      pendingDeleteId = null;
      const reloaded = await loadMacros(false);
      if (!destroyed && reloaded) {
        feedback.setStatus(`Macro « ${macro.name} » supprimée.`, 'ok');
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

  async function execute(macro: MacroResponse, confirmed: boolean): Promise<void> {
    if (busy) return;
    busy = true;
    feedback.setErrors([]);
    feedback.setStatus('Exécution…', 'pending');
    renderList();
    try {
      const runOptions: TargetRunOptions = {};
      if (confirmed) runOptions.confirm = true;
      const ack = await api.run(macro.macroId, runOptions);
      if (destroyed) return;
      pendingRunId = null;
      feedback.setStatus(`Macro « ${macro.name} » exécutée (commande ${ack.commandId}).`, 'ok');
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
  refreshButton.setAttribute('data-action', 'refresh-macros');
  refreshButton.addEventListener('click', () => {
    if (busy) return;
    pendingDeleteId = null;
    pendingRunId = null;
    void loadMacros();
  });
  const newButton = el('button', { type: 'button', class: 'btn btn-primary btn-small' }, [
    'Nouvelle macro',
  ]);
  newButton.setAttribute('data-action', 'new-macro');
  newButton.addEventListener('click', () => {
    if (busy) return;
    openForm();
  });

  const listSection = el('section', { class: 'admin-section', 'aria-label': 'Macros existantes' }, [
    el('div', { class: 'admin-section-header' }, [
      el('h3', {}, ['Macros existantes']),
      el('div', { class: 'admin-section-actions' }, [refreshButton, newButton]),
    ]),
    macrosList,
  ]);

  const root = el('section', { class: 'admin-editor', 'aria-label': 'Macros' }, [
    createAdminHeader(
      'Macros',
      'Créer, modifier et exécuter des macros avec délai. Une macro à risque exige une confirmation.',
      'close-macros',
      options.onClose,
    ),
    feedback.status,
    feedback.errorsBox,
    listSection,
    form,
  ]);

  showListMessage('Chargement des macros…');
  void loadMacros();

  return {
    element: root,
    destroy: () => {
      destroyed = true;
    },
  };
}
