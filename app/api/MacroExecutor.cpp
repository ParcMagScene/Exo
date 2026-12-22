#include "MacroExecutor.h"

#include <QJsonArray>

MacroExecutor::MacroExecutor(CommandManager *manager)
    : m_manager(manager)
{
}

void MacroExecutor::setCommandManager(CommandManager *manager)
{
    m_manager = manager;
}

CommandManager *MacroExecutor::commandManager() const
{
    return m_manager;
}

CommandManager::SubmitResult MacroExecutor::run(const QJsonObject &macro,
                                                const QString &tokenId)
{
    CommandManager::SubmitResult result;
    const QString macroId = macro.value(QStringLiteral("macroId")).toString().trimmed();
    const QJsonArray steps = macro.value(QStringLiteral("steps")).toArray();
    if (macroId.isEmpty() || steps.isEmpty()) {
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
    const bool stopOnError = macro.value(QStringLiteral("stopOnError")).toBool(true);
    return m_manager->submitMacro(macroId, steps, stopOnError, tokenId);
}
