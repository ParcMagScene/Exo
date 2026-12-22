#pragma once

#include <QDateTime>
#include <QHttpServerResponse>
#include <QString>

#include <functional>

struct ApiRequestContext;
class AuditLog;
class HttpRouter;
class PairingService;
class TokenStore;

// Routes d'appairage et de gestion des jetons (T-09) :
//   POST   /api/v1/pairing-codes      (administration) : créer un code
//   POST   /api/v1/pair              (public)         : échanger un code
//   GET    /api/v1/tokens             (administration) : lister les jetons
//   PATCH  /api/v1/tokens/{tokenId}   (administration) : modifier un jeton
//   DELETE /api/v1/tokens/{tokenId}   (administration) : révoquer un jeton
// Le jeton, le rôle, la taille du corps et le format d'erreur sont
// appliqués par HttpRouter. Le code et le jeton en clair ne sont jamais
// journalisés ni audités (T-10).
class TokenController
{
public:
    TokenController(TokenStore *store = nullptr, PairingService *pairing = nullptr);

    void registerRoutes(HttpRouter &router);

    // Journal d'audit (T-10) : une entrée par action d'appairage ou de
    // gestion des jetons.
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;

    // Horloge injectable pour les tests (par défaut, heure UTC courante).
    void setClock(std::function<QDateTime()> clock);

    // Appelé après un changement de rôle, une désactivation ou une
    // révocation réussis : le WebSocket d'état (T-14) ferme les sessions
    // du jeton avec le code 4401.
    void setTokenChangedCallback(std::function<void(const QString &)> callback);

    TokenStore *store() const;
    PairingService *pairing() const;

private:
    QHttpServerResponse createCode(const ApiRequestContext &context);
    QHttpServerResponse pair(const ApiRequestContext &context);
    QHttpServerResponse listTokens(const ApiRequestContext &context);
    QHttpServerResponse updateToken(const ApiRequestContext &context);
    QHttpServerResponse revokeToken(const ApiRequestContext &context);
    QDateTime now() const;
    void recordAudit(const ApiRequestContext &context,
                     const QString &action,
                     const QString &target,
                     const QString &result,
                     const QString &errorCode = QString(),
                     const QString &subjectTokenId = QString(),
                     const QString &subjectDeviceName = QString(),
                     const QString &subjectRole = QString()) const;

    TokenStore *m_store = nullptr;
    PairingService *m_pairing = nullptr;
    AuditLog *m_auditLog = nullptr;
    std::function<QDateTime()> m_clock;
    std::function<void(const QString &)> m_tokenChangedCallback;
};
