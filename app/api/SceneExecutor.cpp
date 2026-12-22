#include "SceneExecutor.h"

#include <QAbstractSocket>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketProtocol>

SceneExecutor::SceneExecutor(QObject *parent)
    : QObject(parent)
{
}

SceneExecutor::~SceneExecutor()
{
    stop();
}

void SceneExecutor::setHomeGraphUrl(const QUrl &url)
{
    m_url = url;
}

QUrl SceneExecutor::homeGraphUrl() const
{
    return m_url;
}

void SceneExecutor::start(const QString &requestId,
                          const QString &sceneName,
                          int timeoutMs)
{
    const QString id = requestId.trimmed();
    if (id.isEmpty() || sceneName.trimmed().isEmpty())
        return;
    if (!m_url.isValid() || m_url.isEmpty()) {
        emit finished(id, false, QJsonObject(),
                      QStringLiteral("Service domotique indisponible"), false);
        return;
    }
    if (m_runs.contains(id))
        return;

    Run run;
    run.sceneName = sceneName.trimmed();
    run.socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
    run.timer = new QTimer(this);
    run.timer->setSingleShot(true);
    m_runs.insert(id, run);

    QJsonObject params;
    params.insert(QStringLiteral("name"), run.sceneName);
    QJsonObject message;
    message.insert(QStringLiteral("action"), QStringLiteral("run_scenario"));
    message.insert(QStringLiteral("params"), params);
    const QByteArray payload = QJsonDocument(message).toJson(QJsonDocument::Compact);

    QWebSocket *socket = run.socket;
    connect(socket, &QWebSocket::connected, this, [socket, payload]() {
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->sendTextMessage(QString::fromUtf8(payload));
    });
    connect(socket, &QWebSocket::textMessageReceived, this,
            [this, id](const QString &text) { onText(id, text); });
    connect(socket, &QWebSocket::errorOccurred, this,
            [this, id](QAbstractSocket::SocketError) { onSocketError(id); });
    connect(socket, &QWebSocket::disconnected, this,
            [this, id]() { onSocketError(id); });
    connect(run.timer, &QTimer::timeout, this, [this, id]() { onTimeout(id); });

    const int timeout = timeoutMs > 0 ? timeoutMs : kDefaultTimeoutMs;
    run.timer->start(timeout);
    socket->open(m_url);
}

void SceneExecutor::cancel(const QString &requestId)
{
    const auto it = m_runs.find(requestId);
    if (it == m_runs.end())
        return;
    const Run run = it.value();
    m_runs.erase(it);
    cleanup(run);
}

bool SceneExecutor::isRunning(const QString &requestId) const
{
    return m_runs.contains(requestId);
}

int SceneExecutor::runningCount() const
{
    return m_runs.size();
}

void SceneExecutor::stop()
{
    const QList<Run> runs = m_runs.values();
    m_runs.clear();
    for (const Run &run : runs)
        cleanup(run);
}

void SceneExecutor::onText(const QString &requestId, const QString &text)
{
    if (!m_runs.contains(requestId))
        return;
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(text.toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return;
    const QJsonObject response = document.object();
    if (!response.contains(QStringLiteral("ok")))
        return;
    if (!response.value(QStringLiteral("ok")).toBool()) {
        QString message = response.value(QStringLiteral("error")).toString().trimmed();
        if (message.isEmpty())
            message = QStringLiteral("Échec de la scène");
        finish(requestId, false, QJsonObject(), message, false);
        return;
    }

    QJsonObject data = response.value(QStringLiteral("data")).toObject();
    if (!data.isEmpty() && data.contains(QStringLiteral("ok"))
        && !data.value(QStringLiteral("ok")).toBool()) {
        QString message = data.value(QStringLiteral("error")).toString().trimmed();
        if (message.isEmpty())
            message = QStringLiteral("Échec de la scène");
        finish(requestId, false, data, message, false);
        return;
    }
    auto running = m_runs.constFind(requestId);
    if (running != m_runs.constEnd() && data.isEmpty())
        data.insert(QStringLiteral("scenario"), running->sceneName);
    finish(requestId, true, data, QString(), false);
}

void SceneExecutor::onSocketError(const QString &requestId)
{
    if (!m_runs.contains(requestId))
        return;
    finish(requestId, false, QJsonObject(), QStringLiteral("Échec de la scène"), false);
}

void SceneExecutor::onTimeout(const QString &requestId)
{
    if (!m_runs.contains(requestId))
        return;
    finish(requestId, false, QJsonObject(),
           QStringLiteral("L'appareil n'a pas répondu dans le délai"), true);
}

void SceneExecutor::finish(const QString &requestId,
                           bool ok,
                           const QJsonObject &result,
                           const QString &errorMessage,
                           bool timedOut)
{
    const auto it = m_runs.find(requestId);
    if (it == m_runs.end())
        return;
    const Run run = it.value();
    m_runs.erase(it);
    cleanup(run);
    emit finished(requestId, ok, result, errorMessage, timedOut);
}

void SceneExecutor::cleanup(const Run &run)
{
    if (run.timer) {
        run.timer->stop();
        run.timer->disconnect();
        run.timer->deleteLater();
    }
    if (run.socket) {
        run.socket->disconnect();
        run.socket->abort();
        run.socket->deleteLater();
    }
}
