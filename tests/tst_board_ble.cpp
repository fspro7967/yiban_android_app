#include "app_core.h"
#include "ble_link.h"
#include "board_vm.h"
#include "platform.h"
#include <QtTest>

// Use the real BoardVM routing and state machine without a Bluetooth adapter.
void Platform::startConnectionService() {}
void Platform::stopConnectionService() {}
static QJsonObject display;
BleLink::BleLink(QObject *parent) : DeviceLink(parent) {}
bool BleLink::isUp() const { return m_state == "ready"; }
bool BleLink::send(const QString &topic, const QJsonObject &payload) {
    if (topic == "home/reminder/Fake")
        display = payload;
    return true;
}
QVariantList BleLink::devices() const { return {}; }
QString BleLink::deviceName() const { return "Fake"; }
bool BleLink::bound() const { return true; }
QString BleLink::detail() const { return {}; }
int BleLink::sentCount() const { return 0; }
int BleLink::receivedCount() const { return 0; }
void BleLink::startScan() {}
void BleLink::stopScan() {}
void BleLink::connectDevice(const QString &) {}
void BleLink::forget() {}
void BleLink::resume() { m_state = "ready"; emit stateChanged(); }

class BoardBle : public QObject {
    Q_OBJECT
private slots:
    void filterAcks() {
        auto *core = AppCore::instance();
        core->resetStorage();
        auto tick = [core](int hour) {
            core->setClockForTests(QDateTime(QDate(2026,11,20), QTime(hour,0)).toMSecsSinceEpoch());
            core->tickForTests();
        };
        tick(7);
        core->setAutoReminders(true);
        auto *link = BoardVM::instance()->link();
        auto ack = [link](qint64 id, QString device = "Fake", QString action = "confirm") {
            emit link->received("home/ack/" + device, {{"occurrence_id", id}, {"action", action}});
        };
        QVariantMap rule{{"kind","daily"},{"times",QStringList{"08:00"}}};
        for (auto title : {"A","B"})
            QVERIFY(core->createPlan({{"title",QString(title)},{"rule",rule}}) > 0);
        tick(8);
        auto a = core->activeOccurrenceId();
        QVERIFY(a > 0);
        QCOMPARE(display.value("occurrence_id").toInteger(), a);
        qint64 b = 0;
        for (const auto &entry : core->occurrencesToday()) {
            const auto id = entry.toMap().value("occurrenceId").toLongLong();
            if (id != a) b = id;
        }
        QVERIFY(b > 0);
        ack(b);
        ack(a, "Other");
        QCOMPARE(core->activeOccurrenceId(), a);
        ack(a);
        QCOMPARE(core->activeOccurrenceId(), b);
        QCOMPARE(display.value("occurrence_id").toInteger(-1), 0);
        ack(b);
        QCOMPARE(core->activeOccurrenceId(), b);
        QTRY_COMPARE_WITH_TIMEOUT(display.value("occurrence_id").toInteger(), b, 4000);
        ack(b, "Fake", "snooze");
        QCOMPARE(core->activeOccurrenceId(), 0);
        QTest::qWait(3100);
        QCOMPARE(display.value("state").toString(), "snoozed");
        ack(b);
        for (const auto &entry : core->occurrencesToday())
            if (entry.toMap().value("occurrenceId").toLongLong() == b)
                QCOMPARE(entry.toMap().value("state").toString(), "snoozed");
    }
};
QTEST_GUILESS_MAIN(BoardBle)
#include "tst_board_ble.moc"
