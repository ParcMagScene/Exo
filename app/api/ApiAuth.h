#pragma once

#include <QDateTime>
#include <QHttpServerRequest>
#include <QString>

#include <functional>

class TokenStore;

// Contrôle d'authentification et d'en-têtes commun à l'API v1 (T-08).
// - Jeton porteur "Authorization: Bearer <jeton>".
// - Rôle exigé par opération ("lecture", "pilotage", "administration", "none").
// - En-têtes Idempotency-Key et X-Confirm.
class ApiAuth
{
public:
    enum class Outcome {
        Allowed,
        Unauthorized,
        Forbidden,
    };

    struct Identity {
        QString tokenId;
        QString deviceName;
        QString deviceId;
        QString deviceType;
        QString role;

        bool isValid() const { return !tokenId.isEmpty(); }
    };

    struct Result {
        Outcome outcome = Outcome::Unauthorized;
        Identity identity;

        bool allowed() const { return outcome == Outcome::Allowed; }
    };

    ApiAuth() = default;
    explicit ApiAuth(const TokenStore *store);

    void setTokenStore(const TokenStore *store);
    const TokenStore *tokenStore() const;

    // Horloge injectable pour les tests. Par défaut, heure UTC courante.
    void setClock(std::function<QDateTime()> clock);

    // Extrait le jeton porteur. Chaîne vide si l'en-tête est absent ou mal formé.
    static QString extractBearerToken(const QHttpServerRequest &request);

    // Vérifie le jeton puis le rôle exigé.
    Result authorize(const QHttpServerRequest &request, const QString &requiredRole) const;
    Result authorizeToken(const QString &plainToken,
                          const QString &requiredRole,
                          const QDateTime &now) const;

    // Rôle "none" ou vide : route publique, aucun jeton exigé.
    static bool isPublicRole(const QString &requiredRole);

    // Vrai seulement si l'en-tête X-Confirm vaut "true" (sans espaces utiles).
    static bool isConfirmed(const QHttpServerRequest &request);

    static bool hasIdempotencyKey(const QHttpServerRequest &request);
    // Valeur de l'en-tête Idempotency-Key, sans espaces autour. Vide si absent.
    static QString idempotencyKey(const QHttpServerRequest &request);
    // 8 à 128 caractères ASCII visibles, sans espace ni caractère de contrôle.
    static bool isValidIdempotencyKey(const QString &key);

private:
    QDateTime now() const;

    const TokenStore *m_store = nullptr;
    std::function<QDateTime()> m_clock;
};
