import './styles/theme.css';
import './styles/app.css';
import {
  forgetDevice,
  refreshSession,
  restoreSession,
  SessionExpiredError,
  type Session,
} from './api/auth';
import { ApiError } from './api/http';
import { VaultError } from './api/vault';
import { LiveConnection } from './api/ws';
import { setupServiceWorker } from './pwa/register-sw';
import { createStateStore, type StoreState } from './store/state';
import { el } from './ui/dom';
import { createConnectionBanner } from './views/connection-banner';
import { renderPairing } from './views/pairing';
import { renderSession } from './views/session';

type ViewState =
  | { kind: 'loading' }
  | { kind: 'pairing'; notice?: string; error?: string }
  | { kind: 'session'; session: Session; banner?: string }
  | { kind: 'error'; message: string }
  | { kind: 'storage-error'; message: string };

const REFRESH_INTERVAL_MS = 30000;

const appRoot = document.querySelector<HTMLElement>('#app');
if (!appRoot) throw new Error('Élément #app introuvable.');

const store = createStateStore();
let live: LiveConnection | null = null;

const updateSlot = el('div', { class: 'header-actions' }, [
  el('span', { class: 'environment-chip' }, ['Local / Tailscale']),
]);
const header = el('header', { class: 'app-header' }, [
  el('div', { class: 'brand' }, [
    el('span', { class: 'brand-mark', 'aria-hidden': 'true' }, ['E']),
    el('span', { class: 'brand-text' }, [
      el('strong', {}, ['EXO']),
      el('span', {}, ['Interface web']),
    ]),
  ]),
  updateSlot,
]);
const main = el('main', { class: 'app-main', id: 'app-main' });
const liveStatus = el('span', { class: 'live-status' });
const liveSummary = el('p', { class: 'live-summary' });
const livePanel = el('section', { class: 'live-panel', 'aria-label': 'État en direct' }, [
  el('div', { class: 'live-panel-header' }, [
    el('h2', { class: 'live-panel-title' }, ['État en direct']),
    liveStatus,
  ]),
  liveSummary,
]);
const connectionBanner = createConnectionBanner(store, {
  onRetry: () => live?.reconnectNow(),
});
const bannerHost = el('div', { class: 'connection-banner-host' }, [connectionBanner.element]);
const footer = el('footer', { class: 'app-footer' }, [
  el('span', {}, [`EXO · Interface web v${__APP_VERSION__}`]),
  el('span', {}, ['Accès local ou Tailscale']),
]);
appRoot.replaceChildren(el('div', { class: 'app-shell' }, [header, bannerHost, main, footer]));

setupServiceWorker(updateSlot);

let state: ViewState = { kind: 'loading' };
let refreshInFlight = false;

function countLabel(count: number, singular: string, pluralForm: string): string {
  return `${count} ${count > 1 ? pluralForm : singular}`;
}

function setLiveStatus(status: string, label: string, summary: string): void {
  liveStatus.textContent = label;
  liveStatus.dataset.status = status;
  liveSummary.textContent = summary;
}

function updateLivePanel(current: Readonly<StoreState>): void {
  const { status, message } = current.connection;
  main.dataset.connection = status;
  if (status === 'online') {
    const data = current.data;
    const parts = [
      countLabel(Object.keys(data.devices).length, 'appareil', 'appareils'),
      countLabel(Object.keys(data.rooms).length, 'pièce', 'pièces'),
      countLabel(Object.keys(data.scenes).length, 'scène', 'scènes'),
    ];
    if (data.layout?.name) parts.push(`Écran « ${data.layout.name} »`);
    setLiveStatus(
      'online',
      'Connecté',
      `Synchronisé (seq ${current.seq ?? '—'}) · ${parts.join(' · ')}`,
    );
    return;
  }
  if (status === 'reconnecting') {
    setLiveStatus(
      'reconnecting',
      'Reconnexion en cours',
      current.seq !== null
        ? `Dernière séquence : ${current.seq}. État figé, commandes désactivées.`
        : 'Établissement de la liaison en direct…',
    );
    return;
  }
  if (status === 'offline') {
    setLiveStatus(
      'offline',
      'Hors ligne',
      'Aucun état actif. Les commandes sont désactivées jusqu’à la prochaine synchronisation.',
    );
    return;
  }
  if (status === 'error') {
    setLiveStatus('error', 'Indisponible', message || 'Connexion en direct indisponible.');
    return;
  }
  setLiveStatus(status, 'Connexion…', 'Préparation de la liaison en direct…');
}

store.subscribe(updateLivePanel);
updateLivePanel(store.getState());

function render(next: ViewState): void {
  state = next;
  if (next.kind !== 'session' && live) {
    live.stop();
    live = null;
  }
  if (next.kind === 'loading') {
    main.replaceChildren(
      el('article', { class: 'card' }, [
        el('div', { class: 'loading-state', role: 'status', 'aria-live': 'polite' }, [
          el('div', { class: 'spinner', 'aria-hidden': 'true' }),
          el('p', {}, ['Vérification de l’appareil…']),
        ]),
      ]),
    );
    return;
  }
  if (next.kind === 'pairing') {
    renderPairing(
      main,
      { notice: next.notice, error: next.error },
      {
        onPaired: (session) => render({ kind: 'session', session }),
      },
    );
    return;
  }
  if (next.kind === 'session') {
    const session = next.session;
    if (!live) {
      live = new LiveConnection({
        store,
        onSessionExpired: (message) => {
          render({ kind: 'pairing', notice: message });
        },
      });
      live.start();
    }
    renderSession(
      main,
      session,
      { banner: next.banner, livePanel },
      {
        onRefresh: () => refreshCurrentSession(),
        onForget: () => forgetCurrentDevice(session),
      },
    );
    return;
  }
  if (next.kind === 'error') {
    const retry = el('button', { type: 'button', class: 'btn btn-primary btn-block' }, [
      'Réessayer',
    ]);
    retry.addEventListener('click', () => void bootstrap());
    main.replaceChildren(
      el('article', { class: 'card' }, [
        el('div', { class: 'card-header' }, [
          el('p', { class: 'eyebrow' }, ['Connexion']),
          el('h1', {}, ['Connexion impossible']),
        ]),
        el('div', { class: 'alert alert-error', role: 'alert' }, [next.message]),
        retry,
      ]),
    );
    return;
  }
  const retry = el('button', { type: 'button', class: 'btn btn-primary btn-block' }, [
    'Réessayer',
  ]);
  retry.addEventListener('click', () => void bootstrap());
  main.replaceChildren(
    el('article', { class: 'card' }, [
      el('div', { class: 'card-header' }, [
        el('p', { class: 'eyebrow' }, ['Sécurité']),
        el('h1', {}, ['Stockage protégé indisponible']),
        el('p', { class: 'subtitle' }, [
          'EXO refuse d’enregistrer le jeton sans chiffrement. Ouvrez l’application en HTTPS ou sur localhost.',
        ]),
      ]),
      el('div', { class: 'alert alert-error', role: 'alert' }, [next.message]),
      retry,
    ]),
  );
}

function describeLoadError(error: unknown): string {
  if (error instanceof ApiError) return error.message;
  return 'Impossible de charger l’application. Vérifiez la connexion puis réessayez.';
}

async function bootstrap(): Promise<void> {
  render({ kind: 'loading' });
  try {
    const session = await restoreSession();
    if (session) render({ kind: 'session', session });
    else render({ kind: 'pairing' });
  } catch (error) {
    if (error instanceof SessionExpiredError) {
      render({ kind: 'pairing', notice: error.message });
    } else if (error instanceof VaultError) {
      render({ kind: 'storage-error', message: error.message });
    } else {
      render({ kind: 'error', message: describeLoadError(error) });
    }
  }
}

async function refreshCurrentSession(): Promise<void> {
  if (refreshInFlight || state.kind !== 'session') return;
  const previousSession = state.session;
  refreshInFlight = true;
  try {
    const session = await refreshSession();
    render({ kind: 'session', session });
  } catch (error) {
    if (error instanceof SessionExpiredError) {
      render({ kind: 'pairing', notice: error.message });
    } else {
      render({
        kind: 'session',
        session: previousSession,
        banner:
          'Connexion perdue : impossible d’actualiser l’état. Les informations affichées peuvent être anciennes.',
      });
    }
  } finally {
    refreshInFlight = false;
  }
}

async function forgetCurrentDevice(session: Session): Promise<void> {
  try {
    await forgetDevice();
    render({
      kind: 'pairing',
      notice:
        'Appareil oublié sur ce navigateur. Le jeton reste valide côté serveur jusqu’à sa révocation par un administrateur.',
    });
  } catch (error) {
    const message =
      error instanceof VaultError
        ? error.message
        : 'Impossible d’oublier le jeton local. Réessayez.';
    render({ kind: 'session', session, banner: message });
  }
}

document.addEventListener('visibilitychange', () => {
  if (document.visibilityState === 'visible' && state.kind === 'session') {
    void refreshCurrentSession();
  }
});

window.setInterval(() => {
  if (!document.hidden && state.kind === 'session') void refreshCurrentSession();
}, REFRESH_INTERVAL_MS);

void bootstrap();
