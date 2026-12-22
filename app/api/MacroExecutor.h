#pragma once

#include "CommandManager.h"

#include <QJsonObject>
#include <QString>

// Exécution d'une macro (T-24).
//
// Une macro est développée en étapes séquentielles. Chaque étape a son
// résultat ; les délais, l'attente de fin et l'arrêt sur échec sont gérés
// par CommandManager (target macro:<macroId>, action run).
class MacroExecutor
{
public:
    explicit MacroExecutor(CommandManager *manager = nullptr);

    void setCommandManager(CommandManager *manager);
    CommandManager *commandManager() const;

    CommandManager::SubmitResult run(const QJsonObject &macro, const QString &tokenId);

private:
    CommandManager *m_manager = nullptr;
};
