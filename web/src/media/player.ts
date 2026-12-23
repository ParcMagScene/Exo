export type PlayerFailure = 'network' | 'stream' | 'connection';

export class PlayerError extends Error {
  readonly reason: PlayerFailure;

  constructor(reason: PlayerFailure) {
    super('Flux vidéo indisponible.');
    this.name = 'PlayerError';
    this.reason = reason;
  }
}

export interface WebRtcPlayerOptions {
  video: HTMLVideoElement;
  playUrl: string;
  onPlaying?: () => void;
  onFailed?: (reason: PlayerFailure) => void;
}

const ICE_GATHERING_TIMEOUT_MS = 1500;
const DISCONNECT_GRACE_MS = 1500;

function signalingUrl(playUrl: string): string {
  const url = new URL(playUrl);
  // Le proxy Caddy et le proxy Vite exposent /webrtc/stream_* sur l'origine de la PWA.
  return url.pathname.startsWith('/webrtc/') ? url.pathname : url.toString();
}

export class WebRtcPlayer {
  private readonly video: HTMLVideoElement;
  private readonly playUrl: string;
  private readonly onPlaying?: () => void;
  private readonly onFailed?: (reason: PlayerFailure) => void;
  private pc: RTCPeerConnection | null = null;
  private abort: AbortController | null = null;
  private disconnectTimer: ReturnType<typeof setTimeout> | null = null;
  private mediaStream: MediaStream | null = null;
  private stopped = false;
  private playingNotified = false;

  constructor(options: WebRtcPlayerOptions) {
    this.video = options.video;
    this.playUrl = options.playUrl;
    this.onPlaying = options.onPlaying;
    this.onFailed = options.onFailed;
  }

  async start(): Promise<void> {
    this.stopped = false;
    const pc = new RTCPeerConnection({ iceServers: [] });
    this.pc = pc;

    pc.ontrack = (event) => {
      if (this.stopped || this.pc !== pc) return;
      let stream: MediaStream;
      if (event.streams[0]) {
        stream = event.streams[0];
      } else {
        if (!this.mediaStream) this.mediaStream = new MediaStream();
        if (!this.mediaStream.getTracks().includes(event.track)) {
          this.mediaStream.addTrack(event.track);
        }
        stream = this.mediaStream;
      }
      if (this.video.srcObject !== stream) {
        this.video.srcObject = stream;
      }
      void this.video.play().catch(() => {
        if (this.stopped || this.pc !== pc) return;
        this.fail('connection');
      });
    };

    pc.onconnectionstatechange = () => {
      if (this.stopped || this.pc !== pc) return;
      const state = pc.connectionState;
      if (state === 'connected') {
        this.clearDisconnectTimer();
        if (!this.playingNotified) {
          this.playingNotified = true;
          this.onPlaying?.();
        }
        return;
      }
      if (state === 'failed' || state === 'closed') {
        this.fail('connection');
        return;
      }
      if (state === 'disconnected') {
        if (this.disconnectTimer === null) {
          this.disconnectTimer = setTimeout(() => {
            this.disconnectTimer = null;
            if (this.stopped || this.pc !== pc) return;
            if (pc.connectionState !== 'connected') this.fail('connection');
          }, DISCONNECT_GRACE_MS);
        }
      } else {
        this.clearDisconnectTimer();
      }
    };

    pc.addTransceiver('video', { direction: 'recvonly' });
    pc.addTransceiver('audio', { direction: 'recvonly' });

    let offer: RTCSessionDescriptionInit;
    try {
      offer = await pc.createOffer();
      await pc.setLocalDescription(offer);
    } catch {
      throw new PlayerError('connection');
    }
    await this.waitForIceGathering(pc);
    if (this.stopped) return;

    const localSdp = pc.localDescription?.sdp;
    if (!localSdp) throw new PlayerError('connection');

    const controller = new AbortController();
    this.abort = controller;
    let response: Response;
    try {
      response = await fetch(signalingUrl(this.playUrl), {
        method: 'POST',
        headers: { 'Content-Type': 'application/sdp', Accept: 'application/sdp' },
        body: localSdp,
        cache: 'no-store',
        credentials: 'omit',
        signal: controller.signal,
      });
    } catch (error) {
      if (this.stopped) return;
      if (error instanceof DOMException && error.name === 'AbortError') return;
      throw new PlayerError('network');
    }
    if (this.stopped) return;
    if (!response.ok) {
      const reason: PlayerFailure =
        response.status >= 500 || response.status === 0 ? 'network' : 'stream';
      throw new PlayerError(reason);
    }
    const answerSdp = await response.text();
    if (this.stopped) return;
    if (!answerSdp.trim()) throw new PlayerError('stream');

    try {
      await pc.setRemoteDescription({ type: 'answer', sdp: answerSdp });
    } catch {
      if (this.stopped) return;
      throw new PlayerError('stream');
    }
  }

  stop(): void {
    this.stopped = true;
    this.abort?.abort();
    this.abort = null;
    this.clearDisconnectTimer();
    const pc = this.pc;
    this.pc = null;
    if (pc) {
      pc.ontrack = null;
      pc.onconnectionstatechange = null;
      try {
        pc.close();
      } catch {
        // Déjà fermé.
      }
    }
    this.mediaStream = null;
    this.video.srcObject = null;
  }

  private fail(reason: PlayerFailure): void {
    if (this.stopped) return;
    this.stop();
    this.onFailed?.(reason);
  }

  private waitForIceGathering(pc: RTCPeerConnection): Promise<void> {
    if (pc.iceGatheringState === 'complete') return Promise.resolve();
    return new Promise((resolve) => {
      let done = false;
      const finish = (): void => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        pc.removeEventListener('icegatheringstatechange', onState);
        resolve();
      };
      const onState = (): void => {
        if (pc.iceGatheringState === 'complete') finish();
      };
      const timer = setTimeout(finish, ICE_GATHERING_TIMEOUT_MS);
      pc.addEventListener('icegatheringstatechange', onState);
    });
  }

  private clearDisconnectTimer(): void {
    if (this.disconnectTimer !== null) {
      clearTimeout(this.disconnectTimer);
      this.disconnectTimer = null;
    }
  }
}
