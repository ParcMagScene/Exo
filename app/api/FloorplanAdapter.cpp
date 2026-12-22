#include "FloorplanAdapter.h"

#include "EventBus.h"
#include "JsonFileStore.h"
#include "floorplan/FloorPlanModel.h"

#include <QFileInfo>
#include <QJsonValue>
#include <QLoggingCategory>
#include <QStringList>
#include <QVariantList>

Q_LOGGING_CATEGORY(lcFloorplanAdapter, "exo.api.floorplan")

namespace {

QString propertyString(const QVariantMap &properties, const QStringList &keys)
{
    for (const QString &key : keys) {
        const QVariant value = properties.value(key);
        if (value.isValid()) {
            const QString text = value.toString().trimmed();
            if (!text.isEmpty())
                return text;
        }
    }
    return QString();
}

QString normalizedItemType(const QString &rawType)
{
    const QString type = rawType.trimmed().toLower();
    if (type == QLatin1String("furniture") || type == QLatin1String("door")
        || type == QLatin1String("window") || type == QLatin1String("device")) {
        return type;
    }
    if (type == QLatin1String("camera") || type == QLatin1String("sensor")) {
        return QStringLiteral("device");
    }
    return QStringLiteral("furniture");
}

} // namespace

FloorplanAdapter::FloorplanAdapter(EventBus *eventBus, QObject *parent)
    : QObject(parent)
    , m_eventBus(eventBus)
    , m_model(new FloorPlanModel(this))
{
    m_planPath = qEnvironmentVariable("EXO_FLOORPLAN_FILE").trimmed();
    if (m_planPath.isEmpty())
        m_planPath = QStringLiteral("config/floorplan.json");

    connect(m_model, &FloorPlanModel::itemAdded, this,
            [this](const QString &id) { onItemChanged(id); });
    connect(m_model, &FloorPlanModel::itemRemoved, this,
            [this](const QString &id) { onItemRemoved(id); });
    connect(m_model, &FloorPlanModel::itemUpdated, this,
            [this](const QString &id) { onItemChanged(id); });
}

FloorplanAdapter::~FloorplanAdapter() = default;

void FloorplanAdapter::setEventBus(EventBus *eventBus)
{
    m_eventBus = eventBus;
}

EventBus *FloorplanAdapter::eventBus() const
{
    return m_eventBus;
}

void FloorplanAdapter::setPlanPath(const QString &path)
{
    m_planPath = path;
}

QString FloorplanAdapter::planPath() const
{
    return m_planPath;
}

void FloorplanAdapter::setFloorId(const QString &floorId)
{
    m_floorId = floorId.trimmed().isEmpty() ? QStringLiteral("0") : floorId.trimmed();
}

QString FloorplanAdapter::floorId() const
{
    return m_floorId;
}

void FloorplanAdapter::setClock(std::function<QDateTime()> clock)
{
    m_clock = std::move(clock);
}

QDateTime FloorplanAdapter::now() const
{
    if (m_clock)
        return m_clock().toUTC();
    return QDateTime::currentDateTimeUtc();
}

void FloorplanAdapter::load()
{
    if (QFileInfo::exists(m_planPath)) {
        m_model->load(m_planPath);
    } else {
        qCDebug(lcFloorplanAdapter) << "Plan introuvable :" << m_planPath;
        m_model->clear();
    }
    m_loaded = true;
    m_revision = 1;
    m_updatedAt = now();
    emit planChanged();
}

bool FloorplanAdapter::save()
{
    if (!m_model)
        return false;
    const QString path = m_planPath.trimmed();
    if (path.isEmpty())
        return false;
    QString error;
    if (!JsonFileStore::writeObject(path, m_model->exportJson(), &error)) {
        qCWarning(lcFloorplanAdapter) << "Plan non enregistré :" << error;
        return false;
    }
    return true;
}

bool FloorplanAdapter::isLoaded() const
{
    return m_loaded;
}

int FloorplanAdapter::revision() const
{
    return m_revision;
}

QDateTime FloorplanAdapter::updatedAt() const
{
    return m_updatedAt;
}

QString FloorplanAdapter::version() const
{
    const QDateTime date = m_updatedAt.isValid() ? m_updatedAt.toUTC() : now();
    return QStringLiteral("v%1-%2").arg(m_revision).arg(date.toString(QStringLiteral("yyyyMMdd")));
}

FloorPlanModel *FloorplanAdapter::model() const
{
    return m_model;
}

void FloorplanAdapter::beginBatch()
{
    ++m_batchDepth;
}

void FloorplanAdapter::endBatch(const QString &changedItemId)
{
    if (m_batchDepth <= 0)
        return;
    if (--m_batchDepth > 0)
        return;
    if (changedItemId.isEmpty()) {
        ++m_revision;
        m_updatedAt = now();
        emit planChanged();
        publishPlanUpdated(QString());
        return;
    }
    onItemChanged(changedItemId);
}

QJsonObject FloorplanAdapter::floorplanJson() const
{
    QJsonObject plan;
    plan.insert(QStringLiteral("floorId"), m_floorId);
    const QString name = m_model ? m_model->planName().trimmed() : QString();
    plan.insert(QStringLiteral("name"), name.isEmpty() ? QStringLiteral("Plan") : name);
    plan.insert(QStringLiteral("version"), version());
    plan.insert(QStringLiteral("width"), kDefaultWidth);
    plan.insert(QStringLiteral("height"), kDefaultHeight);
    const QDateTime updated = m_updatedAt.isValid() ? m_updatedAt.toUTC() : now();
    plan.insert(QStringLiteral("updatedAt"), updated.toString(Qt::ISODate));
    plan.insert(QStringLiteral("rooms"), roomsFromModel(m_model));
    plan.insert(QStringLiteral("walls"), wallsFromModel(m_model));
    plan.insert(QStringLiteral("items"), itemsFromModel(m_model));
    return plan;
}

QJsonArray FloorplanAdapter::roomsFromModel(const FloorPlanModel *model)
{
    QJsonArray rooms;
    if (!model)
        return rooms;
    const QStringList ids = model->getItemIds();
    for (const QString &id : ids) {
        const QVariantMap data = model->getItemData(id);
        if (data.value(QStringLiteral("type")).toString().compare(QLatin1String("room"),
                                                                  Qt::CaseInsensitive)
            != 0) {
            continue;
        }
        const QVariantMap properties = data.value(QStringLiteral("properties")).toMap();
        const QString roomId = propertyString(properties, { QStringLiteral("roomId"),
                                                             QStringLiteral("room_id") });
        const QString name = propertyString(properties, { QStringLiteral("name"),
                                                           QStringLiteral("label") });
        QJsonObject room;
        room.insert(QStringLiteral("roomId"),
                    roomId.isEmpty() ? data.value(QStringLiteral("id")).toString() : roomId);
        room.insert(QStringLiteral("name"),
                    name.isEmpty() ? data.value(QStringLiteral("id")).toString() : name);
        room.insert(QStringLiteral("x"), data.value(QStringLiteral("x")).toDouble());
        room.insert(QStringLiteral("y"), data.value(QStringLiteral("y")).toDouble());
        room.insert(QStringLiteral("width"), data.value(QStringLiteral("width")).toDouble());
        room.insert(QStringLiteral("height"), data.value(QStringLiteral("height")).toDouble());
        rooms.append(room);
    }
    return rooms;
}

QJsonArray FloorplanAdapter::wallsFromModel(const FloorPlanModel *model)
{
    QJsonArray walls;
    if (!model)
        return walls;
    const QStringList ids = model->getItemIds();
    for (const QString &id : ids) {
        const QVariantMap data = model->getItemData(id);
        if (data.value(QStringLiteral("type")).toString().compare(QLatin1String("wall"),
                                                                  Qt::CaseInsensitive)
            != 0) {
            continue;
        }
        const QVariantMap properties = data.value(QStringLiteral("properties")).toMap();
        const double x1 = data.value(QStringLiteral("x")).toDouble();
        const double y1 = data.value(QStringLiteral("y")).toDouble();
        const bool hasEnd = properties.contains(QStringLiteral("x2"))
            && properties.contains(QStringLiteral("y2"));
        const double x2 = hasEnd ? properties.value(QStringLiteral("x2")).toDouble()
                                 : x1 + data.value(QStringLiteral("width")).toDouble();
        const double y2 = hasEnd ? properties.value(QStringLiteral("y2")).toDouble()
                                 : y1 + data.value(QStringLiteral("height")).toDouble();
        double thickness = 0.2;
        if (properties.contains(QStringLiteral("thickness")))
            thickness = properties.value(QStringLiteral("thickness")).toDouble();

        QJsonObject wall;
        wall.insert(QStringLiteral("id"), data.value(QStringLiteral("id")).toString());
        wall.insert(QStringLiteral("x1"), x1);
        wall.insert(QStringLiteral("y1"), y1);
        wall.insert(QStringLiteral("x2"), x2);
        wall.insert(QStringLiteral("y2"), y2);
        wall.insert(QStringLiteral("thickness"), thickness);
        walls.append(wall);
    }
    return walls;
}

QJsonArray FloorplanAdapter::itemsFromModel(const FloorPlanModel *model)
{
    QJsonArray items;
    if (!model)
        return items;
    const QStringList ids = model->getItemIds();
    for (const QString &id : ids) {
        const QVariantMap data = model->getItemData(id);
        const QString type = data.value(QStringLiteral("type")).toString().toLower();
        if (type == QLatin1String("room") || type == QLatin1String("wall"))
            continue;
        items.append(itemToApi(data));
    }
    return items;
}

QJsonObject FloorplanAdapter::itemToApi(const QVariantMap &item)
{
    const QString id = item.value(QStringLiteral("id")).toString();
    if (id.isEmpty())
        return QJsonObject();
    const QVariantMap properties = item.value(QStringLiteral("properties")).toMap();
    const QString name = propertyString(properties, { QStringLiteral("name"),
                                                      QStringLiteral("label") });
    const QString roomId = propertyString(properties, { QStringLiteral("roomId"),
                                                        QStringLiteral("room_id") });
    QString deviceId = item.value(QStringLiteral("linkedDeviceId")).toString().trimmed();
    if (deviceId.isEmpty()) {
        deviceId = propertyString(properties, { QStringLiteral("deviceId"),
                                                QStringLiteral("device_id") });
    }
    const QString icon = propertyString(properties, { QStringLiteral("icon") });

    QJsonObject result;
    result.insert(QStringLiteral("id"), id);
    result.insert(QStringLiteral("type"),
                  normalizedItemType(item.value(QStringLiteral("type")).toString()));
    result.insert(QStringLiteral("name"), name.isEmpty() ? id : name);
    result.insert(QStringLiteral("x"), item.value(QStringLiteral("x")).toDouble());
    result.insert(QStringLiteral("y"), item.value(QStringLiteral("y")).toDouble());
    result.insert(QStringLiteral("width"), item.value(QStringLiteral("width")).toDouble());
    result.insert(QStringLiteral("height"), item.value(QStringLiteral("height")).toDouble());
    result.insert(QStringLiteral("rotation"), item.value(QStringLiteral("rotation")).toDouble());
    if (!roomId.isEmpty())
        result.insert(QStringLiteral("roomId"), roomId);
    if (!deviceId.isEmpty())
        result.insert(QStringLiteral("deviceId"), deviceId);
    if (!icon.isEmpty())
        result.insert(QStringLiteral("icon"), icon);
    return result;
}

void FloorplanAdapter::onItemChanged(const QString &itemId)
{
    if (m_batchDepth > 0)
        return;
    ++m_revision;
    m_updatedAt = now();
    emit planChanged();
    publishPlanUpdated(itemId);
    if (!m_eventBus || itemId.isEmpty())
        return;
    const QVariantMap item = m_model->getItemData(itemId);
    const QJsonObject apiItem = itemToApi(item);
    if (!apiItem.isEmpty()) {
        QJsonObject data;
        data.insert(QStringLiteral("item"), apiItem);
        m_eventBus->publish(QStringLiteral("floorplan:") + m_floorId,
                            QStringLiteral("floorplan.item.changed"), data);
    }
}

void FloorplanAdapter::onItemRemoved(const QString &itemId)
{
    if (m_batchDepth > 0)
        return;
    ++m_revision;
    m_updatedAt = now();
    emit planChanged();
    publishPlanUpdated(itemId);
    if (!m_eventBus || itemId.isEmpty())
        return;
    QJsonObject data;
    data.insert(QStringLiteral("itemId"), itemId);
    m_eventBus->publish(QStringLiteral("floorplan:") + m_floorId,
                        QStringLiteral("floorplan.item.removed"), data);
}

void FloorplanAdapter::publishPlanUpdated(const QString &changedItemId)
{
    if (!m_eventBus)
        return;
    QJsonObject data;
    data.insert(QStringLiteral("floor"), m_floorId);
    data.insert(QStringLiteral("version"), version());
    if (!changedItemId.isEmpty())
        data.insert(QStringLiteral("changedItemId"), changedItemId);
    m_eventBus->publish(QStringLiteral("floorplan:") + m_floorId,
                        QStringLiteral("floorplan.updated"), data);
}
