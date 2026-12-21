#pragma once

#include "RateLimiter.h"
#include "TokenStore.h"

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QString>

// Appairage des appareils (T-07).
// Codes à 6 chiffres, valables 5 minutes, à usage unique. 5 échecs en
// 5 minutes bloquent l'appairage (429, retryAfterSeconds). Le code et le
// jeton en clair n'apparaissent jamais dans un journal.
class PairingService
{
public:
    static constexpr int kCodeDigits = 6;
    static constexpr int kCodeTtlSeconds = 300;
    static constexpr int kFailureWindowSeconds = 300;

    struct PairingCode {
        QString code;
        QString role;
        QString deviceNameHint;
        QDateTime createdAt;
        QDateTime expiresAt;

        // Schéma PairingCode : code, role, expiresAt.
        QJsonObject toJson() const;
    };

    struct CodeResult {
        bool ok = false;
        int httpStatus = 0; // 201, 422 ou 500
        PairingCode pairingCode;
        QString errorCode;
        QString message;
    };

    struct PairResult {
        bool ok = false;
        int httpStatus = 0; // 201, 401, 422, 429 ou 500
        QString errorCode;
        QString message;
        int retryAfterSeconds = 0;
        TokenStore::DeviceToken token;
        QString plainToken; // renvoyé une seule fois
    };

    explicit PairingService(TokenStore *store = nullptr);

    void setStore(TokenStore *store);
    TokenStore *store() const;

    void setFailureLimit(int maxFailures,
                         qint64 windowMs = kFailureWindowSeconds * 1000);
    int failureLimit() const;
    qint64 failureWindowMs() const;

    CodeResult createCode(const QString &role,
                          const QString &deviceNameHint = QString(),
                          const QDateTime &now = QDateTime::currentDateTimeUtc());

    // Échange un code contre un jeton d'appareil.
    // clientKey identifie le demandeur pour la limitation des échecs
    // (adresse IP ou "local" si inconnu).
    PairResult pair(const QString &code,
                    const QString &deviceName,
                    const QString &deviceType,
                    const QString &deviceId = QString(),
                    const QString &clientKey = QStringLiteral("local"),
                    const QDateTime &now = QDateTime::currentDateTimeUtc());

    int activeCodeCount(const QDateTime &now = QDateTime::currentDateTimeUtc()) const;
    void clearCodes();

private:
    static QString normalizeCode(const QString &code);
    static bool isValidCodeFormat(const QString &code);
    void pruneOldCodes(const QDateTime &now);
    PairResult failure(int httpStatus,
                       const QString &errorCode,
                       const QString &message,
                       int retryAfterSeconds = 0) const;

    TokenStore *m_store = nullptr;
    QHash<QString, PairingCode> m_codes;
    RateLimiter m_failures;
};
