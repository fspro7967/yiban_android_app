#include "app_core.h"
#include "board_vm.h"
#include "reminder_vm.h"
#include "wifi_link.h"
#include <QtTest>
#include <QNetworkAccessManager>
#include <QNetworkReply>

class BoardFlow : public QObject {
    Q_OBJECT
    AppCore *core = AppCore::instance();
    ReminderVM phone;
    BoardVM *board = BoardVM::instance();
    WifiLink *wifi = qobject_cast<WifiLink *>(board->link());
    QNetworkAccessManager net;
    QJsonObject result;

    void tick(int hour, int minute = 0, int day = 20) {
        core->setClockForTests(QDateTime(QDate(2026,11,day), QTime(hour,minute)).toMSecsSinceEpoch());
        core->tickForTests();
    }
    qint64 plan(QString title, QString time) {
        QVariantMap rule{{"kind","daily"},{"times",QStringList{time}}};
        const auto pid = core->createPlan({{"title",title},{"rule",rule},
                                           {"windowMin",60},{"escalateAfterMin",15}});
        for (const auto &row : core->occurrencesToday())
            if (row.toMap().value("planId").toLongLong() == pid)
                return row.toMap().value("occurrenceId").toLongLong();
        return 0;
    }
    QVariantMap row(qint64 id) {
        for (const auto &entry : core->occurrencesToday())
            if (entry.toMap().value("occurrenceId").toLongLong() == id) return entry.toMap();
        return {};
    }
    int request(QJsonObject ack = {}, bool panel = false) {
        QTest::qWait(60);
        QNetworkRequest req(QUrl(QString("http://127.0.0.1:%1/home/%2")
            .arg(wifi->testPort()).arg(ack.isEmpty() ? "display" : "ack")));
        req.setRawHeader("X-Board-Key", BOARD_PAIR_KEY);
        if (panel) req.setRawHeader("X-Board-Role", "panel");
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        req.setTransferTimeout(2000);
        auto *reply = ack.isEmpty() ? net.get(req) : net.post(req, QJsonDocument(ack).toJson());
        QEventLoop wait;
        connect(reply, &QNetworkReply::finished, &wait, &QEventLoop::quit);
        wait.exec();
        result = QJsonDocument::fromJson(reply->readAll()).object();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        reply->deleteLater();
        return status;
    }
    QJsonObject press(QString action = "confirm") const {
        return {{"occurrence_id",result.value("occurrence_id")},
                {"revision",result.value("revision")},{"action",action}};
    }
    void aligned(qint64 id) {
        QVERIFY(id > 0);
        QCOMPARE(phone.activeOccurrenceId(), id);
        QCOMPARE(phone.current().value("occurrenceId").toLongLong(), id);
        QCOMPARE(request(), 200);
        QCOMPARE(result.value("occurrence_id").toInteger(-1), id);
    }
    void locked(QString color) {
        QCOMPARE(request(), 200);
        QCOMPARE(result.value("occurrence_id").toInteger(-1), 0);
        QCOMPARE(result.value("color").toString(), color);
    }
private slots:
    void init() {
        net.setProxy(QNetworkProxy::NoProxy);
        board->forget();
        core->resetStorage();
        tick(7);
        core->setAutoReminders(true);
        board->startScan();
        QCOMPARE(request(), 200);
    }
    void simultaneousEscalation_data() {
        QTest::addColumn<int>("count");
        QTest::newRow("two") << 2;
        QTest::newRow("three") << 3;
    }
    void simultaneousEscalation() {
        QFETCH(int, count);
        QList<qint64> ids;
        for (int i = 0; i < count; ++i)
            ids.append(plan(QString::number(i + 1), "08:00"));
        tick(8);
        aligned(ids.first());
        QSignalSpy changes(&phone, &ReminderVM::activeOccurrenceChanged);
        tick(8,15);
        QCOMPARE(changes.size(), 0);
        aligned(ids.first());
        for (auto id : ids)
            QCOMPARE(row(id).value("state").toString(), "escalated");
    }
    void switchGuard_data() {
        QTest::addColumn<QString>("source");
        QTest::newRow("board") << QString("board");
        QTest::newRow("phone") << QString("phone");
        QTest::newRow("snooze") << QString("snooze");
    }
    void switchGuard() {
        QFETCH(QString, source);
        auto a = plan("A","08:00"), b = plan("B","08:00");
        tick(8);
        aligned(a);
        QVERIFY(!phone.actionsLocked());
        QElapsedTimer guard;
        guard.start();
        if (source == "board")
            QCOMPARE(request(press()), 200);
        else if (source == "snooze")
            phone.snoozeActive(a);
        else
            phone.confirmActive(a);
        QCOMPARE(phone.activeOccurrenceId(), b);
        for (int delay : {250, 350, 900}) {
            QTest::qWait(delay);
            QVERIFY(phone.actionsLocked());
            phone.confirmActive(b);
            phone.snoozeActive(b);
            QCOMPARE(row(b).value("state").toString(), "notified");
        }
        QTRY_VERIFY_WITH_TIMEOUT(!phone.actionsLocked(), 1200);
        QVERIFY(guard.elapsed() >= 2000);
        phone.confirmActive(b);
        QCOMPARE(row(b).value("state").toString(), "confirmed");
    }
    void returningFromCall() {
        auto a = plan("A","08:00"), b = plan("B","08:00");
        tick(8);
        phone.guardReminderActions();
        QTest::qWait(600);
        phone.snoozeActive(a);
        QCOMPARE(phone.activeOccurrenceId(), a);
        QVERIFY(core->confirm(a)); // another device acts during the call
        QTRY_VERIFY_WITH_TIMEOUT(!phone.actionsLocked(), 2600);
        QCOMPARE(phone.activeOccurrenceId(), b);
        phone.guardReminderActions();
        phone.confirmActive(b);
        QCOMPARE(phone.activeOccurrenceId(), b);
        QVERIFY(phone.actionsLocked());
    }
    void reminderClockRollback() {
        QCOMPARE(request({}, true), 200);
        tick(6); // init set the reminder clock to 07:00
        auto a = plan("A","06:01");
        tick(6,1);
        QCOMPARE(request({}, true), 200);
        QCOMPARE(result.value("occurrence_id").toInteger(), a);
        aligned(a);
        QVERIFY(wifi->panelUp() && wifi->isUp());
        QCOMPARE(request(press()), 200);
        QCOMPARE(row(a).value("state").toString(), "confirmed");
    }
    void returningSnoozeCannotStealFocus() {
        auto b = plan("B","07:58"), a = plan("A","08:07");
        tick(7,58);
        QVERIFY(core->snooze(b));
        tick(8,7);
        QTest::qWait(3100);
        aligned(a);
        auto ack = press();
        tick(8,8);
        aligned(a);
        QCOMPARE(request(ack), 200);
        QCOMPARE(row(a).value("state").toString(), "confirmed");
        QCOMPARE(row(b).value("state").toString(), "notified");
    }
    void oldEscalationYields() {
        auto a = plan("A","08:00"), b = plan("B","12:00");
        tick(8);
        tick(8,15);
        aligned(a);
        tick(12);
        locked("off");
        QTest::qWait(3100);
        aligned(b);
        QCOMPARE(request(press()), 200);
        QCOMPARE(row(a).value("state").toString(), "escalated");
        QCOMPARE(phone.activeOccurrenceId(), 0);
    }
    void snoozedIsDisplayOnly() {
        auto b = plan("B","08:00"), a = plan("A","08:01");
        tick(8);
        QVERIFY(core->snooze(b));
        tick(8,1);
        QTest::qWait(3100);
        aligned(a);
        auto ack = press();
        QCOMPARE(request(ack), 200);
        locked("green");
        QCOMPARE(request(ack), 409);
        QTest::qWait(3100);
        locked("yellow");
        QCOMPARE(result.value("mode").toString(), "breath");
        QCOMPARE(request(press()), 409);
        QCOMPARE(row(b).value("state").toString(), "snoozed");
    }
    void simultaneous() {
        auto a = plan("A","08:00"), b = plan("B","08:00");
        tick(8);
        aligned(qMin(a,b));
        QCOMPARE(request(press()), 200);
        locked("green");
        QCOMPARE(phone.activeOccurrenceId(), qMax(a,b));
        QTest::qWait(3100);
        aligned(qMax(a,b));
    }
    void phoneConfirmation() {
        auto a = plan("A","08:00");
        tick(8);
        aligned(a);
        auto ack = press();
        phone.confirm(a);
        locked("green");
        QCOMPARE(request(ack), 409);
    }
    void invalidated_data() {
        QTest::addColumn<int>("reason");
        QTest::newRow("pause") << 0;
        QTest::newRow("delete") << 1;
        QTest::newRow("midnight") << 2;
    }
    void invalidated() {
        QFETCH(int, reason);
        auto a = plan("A","08:00");
        tick(8);
        aligned(a);
        auto ack = press();
        if (!reason) QVERIFY(core->pauseForMinutes(30));
        else if (reason == 1) QVERIFY(core->deletePlan(row(a).value("planId").toLongLong()));
        else tick(0,0,21);
        QCOMPARE(phone.activeOccurrenceId(), 0);
        locked("off");
        QCOMPARE(request(ack), 409);
    }
    void reconnect() {
        auto a = plan("A","08:00"), b = plan("B","08:02");
        tick(8);
        aligned(a);
        auto old = press();
        board->forget();
        phone.confirm(a);
        tick(8,2);
        board->startScan();
        aligned(b);
        QCOMPARE(request(old), 409);
    }
    void switchingDataDomainInvalidatesAck() {
        auto a = plan("A","08:00");
        tick(8);
        aligned(a);
        auto old = press();
        QSignalSpy changes(&phone, &ReminderVM::activeOccurrenceChanged);
        core->setDemoMode(true);
        core->setDemoMode(false);
        QVERIFY(!changes.isEmpty());
        QCOMPARE(changes.first().first().toLongLong(), 0);
        QCOMPARE(request(old), 409);
        QCOMPARE(row(a).value("state").toString(), "notified");
    }
    void snoozeLimit() {
        auto a = plan("A","08:00");
        tick(8);
        board->forget();
        for (int i = 1; i <= 3; ++i) {
            QVERIFY(core->snooze(a));
            tick(8,10*i);
        }
        board->startScan();
        aligned(a);
        QCOMPARE(request(press("snooze")), 422);
        QCOMPARE(result.value("error").toString(), "snooze_limit");
        QCOMPARE(row(a).value("snoozeCount").toInt(), 3);
        aligned(a);
    }
};
QTEST_GUILESS_MAIN(BoardFlow)
#include "tst_board_flow.moc"
