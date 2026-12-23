#include "VoiceSpeechBackend.h"

#include "AssistantController.h"
#include "SpeechBridge.h"
#include "VoiceAudioCodec.h"
#include "audio/TTSManager.h"
#include "audio/VoicePipeline.h"

#include <QAudioFormat>
#include <QBuffer>
#include <QMetaObject>
#include <QThread>
#include <QTimer>
#include <QUuid>

namespace {

constexpr int kPartialDecodeIntervalMs = 500;
constexpr int kSttConnectTimeoutMs = 3000;
constexpr int kTtsSampleRate = 24000;

QString makeConversationId()
{
    const QString hex =
        QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-');
    return QStringLiteral("conv_") + hex.left(16).toUpper();
}

} // namespace

VoiceSpeechBackend::VoiceSpeechBackend(AssistantBackend *assistant,
                                       SpeechBridge *bridge,
                                       QObject *parent)
    : QObject(parent)
    , m_assistant(assistant)
    , m_bridge(bridge)
{
    m_partialTimer = new QTimer(this);
    m_partialTimer->setInterval(kPartialDecodeIntervalMs);
    connect(m_partialTimer, &QTimer::timeout,
            this, &VoiceSpeechBackend::onPartialTick);
}

VoiceSpeechBackend::~VoiceSpeechBackend()
{
    stop();
}

void VoiceSpeechBackend::setSttUrl(const QUrl &url)
{
    if (m_started || !url.isValid() || url.isEmpty())
        return;
    m_sttUrl = url;
}

void VoiceSpeechBackend::setTtsUrl(const QUrl &url)
{
    if (m_started || !url.isValid() || url.isEmpty())
        return;
    m_ttsUrl = url;
}

void VoiceSpeechBackend::setLanguage(const QString &language)
{
    if (m_started || language.trimmed().isEmpty())
        return;
    m_language = language.trimmed();
}

void VoiceSpeechBackend::setVoice(const QString &voice)
{
    if (m_started || voice.trimmed().isEmpty())
        return;
    m_voice = voice.trimmed();
}

void VoiceSpeechBackend::start()
{
    if (m_started)
        return;
    m_started = true;

    if (m_bridge) {
        SpeechBridge::Backend backend;
        backend.startListening = [this](const QString &voiceSessionId) {
            return startListening(voiceSessionId);
        };
        backend.pushAudio = [this](const QString &voiceSessionId,
                                   const QByteArray &opusFrame) {
            return pushAudio(voiceSessionId, opusFrame);
        };
        backend.stopListening = [this](const QString &voiceSessionId) {
            return stopListening(voiceSessionId);
        };
        backend.cancelListening = [this](const QString &voiceSessionId) {
            cancelListening(voiceSessionId);
            return true;
        };
        backend.askAssistant = [this](const QString &voiceSessionId,
                                      const QString &text) {
            return askAssistant(voiceSessionId, text);
        };
        backend.synthesize = [this](const QString &voiceSessionId,
                                    const QString &text) {
            return synthesize(voiceSessionId, text);
        };
        m_bridge->setBackend(backend);
    }

    if (!m_partialTimer->isActive())
        m_partialTimer->start();

    if (m_assistant) {
        connect(m_assistant, &AssistantBackend::requestAnswered,
                this, &VoiceSpeechBackend::onAssistantResponse);
        connect(m_assistant, &AssistantBackend::requestFailed,
                this, &VoiceSpeechBackend::onAssistantError);
    }

    m_ttsThread = new QThread(this);
    m_ttsThread->setObjectName(QStringLiteral("EXO-API-VoiceTTS"));
    m_ttsWorker = new TTSWorker();
    m_ttsWorker->moveToThread(m_ttsThread);
    connect(m_ttsThread, &QThread::started, m_ttsWorker, [this]() {
        if (!m_ttsWorker)
            return;
        m_ttsWorker->init(m_ttsUrl.toString());
        m_ttsWorker->setVoice(m_voice);
#ifdef ENABLE_XTTS
        m_ttsWorker->setXTTSLang(m_language);
#endif
    });
    connect(m_ttsWorker, &TTSWorker::started,
            this, &VoiceSpeechBackend::onTtsStarted, Qt::QueuedConnection);
    connect(m_ttsWorker, &TTSWorker::chunk,
            this, &VoiceSpeechBackend::onTtsChunk, Qt::QueuedConnection);
    connect(m_ttsWorker, &TTSWorker::finished,
            this, &VoiceSpeechBackend::onTtsFinished, Qt::QueuedConnection);
    connect(m_ttsWorker, &TTSWorker::error,
            this, &VoiceSpeechBackend::onTtsError, Qt::QueuedConnection);
    connect(m_ttsThread, &QThread::finished,
            m_ttsWorker, &QObject::deleteLater);
    m_ttsThread->start();
}

void VoiceSpeechBackend::stop()
{
    if (!m_started)
        return;
    m_started = false;

    const auto captureIds = m_captures.keys();
    for (const QString &voiceSessionId : captureIds)
        resetCapture(voiceSessionId);
    if (m_partialTimer)
        m_partialTimer->stop();
    if (m_assistant) {
        for (qsizetype index = 0; index < m_assistantQueue.size(); ++index)
            m_assistant->cancel(m_assistantQueue.at(index).conversationId);
        if (m_assistantBusy)
            m_assistant->cancel(m_activeAssistant.conversationId);
    }
    m_assistantQueue.clear();
    m_activeAssistant = {};
    m_assistantBusy = false;
    m_ttsQueue.clear();
    m_activeTts = {};
    m_ttsBusy = false;
    m_ttsPcm.clear();

    if (m_assistant)
        disconnect(m_assistant, nullptr, this, nullptr);
    if (m_bridge)
        m_bridge->setBackend(SpeechBridge::Backend{});

    if (m_ttsWorker) {
        QMetaObject::invokeMethod(m_ttsWorker, [worker = m_ttsWorker]() {
            worker->cancelCurrent();
            worker->resetPythonConnection();
        }, Qt::QueuedConnection);
    }
    if (m_ttsThread) {
        m_ttsThread->quit();
        if (!m_ttsThread->wait(5000)) {
            m_ttsThread->terminate();
            m_ttsThread->wait(2000);
        }
        m_ttsThread->disconnect(this);
        m_ttsThread->deleteLater();
        m_ttsThread = nullptr;
    }
    m_ttsWorker = nullptr;
}

QSharedPointer<VoiceSpeechBackend::Capture> VoiceSpeechBackend::captureFor(
    const QString &voiceSessionId) const
{
    return m_captures.value(voiceSessionId);
}

bool VoiceSpeechBackend::startListening(const QString &voiceSessionId)
{
    if (!m_started || voiceSessionId.isEmpty())
        return false;
    if (m_captures.contains(voiceSessionId))
        return false;

    auto capture = QSharedPointer<Capture>::create();
    capture->voiceSessionId = voiceSessionId;
    capture->active = true;

    auto *stt = new StreamingSTT(this);
    capture->stt = stt;
    m_captures.insert(voiceSessionId, capture);

    connect(stt, &StreamingSTT::connected, this,
            [this, voiceSessionId]() {
                onCaptureSttConnected(voiceSessionId);
            });
    connect(stt, &StreamingSTT::partialTranscript, this,
            [this, voiceSessionId](const QString &text) {
                onCaptureSttPartial(voiceSessionId, text);
            });
    connect(stt, &StreamingSTT::finalTranscript, this,
            [this, voiceSessionId](const QString &text) {
                onCaptureSttFinal(voiceSessionId, text);
            });
    connect(stt, &StreamingSTT::error, this,
            [this, voiceSessionId](const QString &message) {
                onCaptureSttError(voiceSessionId, message);
            });
    connect(stt, &StreamingSTT::disconnected, this,
            [this, voiceSessionId]() {
                onCaptureSttDisconnected(voiceSessionId);
            });
    stt->setLanguage(m_language);
    stt->initialize(m_sttUrl.toString());

    QTimer::singleShot(kSttConnectTimeoutMs, this, [this, voiceSessionId]() {
        const auto current = captureFor(voiceSessionId);
        if (current && current->active && !current->sttConnected) {
            failCapture(voiceSessionId,
                        QStringLiteral("subsystem_unavailable"),
                        QStringLiteral("Service de reconnaissance vocale indisponible"));
        }
    });
    return true;
}

bool VoiceSpeechBackend::pushAudio(const QString &voiceSessionId,
                                   const QByteArray &opusFrame)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active || capture->stopping
        || opusFrame.isEmpty()) {
        return false;
    }
    capture->packets.append(opusFrame);
    return true;
}

bool VoiceSpeechBackend::stopListening(const QString &voiceSessionId)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active || capture->stopping)
        return false;
    capture->stopping = true;
    if (capture->packets.isEmpty()) {
        if (capture->sttConnected && capture->stt)
            capture->stt->endUtterance();
    } else if (!capture->decodeInFlight) {
        beginDecode(voiceSessionId);
    }
    return true;
}

void VoiceSpeechBackend::cancelListening(const QString &voiceSessionId)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active)
        return;
    resetCapture(voiceSessionId, true);
}

void VoiceSpeechBackend::resetCapture(const QString &voiceSessionId,
                                      bool cancelStt)
{
    const QSharedPointer<Capture> capture = m_captures.take(voiceSessionId);
    if (!capture)
        return;
    capture->active = false;
    if (capture->decoder) {
        capture->decoder->disconnect(this);
        capture->decoder->stop();
        capture->decoder->deleteLater();
        capture->decoder = nullptr;
    }
    if (capture->buffer) {
        capture->buffer->close();
        capture->buffer->deleteLater();
        capture->buffer = nullptr;
    }
    if (capture->stt) {
        StreamingSTT *stt = capture->stt;
        capture->stt = nullptr;
        stt->disconnect(this);
        if (cancelStt)
            stt->cancelUtterance();
        stt->deleteLater();
    }
    capture->packets.clear();
    capture->decodeResult.clear();
}

void VoiceSpeechBackend::failCapture(const QString &voiceSessionId,
                                     const QString &code,
                                     const QString &message)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active)
        return;
    resetCapture(voiceSessionId, true);
    emitError(voiceSessionId, code, message);
}

void VoiceSpeechBackend::onPartialTick()
{
    const auto captureIds = m_captures.keys();
    for (const QString &voiceSessionId : captureIds) {
        const auto capture = captureFor(voiceSessionId);
        if (!capture || !capture->active || capture->stopping
            || capture->decodeInFlight || capture->packets.isEmpty()) {
            continue;
        }
        beginDecode(voiceSessionId);
    }
}

void VoiceSpeechBackend::beginDecode(const QString &voiceSessionId)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active || capture->decodeInFlight
        || capture->packets.isEmpty()) {
        return;
    }
    const QByteArray ogg = VoiceAudioCodec::oggOpusStream(capture->packets);
    if (ogg.isEmpty()) {
        failCapture(voiceSessionId, QStringLiteral("internal_error"),
                    QStringLiteral("Décodage audio impossible"));
        return;
    }

    auto *buffer = new QBuffer(this);
    buffer->setData(ogg);
    buffer->open(QIODevice::ReadOnly);

    auto *decoder = new QAudioDecoder(this);
    QAudioFormat format;
    format.setSampleRate(16000);
    format.setChannelCount(1);
    format.setSampleFormat(QAudioFormat::Int16);
    decoder->setAudioFormat(format);
    decoder->setSourceDevice(buffer);

    capture->buffer = buffer;
    capture->decoder = decoder;
    capture->decodedPacketCount = capture->packets.size();
    capture->decodeInFlight = true;
    capture->decodeResult.clear();

    connect(decoder, &QAudioDecoder::bufferReady, this,
            [this, voiceSessionId, decoder]() {
                const auto current = captureFor(voiceSessionId);
                if (!current || current->decoder != decoder)
                    return;
                while (decoder->bufferAvailable()) {
                    const QAudioBuffer audio = decoder->read();
                    if (!audio.isValid())
                        continue;
                    current->decodeResult.append(audio.constData<char>(),
                                                 audio.byteCount());
                }
            });
    connect(decoder, &QAudioDecoder::finished, this,
            [this, voiceSessionId, decoder]() {
                const auto current = captureFor(voiceSessionId);
                if (!current || current->decoder != decoder)
                    return;
                finishDecode(voiceSessionId, true);
            });
    connect(decoder, QOverload<QAudioDecoder::Error>::of(&QAudioDecoder::error),
            this, [this, voiceSessionId, decoder](QAudioDecoder::Error) {
                const auto current = captureFor(voiceSessionId);
                if (!current || current->decoder != decoder)
                    return;
                finishDecode(voiceSessionId, false);
            });
    decoder->start();
}

void VoiceSpeechBackend::finishDecode(const QString &voiceSessionId, bool ok)
{
    auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->decodeInFlight)
        return;

    QAudioDecoder *decoder = capture->decoder;
    QBuffer *buffer = capture->buffer;
    capture->decoder = nullptr;
    capture->buffer = nullptr;
    capture->decodeInFlight = false;
    if (decoder) {
        decoder->disconnect(this);
        decoder->stop();
        decoder->deleteLater();
    }
    if (buffer) {
        buffer->close();
        buffer->deleteLater();
    }

    if (!capture->active)
        return;
    if (!ok || capture->decodeResult.isEmpty()) {
        failCapture(voiceSessionId, QStringLiteral("internal_error"),
                    QStringLiteral("Décodage audio impossible"));
        return;
    }
    if (!capture->sttConnected)
        return;

    const QByteArray pcm = capture->decodeResult;
    sendDecodedToStt(voiceSessionId, pcm);
    capture = captureFor(voiceSessionId);
    if (!capture)
        return;
    if (capture->stopping) {
        if (capture->decodedPacketCount < capture->packets.size()) {
            beginDecode(voiceSessionId);
            return;
        }
        if (capture->stt && capture->sttConnected)
            capture->stt->endUtterance();
    }
}

void VoiceSpeechBackend::sendDecodedToStt(const QString &voiceSessionId,
                                          const QByteArray &pcm)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active)
        return;
    if (!capture->stt || !capture->sttConnected) {
        failCapture(voiceSessionId, QStringLiteral("subsystem_unavailable"),
                    QStringLiteral("Service de reconnaissance vocale indisponible"));
        return;
    }
    if (pcm.size() <= capture->sentBytes) {
        if (pcm.size() < capture->sentBytes)
            capture->sentBytes = pcm.size() & ~qsizetype(1);
        return;
    }
    qsizetype usable = pcm.size() - capture->sentBytes;
    usable -= usable % 2;
    if (usable <= 0)
        return;
    const auto *samples =
        reinterpret_cast<const int16_t *>(pcm.constData() + capture->sentBytes);
    capture->stt->feedAudio(samples, static_cast<int>(usable / 2));
    capture->sentBytes += usable;
}

void VoiceSpeechBackend::onCaptureSttConnected(const QString &voiceSessionId)
{
    auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active || capture->sttConnected)
        return;
    capture->sttConnected = true;
    if (capture->stt)
        capture->stt->startUtterance();
    if (capture->decodeInFlight)
        return;
    if (!capture->decodeResult.isEmpty()) {
        const QByteArray pcm = capture->decodeResult;
        sendDecodedToStt(voiceSessionId, pcm);
        capture = captureFor(voiceSessionId);
        if (!capture)
            return;
    }
    if (capture->stopping) {
        if (capture->decodedPacketCount < capture->packets.size()) {
            beginDecode(voiceSessionId);
            return;
        }
        if (capture->stt && capture->sttConnected)
            capture->stt->endUtterance();
        return;
    }
    if (!capture->packets.isEmpty()
        && capture->decodedPacketCount < capture->packets.size()) {
        beginDecode(voiceSessionId);
    }
}

void VoiceSpeechBackend::onCaptureSttPartial(const QString &voiceSessionId,
                                             const QString &text)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active || capture->stopping || text.isEmpty())
        return;
    if (m_bridge)
        emit m_bridge->partial(voiceSessionId, text);
}

void VoiceSpeechBackend::onCaptureSttFinal(const QString &voiceSessionId,
                                           const QString &text)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active || !capture->stopping)
        return;
    resetCapture(voiceSessionId, false);
    if (m_bridge)
        emit m_bridge->finalText(voiceSessionId, text);
}

void VoiceSpeechBackend::onCaptureSttError(const QString &voiceSessionId,
                                           const QString &message)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active)
        return;
    failCapture(voiceSessionId, QStringLiteral("subsystem_unavailable"), message);
}

void VoiceSpeechBackend::onCaptureSttDisconnected(const QString &voiceSessionId)
{
    const auto capture = captureFor(voiceSessionId);
    if (!capture || !capture->active)
        return;
    failCapture(voiceSessionId, QStringLiteral("subsystem_unavailable"),
                QStringLiteral("Service de reconnaissance vocale indisponible"));
}

bool VoiceSpeechBackend::askAssistant(const QString &voiceSessionId,
                                      const QString &text)
{
    if (!m_started || !m_assistant || !m_assistant->isAvailable())
        return false;
    AssistantRequest request;
    request.voiceSessionId = voiceSessionId;
    request.text = text;
    request.conversationId = makeConversationId();
    m_assistantQueue.enqueue(request);
    if (!m_assistantBusy)
        dispatchNextAssistant();
    return true;
}

void VoiceSpeechBackend::dispatchNextAssistant()
{
    if (!m_started || m_assistantBusy || m_assistantQueue.isEmpty()
        || !m_assistant || !m_assistant->isAvailable()) {
        return;
    }
    m_activeAssistant = m_assistantQueue.dequeue();
    m_assistantBusy = true;
    if (!m_assistant->request(m_activeAssistant.conversationId,
                              m_activeAssistant.text, false)) {
        const AssistantRequest failed = m_activeAssistant;
        m_activeAssistant = {};
        m_assistantBusy = false;
        emitError(failed.voiceSessionId, QStringLiteral("subsystem_unavailable"),
                  QStringLiteral("Service assistant indisponible"));
        dispatchNextAssistant();
    }
}

void VoiceSpeechBackend::onAssistantResponse(const QString &requestId,
                                             const QString &answer)
{
    if (!m_assistantBusy
        || requestId != m_activeAssistant.conversationId) {
        return;
    }
    const AssistantRequest done = m_activeAssistant;
    m_activeAssistant = {};
    m_assistantBusy = false;
    if (m_bridge) {
        emit m_bridge->replyReceived(done.voiceSessionId, answer,
                                     done.conversationId);
    }
    dispatchNextAssistant();
}

void VoiceSpeechBackend::onAssistantError(const QString &requestId,
                                          const QString &code,
                                          const QString &message)
{
    if (!m_assistantBusy
        || requestId != m_activeAssistant.conversationId) {
        return;
    }
    const AssistantRequest failed = m_activeAssistant;
    m_activeAssistant = {};
    m_assistantBusy = false;
    const QString displayMessage =
        code == QLatin1String("subsystem_unavailable")
        ? QStringLiteral("Service assistant indisponible")
        : message;
    emitError(failed.voiceSessionId, code, displayMessage);
    dispatchNextAssistant();
}

bool VoiceSpeechBackend::synthesize(const QString &voiceSessionId,
                                    const QString &text)
{
    if (!m_started || !m_ttsWorker || text.trimmed().isEmpty())
        return false;
    TtsRequest request;
    request.voiceSessionId = voiceSessionId;
    request.text = text;
    m_ttsQueue.enqueue(request);
    if (!m_ttsBusy)
        dispatchNextTts();
    return true;
}

void VoiceSpeechBackend::dispatchNextTts()
{
    if (!m_started || m_ttsBusy || m_ttsQueue.isEmpty() || !m_ttsWorker)
        return;
    m_activeTts = m_ttsQueue.dequeue();
    m_ttsBusy = true;
    m_ttsPcm.clear();

    TTSRequest request;
    request.text = m_activeTts.text;
    request.prosody = ProsodyProfile{};
    QMetaObject::invokeMethod(
        m_ttsWorker,
        [worker = m_ttsWorker, request]() { worker->processRequest(request); },
        Qt::QueuedConnection);
}

void VoiceSpeechBackend::onTtsStarted(const QString &text)
{
    Q_UNUSED(text);
}

void VoiceSpeechBackend::onTtsChunk(const QByteArray &pcm)
{
    if (!m_ttsBusy || pcm.isEmpty())
        return;
    m_ttsPcm.append(pcm);
}

void VoiceSpeechBackend::onTtsFinished()
{
    if (!m_ttsBusy)
        return;
    const TtsRequest done = m_activeTts;
    const QByteArray pcm = m_ttsPcm;
    m_activeTts = {};
    m_ttsBusy = false;
    m_ttsPcm.clear();

    const QByteArray wav = VoiceAudioCodec::wavFromPcm16(pcm, kTtsSampleRate);
    if (wav.isEmpty())
        emitError(done.voiceSessionId, QStringLiteral("subsystem_unavailable"),
                  QStringLiteral("Réponse vocale vide"));
    else if (m_bridge)
        emit m_bridge->audioReady(done.voiceSessionId, wav);
    dispatchNextTts();
}

void VoiceSpeechBackend::onTtsError(const QString &message)
{
    if (!m_ttsBusy)
        return;
    const TtsRequest failed = m_activeTts;
    m_activeTts = {};
    m_ttsBusy = false;
    m_ttsPcm.clear();
    emitError(failed.voiceSessionId, QStringLiteral("subsystem_unavailable"),
              message);
    dispatchNextTts();
}

void VoiceSpeechBackend::emitError(const QString &voiceSessionId,
                                   const QString &code,
                                   const QString &message)
{
    if (m_bridge && !voiceSessionId.isEmpty())
        emit m_bridge->errorOccurred(voiceSessionId, code, message);
}
