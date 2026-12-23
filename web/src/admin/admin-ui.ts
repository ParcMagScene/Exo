import { SessionExpiredError } from '../api/auth';
import { ApiError, type Role } from '../api/http';
import { el } from '../ui/dom';

export const ROLE_LABELS: Record<Role, string> = {
  lecture: 'Lecture',
  pilotage: 'Pilotage',
  administration: 'Administration',
};

export function plural(count: number, singular: string, pluralForm: string): string {
  return `${count} ${count > 1 ? pluralForm : singular}`;
}

export function formatDateTime(iso: string | undefined): string {
  if (!iso) return '—';
  const date = new Date(iso);
  if (Number.isNaN(date.getTime())) return '—';
  return date.toLocaleString('fr-FR', { dateStyle: 'short', timeStyle: 'short' });
}

export interface FeedbackHandle {
  status: HTMLElement;
  errorsBox: HTMLElement;
  setStatus: (message: string, state?: 'idle' | 'ok' | 'pending' | 'error') => void;
  setErrors: (messages: string[]) => void;
  handleError: (error: unknown) => void;
}

export function createFeedback(
  onSessionExpired?: (message: string) => void,
): FeedbackHandle {
  const status = el('p', { class: 'admin-status', role: 'status', 'aria-live': 'polite' });
  const errorsBox = el('div', { class: 'alert alert-error admin-errors', role: 'alert' });
  errorsBox.hidden = true;

  function setStatus(
    message: string,
    state: 'idle' | 'ok' | 'pending' | 'error' = 'idle',
  ): void {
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
    if (error instanceof SessionExpiredError && onSessionExpired) {
      onSessionExpired(error.message);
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

  return { status, errorsBox, setStatus, setErrors, handleError };
}

export function createAdminHeader(
  title: string,
  subtitle: string,
  closeAction: string,
  onClose: () => void,
): HTMLElement {
  const closeButton = el('button', { type: 'button', class: 'btn btn-ghost' }, ['Retour']);
  closeButton.setAttribute('data-action', closeAction);
  closeButton.addEventListener('click', () => onClose());
  return el('div', { class: 'admin-editor-header' }, [
    el('div', {}, [
      el('p', { class: 'eyebrow' }, ['Administration']),
      el('h2', {}, [title]),
      el('p', { class: 'subtitle' }, [subtitle]),
    ]),
    closeButton,
  ]);
}

export interface PageInfo {
  page: number;
  total: number;
  limit: number;
  nextPage?: number;
}

export interface PaginationOptions {
  prevAction: string;
  nextAction: string;
  limit: number;
  singular: string;
  pluralForm: string;
  onPrev: () => void;
  onNext: () => void;
}

export interface PaginationHandle {
  element: HTMLElement;
  update: (info: PageInfo | null) => void;
}

export function createPagination(options: PaginationOptions): PaginationHandle {
  const summary = el('p', { class: 'admin-pagination-summary' });
  const prevButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Précédent',
  ]);
  prevButton.setAttribute('data-action', options.prevAction);
  prevButton.addEventListener('click', () => options.onPrev());
  const nextButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Suivant',
  ]);
  nextButton.setAttribute('data-action', options.nextAction);
  nextButton.addEventListener('click', () => options.onNext());
  const element = el('div', { class: 'admin-pagination' }, [prevButton, summary, nextButton]);

  function update(info: PageInfo | null): void {
    if (!info) {
      summary.textContent = '';
      prevButton.disabled = true;
      nextButton.disabled = true;
      return;
    }
    const totalPages = Math.max(1, Math.ceil(info.total / options.limit));
    summary.textContent = `Page ${info.page} sur ${totalPages} · ${plural(info.total, options.singular, options.pluralForm)}`;
    prevButton.disabled = info.page <= 1;
    nextButton.disabled = !info.nextPage;
  }

  update(null);
  return { element, update };
}
