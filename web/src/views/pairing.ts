import { pairDevice, type Session } from '../api/auth';
import { ApiError, type DeviceType } from '../api/http';
import { VaultError } from '../api/vault';
import { el } from '../ui/dom';

export interface PairingViewOptions {
  notice?: string;
  error?: string;
}

export interface PairingViewHandlers {
  onPaired: (session: Session) => void;
}

const DEVICE_LABELS: Record<DeviceType, string> = {
  desktop: 'Ordinateur',
  mobile: 'Téléphone / tablette',
  panel: 'Platine (kiosque)',
};

function detectDeviceType(): DeviceType {
  const ua = navigator.userAgent;
  const coarsePointer = window.matchMedia?.('(pointer: coarse)').matches ?? false;
  return /Android|iPhone|iPad|iPod|Mobile/i.test(ua) || coarsePointer ? 'mobile' : 'desktop';
}

function defaultName(type: DeviceType): string {
  if (type === 'mobile') return 'Mon téléphone';
  if (type === 'panel') return 'Ma platine';
  return 'Mon ordinateur';
}

function formatSeconds(seconds: number): string {
  if (seconds >= 120) return `${Math.ceil(seconds / 60)} minutes`;
  return `${seconds} secondes`;
}

function describePairingError(error: unknown): string {
  if (error instanceof ApiError) {
    if (error.status === 401) return error.message || 'Code d’appairage inconnu, expiré ou déjà utilisé.';
    if (error.status === 429) {
      return error.retryAfterSeconds && error.retryAfterSeconds > 0
        ? `Trop d’essais d’appairage. Réessayez dans ${formatSeconds(error.retryAfterSeconds)}.`
        : error.message || 'Trop d’essais d’appairage. Réessayez plus tard.';
    }
    if (error.status === 422) {
      const firstDetail = Object.values(error.details)[0];
      return firstDetail ?? error.message ?? 'Vérifiez le code et le nom de l’appareil.';
    }
    if (error.status === 413) return 'La demande est trop volumineuse.';
    if (error.status >= 500) return 'Le serveur EXO a rencontré une erreur. Réessayez.';
    return error.message || 'Appairage impossible.';
  }
  if (error instanceof VaultError) return error.message;
  return 'Appairage impossible. Vérifiez la connexion puis réessayez.';
}

function setFieldError(
  field: HTMLInputElement | HTMLSelectElement,
  errorNode: HTMLElement,
  message: string | null,
): void {
  if (message) {
    errorNode.textContent = message;
    errorNode.hidden = false;
    field.setAttribute('aria-invalid', 'true');
  } else {
    errorNode.textContent = '';
    errorNode.hidden = true;
    field.removeAttribute('aria-invalid');
  }
}

export function renderPairing(
  root: HTMLElement,
  options: PairingViewOptions,
  handlers: PairingViewHandlers,
): void {
  const initialType = detectDeviceType();
  let defaultNameValue = defaultName(initialType);

  const errorBox = el('div', { class: 'alert alert-error', role: 'alert' });
  errorBox.hidden = !options.error;
  if (options.error) errorBox.textContent = options.error;

  const noticeBox = options.notice
    ? el('div', { class: 'alert alert-warning', role: 'status' }, [options.notice])
    : null;

  const codeInput = el('input', {
    id: 'pair-code',
    name: 'code',
    class: 'input input-code',
    type: 'text',
    inputmode: 'numeric',
    autocomplete: 'one-time-code',
    autocapitalize: 'off',
    spellcheck: 'false',
    maxlength: '6',
    pattern: '[0-9]{6}',
    placeholder: '••••••',
    required: true,
    'aria-describedby': 'pair-code-help pair-code-error',
  });
  const codeError = el('p', { id: 'pair-code-error', class: 'field-error', role: 'alert' });
  codeError.hidden = true;

  const nameInput = el('input', {
    id: 'pair-name',
    name: 'deviceName',
    class: 'input',
    type: 'text',
    autocomplete: 'off',
    maxlength: '80',
    required: true,
    'aria-describedby': 'pair-name-help pair-name-error',
  });
  nameInput.value = defaultNameValue;
  const nameError = el('p', { id: 'pair-name-error', class: 'field-error', role: 'alert' });
  nameError.hidden = true;

  const typeSelect = el('select', {
    id: 'pair-type',
    name: 'deviceType',
    class: 'select',
    'aria-describedby': 'pair-type-help',
  });
  for (const type of ['desktop', 'mobile', 'panel'] as DeviceType[]) {
    const option = el('option', { value: type }, [DEVICE_LABELS[type]]);
    typeSelect.append(option);
  }
  typeSelect.value = initialType;

  const submitButton = el('button', { type: 'submit', class: 'btn btn-primary btn-block' }, [
    'Appairer l’appareil',
  ]);

  const form = el(
    'form',
    { class: 'form', novalidate: true, 'aria-describedby': 'pairing-error' },
    [
      el('div', { class: 'field' }, [
        el('label', { for: 'pair-code' }, ['Code d’appairage']),
        codeInput,
        el('p', { id: 'pair-code-help', class: 'field-help' }, [
          'Les 6 chiffres affichés par l’administrateur EXO. Valable 5 minutes, à usage unique.',
        ]),
        codeError,
      ]),
      el('div', { class: 'field' }, [
        el('label', { for: 'pair-name' }, ['Nom de l’appareil']),
        nameInput,
        el('p', { id: 'pair-name-help', class: 'field-help' }, ['De 1 à 80 caractères.']),
        nameError,
      ]),
      el('div', { class: 'field' }, [
        el('label', { for: 'pair-type' }, ['Type d’appareil']),
        typeSelect,
        el('p', { id: 'pair-type-help', class: 'field-help' }, [
          'Le rôle (lecture, pilotage ou administration) est fixé par le code d’appairage.',
        ]),
      ]),
      submitButton,
    ],
  );
  errorBox.id = 'pairing-error';

  codeInput.addEventListener('input', () => {
    codeInput.value = codeInput.value.replace(/\D+/g, '').slice(0, 6);
    if (codeInput.getAttribute('aria-invalid') === 'true') {
      setFieldError(codeInput, codeError, null);
    }
    clearError();
  });
  nameInput.addEventListener('input', () => {
    if (nameInput.getAttribute('aria-invalid') === 'true') {
      setFieldError(nameInput, nameError, null);
    }
    clearError();
  });
  typeSelect.addEventListener('change', () => {
    const nextType = typeSelect.value as DeviceType;
    const nextDefaultName = defaultName(nextType);
    if (nameInput.value.trim() === defaultNameValue) {
      nameInput.value = nextDefaultName;
    }
    defaultNameValue = nextDefaultName;
    clearError();
  });

  let pending = false;

  function showError(message: string): void {
    errorBox.textContent = message;
    errorBox.hidden = false;
  }
  function clearError(): void {
    errorBox.textContent = '';
    errorBox.hidden = true;
  }

  async function submit(): Promise<void> {
    if (pending) return;

    const code = codeInput.value.trim();
    const name = nameInput.value.trim();
    const deviceType = typeSelect.value as DeviceType;
    let firstInvalid: HTMLElement | null = null;
    let invalid = false;

    if (!/^[0-9]{6}$/.test(code)) {
      setFieldError(codeInput, codeError, 'Entrez les 6 chiffres du code d’appairage.');
      invalid = true;
      firstInvalid ??= codeInput;
    } else {
      setFieldError(codeInput, codeError, null);
    }
    if (name.length < 1 || name.length > 80) {
      setFieldError(nameInput, nameError, 'Entrez un nom de 1 à 80 caractères.');
      invalid = true;
      firstInvalid ??= nameInput;
    } else {
      setFieldError(nameInput, nameError, null);
    }
    if (invalid) {
      showError('Corrigez les champs indiqués avant de continuer.');
      firstInvalid?.focus();
      return;
    }

    clearError();
    pending = true;
    submitButton.disabled = true;
    submitButton.textContent = 'Appairage en cours…';
    try {
      const session = await pairDevice(code, name, deviceType);
      handlers.onPaired(session);
    } catch (error) {
      showError(describePairingError(error));
      if (error instanceof ApiError && (error.status === 401 || error.status === 422)) {
        codeInput.focus();
        codeInput.select();
      }
    } finally {
      pending = false;
      submitButton.disabled = false;
      submitButton.textContent = 'Appairer l’appareil';
    }
  }

  form.addEventListener('submit', (event) => {
    event.preventDefault();
    void submit();
  });

  const card = el('article', { class: 'card' }, [
    el('div', { class: 'card-header' }, [
      el('p', { class: 'eyebrow' }, ['Première utilisation']),
      el('h1', {}, ['Appairer cet appareil']),
      el('p', { class: 'subtitle' }, [
        'Cet appareil n’est pas encore associé à EXO. Demandez un code à un administrateur.',
      ]),
    ]),
    noticeBox,
    errorBox,
    form,
    el('p', { class: 'card-footnote' }, [
      'Le jeton d’appareil est rangé chiffré dans le navigateur (AES-GCM, clé non exportable). Il n’est jamais affiché ni placé dans l’URL.',
    ]),
  ]);
  root.replaceChildren(card);
  codeInput.focus();
}
