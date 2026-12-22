#include "GroupExecutor.h"

#include <QJsonArray>

GroupExecutor::GroupExecutor(CommandManager *manager)
    : m_manager(manager)
{
}

void GroupExecutor::setCommandManager(CommandManager *manager)
{
    m_manager = manager;
}

CommandManager *GroupExecutor::commandManager() const
{
    return m_manager;
}

CommandManager::SubmitResult GroupExecutor::run(const QJsonObject &group,
                                                const QString &tokenId)
{
    CommandManager::SubmitResult result;
    const QString groupId = group.value(QStringLiteral("groupId")).toString().trimmed();
    const QJsonArray items = group.value(QStringLiteral("items")).toArray();
    if (groupId.isEmpty() || items.isEmpty()) {
        result.ok = false;
        result.httpStatus = 404;
        result.errorCode = QStringLiteral("not_found");
        result.errorMessage = QStringLiteral("Ressource inconnue");
        return result;
    }
    if (!m_manager) {
        result.ok = false;
        result.httpStatus = 503;
        result.errorCode = QStringLiteral("subsystem_unavailable");
        result.errorMessage = QStringLiteral("Service domotique indisponible");
        return result;
    }
    return m_manager->submitGroup(groupId, items, tokenId);
}
