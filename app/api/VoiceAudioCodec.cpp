#include "VoiceAudioCodec.h"

#include <QtGlobal>

namespace {

constexpr quint32 kOggSerial = 0x45584F31; // "EXO1"
constexpr int kOpusSamplesPerPacket = 960;  // 20 ms à 48 kHz
constexpr int kOggPageHeaderBytes = 27;

void appendLe16(QByteArray &out, quint16 value)
{
    out.append(static_cast<char>(value & 0xFF));
    out.append(static_cast<char>((value >> 8) & 0xFF));
}

void appendLe32(QByteArray &out, quint32 value)
{
    for (int shift = 0; shift < 32; shift += 8)
        out.append(static_cast<char>((value >> shift) & 0xFF));
}

quint32 oggCrc(const QByteArray &bytes)
{
    quint32 crc = 0;
    for (char byte : bytes) {
        crc ^= static_cast<quint32>(static_cast<quint8>(byte)) << 24;
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x80000000U)
                crc = (crc << 1) ^ 0x04C11DB7U;
            else
                crc <<= 1;
        }
    }
    return crc;
}

bool appendPage(QByteArray &out,
                quint32 &sequence,
                quint8 headerType,
                quint64 granule,
                const QByteArray &payload)
{
    QByteArray segments;
    segments.reserve(payload.size() / 255 + 1);
    qsizetype remaining = payload.size();
    while (remaining >= 255) {
        segments.append(static_cast<char>(255));
        remaining -= 255;
    }
    segments.append(static_cast<char>(remaining));
    if (segments.size() > 255)
        return false;

    QByteArray page;
    page.reserve(kOggPageHeaderBytes + segments.size() + payload.size());
    page.append("OggS", 4);
    page.append(static_cast<char>(0)); // version
    page.append(static_cast<char>(headerType));
    for (int shift = 0; shift < 64; shift += 8)
        page.append(static_cast<char>((granule >> shift) & 0xFF));
    appendLe32(page, kOggSerial);
    appendLe32(page, sequence++);
    appendLe32(page, 0); // checksum calculé après
    page.append(static_cast<char>(segments.size()));
    page.append(segments);
    page.append(payload);

    const quint32 crc = oggCrc(page);
    page[22] = static_cast<char>(crc & 0xFF);
    page[23] = static_cast<char>((crc >> 8) & 0xFF);
    page[24] = static_cast<char>((crc >> 16) & 0xFF);
    page[25] = static_cast<char>((crc >> 24) & 0xFF);
    out.append(page);
    return true;
}

} // namespace

namespace VoiceAudioCodec {

QByteArray oggOpusStream(const QVector<QByteArray> &opusPackets)
{
    if (opusPackets.isEmpty())
        return {};

    // Un paquet Opus 20 ms dépasse rarement 1 Ko ; 65 025 octets est la
    // limite d'une page Ogg à 255 segments.
    for (const QByteArray &packet : opusPackets) {
        if (packet.isEmpty() || packet.size() > 65025)
            return {};
    }

    QByteArray out;
    quint32 sequence = 0;

    QByteArray head;
    head.append("OpusHead", 8);
    head.append(static_cast<char>(1)); // version
    head.append(static_cast<char>(1)); // mono
    appendLe16(head, 312);             // pre-skip à 48 kHz
    appendLe32(head, 48000);           // fréquence d'entrée
    appendLe16(head, 0);               // gain de sortie
    head.append(static_cast<char>(0)); // famille de mapping
    if (!appendPage(out, sequence, 0x02, 0, head))
        return {};

    QByteArray tags;
    tags.append("OpusTags", 8);
    appendLe32(tags, 3);
    tags.append("EXO", 3);
    appendLe32(tags, 0); // aucun commentaire
    if (!appendPage(out, sequence, 0x00, 0, tags))
        return {};

    for (int index = 0; index < opusPackets.size(); ++index) {
        const quint8 headerType = index == opusPackets.size() - 1 ? 0x04 : 0x00;
        const quint64 granule =
            static_cast<quint64>(index + 1) * kOpusSamplesPerPacket;
        if (!appendPage(out, sequence, headerType, granule, opusPackets.at(index)))
            return {};
    }
    return out;
}

QByteArray wavFromPcm16(const QByteArray &pcm, int sampleRate)
{
    if (pcm.isEmpty() || sampleRate <= 0)
        return {};
    const qsizetype dataSize = pcm.size() & ~qsizetype(1);
    if (dataSize <= 0)
        return {};

    QByteArray wav;
    wav.reserve(44 + dataSize);
    wav.append("RIFF", 4);
    appendLe32(wav, static_cast<quint32>(36 + dataSize));
    wav.append("WAVE", 4);
    wav.append("fmt ", 4);
    appendLe32(wav, 16);
    appendLe16(wav, 1); // PCM
    appendLe16(wav, 1); // mono
    appendLe32(wav, static_cast<quint32>(sampleRate));
    appendLe32(wav, static_cast<quint32>(sampleRate * 2));
    appendLe16(wav, 2); // alignement de bloc
    appendLe16(wav, 16);
    wav.append("data", 4);
    appendLe32(wav, static_cast<quint32>(dataSize));
    wav.append(pcm.constData(), dataSize);
    return wav;
}

} // namespace VoiceAudioCodec
