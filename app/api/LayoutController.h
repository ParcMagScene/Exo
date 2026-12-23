#pragma once

#include <QHttpServerResponse>
#include <QJsonObject>

#include <functional>

struct ApiRequestContext;
class AuditLog;
class EventBus;
class HttpRouter;
class IdempotencyStore;
class LayoutStore;

// Routes des écrans configurables (T-36, contrat API v1) :
//   GET    /api/v1/ui/layout                        (lecture)
//   GET    /api/v1/ui/layouts                       (lecture)
//   POST   /api/v1/ui/layouts                       (administration, idempotence)
//   GET    /api/v1/ui/layouts/{layoutId}            (lecture)
//   PATCH  /api/v1/ui/layouts/{layoutId}            (administration)
//   DELETE /api/v1/ui/layouts/{layoutId}            (administration)
//   POST   /api/v1/ui/layouts/{layoutId}/duplicate  (administration, idempotence)
class LayoutController
{
public:
    explicit LayoutController(LayoutStore *store = nullptr,
                              EventBus *eventBus = nullptr,
                              IdempotencyStore *idempotency = nullptr);

    void registerRoutes(HttpRouter &router);
    LayoutStore *store() const;
    void setAuditLog(AuditLog *auditLog);
    AuditLog *auditLog() const;

    // Résout l'écran à afficher pour un appareil, un rôle et un mode (T-37).
    // Priorité : appareil + rôle + mode, appareil + rôle, appareil,
    // rôle + mode, rôle, mode seul, puis écran par défaut (isDefault).
    // Renvoie un objet vide si aucun écran ne correspond.
    QJsonObject resolveLayout(const QString &device,
                              const QString &role,
                              const QString &mode) const;

    // Vrai si un écran demandé par layoutId est autorisé pour ce rôle et
    // cet appareil (sinon 404 not_found).
    static bool isLayoutAllowed(const QJsonObject &layout,
                                const QString &role,
                                const QString &device);

    QHttpServerResponse getEffectiveLayout(const ApiRequestContext &context) const;
    QHttpServerResponse listLayouts(const ApiRequestContext &context) const;
    QHttpServerResponse createLayout(const ApiRequestContext &context);
    QHttpServerResponse getLayout(const ApiRequestContext &context) const;
    QHttpServerResponse updateLayout(const ApiRequestContext &context);
    QHttpServerResponse deleteLayout(const ApiRequestContext &context);
    QHttpServerResponse duplicateLayout(const ApiRequestContext &context);

private:
    QHttpServerResponse executeIdempotent(const ApiRequestContext &context,
                                          const std::function<QHttpServerResponse()> &handler);
    void publishUpdated(const QJsonObject &layout, bool deleted);

    LayoutStore *m_store = nullptr;
    EventBus *m_eventBus = nullptr;
    IdempotencyStore *m_idempotency = nullptr;
    AuditLog *m_auditLog = nullptr;
};
