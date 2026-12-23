import { closeCameraStream, openCameraStream, SessionExpiredError } from '../api/auth';
import { ApiError, type Camera, type Role, type StreamSession } from '../api/http';
import { PlayerError, WebRtcPlayer, type PlayerFailure } from '../media/player';
import { el } from '../ui/dom';

export interface CameraTileOptions {
  camera: Camera;
  role: Role;
  onSessionExpired?: (message: string) => void;
}

export interface CameraTileHandle {
  element: HTMLElement;
  destroy: () => void;
}

type TileState = 'idle' | 'connecting' | 'playing' | 'error' | 'blocked';

const STATUS_LABELS: Record<TileState, string> = {
  idle: 'Non affiché',
  connecting: 'Connexion…',
  playing: 'En lecture',
  error: 'Interrompu',
  blocked: 'Privée',
};

function failureMessage(reason: PlayerFailure): string {
  if (reason === 'network') return 'Hors ligne ou serveur injoignable : flux vidéo interrompu.';
  if (reason === 'stream') return 'Flux vidéo expiré ou indisponible. Réessayez.';
  return 'Connexion vidéo interrompue. Réessayez.';
}

function openErrorMessage(error: unknown): string {
  if (error instanceof ApiError) {
    if (error.status === 403) {
      return error.message || 'Accès refusé pour cette caméra.';
    }
    if (error.status === 429) {
      return error.message || 'Limite de flux atteinte pour cette caméra.';
    }
    if (error.status === 503) {
      return 'Caméra hors ligne ou flux vidéo indisponible.';
    }
    if (error.code === 'network_error' || error.code === 'timeout') {
      return navigator.onLine
        ? 'Serveur EXO injoignable : impossible d’ouvrir le flux vidéo.'
        : 'Hors ligne : impossible d’ouvrir le flux vidéo.';
    }
    return error.message || 'Impossible d’ouvrir le flux vidéo.';
  }
  return 'Impossible d’ouvrir le flux vidéo.';
}

export function createCameraTile(options: CameraTileOptions): CameraTileHandle {
  const { camera, role } = options;
  const blocked = camera.private && role !== 'administration';

  const title = el('h3', { class: 'camera-tile-title' }, [camera.name || camera.cameraId]);
  const status = el('span', { class: 'camera-tile-status' }, [STATUS_LABELS.idle]);
  const video = el('video', {
    class: 'camera-tile-video',
    autoplay: true,
    playsinline: true,
  });
  video.playsInline = true;
  const message = el('p', { class: 'camera-tile-message', role: 'status', 'aria-live': 'polite' });
  const actionButton = el('button', {
    type: 'button',
    class: 'btn btn-secondary btn-small',
  });
  const closeButton = el('button', {
    type: 'button',
    class: 'btn btn-ghost btn-small',
  }, ['Fermer']);
  const overlay = el('div', { class: 'camera-tile-overlay' }, [message, actionButton]);
  const stage = el('div', { class: 'camera-tile-stage' }, [video, overlay]);
  const element = el('article', { class: 'camera-tile' }, [
    el('div', { class: 'camera-tile-header' }, [title, status]),
    stage,
    el('div', { class: 'camera-tile-actions' }, [closeButton]),
  ]);

  let tileState: TileState = 'idle';
  let generation = 0;
  let active = false;
  let destroyed = false;
  let resumeOnOnline = false;
  let player: WebRtcPlayer | null = null;
  let session: StreamSession | null = null;

  function setState(next: TileState, text: string, buttonLabel: string | null): void {
    tileState = next;
    element.dataset.state = next;
    status.textContent = STATUS_LABELS[next];
    overlay.hidden = next === 'playing';
    message.textContent = text;
    actionButton.hidden = buttonLabel === null;
    actionButton.textContent = buttonLabel ?? '';
    closeButton.hidden = next !== 'connecting' && next !== 'playing';
  }

  function stopPlayback(): void {
    if (player) {
      player.stop();
      player = null;
    }
    video.srcObject = null;
  }

  async function closeServerSession(): Promise<void> {
    const current = session;
    session = null;
    if (!current) return;
    try {
      await closeCameraStream(current.cameraId, current.sessionId);
    } catch {
      // Session expirée ou réseau coupé : le serveur la retire seul.
    }
  }

  function failWithMessage(text: string): void {
    active = false;
    generation += 1;
    stopPlayback();
    void closeServerSession();
    setState('error', text, 'Réessayer');
  }

  function resetToIdle(text: string): void {
    active = false;
    resumeOnOnline = false;
    generation += 1;
    stopPlayback();
    void closeServerSession();
    setState('idle', text, 'Afficher le flux');
  }

  function handleOpenError(error: unknown): void {
    if (error instanceof SessionExpiredError) {
      failWithMessage(error.message);
      options.onSessionExpired?.(error.message);
      return;
    }
    failWithMessage(openErrorMessage(error));
  }

  function handlePlayerFailure(reason: PlayerFailure): void {
    if (!active) return;
    failWithMessage(failureMessage(reason));
  }

  async function startStream(): Promise<void> {
    if (destroyed || blocked) return;
    const currentGeneration = ++generation;
    active = true;
    resumeOnOnline = false;
    stopPlayback();
    setState('connecting', 'Connexion au flux vidéo…', null);

    await closeServerSession();
    if (destroyed || currentGeneration !== generation || !active) return;

    let opened: StreamSession;
    try {
      opened = await openCameraStream(camera.cameraId);
    } catch (error) {
      if (destroyed || currentGeneration !== generation || !active) return;
      handleOpenError(error);
      return;
    }
    if (destroyed || currentGeneration !== generation || !active) {
      try {
        await closeCameraStream(opened.cameraId, opened.sessionId);
      } catch {
        // Session inutile : le serveur la retire seul.
      }
      return;
    }
    session = opened;

    const nextPlayer = new WebRtcPlayer({
      video,
      playUrl: opened.playUrl,
      onPlaying: () => {
        if (destroyed || currentGeneration !== generation) return;
        setState('playing', '', null);
      },
      onFailed: (reason) => {
        if (destroyed || currentGeneration !== generation) return;
        handlePlayerFailure(reason);
      },
    });
    player = nextPlayer;
    try {
      await nextPlayer.start();
    } catch (error) {
      if (destroyed || currentGeneration !== generation || player !== nextPlayer) return;
      handlePlayerFailure(error instanceof PlayerError ? error.reason : 'connection');
    }
  }

  actionButton.addEventListener('click', () => {
    if (tileState === 'idle' || tileState === 'error') void startStream();
  });

  closeButton.addEventListener('click', () => {
    if (tileState === 'connecting' || tileState === 'playing') {
      resetToIdle('Flux vidéo arrêté.');
    }
  });

  const handleBrowserOffline = (): void => {
    if (destroyed) return;
    if (tileState !== 'connecting' && tileState !== 'playing') return;
    resumeOnOnline = true;
    active = false;
    generation += 1;
    stopPlayback();
    void closeServerSession();
    setState('error', 'Hors ligne : le flux vidéo est interrompu.', 'Réessayer');
  };

  const handleBrowserOnline = (): void => {
    if (destroyed || !resumeOnOnline) return;
    resumeOnOnline = false;
    if (tileState === 'error') void startStream();
  };

  const handleVisibilityChange = (): void => {
    if (destroyed || document.visibilityState !== 'hidden') return;
    if (tileState === 'connecting' || tileState === 'playing') {
      resetToIdle('Flux vidéo arrêté : onglet en arrière-plan.');
    }
  };

  window.addEventListener('offline', handleBrowserOffline);
  window.addEventListener('online', handleBrowserOnline);
  document.addEventListener('visibilitychange', handleVisibilityChange);

  if (blocked) {
    setState('blocked', 'Caméra privée : accès réservé au rôle administration.', null);
  } else {
    setState('idle', 'Flux vidéo non affiché.', 'Afficher le flux');
  }

  return {
    element,
    destroy: () => {
      if (destroyed) return;
      destroyed = true;
      active = false;
      resumeOnOnline = false;
      generation += 1;
      stopPlayback();
      void closeServerSession();
      window.removeEventListener('offline', handleBrowserOffline);
      window.removeEventListener('online', handleBrowserOnline);
      document.removeEventListener('visibilitychange', handleVisibilityChange);
      element.remove();
    },
  };
}
