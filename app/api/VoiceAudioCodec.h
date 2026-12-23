#pragma once

#include <QByteArray>
#include <QVector>

// Encodage audio du WebSocket voix (T-33).
//
// - oggOpusStream : emballe des paquets Opus bruts (20 ms, 48 kHz, mono) dans
//   un flux Ogg Opus en mémoire, lisible par QAudioDecoder.
// - wavFromPcm16 : ajoute l'en-tête RIFF/WAVE à du PCM16 mono.
namespace VoiceAudioCodec {

QByteArray oggOpusStream(const QVector<QByteArray> &opusPackets);
QByteArray wavFromPcm16(const QByteArray &pcm, int sampleRate);

} // namespace VoiceAudioCodec
