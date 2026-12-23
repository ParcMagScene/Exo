#include "AuditController.h"

#include "ApiErrors.h"
#include "AuditLog.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>
#include <QJsonObject>
#include <QUrlQuery>

namespace {

QHttpServerResponse validationError(const ApiRequestContext &context,
                                    const QString &field,
                                    const QString &message)
{
    QJsonObject details;
    details.insert(field, message);
    return ApiErrors::validationFailed(context.requestId, details);
}

bool parseDateTimeParam(const QUrlQuery &query,
                        const QString &name,
                        QDateTime *result,
                        QString *error)
{
    if (!query.hasQueryItem(name)) {
        *result = QDateTime();
        return true;
    }
    const QString raw = ApiQuery::value(query, name).trimmed();
    const QDateTime parsed = QDateTime::fromString(raw, Qt::ISODate);
    if (!parsed.isValid()) {
        *error = QStringLiteral("Date ISO 8601 attendue");
        return false;
    }
    *result = parsed.toUTC();
    return true;
}

bool parseBoundedInt(const QUrlQuery &query,
                     const QString &name,
                     int defaultValue,
                     int minimum,
                     int maximum,
                     int *result,
                     QString *error)
{
    if (!query.hasQueryItem(name)) {
        *result = defaultValue;
        return true;
    }
    const QString raw = ApiQuery::value(query, name).trimmed();
    bool ok = false;
    const int value = raw.toInt(&ok);
    if (!ok || value < minimum || value > maximum) {
        *error = QStringLiteral("Entier entre %1 et %2 attendu").arg(minimum).arg(maximum);
        return false;
    }
    *result = value;
    return true;
}

} // namespace

AuditController::AuditController(const AuditLog *auditLog)
    : m_auditLog(auditLog)
{
}

void AuditController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/audit"), QHttpServerRequest::Method::Get,
                 QStringLiteral("administration"),
                 [this](const ApiRequestContext &context) { return listAudit(context); });
}

const AuditLog *AuditController::auditLog() const
{
    return m_auditLog;
}

QHttpServerResponse AuditController::listAudit(const ApiRequestContext &context) const
{
    if (!m_auditLog)
        return ApiErrors::response(500, QStringLiteral("internal_error"),
                                   QStringLiteral("Journal d'audit indisponible"),
                                   context.requestId);

    const QUrlQuery query = context.request ? context.request->query() : QUrlQuery();
    AuditLog::Filter filter;
    QString error;

    if (!parseDateTimeParam(query, QStringLiteral("from"), &filter.from, &error))
        return validationError(context, QStringLiteral("from"), error);
    if (!parseDateTimeParam(query, QStringLiteral("to"), &filter.to, &error))
        return validationError(context, QStringLiteral("to"), error);

    filter.tokenId = ApiQuery::value(query, QStringLiteral("tokenId")).trimmed();
    filter.target = ApiQuery::value(query, QStringLiteral("target")).trimmed();

    if (query.hasQueryItem(QStringLiteral("result"))) {
        const QString value = ApiQuery::value(query, QStringLiteral("result")).trimmed();
        if (value != QLatin1String("ok") && value != QLatin1String("failed"))
            return validationError(context, QStringLiteral("result"),
                                   QStringLiteral("Valeur attendue : ok ou failed"));
        filter.result = value;
    }

    int page = 1;
    int limit = 50;
    if (!parseBoundedInt(query, QStringLiteral("page"), 1, 1, 1000000, &page, &error))
        return validationError(context, QStringLiteral("page"), error);
    if (!parseBoundedInt(query, QStringLiteral("limit"), 50, 1, 200, &limit, &error))
        return validationError(context, QStringLiteral("limit"), error);

    return QHttpServerResponse(AuditLog::listToJson(m_auditLog->query(filter, page, limit)));
}
