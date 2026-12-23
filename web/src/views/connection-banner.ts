import type { StateStore, StoreState } from '../store/state';
import { el } from '../ui/dom';

export interface ConnectionBannerOptions {
  onRetry?: () => void;
}

export interface ConnectionBannerHandle {
  element: HTMLElement;
  destroy: () => void;
}

export function createConnectionBanner(
  store: StateStore,
  options: ConnectionBannerOptions = {},
): ConnectionBannerHandle {
  const title = el('p', { class: 'connection-banner-title' });
  const detail = el('p', { class: 'connection-banner-detail' });
  const retry = el('button', { type: 'button', class: 'btn btn-secondary btn-small' }, [
    'Réessayer',
  ]);
  retry.hidden = true;

  const banner = el('div', { class: 'connection-banner', role: 'status', 'aria-live': 'polite' }, [
    el('div', { class: 'connection-banner-text' }, [title, detail]),
    retry,
  ]);
  const wrapper = el('div', { class: 'connection-banner-wrap' }, [banner]);
  wrapper.hidden = true;

  retry.addEventListener('click', () => {
    options.onRetry?.();
  });

  const update = (state: Readonly<StoreState>): void => {
    const { status, message } = state.connection;
    if (status === 'reconnecting') {
      wrapper.hidden = false;
      banner.className = 'connection-banner connection-banner--reconnecting';
      banner.setAttribute('role', 'status');
      banner.setAttribute('aria-live', 'polite');
      title.textContent = 'Reconnexion en cours';
      detail.textContent = 'L’état affiché est figé et les commandes sont désactivées.';
      retry.hidden = !options.onRetry;
      retry.disabled = false;
      return;
    }
    if (status === 'offline') {
      wrapper.hidden = false;
      banner.className = 'connection-banner connection-banner--offline';
      banner.setAttribute('role', 'alert');
      banner.setAttribute('aria-live', 'assertive');
      title.textContent = 'Hors ligne';
      detail.textContent =
        'Aucun état actif. Les commandes sont désactivées. La reconnexion reprend automatiquement.';
      retry.hidden = !options.onRetry;
      retry.disabled = false;
      return;
    }
    if (status === 'error') {
      wrapper.hidden = false;
      banner.className = 'connection-banner connection-banner--error';
      banner.setAttribute('role', 'alert');
      banner.setAttribute('aria-live', 'assertive');
      title.textContent = message || 'Connexion en direct impossible.';
      detail.textContent = 'Vérifiez les droits de cet appareil ou rétablissez la connexion.';
      retry.hidden = true;
      return;
    }
    wrapper.hidden = true;
  };

  const unsubscribe = store.subscribe(update);
  update(store.getState());

  return {
    element: wrapper,
    destroy: () => {
      unsubscribe();
      wrapper.remove();
    },
  };
}
