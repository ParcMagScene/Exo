g++ --version

#include "ExoSpeechPipeline.h"
#include <cstdarg>
#include <cstdio>
#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#endif

namespace exo {
// ---------------------------------------------------------------------------
//  Accesseurs audio/tts (déplacés du header pour compatibilité MOC)
// ---------------------------------------------------------------------------
ExoAudioEngine& ExoSpeechPipeline::audio() noexcept { return *m_audio; }
ExoTtsOrpheus&  ExoSpeechPipeline::tts()   noexcept { return *m_tts; }
const ExoAudioEngine& ExoSpeechPipeline::audio() const noexcept { return *m_audio; }
const ExoTtsOrpheus&  ExoSpeechPipeline::tts()   const noexcept { return *m_tts; }

// ---------------------------------------------------------------------------
//  Logging
// ---------------------------------------------------------------------------
namespace {
void vlog(const char* level, const char* fmt, va_list ap)
{
    char body[512];
    vsnprintf(body, sizeof(body), fmt, ap);
    char line[640];
    snprintf(line, sizeof(line), "[ExoSpeechPipeline][%s] %s\n", level, body);
    fputs(line, stderr);
#ifdef _WIN32
    OutputDebugStringA(line);
#endif
}

const char* stateName(ExoSpeechPipeline::State s)
{
    switch (s) {
    case ExoSpeechPipeline::State::Idle:      return "Idle";
    case ExoSpeechPipeline::State::Listening: return "Listening";
    case ExoSpeechPipeline::State::Thinking:  return "Thinking";
    case ExoSpeechPipeline::State::Speaking:  return "Speaking";
    }
    return "?";
}
} // anonymous

void ExoSpeechPipeline::logInfo (const char* fmt, ...) { va_list ap; va_start(ap, fmt); vlog("INFO",  fmt, ap); va_end(ap); }
void ExoSpeechPipeline::logWarn (const char* fmt, ...) { va_list ap; va_start(ap, fmt); vlog("WARN",  fmt, ap); va_end(ap); }
void ExoSpeechPipeline::logError(const char* fmt, ...) { va_list ap; va_start(ap, fmt); vlog("ERROR", fmt, ap); va_end(ap); }

// ---------------------------------------------------------------------------
//  Construction / destruction
// ---------------------------------------------------------------------------
ExoSpeechPipeline::ExoSpeechPipeline(Config cfg, QObject* parent)
    : QObject(parent)
    , m_cfg(std::move(cfg))
    , m_audio(std::make_unique<ExoAudioEngine>())
{
    ExoTtsOrpheus::Config tcfg;
    tcfg.voice            = m_cfg.voice;
    tcfg.format           = "pcm16";
    tcfg.sampleRate       = kExoSampleRate;
    tcfg.channels         = kExoChannels;
    tcfg.minChunkFrames   = m_cfg.minChunkFrames;
    tcfg.maxChunkFrames   = m_cfg.maxChunkFrames;
    tcfg.stallWatchdogMs  = m_cfg.stallWatchdogMs;

    m_tts = std::make_unique<ExoTtsOrpheus>(std::move(tcfg));
}

ExoSpeechPipeline::~ExoSpeechPipeline()
{
    shutdown();
}

// ---------------------------------------------------------------------------
//  Cycle de vie
// ---------------------------------------------------------------------------
bool ExoSpeechPipeline::init()
{
    if (m_initialized.load(std::memory_order_acquire)) {
        return true;
    }

    logInfo("Initializing pipeline (output device='%ls').",
            m_cfg.outputDeviceSubstr.empty() ? L"<default>"
                                             : m_cfg.outputDeviceSubstr.c_str());

    if (!m_audio->init(m_cfg.outputDeviceSubstr)) {
        logError("ExoAudioEngine::init() failed (WASAPI Exclusive refused).");
        return false;
    }
    if (!m_audio->start()) {
        logError("ExoAudioEngine::start() failed.");
        return false;
    }

    wireCallbacks();

    logInfo("Opening Orpheus WebSocket: %s",
            m_cfg.orpheusUrl.toString().toUtf8().constData());
    m_tts->connectTo(m_cfg.orpheusUrl);
    // Orpheus supprimé : plus de connexion WebSocket Orpheus.

    m_initialized.store(true, std::memory_order_release);
    setState(State::Idle);
    return true;
}

void ExoSpeechPipeline::shutdown()
{
    if (!m_initialized.exchange(false, std::memory_order_acq_rel)) {
        return;
    }
    logInfo("Shutting down pipeline.");

    if (m_tts)   m_tts->disconnectFrom();
    if (m_audio) m_audio->stop();

    setState(State::Idle);
}

// ---------------------------------------------------------------------------
//  API vocale
// ---------------------------------------------------------------------------
void ExoSpeechPipeline::speak(const QString& text)
{
    if (!m_initialized.load(std::memory_order_acquire)) {
        logWarn("speak() ignored: pipeline not initialized.");
        return;
    }
    if (text.trimmed().isEmpty()) {
        logWarn("speak() ignored: empty text.");
        return;
    }

    // Si déjà en train de parler/penser, on coupe proprement avant.
    const State cur = state();
    if (cur == State::Speaking || cur == State::Thinking) {
        logInfo("speak(): preempting current synthesis.");
        m_tts->stop();
    }

    setState(State::Thinking);
    m_tts->speak(text);
}

void ExoSpeechPipeline::stop()
{
    if (!m_initialized.load(std::memory_order_acquire)) return;
    logInfo("stop() requested.");
    if (m_tts) m_tts->stop();

    // Vider la file audio pour couper la sortie immédiatement.
    if (m_audio) m_audio->setState(ExoAudioEngine::State::Idle);

    // Si on était en train de parler, retour à Idle (sauf si Listening actif).
    const State cur = state();
    if (cur == State::Thinking || cur == State::Speaking) {
        setState(State::Idle);
    }
}

// ---------------------------------------------------------------------------
//  Câblage TTS → AudioEngine
// ---------------------------------------------------------------------------
void ExoSpeechPipeline::wireCallbacks()
{
    // Chunks PCM16 : forward direct vers le ring SPSC (non bloquant).
    m_tts->setOnAudioChunk([this](const int16_t* data, size_t frames) {
        if (!data || frames == 0) return;
        const size_t written = m_audio->pushPcmData(data, frames);
        if (written < frames) {
            // Le producteur (TTS) génère plus vite que la conso : overrun
            // ring. On préfère drop le surplus que bloquer le thread Qt.
            logWarn("Ring overflow: pushed %zu / requested %zu frames.",
                    written, frames);
        }
    });

    // Transitions d'état TTS → état pipeline.
    // Orpheus supprimé : plus de callback d'état TTS Orpheus.
    m_tts->setOnStateChanged([this](int prev, int cur)
    {
        (void)prev;
        switch (cur) {
        case ExoTtsOrpheus::State::Thinking:
            if (state() == State::Idle) setState(State::Thinking);
            // L'engine reste en Idle jusqu'au 1er chunk pour ne pas activer
            // le mode Speaking avant que de l'audio ne soit prêt.
            break;

        case ExoTtsOrpheus::State::Speaking:
            // Premier chunk reçu : l'engine peut maintenant être marqué
            // Speaking (la consommation est déjà active de toute façon).
            m_audio->setState(ExoAudioEngine::State::Speaking);
            setState(State::Speaking);
            break;

        case ExoTtsOrpheus::State::Idle:
            // Retour à l'idle TTS (après end ou stop).
            if (state() != State::Listening) {
                m_audio->setState(ExoAudioEngine::State::Idle);
                setState(State::Idle);
            }
            break;

        case ExoTtsOrpheus::State::Reconnecting:
            logWarn("TTS reconnecting…");
            break;

        case ExoTtsOrpheus::State::Disconnected:
            logWarn("TTS disconnected.");
            if (state() != State::Listening) setState(State::Idle);
            break;

        case ExoTtsOrpheus::State::Connecting:
        default:
            break;
        }
    });

    // Fin de synthèse côté serveur.
    m_tts->setOnEnd([this] {
        logInfo("Synthesis end-of-stream.");
        if (state() != State::Listening) {
            m_audio->setState(ExoAudioEngine::State::Idle);
            setState(State::Idle);
        }
    });

    // Erreurs : on remonte au consommateur sans casser l'état audio.
    m_tts->setOnError([this](const std::string& msg) {
        logError("TTS error: %s", msg.c_str());
        ErrorCallback cb;
        { std::lock_guard<std::mutex> lk(m_cbMtx); cb = m_onError; }
        if (cb) cb(msg);
    });
}

// ---------------------------------------------------------------------------
//  Machine d'état
// ---------------------------------------------------------------------------
void ExoSpeechPipeline::setState(State s)
{
    const State prev = m_state.exchange(s, std::memory_order_acq_rel);
    if (prev == s) return;
    logInfo("State: %s -> %s", stateName(prev), stateName(s));

    StateCallback cb;
    { std::lock_guard<std::mutex> lk(m_cbMtx); cb = m_onState; }
    if (cb) cb(prev, s);
}

void ExoSpeechPipeline::setOnStateChanged(StateCallback cb)
{ std::lock_guard<std::mutex> lk(m_cbMtx); m_onState = std::move(cb); }

void ExoSpeechPipeline::setOnError(ErrorCallback cb)
{ std::lock_guard<std::mutex> lk(m_cbMtx); m_onError = std::move(cb); }

} // namespace exo
