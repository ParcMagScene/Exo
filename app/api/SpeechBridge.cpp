#include "SpeechBridge.h"

SpeechBridge::SpeechBridge(QObject *parent)
    : QObject(parent)
{
}

void SpeechBridge::setBackend(const Backend &backend)
{
    m_backend = backend;
}

const SpeechBridge::Backend &SpeechBridge::backend() const
{
    return m_backend;
}

bool SpeechBridge::startListening(const QString &voiceSessionId) const
{
    return m_backend.startListening && m_backend.startListening(voiceSessionId);
}

bool SpeechBridge::pushAudio(const QString &voiceSessionId,
                             const QByteArray &opusFrame) const
{
    return m_backend.pushAudio
        && m_backend.pushAudio(voiceSessionId, opusFrame);
}

bool SpeechBridge::stopListening(const QString &voiceSessionId) const
{
    return m_backend.stopListening && m_backend.stopListening(voiceSessionId);
}

void SpeechBridge::cancelListening(const QString &voiceSessionId) const
{
    if (m_backend.cancelListening)
        m_backend.cancelListening(voiceSessionId);
}

bool SpeechBridge::askAssistant(const QString &voiceSessionId,
                                const QString &text) const
{
    return m_backend.askAssistant
        && m_backend.askAssistant(voiceSessionId, text);
}

bool SpeechBridge::synthesize(const QString &voiceSessionId,
                              const QString &text) const
{
    return m_backend.synthesize
        && m_backend.synthesize(voiceSessionId, text);
}
