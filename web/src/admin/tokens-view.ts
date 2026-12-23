import { listTokens, revokeToken } from '../api/auth';
import type { DeviceToken, DeviceType, TokenListResponse } from '../api/http';
import { el } from '../ui/dom';
import {
  ROLE_LABELS,
  createAdminHeader,
  createFeedback,
  createPagination,
  formatDateTime,
  plural,
} from './admin-ui';

export interface TokensAdminApi {
  list(page: number, limit: number): Promise<TokenListResponse>;
  revoke(tokenId: string): Promise<void>;
}

export interface TokensViewOptions {
  onClose: () => void;
  onSessionExpired?: (message: string) => void;
  api?: TokensAdminApi;
  currentTokenId?: string;
  pageSize?: number;
}

export interface TokensViewHandle {
  element: HTMLElement;
  destroy: () => void;
}

const TYPE_LABELS: Record<DeviceType, string> = {
  desktop: 'Ordinateur',
  mobile: 'Téléphone / tablette',
  panel: 'Platine (kiosque)',
};

function tokenState(token: DeviceToken): string {
  if (!token.enabled) return 'Désactivé';
  if (token.expiresAt) {
    const expires = new Date(token.expiresAt);
    if (!Number.isNaN(expires.getTime()) && expires.getTime() <= Date.now()) return 'Expiré';
  }
  return 'Actif';
}

export function createTokensView(options: TokensViewOptions): TokensViewHandle {
  const api: TokensAdminApi = options.api ?? {
    list: (page, limit) => listTokens(page, limit),
    revoke: (tokenId) => revokeToken(tokenId),
  };
  const limit = options.pageSize ?? 25;
  const feedback = createFeedback(options.onSessionExpired);
  let destroyed = false;
  let loading = false;
  let actionBusy = false;
  let page = 1;
  let data: TokenListResponse | null = null;
  let pendingRevokeId: string | null = null;

  const tokenList = el('div', { class: 'admin-token-list', 'aria-live': 'polite' });

  function showListMessage(message: string): void {
    tokenList.replaceChildren(el('p', { class: 'admin-empty' }, [message]));
  }

  function renderToken(token: DeviceToken): HTMLElement {
    const name = token.deviceName.trim() || token.tokenId;
    const isCurrent = options.currentTokenId === token.tokenId;
    const actions = el('div', { class: 'admin-token-actions' });

    if (isCurrent) {
      const selfButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
        'Cet appareil',
      ]);
      selfButton.disabled = true;
      selfButton.setAttribute(
        'aria-label',
        'Cet appareil : impossible de le révoquer depuis lui-même.',
      );
      selfButton.setAttribute(
        'title',
        'Impossible de révoquer l’appareil utilisé pour l’administration.',
      );
      actions.append(selfButton);
    } else if (pendingRevokeId === token.tokenId) {
      const confirm = el('button', { type: 'button', class: 'btn btn-danger btn-small' }, [
        'Confirmer la révocation',
      ]);
      confirm.setAttribute('data-action', 'confirm-revoke-token');
      confirm.setAttribute('data-token-id', token.tokenId);
      confirm.disabled = actionBusy;
      confirm.addEventListener('click', () => void revokeDevice(token.tokenId, name));
      const cancel = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
        'Annuler',
      ]);
      cancel.setAttribute('data-action', 'cancel-revoke-token');
      cancel.setAttribute('data-token-id', token.tokenId);
      cancel.disabled = actionBusy;
      cancel.addEventListener('click', () => {
        pendingRevokeId = null;
        renderList();
      });
      actions.append(confirm, cancel);
    } else {
      const revoke = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
        'Révoquer',
      ]);
      revoke.setAttribute('data-action', 'revoke-token');
      revoke.setAttribute('data-token-id', token.tokenId);
      revoke.disabled = actionBusy;
      revoke.addEventListener('click', () => {
        pendingRevokeId = token.tokenId;
        renderList();
      });
      actions.append(revoke);
    }

    const details = [
      `${ROLE_LABELS[token.role]} · ${TYPE_LABELS[token.deviceType]} · ${tokenState(token)}`,
      `${token.tokenId} · Créé le ${formatDateTime(token.createdAt)}`,
      `Dernière utilisation : ${formatDateTime(token.lastUsedAt)} · Expiration : ${formatDateTime(token.expiresAt)}`,
    ];

    return el('article', { class: 'admin-token-item', 'data-token-id': token.tokenId }, [
      el('div', { class: 'admin-token-info' }, [
        el('strong', { class: 'admin-token-name' }, [name]),
        ...details.map((line) => el('span', { class: 'admin-token-meta' }, [line])),
      ]),
      actions,
    ]);
  }

  function renderList(): void {
    if (!data || data.items.length === 0) {
      showListMessage('Aucun appareil appairé.');
      pagination.update(data);
      return;
    }
    tokenList.replaceChildren(...data.items.map(renderToken));
    pagination.update(data);
  }

  async function loadTokens(targetPage = page, showStatus = true): Promise<boolean> {
    if (loading) return false;
    loading = true;
    if (showStatus) feedback.setStatus('Chargement des jetons…', 'pending');
    try {
      let result = await api.list(targetPage, limit);
      if (destroyed) return false;
      if (result.items.length === 0 && targetPage > 1 && result.total > 0) {
        targetPage = Math.max(1, Math.ceil(result.total / limit));
        result = await api.list(targetPage, limit);
        if (destroyed) return false;
      }
      page = result.page;
      data = result;
      renderList();
      if (showStatus) {
        feedback.setStatus(
          `${plural(result.total, 'appareil appairé chargé', 'appareils appairés chargés')}.`,
          'idle',
        );
      }
      return true;
    } catch (error) {
      if (!destroyed) {
        feedback.handleError(error);
        pagination.update(data);
        if (!data) showListMessage('Liste des jetons indisponible.');
      }
      return false;
    } finally {
      loading = false;
    }
  }

  async function revokeDevice(tokenId: string, name: string): Promise<void> {
    if (actionBusy) return;
    actionBusy = true;
    feedback.setErrors([]);
    feedback.setStatus('Révocation…', 'pending');
    renderList();
    try {
      await api.revoke(tokenId);
      if (destroyed) return;
      pendingRevokeId = null;
      if (data) {
        data = {
          ...data,
          items: data.items.filter((token) => token.tokenId !== tokenId),
          total: Math.max(0, data.total - 1),
        };
      }
      renderList();
      const reloaded = await loadTokens(data?.page ?? page, false);
      if (!destroyed && reloaded) {
        feedback.setStatus(`Appareil « ${name} » révoqué. L’accès est refusé immédiatement.`, 'ok');
      }
    } catch (error) {
      if (!destroyed) {
        pendingRevokeId = null;
        feedback.handleError(error);
      }
    } finally {
      actionBusy = false;
      if (!destroyed) renderList();
    }
  }

  const pagination = createPagination({
    prevAction: 'tokens-prev',
    nextAction: 'tokens-next',
    limit,
    singular: 'appareil',
    pluralForm: 'appareils',
    onPrev: () => {
      if (actionBusy || loading || page <= 1) return;
      pendingRevokeId = null;
      void loadTokens(page - 1);
    },
    onNext: () => {
      if (actionBusy || loading || !data?.nextPage) return;
      pendingRevokeId = null;
      void loadTokens(data.nextPage);
    },
  });

  const refreshButton = el('button', { type: 'button', class: 'btn btn-ghost btn-small' }, [
    'Actualiser',
  ]);
  refreshButton.setAttribute('data-action', 'refresh-tokens');
  refreshButton.addEventListener('click', () => {
    if (actionBusy) return;
    pendingRevokeId = null;
    void loadTokens();
  });

  const listSection = el('section', { class: 'admin-section', 'aria-label': 'Jetons des appareils' }, [
    el('div', { class: 'admin-section-header' }, [
      el('h3', {}, ['Appareils appairés']),
      el('div', { class: 'admin-section-actions' }, [refreshButton]),
    ]),
    tokenList,
    pagination.element,
  ]);

  const root = el('section', { class: 'admin-editor', 'aria-label': 'Jetons et appareils' }, [
    createAdminHeader(
      'Jetons et appareils',
      'Consulter les appareils appairés et révoquer un jeton. La révocation refuse l’accès immédiatement.',
      'close-tokens',
      options.onClose,
    ),
    feedback.status,
    feedback.errorsBox,
    listSection,
  ]);

  showListMessage('Chargement des jetons…');
  void loadTokens();

  return {
    element: root,
    destroy: () => {
      destroyed = true;
    },
  };
}
