"""XTTS-v2 (Coqui) -- serveur WebSocket TTS EXO (streaming PCM16 24 kHz).

Protocole WebSocket (miroir 1:1 du serveur Orpheus pour compatibilite GUI) :

    -> JSON  {"type":"synthesize","text":"...","voice":"xtts","rate":1.0}
             {"type":"cancel"} | {"type":"ping"} | {"type":"list_voices"}
             {"type":"set_voice","voice":"xtts"}
    <- JSON  {"type":"ready","sample_rate":24000,"backend":"xtts-v2","phase":...}
    <- JSON  {"type":"start","text":"..."}
    <- bytes PCM16 24 kHz mono LE  (chunks paces)
    <- JSON  {"type":"end","duration":..,"first_chunk_ms":..,"total_ms":..,"chunks":..,"rtf":..}
    <- JSON  {"type":"voices"|"voice_set"|"pong"|"error",...}

HTTP /health multiplexe sur le meme port.

Variables d'environnement :
    XTTS_MODEL_NAME         nom modele Coqui (defaut: tts_models/multilingual/multi-dataset/xtts_v2)
    XTTS_DEFAULT_VOICE      voix par defaut (defaut: "Damien Black")
    XTTS_VOICES_DIR         dossier WAV cloning (defaut: services/xtts/voices)
    XTTS_LANGUAGE           code langue (defaut: fr)
    XTTS_STREAM_CHUNK_SIZE  tokens par chunk stream XTTS (defaut: 20)
    XTTS_DEFAULT_RATE       rate par defaut (defaut: 1.0)
    XTTS_SENTENCE_PAUSE_MS  pause silence inter-phrase ms (defaut: 0)
    XTTS_COMMA_PAUSE_MS     pause silence inter-virgule ms (defaut: 0)
    XTTS_WS_HOST            host bind (defaut: 0.0.0.0)
    XTTS_WS_PORT            port (defaut: 8767)
    XTTS_WS_CHUNK_BYTES     taille chunk WS PCM16 (defaut: 1920)
    COQUI_TOS_AGREED        accepte CPML license XTTS (doit etre "1")
"""
from __future__ import annotations

import argparse
import asyncio
import concurrent.futures
try:
    import ujson as json
except ImportError:
    import json
import logging
import os
import sys
import threading
import time
from pathlib import Path
from typing import Iterator, List, Optional

import numpy as np
import torch
import websockets

logging.basicConfig(
    level=logging.INFO,
    format="%(asctime)s [XTTS-WS] %(levelname)s %(message)s",
    datefmt="%H:%M:%S",
)
log = logging.getLogger("xtts.ws")


SAMPLE_RATE = 24000
OUTPUT_BYTES_PER_SAMPLE = 2  # PCM16 mono
CHANNELS = 1

# Tailles autorisees (samples @24 kHz) : alignees sur Orpheus pour
# compatibilite resampler EXO C++ (24->48 kHz mono->stereo, 192k B/s).
#   480  samples = 20  ms = 960  B
#   960  samples = 40  ms = 1920 B   (default historique)
#   1920 samples = 80  ms = 3840 B   (anti-underflow recommande)
#   2880 samples = 120 ms = 5760 B
ALLOWED_CHUNK_SAMPLES = (480, 960, 1920, 2880)
DEFAULT_CHUNK_SAMPLES = 960
DEFAULT_CHUNK_BYTES   = DEFAULT_CHUNK_SAMPLES * OUTPUT_BYTES_PER_SAMPLE

_SILENCE_PAD = bytes(max(ALLOWED_CHUNK_SAMPLES) * OUTPUT_BYTES_PER_SAMPLE)

# ---------------------------------------------------------------------------
# Phase de readiness globale (parite avec serveur Orpheus)
# ---------------------------------------------------------------------------
READY_PHASE: str = "ready_loading"
LOAD_DONE: "asyncio.Event | None" = None
CONNECTED_CLIENTS: "set" = set()


# ---------------------------------------------------------------------------
# Etat moteur XTTS
# ---------------------------------------------------------------------------
class XttsState:
    model = None                 # Xtts (TTS.tts.models.xtts.Xtts)
    config = None                # XttsConfig
    builtin_speakers: List[str] = []
    cloned_voices: dict = {}     # name -> (gpt_cond_latent, speaker_embedding)
    default_voice: str = "Damien Black"
    voices: List[str] = []       # union builtin + cloned, lower-case keys exposees
    language: str = "fr"
    device: str = "cuda" if torch.cuda.is_available() else "cpu"


STATE = XttsState()


# Alias GUI -> voix interne. "xtts" est la voix logique unique exposee
# (parite avec "orpheus" cote Orpheus). Tout autre nom inconnu tombe sur
# STATE.default_voice.
VOICE_ALIASES = {
    "xtts":          "__default__",
    "orpheus":       "__default__",   # remap retro-compatibilite
    "exo_default":   "__default__",
    "default":       "__default__",
    "fr_male_01":    "__default__",
    "fr_male":       "__default__",
    "male":          "__default__",
    "fr_female_01":  "__default__",
    "fr_female_02":  "__default__",
    "fr_female":     "__default__",
    "female":        "__default__",
    # legacy XTTS direct names (deja XTTS, donc passent)
    "pierre":        "__default__",
    "amelie":        "__default__",
    "marie":         "__default__",
}


def _resolve_voice(voice: Optional[str]) -> str:
    """Renvoie le nom de voix XTTS reelle (builtin ou cloned)."""
    raw = (voice or "").strip()
    if not raw:
        return STATE.default_voice
    low = raw.lower()
    # Cloned voices (cle exacte tolerante a la casse)
    for name in STATE.cloned_voices:
        if name.lower() == low:
            return name
    # Builtin speakers (matching exact insensible casse)
    for name in STATE.builtin_speakers:
        if name.lower() == low:
            return name
    # Alias logique
    if low in VOICE_ALIASES:
        return STATE.default_voice
    log.warning("voice inconnue '%s' -> fallback '%s'", raw, STATE.default_voice)
    return STATE.default_voice


# ---------------------------------------------------------------------------
# Conversion audio (identique a Orpheus pour parite)
# ---------------------------------------------------------------------------
def _float_to_pcm16(wave: np.ndarray) -> bytes:
    if wave is None or wave.size == 0:
        return b""
    arr = np.asarray(wave)
    if arr.ndim > 1:
        if arr.shape[0] in (1, 2):
            arr = arr[0]
        elif arr.shape[-1] in (1, 2):
            arr = arr[..., 0]
        else:
            arr = arr.reshape(-1)
    if arr.dtype != np.float32 or not arr.flags.writeable:
        arr = arr.astype(np.float32, copy=True)
    np.clip(arr, -1.0, 1.0, out=arr)
    pcm = (arr * 32767.0).astype("<i2", copy=False)
    return np.ascontiguousarray(pcm).tobytes()


def _pcm_duration_seconds(pcm_bytes: int) -> float:
    samples = pcm_bytes // OUTPUT_BYTES_PER_SAMPLE
    return samples / float(SAMPLE_RATE)


def _normalize_chunk_bytes(raw: int) -> int:
    samples = max(1, int(raw)) // OUTPUT_BYTES_PER_SAMPLE
    if samples in ALLOWED_CHUNK_SAMPLES:
        return samples * OUTPUT_BYTES_PER_SAMPLE
    snapped = min(ALLOWED_CHUNK_SAMPLES, key=lambda s: abs(s - samples))
    log.warning(
        "chunk_bytes=%d (=%d samples) hors specs ; snap -> %d samples (%d B)",
        raw, samples, snapped, snapped * OUTPUT_BYTES_PER_SAMPLE,
    )
    return snapped * OUTPUT_BYTES_PER_SAMPLE


# ---------------------------------------------------------------------------
# Chargement modele
# ---------------------------------------------------------------------------
def load_xtts() -> None:
    """Charge le modele XTTS-v2 + scanne voices/*.wav pour cloning."""
    from TTS.tts.configs.xtts_config import XttsConfig
    from TTS.tts.models.xtts import Xtts
    from TTS.utils.manage import ModelManager

    model_name = os.environ.get(
        "XTTS_MODEL_NAME",
        "tts_models/multilingual/multi-dataset/xtts_v2",
    )
    log.info("download/check XTTS model: %s", model_name)
    mgr = ModelManager()
    model_path, config_path, _ = mgr.download_model(model_name)

    config = XttsConfig()
    config.load_json(os.path.join(model_path, "config.json"))
    model = Xtts.init_from_config(config)
    model.load_checkpoint(
        config,
        checkpoint_dir=model_path,
        eval=True,
        use_deepspeed=False,
    )
    if STATE.device == "cuda":
        model.cuda()
    STATE.model = model
    STATE.config = config
    # Speakers built-in XTTS (Damien Black, Andrew Chipper, ...).
    try:
        speakers = list(model.speaker_manager.speakers.keys())
    except Exception:
        speakers = []
    STATE.builtin_speakers = speakers
    log.info("XTTS builtin speakers: %d (%s ...)", len(speakers), ", ".join(speakers[:3]))

    # Cloning voices : services/xtts/voices/*.wav
    voices_dir = Path(os.environ.get(
        "XTTS_VOICES_DIR",
        str(Path(__file__).parent / "voices"),
    ))
    if voices_dir.is_dir():
        for wav in sorted(voices_dir.glob("*.wav")):
            name = wav.stem
            try:
                gpt_latent, speaker_embed = model.get_conditioning_latents(
                    audio_path=[str(wav)]
                )
                STATE.cloned_voices[name] = (gpt_latent, speaker_embed)
                log.info("XTTS cloned voice loaded: %s", name)
            except Exception as exc:
                log.warning("XTTS cloning '%s' echoue: %s", name, exc)

    # Default voice : env > 1ere clonee > 1er builtin
    default = os.environ.get("XTTS_DEFAULT_VOICE", "").strip()
    if default:
        STATE.default_voice = default
    elif STATE.cloned_voices:
        STATE.default_voice = next(iter(STATE.cloned_voices))
    elif STATE.builtin_speakers:
        STATE.default_voice = STATE.builtin_speakers[0]
    STATE.voices = list(STATE.cloned_voices.keys()) + list(STATE.builtin_speakers)
    STATE.language = os.environ.get("XTTS_LANGUAGE", "fr")
    log.info("XTTS ready : default='%s' lang='%s' device=%s voices=%d",
             STATE.default_voice, STATE.language, STATE.device, len(STATE.voices))


def _get_conditioning(voice: str):
    """Retourne (gpt_cond_latent, speaker_embedding) pour la voix demandee."""
    if voice in STATE.cloned_voices:
        return STATE.cloned_voices[voice]
    # Builtin : lookup direct dans speaker_manager
    sm = STATE.model.speaker_manager
    if voice in sm.speakers:
        d = sm.speakers[voice]
        return d["gpt_cond_latent"], d["speaker_embedding"]
    # Fallback : 1er builtin
    if STATE.builtin_speakers:
        first = STATE.builtin_speakers[0]
        d = sm.speakers[first]
        return d["gpt_cond_latent"], d["speaker_embedding"]
    raise RuntimeError("aucune voix XTTS disponible")


# ---------------------------------------------------------------------------
# Generateur streaming : XTTS inference_stream -> PCM16 chunks paces
# ---------------------------------------------------------------------------
def _stream_pcm(
    text: str,
    voice: str,
    speed: float,
    chunk_bytes: int,
    cancel_flag: "threading.Event",
) -> Iterator[bytes]:
    voice = _resolve_voice(voice)
    text_norm = text.strip().replace("\n", " ")
    if not text_norm:
        return

    log.info("stream voice=%s len=%d", voice, len(text_norm))
    gpt_latent, speaker_embed = _get_conditioning(voice)

    try:
        stream_chunk_size = int(os.environ.get("XTTS_STREAM_CHUNK_SIZE", "20"))
    except ValueError:
        stream_chunk_size = 20

    out = STATE.model.inference_stream(
        text=text_norm,
        language=STATE.language,
        gpt_cond_latent=gpt_latent,
        speaker_embedding=speaker_embed,
        stream_chunk_size=stream_chunk_size,
        enable_text_splitting=True,
        temperature=0.7,
        length_penalty=1.0,
        repetition_penalty=5.0,
        top_k=50,
        top_p=0.85,
        speed=float(speed) if speed and speed > 0 else 1.0,
    )

    pcm_buf = bytearray()
    target = _normalize_chunk_bytes(chunk_bytes)

    for wav_chunk in out:
        if cancel_flag.is_set():
            log.info("stream annule (cancel)")
            break
        if wav_chunk is None:
            continue
        # tensor float32 [N] @24kHz, range [-1,1]
        if hasattr(wav_chunk, "detach"):
            seg_np = wav_chunk.detach().cpu().float().numpy()
        else:
            seg_np = np.asarray(wav_chunk, dtype=np.float32)
        if seg_np.size == 0:
            continue
        pcm_buf.extend(_float_to_pcm16(seg_np))
        while len(pcm_buf) >= target:
            yield bytes(pcm_buf[:target])
            del pcm_buf[:target]

    # Drain final pade silence pour alignement chunk
    if pcm_buf and not cancel_flag.is_set():
        remaining = len(pcm_buf)
        if remaining % OUTPUT_BYTES_PER_SAMPLE != 0:
            remaining -= 1
            del pcm_buf[remaining:]
        pad = target - (remaining % target)
        if pad and pad != target:
            pcm_buf.extend(_SILENCE_PAD[:pad])
        for off in range(0, len(pcm_buf), target):
            yield bytes(pcm_buf[off:off + target])
        pcm_buf.clear()


# ---------------------------------------------------------------------------
# Session WebSocket (parite Orpheus : mainloop + cancel async)
# ---------------------------------------------------------------------------
class Session:
    _executor: "concurrent.futures.ThreadPoolExecutor | None" = None

    def __init__(self, chunk_bytes: int) -> None:
        self.chunk_bytes = _normalize_chunk_bytes(chunk_bytes)
        self._cancel = threading.Event()
        if Session._executor is None:
            Session._executor = concurrent.futures.ThreadPoolExecutor(
                max_workers=2, thread_name_prefix="xtts-ws"
            )

    async def handle(self, ws) -> None:
        await ws.send(json.dumps({
            "type": "ready",
            "phase": READY_PHASE,
            "sample_rate": SAMPLE_RATE,
            "backend": "xtts-v2",
        }))
        CONNECTED_CLIENTS.add(ws)
        synth_task: "asyncio.Task | None" = None
        try:
            async for raw in ws:
                if not isinstance(raw, str):
                    continue
                try:
                    msg = json.loads(raw)
                except (TypeError, ValueError):
                    continue
                t = msg.get("type")
                if t == "synthesize":
                    if READY_PHASE != "ready_online":
                        await ws.send(json.dumps({
                            "type": "error",
                            "message": f"xtts not ready (phase={READY_PHASE})",
                        }))
                        continue
                    if synth_task and not synth_task.done():
                        self._cancel.set()
                        try:
                            await synth_task
                        except Exception:
                            log.exception("synth_task precedent err")
                    self._cancel.clear()
                    synth_task = asyncio.create_task(self._do_synthesize(ws, msg))
                elif t == "cancel":
                    self._cancel.set()
                elif t == "ping":
                    await ws.send(json.dumps({"type": "pong"}))
                elif t == "list_voices":
                    # Expose toutes les voix XTTS (builtin + cloned) pour le client
                    await ws.send(json.dumps({
                        "type": "voices",
                        "available": STATE.voices,
                        "current": STATE.default_voice,
                    }))
                elif t == "set_voice":
                    requested = (msg.get("voice") or "").strip()
                    resolved = _resolve_voice(requested)
                    if resolved in STATE.voices:
                        STATE.default_voice = resolved
                        await ws.send(json.dumps({
                            "type": "voice_set",
                            "voice": "xtts",
                        }))
                    else:
                        await ws.send(json.dumps({
                            "type": "error",
                            "message": f"unknown voice: {requested!r}",
                        }))
        except websockets.exceptions.ConnectionClosed:
            pass
        except Exception:
            log.exception("Session erreur")
        finally:
            if synth_task and not synth_task.done():
                self._cancel.set()
                try:
                    await asyncio.wait_for(synth_task, timeout=2.0)
                except (asyncio.TimeoutError, Exception):
                    synth_task.cancel()
            CONNECTED_CLIENTS.discard(ws)

    async def _do_synthesize(self, ws, msg: dict) -> None:
        text = (msg.get("text") or "").strip()
        if not text:
            await ws.send(json.dumps({"type": "error", "message": "Empty text"}))
            return

        try:
            _env_rate = float(os.environ.get("XTTS_DEFAULT_RATE", "1.0"))
        except ValueError:
            _env_rate = 1.0
        rate = float(msg.get("rate", _env_rate))

        try:
            _sent_ms = int(os.environ.get("XTTS_SENTENCE_PAUSE_MS", "0"))
        except ValueError:
            _sent_ms = 0
        try:
            _comma_ms = int(os.environ.get("XTTS_COMMA_PAUSE_MS", "0"))
        except ValueError:
            _comma_ms = 0

        voice = (msg.get("voice") or "").strip() or STATE.default_voice
        await ws.send(json.dumps({"type": "start", "text": text}))

        target_bytes = self.chunk_bytes
        chunk_duration_s = target_bytes / float(SAMPLE_RATE * OUTPUT_BYTES_PER_SAMPLE)

        def _segment(t: str) -> list[tuple[str, int]]:
            if _sent_ms <= 0 and _comma_ms <= 0:
                return [(t, 0)]
            out: list[tuple[str, int]] = []
            buf: list[str] = []
            for ch in t:
                buf.append(ch)
                if ch in ".!?;":
                    seg = "".join(buf).strip()
                    if seg: out.append((seg, _sent_ms))
                    buf = []
                elif ch == ",":
                    seg = "".join(buf).strip()
                    if seg: out.append((seg, _comma_ms))
                    buf = []
            tail = "".join(buf).strip()
            if tail: out.append((tail, 0))
            return out or [(t, 0)]

        segments = _segment(text)

        loop = asyncio.get_event_loop()
        t0 = time.monotonic()
        first_chunk_ms = None
        total_bytes = 0
        chunks_sent = 0
        err_msg: "str | None" = None
        next_send_at = None

        for seg_idx, (seg_text, pause_ms) in enumerate(segments):
            if self._cancel.is_set():
                break

            queue: asyncio.Queue = asyncio.Queue(maxsize=64)
            SENTINEL = object()

            def _producer(_seg=seg_text) -> None:
                try:
                    for pcm_chunk in _stream_pcm(
                        text=_seg,
                        voice=voice,
                        speed=rate,
                        chunk_bytes=self.chunk_bytes,
                        cancel_flag=self._cancel,
                    ):
                        if self._cancel.is_set():
                            break
                        asyncio.run_coroutine_threadsafe(
                            queue.put(pcm_chunk), loop
                        ).result()
                except Exception as exc:
                    log.exception("Engine erreur: %s", exc)
                    asyncio.run_coroutine_threadsafe(
                        queue.put(("error", str(exc))), loop
                    ).result()
                finally:
                    asyncio.run_coroutine_threadsafe(
                        queue.put(SENTINEL), loop
                    ).result()

            fut = loop.run_in_executor(Session._executor, _producer)

            while True:
                item = await queue.get()
                if item is SENTINEL:
                    break
                if isinstance(item, tuple) and item[0] == "error":
                    err_msg = item[1]
                    break
                if self._cancel.is_set():
                    continue

                n = len(item)
                if n == 0:
                    continue
                if n % OUTPUT_BYTES_PER_SAMPLE != 0:
                    item = item[: n - (n % OUTPUT_BYTES_PER_SAMPLE)]
                    n = len(item)

                now = time.monotonic()
                if next_send_at is not None:
                    wait = next_send_at - now
                    if wait > 0:
                        await asyncio.sleep(min(wait, chunk_duration_s))
                await ws.send(item)
                sent_at = time.monotonic()
                total_bytes += n
                chunks_sent += 1
                if first_chunk_ms is None:
                    first_chunk_ms = (sent_at - t0) * 1000.0
                    log.info(
                        "[ws] first_chunk_ms=%.0f size=%dB dur=%.1fms segs=%d",
                        first_chunk_ms, n, chunk_duration_s * 1000.0, len(segments),
                    )
                    next_send_at = sent_at + chunk_duration_s
                else:
                    next_send_at = max(sent_at, next_send_at) + chunk_duration_s

            await fut

            if err_msg:
                break

            if pause_ms > 0 and seg_idx < len(segments) - 1 and not self._cancel.is_set():
                silence_total = int(SAMPLE_RATE * pause_ms / 1000) * OUTPUT_BYTES_PER_SAMPLE
                full_chunks = silence_total // target_bytes
                for _ in range(max(1, full_chunks)):
                    if self._cancel.is_set():
                        break
                    now = time.monotonic()
                    if next_send_at is not None:
                        wait = next_send_at - now
                        if wait > 0:
                            await asyncio.sleep(min(wait, chunk_duration_s))
                    await ws.send(_SILENCE_PAD[:target_bytes])
                    sent_at = time.monotonic()
                    total_bytes += target_bytes
                    chunks_sent += 1
                    next_send_at = (next_send_at or sent_at) + chunk_duration_s

        if err_msg:
            await ws.send(json.dumps({"type": "error", "message": err_msg}))
            return

        total_ms = (time.monotonic() - t0) * 1000.0
        audio_s = _pcm_duration_seconds(total_bytes)
        rtf = (total_ms / 1000.0) / audio_s if audio_s > 0 else float("inf")
        log.info(
            "[ws] DONE first=%.0fms total=%.0fms chunks=%d audio=%.2fs RTF=%.2f",
            first_chunk_ms or -1, total_ms, chunks_sent, audio_s, rtf,
        )
        await ws.send(json.dumps({
            "type": "end",
            "duration": round(audio_s, 3),
            "first_chunk_ms": int(first_chunk_ms or 0),
            "total_ms": int(total_ms),
            "chunks": chunks_sent,
            "rtf": round(rtf, 3),
        }))


# ---------------------------------------------------------------------------
# Warmup
# ---------------------------------------------------------------------------
def _warmup() -> None:
    """Warmup XTTS pour amortir init CUDA + 1ere generation."""
    global READY_PHASE
    READY_PHASE = "ready_warmup"
    log.info("warmup XTTS demarrage...")
    try:
        t0 = time.monotonic()
        cancel = threading.Event()
        text = "Bonjour, je suis prête."
        consumed = 0
        for chunk in _stream_pcm(
            text=text,
            voice=STATE.default_voice,
            speed=1.0,
            chunk_bytes=DEFAULT_CHUNK_BYTES,
            cancel_flag=cancel,
        ):
            consumed += len(chunk)
        dt = (time.monotonic() - t0) * 1000.0
        log.info("warmup OK : %.0fms (%d B consommes)", dt, consumed)
    except Exception:
        log.exception("warmup erreur (non-fatal)")
    READY_PHASE = "ready_online"
    if LOAD_DONE is not None:
        LOAD_DONE.set()
    # Notifie clients deja connectes
    for ws in list(CONNECTED_CLIENTS):
        try:
            asyncio.run_coroutine_threadsafe(
                ws.send(json.dumps({
                    "type": "ready",
                    "phase": READY_PHASE,
                    "sample_rate": SAMPLE_RATE,
                    "backend": "xtts-v2",
                })),
                asyncio.get_event_loop(),
            )
        except Exception:
            pass


# ---------------------------------------------------------------------------
# Bootstrap
# ---------------------------------------------------------------------------
async def _serve(host: str, port: int, chunk_bytes: int) -> None:
    health_body_factory = lambda: json.dumps({
        "status": "ok" if READY_PHASE == "ready_online" else "starting",
        "engine": "xtts_coqui",
        "phase": READY_PHASE,
        "providers": ["cuda"] if torch.cuda.is_available() else ["cpu"],
        "sample_rate": SAMPLE_RATE,
        "port": port,
        "voices": list(STATE.voices),
        "default_voice": STATE.default_voice,
        "language": STATE.language,
    }).encode("utf-8")

    from websockets.http11 import Response
    from websockets.datastructures import Headers

    def process_request(connection, request):
        try:
            raw_path = request.path
        except AttributeError:
            return None
        clean = raw_path.split("?", 1)[0]
        if clean == "/health":
            body = health_body_factory()
            headers = Headers([
                ("Content-Type", "application/json"),
                ("Cache-Control", "no-store"),
                ("Content-Length", str(len(body))),
            ])
            return Response(200, "OK", headers, body)
        return None

    async def handler(ws):
        sess = Session(chunk_bytes=chunk_bytes)
        await sess.handle(ws)

    bind_host = host
    if host in ("0.0.0.0", "*", ""):
        bind_host = ["0.0.0.0", "::"]
    log.info(
        "WebSocket XTTS sur ws://%s:%d (health: http://127.0.0.1:%d/health, chunk=%dB)",
        host, port, port, chunk_bytes,
    )
    try:
        from python.shared.graceful_shutdown import install_shutdown
    except ImportError:
        import pathlib
        sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2]))
        from python.shared.graceful_shutdown import install_shutdown
    token = install_shutdown(name="xtts")

    async with websockets.serve(
        handler,
        bind_host,
        port,
        max_size=None,
        process_request=process_request,
    ) as server:
        # Charge le modele en arriere-plan apres ouverture du port
        loop = asyncio.get_event_loop()
        global LOAD_DONE
        LOAD_DONE = asyncio.Event()

        def _bg_load():
            try:
                load_xtts()
                _warmup()
            except Exception:
                log.exception("XTTS load/warmup erreur fatale")

        loop.run_in_executor(None, _bg_load)
        try:
            await token.wait()
        finally:
            log.info("[xtts] fermeture WS server (clients=%d)", len(CONNECTED_CLIENTS))
            for ws in list(CONNECTED_CLIENTS):
                try:
                    await ws.close()
                except Exception:
                    pass
            CONNECTED_CLIENTS.clear()


def main() -> None:
    p = argparse.ArgumentParser(description="XTTS-v2 WebSocket TTS server")
    p.add_argument("--host", default=os.environ.get("XTTS_WS_HOST", "0.0.0.0"))
    p.add_argument("--port", type=int,
                   default=int(os.environ.get("XTTS_WS_PORT", "8767")))
    p.add_argument("--chunk-bytes", type=int,
                   default=int(os.environ.get("XTTS_WS_CHUNK_BYTES",
                                              str(DEFAULT_CHUNK_BYTES))))
    args = p.parse_args()

    if os.environ.get("COQUI_TOS_AGREED") != "1":
        log.warning("COQUI_TOS_AGREED!=1 : XTTS license CPML doit etre acceptee.")
        os.environ["COQUI_TOS_AGREED"] = "1"

    chunk = _normalize_chunk_bytes(args.chunk_bytes)
    try:
        asyncio.run(_serve(args.host, args.port, chunk))
    except KeyboardInterrupt:
        log.info("interrompu (Ctrl+C)")


if __name__ == "__main__":
    main()
