import type { Session } from '../api/auth';
import type { DeviceType, Role } from '../api/http';
import { el } from '../ui/dom';

export interface SessionViewOptions {
  banner?: string;
  livePanel?: HTMLElement;
  widgetPanel?: HTMLElement;
}

export interface SessionViewHandlers {
  onRefresh: () => Promise<void>;
  onForget: () => Promise<void>;
  onOpenLayoutEditor?: () => void;
  onOpenTokens?: () => void;
  onOpenAudit?: () => void;
  onOpenGroups?: () => void;
  onOpenMacros?: () => void;
}

const ROLE_LABELS: Record<Role, string> = {
  lecture: 'Lecture',
  pilotage: 'Pilotage',
  administration: 'Administration',
};

const ROLE_DESCRIPTIONS: Record<Role, string> = {
  lecture: 'Consultation uniquement.',
  pilotage: 'Commandes autorisées.',
  administration: 'Administration complète.',
};

const TYPE_LABELS: Record<DeviceType, string> = {
  desktop: 'Ordinateur',
  mobile: 'Téléphone / tablette',
  panel: 'Platine (kiosque)',
};

function modeLabel(mode: string | undefined): string {
  if (mode === 'normal') return 'Normal';
  if (mode === 'maintenance') return 'Maintenance';
  if (mode === 'degraded') return 'Dégradé';
  return '—';
}

function formatTime(iso: string): string {
  const date = new Date(iso);
  if (Number.isNaN(date.getTime())) return '—';
  return date.toLocaleTimeString('fr-FR', { hour: '2-digit', minute: '2-digit', second: '2-digit' });
}

function formatDate(iso: string | undefined): string {
  if (!iso) return '—';
  const date = new Date(iso);
  if (Number.isNaN(date.getTime())) return '—';
  return date.toLocaleDateString('fr-FR');
}

function infoItem(label: string, value: string): HTMLElement {
  return el('div', { class: 'info-item' }, [el('dt', {}, [label]), el('dd', {}, [value])]);
}

export function renderSession(
  root: HTMLElement,
  session: Session,
  options: SessionViewOptions,
  handlers: SessionViewHandlers,
): void {
  const bannerText =
    options.banner ??
    (session.info ? null : 'Impossible de lire l’état du serveur EXO. Actualisez pour réessayer.');
  const bannerBox = bannerText
    ? el('div', { class: 'alert alert-warning', role: 'alert' }, [bannerText])
    : null;

  const refreshButton = el('button', { type: 'button', class: 'btn btn-primary' }, [
    'Actualiser l’état',
  ]);
  refreshButton.disabled = false;
  refreshButton.addEventListener('click', async () => {
    refreshButton.disabled = true;
    refreshButton.textContent = 'Actualisation…';
    await handlers.onRefresh();
    if (refreshButton.isConnected) {
      refreshButton.disabled = false;
      refreshButton.textContent = 'Actualiser l’état';
    }
  });

  const forgetButton = el('button', { type: 'button', class: 'btn btn-ghost' }, [
    'Oublier cet appareil',
  ]);
  const confirmButton = el('button', { type: 'button', class: 'btn btn-danger' }, [
    'Confirmer l’oubli',
  ]);
  const cancelButton = el('button', { type: 'button', class: 'btn btn-secondary' }, ['Annuler']);
  const confirmPanel = el('div', { class: 'confirm-panel' }, [
    el('p', {}, [
      'Oublier le jeton sur ce navigateur ? Le jeton reste valide côté serveur jusqu’à sa révocation par un administrateur.',
    ]),
    el('div', { class: 'confirm-actions' }, [confirmButton, cancelButton]),
  ]);
  confirmPanel.hidden = true;

  forgetButton.addEventListener('click', () => {
    confirmPanel.hidden = false;
    forgetButton.disabled = true;
    confirmButton.focus();
  });
  cancelButton.addEventListener('click', () => {
    confirmPanel.hidden = true;
    forgetButton.disabled = false;
    forgetButton.focus();
  });
  confirmButton.addEventListener('click', async () => {
    confirmButton.disabled = true;
    cancelButton.disabled = true;
    confirmButton.textContent = 'Oubli en cours…';
    await handlers.onForget();
  });

  const adminActions = el('div', { class: 'admin-entry-actions' });
  if (handlers.onOpenLayoutEditor) {
    const openButton = el('button', { type: 'button', class: 'btn btn-secondary' }, [
      'Éditeur d’écrans',
    ]);
    openButton.setAttribute('data-admin-action', 'open-layout-editor');
    openButton.addEventListener('click', () => handlers.onOpenLayoutEditor?.());
    adminActions.append(openButton);
  }
  if (handlers.onOpenTokens) {
    const tokensButton = el('button', { type: 'button', class: 'btn btn-secondary' }, [
      'Jetons et appareils',
    ]);
    tokensButton.setAttribute('data-admin-action', 'open-tokens');
    tokensButton.addEventListener('click', () => handlers.onOpenTokens?.());
    adminActions.append(tokensButton);
  }
  if (handlers.onOpenAudit) {
    const auditButton = el('button', { type: 'button', class: 'btn btn-secondary' }, [
      'Journal d’audit',
    ]);
    auditButton.setAttribute('data-admin-action', 'open-audit');
    auditButton.addEventListener('click', () => handlers.onOpenAudit?.());
    adminActions.append(auditButton);
  }
  if (handlers.onOpenGroups) {
    const groupsButton = el('button', { type: 'button', class: 'btn btn-secondary' }, [
      'Groupes',
    ]);
    groupsButton.setAttribute('data-admin-action', 'open-groups');
    groupsButton.addEventListener('click', () => handlers.onOpenGroups?.());
    adminActions.append(groupsButton);
  }
  if (handlers.onOpenMacros) {
    const macrosButton = el('button', { type: 'button', class: 'btn btn-secondary' }, [
      'Macros',
    ]);
    macrosButton.setAttribute('data-admin-action', 'open-macros');
    macrosButton.addEventListener('click', () => handlers.onOpenMacros?.());
    adminActions.append(macrosButton);
  }
  const adminEntry =
    session.profile.role === 'administration' && adminActions.children.length > 0
      ? el('section', { class: 'admin-entry', 'aria-label': 'Administration' }, [
          el('div', { class: 'admin-entry-text' }, [
            el('h2', {}, ['Administration']),
            el('p', { class: 'subtitle' }, [
              'Gérer les écrans, les appareils appairés, les groupes et les macros, consulter le journal d’audit.',
            ]),
          ]),
          adminActions,
        ])
      : null;

  const info = session.info;
  const heading = el('h1', { tabindex: '-1' }, [session.profile.deviceName]);
  const card = el('article', { class: 'card' }, [
    el('div', { class: 'card-header' }, [
      el('p', { class: 'eyebrow' }, ['Appareil appairé']),
      heading,
      el('p', { class: 'subtitle' }, [
        `${TYPE_LABELS[session.profile.deviceType]} · Rôle ${ROLE_LABELS[session.profile.role]} · ${ROLE_DESCRIPTIONS[session.profile.role]}`,
      ]),
    ]),
    el('div', { class: 'status-row' }, [
      el('span', { class: 'chip' }, ['Appareil appairé']),
      el('span', { class: 'chip' }, [`Rôle ${ROLE_LABELS[session.profile.role]}`]),
    ]),
    ...(adminEntry ? [adminEntry] : []),
    ...(options.widgetPanel ? [options.widgetPanel] : []),
    ...(options.livePanel ? [options.livePanel] : []),
    bannerBox,
    el('dl', { class: 'info-grid' }, [
      infoItem('Hôte EXO', info?.hostName ?? '—'),
      infoItem('Version du cœur', info?.coreVersion ?? '—'),
      infoItem('Version API', info?.apiVersion ?? '—'),
      infoItem('Mode', modeLabel(info?.mode)),
      infoItem('Dernière vérification', formatTime(session.checkedAt)),
      infoItem('Expiration du jeton', formatDate(session.profile.expiresAt)),
    ]),
    el('div', { class: 'actions' }, [refreshButton, forgetButton]),
    confirmPanel,
    el('p', { class: 'card-footnote' }, [
      'Le jeton de cet appareil est stocké chiffré (AES-GCM) dans le navigateur. Il n’est jamais affiché ni placé dans l’URL.',
    ]),
  ]);
  root.replaceChildren(card);
  heading.focus({ preventScroll: true });
}
