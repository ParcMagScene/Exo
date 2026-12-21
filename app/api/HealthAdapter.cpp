#include "HealthAdapter.h"

#include "ServiceRegistry.h"

#include <QHostAddress>
#include <QTcpSocket>

namespace {

// Clés de ServiceRegistry rattachées à chaque sous-système. Les noms de
// service du registre sont en minuscules (ServiceDescriptor::fromJson).
const QHash<QString, QStringList> &serviceMap()
{
    static const QHash<QString, QStringList> map = {
        { QStringLiteral("assistant"),
          { QStringLiteral("assistant"), QStringLiteral("orchestrator"), QStringLiteral("nlu"),
            QStringLiteral("context"), QStringLiteral("planner"), QStringLiteral("executor"),
            QStringLiteral("verifier"), QStringLiteral("memory"), QStringLiteral("knowledge"),
            QStringLiteral("tools"), QStringLiteral("websearch"), QStringLiteral("news") } },
        { QStringLiteral("domotique"),
          { QStringLiteral("domotique"), QStringLiteral("domotic"), QStringLiteral("homegraph") } },
        { QStringLiteral("network"), { QStringLiteral("network") } },
        { QStringLiteral("cameras"), { QStringLiteral("cameras"), QStringLiteral("camera") } },
        { QStringLiteral("tts"), { QStringLiteral("tts") } },
        { QStringLiteral("stt"),
          { QStringLiteral("stt"), QStringLiteral("vad"), QStringLiteral("wakeword") } },
        { QStringLiteral("floorplan"), { QStringLiteral("floorplan") } },
        { QStringLiteral("media"),
          { QStringLiteral("media"), QStringLiteral("samsung"), QStringLiteral("echo") } },
        { QStringLiteral("voice"), { QStringLiteral("voice") } },
        { QStringLiteral("ha"), { QStringLiteral("ha"), QStringLiteral("homeassistant") } },
    };
    return map;
}

// Services externes non supervisés par ServiceRegistry : sondés sur leur
// port local quand aucun service du registre ne couvre le sous-système.
const QHash<QString, QList<quint16>> &defaultProbePorts()
{
    static const QHash<QString, QList<quint16>> ports = {
        { QStringLiteral("domotique"), { 8784, 8785 } },
        { QStringLiteral("network"), { 8790 } },
        { QStringLiteral("cameras"), { 8786 } },
    };
    return ports;
}

} // namespace

QJsonObject SubsystemHealth::toJson() const
{
    QJsonObject object;
    object.insert(QStringLiteral("name"), name);
    object.insert(QStringLiteral("status"), status);
    object.insert(QStringLiteral("lastCheck"), lastCheck.toUTC().toString(Qt::ISODate));
    if (!message.isEmpty())
        object.insert(QStringLiteral("message"), message);
    return object;
}

HealthAdapter::HealthAdapter(ServiceRegistry *registry)
    : m_registry(registry)
    , m_probePorts(defaultProbePorts())
{
}

void HealthAdapter::setRegistry(ServiceRegistry *registry)
{
    m_registry = registry;
}

ServiceRegistry *HealthAdapter::registry() const
{
    return m_registry;
}

void HealthAdapter::setProbePorts(const QHash<QString, QList<quint16>> &ports)
{
    m_probePorts = ports;
    m_probeCache.clear();
}

QHash<QString, QList<quint16>> HealthAdapter::probePorts() const
{
    return m_probePorts;
}

void HealthAdapter::setMaintenance(bool enabled)
{
    m_maintenance = enabled;
}

bool HealthAdapter::isMaintenance() const
{
    return m_maintenance;
}

QStringList HealthAdapter::subsystemNames()
{
    return {
        QStringLiteral("assistant"),
        QStringLiteral("domotique"),
        QStringLiteral("network"),
        QStringLiteral("cameras"),
        QStringLiteral("tts"),
        QStringLiteral("stt"),
        QStringLiteral("floorplan"),
        QStringLiteral("media"),
        QStringLiteral("voice"),
        QStringLiteral("ha"),
    };
}

bool HealthAdapter::allOk(const QList<SubsystemHealth> &subsystems)
{
    for (const SubsystemHealth &subsystem : subsystems) {
        if (subsystem.status != QLatin1String("ok"))
            return false;
    }
    return true;
}

QList<SubsystemHealth> HealthAdapter::subsystems(const QDateTime &now) const
{
    QList<SubsystemHealth> list;
    const QStringList names = subsystemNames();
    list.reserve(names.size());
    for (const QString &name : names)
        list.append(evaluate(name, now));
    return list;
}

bool HealthAdapter::isReady() const
{
    return allOk(subsystems());
}

QString HealthAdapter::mode() const
{
    if (m_maintenance)
        return QStringLiteral("maintenance");
    return isReady() ? QStringLiteral("normal") : QStringLiteral("degraded");
}

QList<HealthAdapter::SourceState> HealthAdapter::registrySources(const QString &subsystem) const
{
    QList<SourceState> states;
    if (!m_registry)
        return states;

    const QString label = displayName(subsystem);
    const QStringList keys = serviceMap().value(subsystem);
    for (const QString &key : keys) {
        if (!m_registry->contains(key))
            continue;

        SourceState source;
        switch (m_registry->entry(key).state) {
        case Exo::ServiceState::Ready:
            source.status = QStringLiteral("ok");
            break;
        case Exo::ServiceState::Starting:
        case Exo::ServiceState::WaitingReady:
        case Exo::ServiceState::Restarting:
            source.status = QStringLiteral("degraded");
            source.message = QStringLiteral("Service %1 en cours de démarrage").arg(label);
            break;
        case Exo::ServiceState::Failed:
            source.status = QStringLiteral("down");
            source.message = QStringLiteral("Service %1 en erreur").arg(label);
            break;
        case Exo::ServiceState::Stopped:
        case Exo::ServiceState::Crashed:
            source.status = QStringLiteral("down");
            source.message = QStringLiteral("Service %1 arrêté").arg(label);
            break;
        }
        states.append(source);
    }
    return states;
}

QList<HealthAdapter::SourceState> HealthAdapter::probeSources(const QString &subsystem) const
{
    QList<SourceState> states;
    const QList<quint16> ports = m_probePorts.value(subsystem);
    if (ports.isEmpty())
        return states;

    int upCount = 0;
    for (quint16 port : ports) {
        if (probeLocalPort(port))
            ++upCount;
    }

    const QString label = displayName(subsystem);
    SourceState source;
    if (upCount == ports.size()) {
        source.status = QStringLiteral("ok");
    } else if (upCount == 0) {
        source.status = QStringLiteral("down");
        source.message = QStringLiteral("Service %1 indisponible").arg(label);
    } else {
        source.status = QStringLiteral("degraded");
        source.message = QStringLiteral("Service %1 partiellement disponible").arg(label);
    }
    states.append(source);
    return states;
}

bool HealthAdapter::probeLocalPort(quint16 port) const
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto cached = m_probeCache.constFind(port);
    if (cached != m_probeCache.constEnd() && now - cached->first < kProbeCacheMs)
        return cached->second;

    QTcpSocket socket;
    socket.connectToHost(QHostAddress::LocalHost, port);
    const bool up = socket.waitForConnected(50);
    socket.abort();
    m_probeCache.insert(port, qMakePair(now, up));
    return up;
}

SubsystemHealth HealthAdapter::evaluate(const QString &name, const QDateTime &now) const
{
    QList<SourceState> states = registrySources(name);
    if (states.isEmpty())
        states = probeSources(name);
    return aggregate(name, states, now);
}

SubsystemHealth HealthAdapter::aggregate(const QString &name,
                                         const QList<SourceState> &states,
                                         const QDateTime &now)
{
    SubsystemHealth health;
    health.name = name;
    health.status = QStringLiteral("ok");
    health.lastCheck = now;

    // Un seul élément arrêté met le sous-système en down. Sinon, un élément
    // en démarrage le met en degraded.
    for (const SourceState &source : states) {
        if (source.status == QLatin1String("down")) {
            health.status = source.status;
            health.message = source.message;
            return health;
        }
    }
    for (const SourceState &source : states) {
        if (source.status == QLatin1String("degraded")) {
            health.status = source.status;
            health.message = source.message;
            return health;
        }
    }
    return health;
}

QString HealthAdapter::displayName(const QString &subsystem)
{
    if (subsystem == QLatin1String("network"))
        return QStringLiteral("réseau");
    if (subsystem == QLatin1String("cameras"))
        return QStringLiteral("caméras");
    if (subsystem == QLatin1String("tts"))
        return QStringLiteral("TTS");
    if (subsystem == QLatin1String("stt"))
        return QStringLiteral("STT");
    if (subsystem == QLatin1String("floorplan"))
        return QStringLiteral("plan");
    if (subsystem == QLatin1String("media"))
        return QStringLiteral("média");
    if (subsystem == QLatin1String("voice"))
        return QStringLiteral("voix");
    if (subsystem == QLatin1String("ha"))
        return QStringLiteral("Home Assistant");
    return subsystem;
}
