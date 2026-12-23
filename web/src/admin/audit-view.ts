import { listAudit } from '../api/auth';
import type {
  AuditEntry,
  AuditListResponse,
  AuditQuery,
  AuditResult,
} from '../api/http';
import { el } from '../ui/dom';
import {
  ROLE_LABELS,
  createAdminHeader,
  createFeedback,
  createPagination,
  formatDateTime,
  plural,
} from './admin-ui';

export interface AuditAdminApi {
  list(query: AuditQuery): Promise<AuditListResponse>;
}

export interface AuditViewOptions {
  onClose: () => void;
  onSessionExpired?: (message: string) => void;
  api?: AuditAdminApi;
  pageSize?: number;
}

export interface AuditViewHandle {
  element: HTMLElement;
  destroy: () => void;
}

export interface AuditFilterValues {
  tokenId: string;
  target: string;
  result: '' | AuditResult;
  from: string;
  to: string;
}

const RESULT_LABELS: Record<AuditResult, string> = {
  ok: 'Succès',
  failed: 'Échec',
};

function emptyAuditFilters(): AuditFilterValues {
  return { tokenId: '', target: '', result: '', from: '', to: '' };
}

function toIsoDate(value: string, label: string, errors: string[]): string | undefined {
  const trimmed = value.trim();
  if (!trimmed) return undefined;
  const date = new Date(trimmed);
  if (Number.isNaN(date.getTime())) {
    errors.push(`${label} invalide.`);
    return undefined;
  }
  return date.toISOString();
}

export function buildAuditQuery(
  filters: AuditFilterValues,
  page: number,
  limit: number,
): { query: AuditQuery; errors: string[] } {
  const errors: string[] = [];
  const query: AuditQuery = { page, limit };
  const tokenId = filters.tokenId.trim();
  if (tokenId) query.tokenId = tokenId;
  const target = filters.target.trim();
  if (target) query.target = target;
  if (filters.result) query.result = filters.result;
  const from = toIsoDate(filters.from, 'Date de début', errors);
  const to = toIsoDate(filters.to, 'Date de fin', errors);
  if (from) query.from = from;
  if (to) query.to = to;
  if (from && to && new Date(from).getTime() > new Date(to).getTime()) {
    errors.push('La date de début doit précéder la date de fin.');
  }
  return { query, errors };
}

export function createAuditView(options: AuditViewOptions): AuditViewHandle {
  const api: AuditAdminApi = options.api ?? {
    list: (query) => listAudit(query),
  };
  const limit = options.pageSize ?? 25;
  const feedback = createFeedback(options.onSessionExpired);
  let destroyed = false;
  let loading = false;
  let page = 1;
  let activeFilters: AuditFilterValues = emptyAuditFilters();
  let data: AuditListResponse | null = null;

  const tokenIdInput = el('input', {
    id: 'audit-token-id',
    type: 'text',
    class: 'input',
    autocomplete: 'off',
    placeholder: 'tok_…',
  });
  tokenIdInput.setAttribute('data-audit-filter', 'tokenId');
  const targetInput = el('input', {
    id: 'audit-target',
    type: 'text',
    class: 'input',
    autocomplete: 'off',
    placeholder: 'device:salon-lampe-01',
  });
  targetInput.setAttribute('data-audit-filter', 'target');
  const resultSelect = el('select', { id: 'audit-result', class: 'select' }, [
    el('option', { value: '' }, ['Tous les résultats']),
    el('option', { value: 'ok' }, ['Succès']),
    el('option', { value: 'failed' }, ['Échec']),
  ]);
  resultSelect.setAttribute('data-audit-filter', 'result');
  const fromInput = el('input', { id: 'audit-from', type: 'datetime-local', class: 'input' });
  fromInput.setAttribute('data-audit-filter', 'from');
  const toInput = el('input', { id: 'audit-to', type: 'datetime-local', class: 'input' });
  toInput.setAttribute('data-audit-filter', 'to');

  function filterField(labelText: string, forId: string, control: HTMLElement): HTMLElement {
    return el('div', { class: 'admin-field' }, [
      el('label', { class: 'admin-field-label', for: forId }, [labelText]),
      control,
    ]);
  }

  function readFilters(): AuditFilterValues {
    const result = resultSelect.value;
    return {
      tokenId: tokenIdInput.value,
      target: targetInput.value,
      result: result === 'ok' || result === 'failed' ? result : '',
      from: fromInput.value,
      to: toInput.value,
    };
  }

  function writeFilters(filters: AuditFilterValues): void {
    tokenIdInput.value = filters.tokenId;
    targetInput.value = filters.target;
    resultSelect.value = filters.result;
    fromInput.value = filters.from;
    toInput.value = filters.to;
  }

  const applyButton = el('button', { type: 'button', class: 'btn btn-primary' }, ['Appliquer']);
  applyButton.setAttribute('data-action', 'apply-audit-filters');
  const resetButton = el('button', { type: 'button', class: 'btn btn-secondary' }, [
    'Réinitialiser',
  ]);
  resetButton.setAttribute('data-action', 'reset-audit-filters');

  const filtersSection = el('section', { class: 'admin-section', 'aria-label': 'Filtres du journal' }, [
    el('div', { class: 'admin-section-header' }, [el('h3', {}, ['Filtres'])]),
    el('div', { class: 'admin-filter-grid' }, [
      filterField('Jeton', 'audit-token-id', tokenIdInput),
      filterField('Cible exacte', 'audit-target', targetInput),
      filterField('Résultat', 'audit-result', resultSelect),
      filterField('Depuis', 'audit-from', fromInput),
      filterField('Jusqu’à', 'audit-to', toInput),
    ]),
    el('div', { class: 'admin-filter-actions' }, [applyButton, resetButton]),
  ]);

  const auditList = el('div', { class: 'admin-audit-list', 'aria-live': 'polite' });

  function showListMessage(message: string): void {
    auditList.replaceChildren(el('p', { class: 'admin-empty' }, [message]));
  }

  function renderEntry(entry: AuditEntry): HTMLElement {
    const details = [
      `${formatDateTime(entry.ts)} · ${entry.deviceName || '—'} (${entry.tokenId || '—'}) · Rôle ${ROLE_LABELS[entry.role]}`,
      `Cible : ${entry.target || '—'}${entry.errorCode ? ` · Erreur ${entry.errorCode}` : ''}`,
    ];
    if (entry.requestId) details.push(`Requête ${entry.requestId}`);
    return el('article', { class: 'admin-audit-item', 'data-audit-id': entry.auditId }, [
      el('div', { class: 'admin-audit-main' }, [
        el('div', { class: 'admin-audit-title' }, [
          el('strong', { class: 'admin-audit-action' }, [entry.action || '—']),
          el('span', {
            class: `admin-audit-result admin-audit-result--${entry.result}`,
          }, [RESULT_LABELS[entry.result]]),
        ]),
        ...details.map((line) => el('span', { class: 'admin-audit-meta' }, [line])),
      ]),
    ]);
  }

  function renderList(): void {
    if (!data || data.items.length === 0) {
      showListMessage('Aucune entrée d’audit.');
      pagination.update(data);
      return;
    }
    auditList.replaceChildren(...data.items.map(renderEntry));
    pagination.update(data);
  }

  async function loadAudit(
    targetPage = page,
    targetFilters = activeFilters,
  ): Promise<boolean> {
    if (loading) return false;
    loading = true;
    try {
      const built = buildAuditQuery(targetFilters, targetPage, limit);
      if (built.errors.length > 0) {
        feedback.setErrors(built.errors);
        feedback.setStatus('Corrigez les erreurs avant de filtrer.', 'error');
        return false;
      }
      feedback.setErrors([]);
      feedback.setStatus('Chargement du journal…', 'pending');
      const result = await api.list(built.query);
      if (destroyed) return false;
      page = result.page;
      activeFilters = targetFilters;
      data = result;
      renderList();
      feedback.setStatus(
        `${plural(result.total, 'entrée chargée', 'entrées chargées')}.`,
        'idle',
      );
      return true;
    } catch (error) {
      if (!destroyed) {
        writeFilters(activeFilters);
        feedback.handleError(error);
        pagination.update(data);
        if (!data) showListMessage('Journal d’audit indisponible.');
      }
      return false;
    } finally {
      loading = false;
    }
  }

  const pagination = createPagination({
    prevAction: 'audit-prev',
    nextAction: 'audit-next',
    limit,
    singular: 'entrée',
    pluralForm: 'entrées',
    onPrev: () => {
      if (!loading && page > 1) void loadAudit(page - 1);
    },
    onNext: () => {
      if (!loading && data?.nextPage) void loadAudit(data.nextPage);
    },
  });

  function resetFilters(): void {
    writeFilters(emptyAuditFilters());
    void loadAudit(1, emptyAuditFilters());
  }

  applyButton.addEventListener('click', () => {
    void loadAudit(1, readFilters());
  });
  resetButton.addEventListener('click', () => void resetFilters());

  const refreshButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Actualiser',
  ]);
  refreshButton.setAttribute('data-action', 'refresh-audit');
  refreshButton.addEventListener('click', () => void loadAudit());

  const entriesSection = el('section', { class: 'admin-section', 'aria-label': 'Entrées du journal' }, [
    el('div', { class: 'admin-section-header' }, [
      el('h3', {}, ['Entrées']),
      el('div', { class: 'admin-section-actions' }, [refreshButton]),
    ]),
    auditList,
    pagination.element,
  ]);

  const root = el('section', { class: 'admin-editor', 'aria-label': 'Journal d’audit' }, [
    createAdminHeader(
      'Journal d’audit',
      'Consulter les actions enregistrées. Aucun secret n’est affiché.',
      'close-audit',
      options.onClose,
    ),
    feedback.status,
    feedback.errorsBox,
    filtersSection,
    entriesSection,
  ]);

  showListMessage('Chargement du journal…');
  void loadAudit();

  return {
    element: root,
    destroy: () => {
      destroyed = true;
    },
  };
}
