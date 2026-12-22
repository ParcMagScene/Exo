#include "EventBus.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QtTest/QtTest>

// ═══════════════════════════════════════════════════════
//  test_api_eventbus — T-13 : bus d'événements interne.
//  Sujets, enveloppe, compteur seq global, tampon de reprise
//  de 5 minutes et éviction.
// ═══════════════════════════════════════════════════════

namespace {

QDateTime isoTime(const char *text)
{
    return QDateTime::fromString(QString::fromLatin1(text), Qt::ISODate).toUTC();
}

} // namespace

class TestApiEventBus : public QObject
{
    Q_OBJECT

private slots:
    void testEnvelopeAndSequence();
    void testInvalidEventsRejected();
    void testReplayOrder();
    void testFiveMinuteBuffer();
    void testMaxEventsEviction();
    void testJsonRoundTrip();
};

// Enveloppe, seq croissants, signal eventPublished.
void TestApiEventBus::testEnvelopeAndSequence()
{
    EventBus bus;
    QCOMPARE(bus.retentionMs(), EventBus::kDefaultRetentionMs);
    QCOMPARE(bus.retentionMs(), qint64(5 * 60 * 1000));
    QCOMPARE(bus.maxEvents(), EventBus::kDefaultMaxEvents);
    QCOMPARE(bus.lastSeq(), quint64(0));
    QVERIFY(bus.bufferedEvents().isEmpty());

    QDateTime now = isoTime("2026-12-21T08:00:00Z");
    bus.setClock([&now]() { return now; });
    QSignalSpy spy(&bus, &EventBus::eventPublished);

    const QJsonObject state{ { QStringLiteral("on"), true },
                             { QStringLiteral("level"), 40 },
                             { QStringLiteral("online"), true } };
    const EventBus::Event first =
        bus.publish(QStringLiteral("device:salon-lampe-01"),
                    QStringLiteral("state.changed"), state);
    now = now.addSecs(2);
    const EventBus::Event second =
        bus.publish(QStringLiteral("house"), QStringLiteral("device.updated"));

    QVERIFY(first.isValid());
    QVERIFY(second.isValid());
    QCOMPARE(first.seq, quint64(1));
    QCOMPARE(second.seq, quint64(2));
    QVERIFY(second.seq > first.seq);
    QCOMPARE(bus.lastSeq(), quint64(2));
    QCOMPARE(bus.bufferedCount(), 2);

    QCOMPARE(first.topic, QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(first.type, QStringLiteral("state.changed"));
    QCOMPARE(first.ts, isoTime("2026-12-21T08:00:00Z"));
    QCOMPARE(first.ts.timeSpec(), Qt::UTC);
    QCOMPARE(first.data.value(QStringLiteral("on")).toBool(), true);
    QCOMPARE(first.data.value(QStringLiteral("level")).toInt(), 40);
    QCOMPARE(second.topic, QStringLiteral("house"));
    QCOMPARE(second.type, QStringLiteral("device.updated"));
    QCOMPARE(second.ts, isoTime("2026-12-21T08:00:02Z"));
    QVERIFY(second.data.isEmpty());

    // Le signal porte l'événement publié.
    QCOMPARE(spy.count(), 2);
    const QList<QVariant> args = spy.takeFirst();
    QCOMPARE(args.size(), 1);
    const EventBus::Event emitted = qvariant_cast<EventBus::Event>(args.at(0));
    QCOMPARE(emitted.seq, first.seq);
    QCOMPARE(emitted.topic, first.topic);
    QCOMPARE(emitted.type, first.type);
    QCOMPARE(emitted.data, first.data);

    // Seq strictement croissants sur une série longue.
    quint64 previous = bus.lastSeq();
    for (int i = 0; i < 1000; ++i) {
        const EventBus::Event event =
            bus.publish(QStringLiteral("status"), QStringLiteral("status.changed"),
                        QJsonObject{ { QStringLiteral("ready"), true } });
        QVERIFY(event.isValid());
        QVERIFY(event.seq > previous);
        QCOMPARE(event.seq, previous + 1);
        previous = event.seq;
    }
    QCOMPARE(bus.lastSeq(), quint64(1002));
    QCOMPARE(bus.bufferedCount(), 1002);
    QCOMPARE(spy.count(), 1001);
}

// Sujet ou type invalide : refus sans consommer de seq.
void TestApiEventBus::testInvalidEventsRejected()
{
    EventBus bus;
    QSignalSpy spy(&bus, &EventBus::eventPublished);

    QVERIFY(EventBus::isValidTopic(QStringLiteral("house")));
    QVERIFY(EventBus::isValidTopic(QStringLiteral("device:salon-lampe-01")));
    QVERIFY(EventBus::isValidTopic(QStringLiteral("floorplan:0")));
    QVERIFY(EventBus::isValidTopic(QStringLiteral("assistant:conv_01")));
    QVERIFY(EventBus::isValidType(QStringLiteral("state.changed")));
    QVERIFY(EventBus::isValidType(QStringLiteral("resync.required")));

    QVERIFY(!EventBus::isValidTopic(QString()));
    QVERIFY(!EventBus::isValidTopic(QStringLiteral("house test")));
    QVERIFY(!EventBus::isValidTopic(QStringLiteral(" house")));
    QVERIFY(!EventBus::isValidTopic(QStringLiteral("house\n")));
    QVERIFY(!EventBus::isValidTopic(QString(EventBus::kMaxTopicLength + 1, QLatin1Char('a'))));
    QVERIFY(!EventBus::isValidType(QString()));
    QVERIFY(!EventBus::isValidType(QStringLiteral("state changed")));
    QVERIFY(!EventBus::isValidType(QStringLiteral("state.changed ")));
    QVERIFY(!EventBus::isValidType(QString(EventBus::kMaxTypeLength + 1, QLatin1Char('b'))));

    QVERIFY(!bus.publish(QString(), QStringLiteral("state.changed")).isValid());
    QVERIFY(!bus.publish(QStringLiteral("house"), QString()).isValid());
    QVERIFY(!bus.publish(QStringLiteral("house test"), QStringLiteral("state.changed")).isValid());
    QVERIFY(!bus.publish(QStringLiteral("house"), QStringLiteral("state changed")).isValid());
    QVERIFY(!bus
                 .publish(QString(EventBus::kMaxTopicLength + 1, QLatin1Char('a')),
                          QStringLiteral("state.changed"))
                 .isValid());
    QCOMPARE(bus.lastSeq(), quint64(0));
    QCOMPARE(bus.bufferedCount(), 0);
    QCOMPARE(spy.count(), 0);

    // Après un refus, le premier événement valide prend le seq 1.
    const EventBus::Event valid =
        bus.publish(QStringLiteral("house"), QStringLiteral("device.added"));
    QCOMPARE(valid.seq, quint64(1));
    QCOMPARE(bus.lastSeq(), quint64(1));
}

// Rejeu depuis un seq donné : ordre croissant, aucun doublon.
void TestApiEventBus::testReplayOrder()
{
    EventBus bus;
    QDateTime now = isoTime("2026-12-21T08:00:00Z");
    bus.setClock([&now]() { return now; });

    const QList<QString> topics = {
        QStringLiteral("house"),      QStringLiteral("device:salon-lampe-01"),
        QStringLiteral("status"),     QStringLiteral("device:salon-lampe-01"),
        QStringLiteral("ui.layout"),
    };
    QStringList expectedTypes;
    for (int i = 0; i < topics.size(); ++i) {
        const QString type = QStringLiteral("event.type%1").arg(i + 1);
        expectedTypes.append(type);
        const EventBus::Event event = bus.publish(
            topics.at(i), type, QJsonObject{ { QStringLiteral("index"), i } });
        QCOMPARE(event.seq, static_cast<quint64>(i + 1));
        now = now.addSecs(1);
    }

    // Depuis 0 : tout le tampon, dans l'ordre.
    EventBus::ReplayResult replay = bus.replaySince(0);
    QVERIFY(replay.complete);
    QCOMPARE(replay.oldestSeq, quint64(1));
    QCOMPARE(replay.lastSeq, quint64(5));
    QCOMPARE(replay.events.size(), 5);
    for (int i = 0; i < replay.events.size(); ++i) {
        const EventBus::Event &event = replay.events.at(i);
        QCOMPARE(event.seq, static_cast<quint64>(i + 1));
        QCOMPARE(event.topic, topics.at(i));
        QCOMPARE(event.type, expectedTypes.at(i));
        QCOMPARE(event.data.value(QStringLiteral("index")).toInt(), i);
        if (i > 0) {
            QVERIFY(event.seq > replay.events.at(i - 1).seq);
            QVERIFY(event.ts >= replay.events.at(i - 1).ts);
        }
    }

    // Depuis 2 : seuls les seq 3, 4 et 5.
    replay = bus.replaySince(2);
    QVERIFY(replay.complete);
    QCOMPARE(replay.events.size(), 3);
    QCOMPARE(replay.events.at(0).seq, quint64(3));
    QCOMPARE(replay.events.at(1).seq, quint64(4));
    QCOMPARE(replay.events.at(2).seq, quint64(5));

    // Depuis 4 : un seul événement.
    replay = bus.replaySince(4);
    QVERIFY(replay.complete);
    QCOMPARE(replay.events.size(), 1);
    QCOMPARE(replay.events.first().seq, quint64(5));

    // Depuis le dernier seq exact : rien à rejouer, reprise complète.
    replay = bus.replaySince(5);
    QVERIFY(replay.complete);
    QVERIFY(replay.events.isEmpty());
    // Depuis un seq futur (compteur réinitialisé ou incohérent) : trou.
    replay = bus.replaySince(99);
    QVERIFY(!replay.complete);
    QVERIFY(replay.events.isEmpty());
    QCOMPARE(replay.oldestSeq, quint64(1));
    QCOMPARE(replay.lastSeq, quint64(5));

    // Bus vide : une reprise depuis 0 est complète.
    EventBus emptyBus;
    replay = emptyBus.replaySince(0);
    QVERIFY(replay.complete);
    QVERIFY(replay.events.isEmpty());
    QCOMPARE(replay.oldestSeq, quint64(0));
    QCOMPARE(replay.lastSeq, quint64(0));
}

// Tampon de reprise de 5 minutes : limite exacte, expiration et trou.
void TestApiEventBus::testFiveMinuteBuffer()
{
    EventBus bus;
    QDateTime now = isoTime("2026-12-21T08:00:00Z");
    bus.setClock([&now]() { return now; });

    const EventBus::Event first =
        bus.publish(QStringLiteral("house"), QStringLiteral("device.updated"));
    const EventBus::Event second =
        bus.publish(QStringLiteral("house"), QStringLiteral("room.updated"));
    now = now.addSecs(4 * 60);
    const EventBus::Event third =
        bus.publish(QStringLiteral("status"), QStringLiteral("status.changed"));

    // À 5 minutes piles, les deux premiers événements sont encore gardés.
    now = isoTime("2026-12-21T08:05:00Z");
    EventBus::ReplayResult replay = bus.replaySince(0);
    QVERIFY(replay.complete);
    QCOMPARE(replay.events.size(), 3);
    QCOMPARE(replay.events.at(0).seq, first.seq);
    QCOMPARE(replay.events.at(1).seq, second.seq);
    QCOMPARE(replay.events.at(2).seq, third.seq);
    QCOMPARE(replay.oldestSeq, quint64(1));
    QCOMPARE(bus.bufferedCount(), 3);

    // Une seconde plus tard, les seq 1 et 2 sont hors du tampon.
    now = now.addSecs(1);
    QCOMPARE(bus.bufferedCount(), 1);
    QCOMPARE(bus.bufferedEvents().first().seq, third.seq);

    // Depuis 0 ou 1 : un événement manquant est perdu -> trou.
    replay = bus.replaySince(0);
    QVERIFY(!replay.complete);
    QCOMPARE(replay.oldestSeq, third.seq);
    QCOMPARE(replay.lastSeq, third.seq);
    QCOMPARE(replay.events.size(), 1);
    QCOMPARE(replay.events.first().seq, third.seq);

    replay = bus.replaySince(1);
    QVERIFY(!replay.complete);
    QCOMPARE(replay.events.size(), 1);
    QCOMPARE(replay.events.first().seq, third.seq);

    // Depuis 2 : le seul événement suivant (seq 3) est encore là -> complet.
    replay = bus.replaySince(2);
    QVERIFY(replay.complete);
    QCOMPARE(replay.events.size(), 1);
    QCOMPARE(replay.events.first().seq, third.seq);

    // Rétention plus courte : le dernier événement expire aussi.
    bus.setRetentionMs(60000);
    QCOMPARE(bus.retentionMs(), qint64(60000));
    QCOMPARE(bus.bufferedCount(), 0);
    replay = bus.replaySince(2);
    QVERIFY(!replay.complete);
    QVERIFY(replay.events.isEmpty());
    replay = bus.replaySince(3);
    QVERIFY(replay.complete);
    QVERIFY(replay.events.isEmpty());

    // Le compteur seq ne revient jamais en arrière.
    QCOMPARE(bus.lastSeq(), quint64(3));
    const EventBus::Event fourth =
        bus.publish(QStringLiteral("house"), QStringLiteral("device.added"));
    QCOMPARE(fourth.seq, quint64(4));
}

// Plafond d'événements : le tampon garde les plus récents.
void TestApiEventBus::testMaxEventsEviction()
{
    EventBus bus;
    QDateTime now = isoTime("2026-12-21T08:00:00Z");
    bus.setClock([&now]() { return now; });
    bus.setMaxEvents(3);
    QCOMPARE(bus.maxEvents(), 3);
    bus.setMaxEvents(0);
    QCOMPARE(bus.maxEvents(), 3);

    for (int i = 1; i <= 5; ++i) {
        const EventBus::Event event =
            bus.publish(QStringLiteral("house"), QStringLiteral("device.updated"),
                        QJsonObject{ { QStringLiteral("index"), i } });
        QCOMPARE(event.seq, static_cast<quint64>(i));
        now = now.addSecs(1);
    }
    QCOMPARE(bus.lastSeq(), quint64(5));
    QCOMPARE(bus.bufferedCount(), 3);
    const QList<EventBus::Event> buffered = bus.bufferedEvents();
    QCOMPARE(buffered.size(), 3);
    QCOMPARE(buffered.at(0).seq, quint64(3));
    QCOMPARE(buffered.at(1).seq, quint64(4));
    QCOMPARE(buffered.at(2).seq, quint64(5));

    EventBus::ReplayResult replay = bus.replaySince(0);
    QVERIFY(!replay.complete);
    QCOMPARE(replay.oldestSeq, quint64(3));
    QCOMPARE(replay.events.size(), 3);
    replay = bus.replaySince(1);
    QVERIFY(!replay.complete);
    QCOMPARE(replay.events.size(), 3);
    replay = bus.replaySince(2);
    QVERIFY(replay.complete);
    QCOMPARE(replay.events.size(), 3);
    replay = bus.replaySince(4);
    QVERIFY(replay.complete);
    QCOMPARE(replay.events.size(), 1);
    QCOMPARE(replay.events.first().seq, quint64(5));
}

// Enveloppe JSON : champs du contrat WebSocket et aller-retour.
void TestApiEventBus::testJsonRoundTrip()
{
    EventBus bus;
    const QDateTime fixed = isoTime("2026-12-21T08:00:02Z");
    bus.setClock([&fixed]() { return fixed; });

    const QJsonObject data{ { QStringLiteral("on"), true },
                            { QStringLiteral("level"), 40 },
                            { QStringLiteral("nested"),
                              QJsonObject{ { QStringLiteral("quality"),
                                             QStringLiteral("confirmed") } } } };
    const EventBus::Event event = bus.publish(
        QStringLiteral("device:salon-lampe-01"), QStringLiteral("state.changed"), data);
    QVERIFY(event.isValid());

    const QJsonObject json = event.toJson();
    QCOMPARE(json.size(), 5);
    QCOMPARE(json.keys(), QStringList({ QStringLiteral("data"), QStringLiteral("seq"),
                                        QStringLiteral("topic"), QStringLiteral("ts"),
                                        QStringLiteral("type") }));
    QCOMPARE(json.value(QStringLiteral("seq")).toInteger(), 1);
    QCOMPARE(json.value(QStringLiteral("ts")).toString(),
             QStringLiteral("2026-12-21T08:00:02Z"));
    QCOMPARE(json.value(QStringLiteral("topic")).toString(),
             QStringLiteral("device:salon-lampe-01"));
    QCOMPARE(json.value(QStringLiteral("type")).toString(), QStringLiteral("state.changed"));
    QCOMPARE(json.value(QStringLiteral("data")).toObject(), data);

    // Aller-retour par JSON texte.
    const QByteArray raw = QJsonDocument(json).toJson(QJsonDocument::Compact);
    const QJsonObject parsed = QJsonDocument::fromJson(raw).object();
    const EventBus::Event decoded = EventBus::Event::fromJson(parsed);
    QVERIFY(decoded.isValid());
    QCOMPARE(decoded.seq, event.seq);
    QCOMPARE(decoded.ts, event.ts);
    QCOMPARE(decoded.topic, event.topic);
    QCOMPARE(decoded.type, event.type);
    QCOMPARE(decoded.data, event.data);

    // Objets invalides.
    QVERIFY(!EventBus::Event::fromJson(QJsonObject()).isValid());
    QJsonObject missing = json;
    missing.remove(QStringLiteral("topic"));
    QVERIFY(!EventBus::Event::fromJson(missing).isValid());
    missing = json;
    missing.remove(QStringLiteral("ts"));
    QVERIFY(!EventBus::Event::fromJson(missing).isValid());
    missing = json;
    missing.insert(QStringLiteral("seq"), 0);
    QVERIFY(!EventBus::Event::fromJson(missing).isValid());
    missing = json;
    missing.insert(QStringLiteral("type"), QStringLiteral("type invalide"));
    QVERIFY(!EventBus::Event::fromJson(missing).isValid());
    missing = json;
    missing.insert(QStringLiteral("data"), QStringLiteral("pas un objet"));
    QVERIFY(!EventBus::Event::fromJson(missing).isValid());

    // Un événement sans data garde un objet data vide dans l'enveloppe.
    const EventBus::Event noData =
        bus.publish(QStringLiteral("status"), QStringLiteral("status.changed"));
    const QJsonObject noDataJson = noData.toJson();
    QVERIFY(noDataJson.value(QStringLiteral("data")).isObject());
    QVERIFY(noDataJson.value(QStringLiteral("data")).toObject().isEmpty());
}

QTEST_GUILESS_MAIN(TestApiEventBus)
#include "test_api_eventbus.moc"
