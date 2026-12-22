#pragma once

#include "CommandManager.h"

#include <QJsonObject>
#include <QString>

// Exécution d'un groupe d'appareils (T-23).
//
// Un groupe est développé en commandes, une par élément. Chaque élément a
// son propre résultat ; un échec partiel donne le statut partial avec le
// détail dans results. L'exécution réutilise le moteur de CommandManager
// (envoi aux appareils, occupation, délais, événements command.updated).
class GroupExecutor
{
public:
    explicit GroupExecutor(CommandManager *manager = nullptr);

    void setCommandManager(CommandManager *manager);
    CommandManager *commandManager() const;

    CommandManager::SubmitResult run(const QJsonObject &group, const QString &tokenId);

private:
    CommandManager *m_manager = nullptr;
};
