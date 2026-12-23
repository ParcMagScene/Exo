#include "ActionController.h"

#include "ActionRegistry.h"
#include "HttpRouter.h"

#include <QHttpServerRequest>
#include <QJsonArray>
#include <QJsonObject>
#include <QUrlQuery>

ActionController::ActionController(ActionRegistry *registry)
    : m_registry(registry)
{
}

void ActionController::registerRoutes(HttpRouter &router)
{
    router.route(QStringLiteral("/api/v1/actions"), QHttpServerRequest::Method::Get,
                 QStringLiteral("lecture"),
                 [this](const ApiRequestContext &context) { return listActions(context); });
}

ActionRegistry *ActionController::registry() const
{
    return m_registry;
}

QHttpServerResponse ActionController::listActions(const ApiRequestContext &context) const
{
    const QUrlQuery query = context.request ? context.request->query() : QUrlQuery();
    const QString targetType = ApiQuery::value(query, QStringLiteral("targetType")).trimmed();
    const QString search = ApiQuery::value(query, QStringLiteral("q")).trimmed();

    QJsonArray items;
    if (m_registry) {
        const QList<QJsonObject> definitions = m_registry->definitions(targetType, search);
        for (const QJsonObject &definition : definitions)
            items.append(definition);
    }

    QJsonObject body;
    body.insert(QStringLiteral("items"), items);
    return QHttpServerResponse(body);
}
