#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QUrl>

class QTimer;
class QWebSocket;

// Exécution des scènes de l'API v1 (T-22).
//
// Une scène est lancée par l'action run_scenario du service domotique
// existant (nom de la scène dans le service). Chaque lancement ouvre une
// connexion WebSocket dédiée, attend la réponse et applique un délai.
// Le signal finished() transmet le résultat à l'appelant (CommandManager).
class SceneExecutor : public QObject
{
    Q_OBJECT

public:
    static constexpr int kDefaultTimeoutMs = 30000;

    explicit SceneExecutor(QObject *parent = nullptr);
    ~SceneExecutor() override;

    void setHomeGraphUrl(const QUrl &url);
    QUrl homeGraphUrl() const;

    // Lance une scène. requestId permet d'associer la réponse à la commande.
    void start(const QString &requestId,
               const QString &sceneName,
               int timeoutMs = kDefaultTimeoutMs);
    void cancel(const QString &requestId);
    bool isRunning(const QString &requestId) const;
    int runningCount() const;

    // Annule tous les lancements en cours sans émettre finished().
    void stop();

signals:
    void finished(const QString &requestId,
                  bool ok,
                  const QJsonObject &result,
                  const QString &errorMessage,
                  bool timedOut);

private:
    struct Run {
        QWebSocket *socket = nullptr;
        QTimer *timer = nullptr;
        QString sceneName;
    };

    void onText(const QString &requestId, const QString &text);
    void onSocketError(const QString &requestId);
    void onTimeout(const QString &requestId);
    void finish(const QString &requestId,
                bool ok,
                const QJsonObject &result,
                const QString &errorMessage,
                bool timedOut);
    void cleanup(const Run &run);

    QUrl m_url;
    QHash<QString, Run> m_runs;
};
