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

    m_stt = new StreamingSTT(this);
    connect(m_stt, &StreamingSTT::partialTranscript,
            this, &VoiceSpeechBackend::onSttPartial);
    connect(m_stt, &StreamingSTT::finalTranscript,
            this, &VoiceSpeechBackend::onSttFinal);
    connect(m_stt, &StreamingSTT::error,
            this, &VoiceSpeechBackend::onSttError);
    m_stt->setLanguage(m_language);
    m_stt->initialize(m_sttUrl.toString());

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

    resetCapture();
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

    if (m_stt) {
        disconnect(m_stt, nullptr, this, nullptr);
        m_stt->cancelUtterance();
        delete m_stt;
        m_stt = nullptr;
    }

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

bool VoiceSpeechBackend::startListening(const QString &voiceSessionId)
{
    if (!m_started || !m_stt || !m_stt->isConnected())
        return false;
    if (m_capture.active)
        return false;
    resetCapture();
    m_capture.voiceSessionId = voiceSessionId;
    m_capture.active = true;
    m_stt->startUtterance();
    m_partialTimer->start();
    return true;
}

bool VoiceSpeechBackend::pushAudio(const QString &voiceSessionId,
                                   const QByteArray &opusFrame)
{
    if (!m_capture.active || m_capture.stopping
        || m_capture.voiceSessionId != voiceSessionId
        || opusFrame.isEmpty()) {
        return false;
    }
    m_capture.packets.append(opusFrame);
    return true;
}

bool VoiceSpeechBackend::stopListening(const QString &voiceSessionId)
{
    if (!m_capture.active || m_capture.voiceSessionId != voiceSessionId)
        return false;
    if (!m_stt || !m_stt->isConnected()) {
        resetCapture();
        return false;
    }
    m_capture.stopping = true;
    m_partialTimer->stop();
    if (m_capture.packets.isEmpty()) {
        m_stt->endUtterance();
    } else if (!m_capture.decodeInFlight) {
        beginDecode();
    }
    return true;
}

void VoiceSpeechBackend::cancelListening(const QString &voiceSessionId)
{
    if (!m_capture.active || m_capture.voiceSessionId != voiceSessionId)
        return;
    if (m_stt)
        m_stt->cancelUtterance();
    resetCapture();
}

void VoiceSpeechBackend::resetCapture()
{
    if (m_partialTimer)
        m_partialTimer->stop();
    if (m_capture.decoder) {
        m_capture.decoder->disconnect(this);
        m_capture.decoder->stop();
        m_capture.decoder->deleteLater();
    }
    if (m_capture.buffer) {
        m_capture.buffer->close();
        m_capture.buffer->deleteLater();
    }
    m_capture = Capture{};
    m_decodeResult.clear();
}

void VoiceSpeechBackend::onPartialTick()
{
    if (!m_capture.active || m_capture.stopping || m_capture.decodeInFlight
        || m_capture.packets.isEmpty()) {
        return;
    }
    beginDecode();
}

void VoiceSpeechBackend::beginDecode()
{
    if (!m_capture.active || m_capture.decodeInFlight
        || m_capture.packets.isEmpty()) {
        return;
    }
    const QByteArray ogg = VoiceAudioCodec::oggOpusStream(m_capture.packets);
    if (ogg.isEmpty()) {
        const QString voiceSessionId = m_capture.voiceSessionId;
        if (m_stt)
            m_stt->cancelUtterance();
        resetCapture();
        emitError(voiceSessionId, QStringLiteral("internal_error"),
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

    m_capture.buffer = buffer;
    m_capture.decoder = decoder;
    m_capture.decodedPacketCount = m_capture.packets.size();
    m_capture.decodeInFlight = true;
    m_decodeResult.clear();

    connect(decoder, &QAudioDecoder::bufferReady, this, [this, decoder]() {
        if (m_capture.decoder != decoder)
            return;
        while (decoder->bufferAvailable()) {
            const QAudioBuffer audio = decoder->read();
            if (!audio.isValid())
                continue;
            m_decodeResult.append(audio.constData<char>(), audio.byteCount());
        }
    });
    connect(decoder, &QAudioDecoder::finished, this, [this, decoder]() {
        if (m_capture.decoder != decoder)
            return;
        finishDecode(true, m_decodeResult);
    });
    connect(decoder, QOverload<QAudioDecoder::Error>::of(&QAudioDecoder::error),
            this, [this, decoder](QAudioDecoder::Error) {
                if (m_capture.decoder != decoder)
                    return;
                finishDecode(false, QByteArray());
            });
    decoder->start();
}

void VoiceSpeechBackend::finishDecode(bool ok, const QByteArray &pcm)
{
    if (!m_capture.decodeInFlight)
        return;

    QAudioDecoder *decoder = m_capture.decoder;
    QBuffer *buffer = m_capture.buffer;
    m_capture.decoder = nullptr;
    m_capture.buffer = nullptr;
    m_capture.decodeInFlight = false;
    if (decoder) {
        decoder->disconnect(this);
        decoder->stop();
        decoder->deleteLater();
    }
    if (buffer) {
        buffer->close();
        buffer->deleteLater();
    }

    if (!m_capture.active)
        return;
    if (!ok || pcm.isEmpty()) {
        const QString voiceSessionId = m_capture.voiceSessionId;
        if (m_stt)
            m_stt->cancelUtterance();
        resetCapture();
        emitError(voiceSessionId, QStringLiteral("internal_error"),
                  QStringLiteral("Décodage audio impossible"));
        return;
    }

    sendDecodedToStt(pcm);
    if (!m_capture.active)
        return;
    if (m_capture.stopping) {
        if (m_capture.decodedPacketCount < m_capture.packets.size()) {
            beginDecode();
            return;
        }
        if (m_stt && m_stt->isConnected())
            m_stt->endUtterance();
    }
}

void VoiceSpeechBackend::sendDecodedToStt(const QByteArray &pcm)
{
    if (!m_stt || !m_stt->isConnected()) {
        const QString voiceSessionId = m_capture.voiceSessionId;
        resetCapture();
        emitError(voiceSessionId, QStringLiteral("subsystem_unavailable"),
                  QStringLiteral("Service de reconnaissance vocale indisponible"));
        return;
    }
    if (pcm.size() <= m_capture.sentBytes) {
        if (pcm.size() < m_capture.sentBytes)
            m_capture.sentBytes = pcm.size() & ~qsizetype(1);
        return;
    }
    qsizetype usable = pcm.size() - m_capture.sentBytes;
    usable -= usable % 2;
    if (usable <= 0)
        return;
    const auto *samples =
        reinterpret_cast<const int16_t *>(pcm.constData() + m_capture.sentBytes);
    m_stt->feedAudio(samples, static_cast<int>(usable / 2));
    m_capture.sentBytes += usable;
}

void VoiceSpeechBackend::onSttPartial(const QString &text)
{
    if (!m_capture.active || m_capture.stopping || text.isEmpty())
        return;
    if (m_bridge)
        emit m_bridge->partial(m_capture.voiceSessionId, text);
}

void VoiceSpeechBackend::onSttFinal(const QString &text)
{
    if (!m_capture.active || !m_capture.stopping)
        return;
    const QString voiceSessionId = m_capture.voiceSessionId;
    resetCapture();
    if (m_bridge)
        emit m_bridge->finalText(voiceSessionId, text);
}

void VoiceSpeechBackend::onSttError(const QString &message)
{
    if (!m_capture.active)
        return;
    const QString voiceSessionId = m_capture.voiceSessionId;
    resetCapture();
    emitError(voiceSessionId, QStringLiteral("subsystem_unavailable"), message);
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
