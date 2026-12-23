#pragma once

#include <QAudioDecoder>
#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QQueue>
#include <QSharedPointer>
#include <QString>
#include <QUrl>
#include <QVector>

class AssistantBackend;
class QBuffer;
class QThread;
class QTimer;
class SpeechBridge;
class StreamingSTT;
class TTSWorker;

// Backend de production du WebSocket voix (T-33).
//
// Relie SpeechBridge aux services existants :
// - STT : StreamingSTT (whisper.cpp, ws://...:8766), après décodage Opus ;
// - assistant : AssistantBackend branché sur AssistantManager ;
// - TTS : TTSWorker (XTTS, ws://...:8767), réponse WAV en mémoire.
// Plusieurs captures micro simultanées sont possibles, une par platine :
// chaque capture a sa propre connexion STT et son propre décodage Opus.
// Les demandes assistant et TTS restent mises en file.
class VoiceSpeechBackend : public QObject
{
    Q_OBJECT

public:
    explicit VoiceSpeechBackend(AssistantBackend *assistant,
                                SpeechBridge *bridge,
                                QObject *parent = nullptr);
    ~VoiceSpeechBackend() override;

    void setSttUrl(const QUrl &url);
    void setTtsUrl(const QUrl &url);
    void setLanguage(const QString &language);
    void setVoice(const QString &voice);

    void start();
    void stop();

private:
    struct Capture {
        QString voiceSessionId;
        StreamingSTT *stt = nullptr;
        bool sttConnected = false;
        QVector<QByteArray> packets;
        qsizetype sentBytes = 0;
        int decodedPacketCount = 0;
        bool active = false;
        bool stopping = false;
        bool decodeInFlight = false;
        QAudioDecoder *decoder = nullptr;
        QBuffer *buffer = nullptr;
        QByteArray decodeResult;
    };

    struct AssistantRequest {
        QString voiceSessionId;
        QString text;
        QString conversationId;
    };

    struct TtsRequest {
        QString voiceSessionId;
        QString text;
    };

    bool startListening(const QString &voiceSessionId);
    bool pushAudio(const QString &voiceSessionId, const QByteArray &opusFrame);
    bool stopListening(const QString &voiceSessionId);
    void cancelListening(const QString &voiceSessionId);
    bool askAssistant(const QString &voiceSessionId, const QString &text);
    bool synthesize(const QString &voiceSessionId, const QString &text);

    QSharedPointer<Capture> captureFor(const QString &voiceSessionId) const;
    void onCaptureSttConnected(const QString &voiceSessionId);
    void onCaptureSttPartial(const QString &voiceSessionId, const QString &text);
    void onCaptureSttFinal(const QString &voiceSessionId, const QString &text);
    void onCaptureSttError(const QString &voiceSessionId, const QString &message);
    void onCaptureSttDisconnected(const QString &voiceSessionId);
    void onPartialTick();
    void beginDecode(const QString &voiceSessionId);
    void finishDecode(const QString &voiceSessionId, bool ok);
    void sendDecodedToStt(const QString &voiceSessionId, const QByteArray &pcm);
    void resetCapture(const QString &voiceSessionId, bool cancelStt = true);
    void failCapture(const QString &voiceSessionId, const QString &code,
                     const QString &message);

    void onAssistantResponse(const QString &requestId, const QString &answer);
    void onAssistantError(const QString &requestId, const QString &code,
                          const QString &message);
    void dispatchNextAssistant();

    void onTtsStarted(const QString &text);
    void onTtsChunk(const QByteArray &pcm);
    void onTtsFinished();
    void onTtsError(const QString &message);
    void dispatchNextTts();

    void emitError(const QString &voiceSessionId,
                   const QString &code,
                   const QString &message);

    AssistantBackend *m_assistant = nullptr;
    SpeechBridge *m_bridge = nullptr;
    QUrl m_sttUrl = QUrl(QStringLiteral("ws://127.0.0.1:8766"));
    QUrl m_ttsUrl = QUrl(QStringLiteral("ws://127.0.0.1:8767"));
    QString m_language = QStringLiteral("fr");
    QString m_voice = QStringLiteral("xtts");
    bool m_started = false;

    QTimer *m_partialTimer = nullptr;
    QHash<QString, QSharedPointer<Capture>> m_captures;

    QQueue<AssistantRequest> m_assistantQueue;
    AssistantRequest m_activeAssistant;
    bool m_assistantBusy = false;

    QThread *m_ttsThread = nullptr;
    TTSWorker *m_ttsWorker = nullptr;
    QQueue<TtsRequest> m_ttsQueue;
    TtsRequest m_activeTts;
    bool m_ttsBusy = false;
    QByteArray m_ttsPcm;
};
