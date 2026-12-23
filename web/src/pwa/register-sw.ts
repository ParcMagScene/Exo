import { el } from '../ui/dom';

export function setupServiceWorker(headerActions: HTMLElement): void {
  if (!import.meta.env.PROD || !('serviceWorker' in navigator)) return;

  let reloadOnControllerChange = false;

  navigator.serviceWorker.addEventListener('controllerchange', () => {
    if (!reloadOnControllerChange) return;
    reloadOnControllerChange = false;
    window.location.reload();
  });

  const showUpdateBanner = (registration: ServiceWorkerRegistration): void => {
    const existingButton = headerActions.querySelector<HTMLButtonElement>(
      '.update-banner button',
    );
    if (existingButton) {
      existingButton.disabled = false;
      existingButton.textContent = 'Mettre à jour';
      return;
    }
    const button = el('button', { type: 'button', class: 'btn btn-primary btn-small' }, [
      'Mettre à jour',
    ]);
    button.addEventListener('click', () => {
      const waiting = registration.waiting;
      if (!waiting) {
        button.disabled = false;
        button.textContent = 'Mettre à jour';
        return;
      }
      button.disabled = true;
      button.textContent = 'Mise à jour…';
      reloadOnControllerChange = true;
      waiting.postMessage({ type: 'SKIP_WAITING' });
    });
    const banner = el('div', { class: 'update-banner', role: 'status' }, [
      el('span', {}, ['Nouvelle version disponible.']),
      button,
    ]);
    headerActions.append(banner);
  };

  window.addEventListener('load', () => {
    void navigator.serviceWorker
      .register('/service-worker.js', { updateViaCache: 'none' })
      .then((registration) => {
        if (registration.waiting && navigator.serviceWorker.controller) {
          showUpdateBanner(registration);
        }
        registration.addEventListener('updatefound', () => {
          const installing = registration.installing;
          if (!installing) return;
          installing.addEventListener('statechange', () => {
            if (installing.state === 'installed' && navigator.serviceWorker.controller) {
              showUpdateBanner(registration);
            }
          });
        });
        document.addEventListener('visibilitychange', () => {
          if (document.visibilityState === 'visible') {
            void registration.update().catch(() => undefined);
          }
        });
      })
      .catch(() => {
        // Le service worker est optionnel : l'application reste utilisable en ligne.
      });
  });
}
