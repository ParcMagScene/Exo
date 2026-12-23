#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

#include <functional>

// Pont entre le WebSocket voix et les services de parole (T-33).
//
// Le backend est injecté par l'application (STT, assistant, TTS) ou par les
// tests. Les callbacks retournent true si la demande est acceptée ; les
// résultats arrivent par les signaux partial, finalText, replyReceived,
// audioReady et errorOccurred. Sans backend, les callbacks sont vides et
// VoiceWsHandler répond subsystem_unavailable.
class SpeechBridge : public QObject
{
    Q_OBJECT

public:
    struct Backend {
        std::function<bool(const QString &voiceSessionId)> startListening;
        std::function<bool(const QString &voiceSessionId, const QByteArray &opusFrame)> pushAudio;
        std::function<bool(const QString &voiceSessionId)> stopListening;
        std::function<bool(const QString &voiceSessionId)> cancelListening;
        std::function<bool(const QString &voiceSessionId, const QString &text)> askAssistant;
        std::function<bool(const QString &voiceSessionId, const QString &text)> synthesize;
    };

    explicit SpeechBridge(QObject *parent = nullptr);

    void setBackend(const Backend &backend);
    const Backend &backend() const;

    bool startListening(const QString &voiceSessionId) const;
    bool pushAudio(const QString &voiceSessionId, const QByteArray &opusFrame) const;
    bool stopListening(const QString &voiceSessionId) const;
    void cancelListening(const QString &voiceSessionId) const;
    bool askAssistant(const QString &voiceSessionId, const QString &text) const;
    bool synthesize(const QString &voiceSessionId, const QString &text) const;

signals:
    void partial(const QString &voiceSessionId, const QString &text);
    void finalText(const QString &voiceSessionId, const QString &text);
    void replyReceived(const QString &voiceSessionId,
                       const QString &text,
                       const QString &conversationId);
    void audioReady(const QString &voiceSessionId, const QByteArray &audioBytes);
    void errorOccurred(const QString &voiceSessionId,
                       const QString &code,
                       const QString &message);

private:
    Backend m_backend;
};
