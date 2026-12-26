#include "app_core.h"
#include "app_settings.h"
#include "assistant_vm.h"
#include "device_vm.h"
#include "voice_vm.h"
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QtTest>

// A known clickable layer immediately below each overlay avoids relying on
// which HomePage control happens to be underneath at a given font size.
class ClickProbe : public QQuickItem {
public:
    explicit ClickProbe(QQuickItem *overlay) : QQuickItem(overlay->parentItem()) {
        setSize(overlay->size());
        setAcceptedMouseButtons(Qt::LeftButton);
    }
    int presses = 0;
    void mousePressEvent(QMouseEvent *event) override {
        ++presses;
        event->accept();
    }
};

class OverlayTest : public QObject {
    Q_OBJECT
    QQmlApplicationEngine engine;
    QQuickWindow *window = nullptr;
    AppCore *core = nullptr;
    QQuickItem *reminder = nullptr;
    qint64 id = 0;

    void checkBackground(QQuickItem *overlay) {
        QVERIFY(overlay->isVisible());
        ClickProbe probe(overlay);
        const QPoint point = overlay->mapToScene(QPointF(6, 6)).toPoint();
        probe.setZ(overlay->z() + 1);
        QTest::mouseClick(window, Qt::LeftButton, {}, point);
        QCOMPARE(probe.presses, 1);
        probe.setZ(overlay->z() - 1);
        QTest::mouseClick(window, Qt::LeftButton, {}, point);
        QCOMPARE(probe.presses, 1);
        QCOMPARE(core->activeOccurrenceId(), id);
    }
    void checkLongDialog(QSize size, int level) {
        auto *theme = window->property("theme").value<QObject *>();
        auto *voice = VoiceVM::instance();
        QVERIFY(theme);
        const auto restore = qScopeGuard([&, was = voice->enabled(), oldSize = window->size(),
                                          oldLevel = theme->property("scaleLevel")] {
            voice->setEnabled(was);
            window->resize(oldSize);
            theme->setProperty("scaleLevel", oldLevel);
        });
        voice->setEnabled(false);
        window->resize(size);
        theme->setProperty("scaleLevel", level);
        QQuickItem *dialog = nullptr;
        QTRY_VERIFY((dialog = visual(window->contentItem(), "listenDialog")));
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->isVisible());
        QTest::qWait(600); // 等页面切换动画结束，坐标才稳定
        auto *area = visual(dialog, "messageArea");
        auto *accept = button(dialog, "开启");
        auto *cancel = button(dialog, "取消");
        QVERIFY(area && accept && cancel);
        const auto shoot = [&](const char *part) {
            if (const auto shot = qEnvironmentVariable("YIBAN_TEST_SHOT"); !shot.isEmpty())
                window->grabWindow().save(shot.arg(QString("dialog-%1-%2").arg(level).arg(part)));
        };
        shoot("top");
        const QRectF screen(QPointF(0, 0), QSizeF(window->size()));
        const auto messageRect = area->mapRectToScene(area->boundingRect());
        for (auto *item : { accept, cancel }) {
            const auto rect = item->mapRectToScene(item->boundingRect());
            QVERIFY2(screen.contains(rect) && !rect.intersects(messageRect),
                     qPrintable(QString("按钮 %1..%2，说明 %3..%4，屏幕高 %5")
                                    .arg(rect.top()).arg(rect.bottom())
                                    .arg(messageRect.top()).arg(messageRect.bottom()).arg(screen.height())));
        }
        const qreal hidden = area->property("contentHeight").toReal() - area->height();
        if (level == 2) {
            QVERIFY(hidden > 1);
            QVERIFY(area->height() > 60);        // 至少看得见两行
        }
        for (int i = 0; i < 40 && hidden > 1 && !area->property("atYEnd").toBool(); ++i) {
            const QPoint from = messageRect.center().toPoint();
            QTest::mousePress(window, Qt::LeftButton, {}, from);
            for (int step = 1; step <= 6; ++step)
                QTest::mouseMove(window, from - QPoint(0, step * 10), 10);
            QTest::mouseRelease(window, Qt::LeftButton, {}, from - QPoint(0, 60));
            QTest::qWait(80);
        }
        if (hidden > 1)
            QTRY_VERIFY(area->property("atYEnd").toBool());
        shoot("end");
        click(accept);
        QTRY_VERIFY(!dialog->isVisible());
        QVERIFY(voice->enabled());
    }
    static QQuickItem *button(QQuickItem *screen, const QString &label) {
        for (auto *item : screen->findChildren<QQuickItem *>())
            if (item->metaObject()->indexOfSignal("clicked()") >= 0
                && item->property("text").toString() == label)
                return item;
        return nullptr;
    }
    // Repeater 的行不在 QObject 父子树里，findChild 找不到，按可视树找。
    static QQuickItem *visual(QQuickItem *root, const QString &name) {
        if (root->objectName() == name)
            return root;
        for (auto *child : root->childItems())
            if (auto *hit = visual(child, name))
                return hit;
        return nullptr;
    }
    void click(QQuickItem *item) {
        QTest::mouseClick(window, Qt::LeftButton, {},
                          item->mapToScene(item->boundingRect().center()).toPoint());
    }

private slots:
    void initTestCase() {
        AppSettings::instance()->setVoiceEnabled(false);
        core = AppCore::instance();
        const auto due = QDateTime(QDate(2026, 11, 20), QTime(8, 0));
        core->setClockForTests(due.addSecs(-60).toMSecsSinceEpoch());
        core->tickForTests();
        core->setAutoReminders(true);
        QVariantMap rule{{"kind", "daily"}, {"times", QStringList{"08:00"}}};
        QVERIFY(core->createPlan({{"title", "晨起喝水"}, {"rule", rule}}) > 0);

        engine.loadFromModule("SmartGlasses", "Main");
        QVERIFY(!engine.rootObjects().isEmpty());
        window = qobject_cast<QQuickWindow *>(engine.rootObjects().first());
        QVERIFY(window);
        QVERIFY(QTest::qWaitForWindowExposed(window));
        reminder = window->findChild<QQuickItem *>("reminderScreen");
        QVERIFY(reminder);
        core->setClockForTests(due.toMSecsSinceEpoch());
        core->tickForTests();
        id = core->activeOccurrenceId();
        QVERIFY(id > 0);
        QTRY_VERIFY(reminder->isVisible());
    }
    void reminderBackground() {
        checkBackground(reminder);
    }
    void returnToReminder_data() {
        QTest::addColumn<QString>("screen");
        QTest::addColumn<QString>("cancel");
        QTest::newRow("call") << QString("callScreen") << QString("取消呼救");
        QTest::newRow("crisis") << QString("crisisConfirm") << QString("不用，我没事");
    }
    void returnToReminder() {
        QFETCH(QString, screen);
        QFETCH(QString, cancel);
        auto *overlay = window->findChild<QQuickItem *>(screen);
        QVERIFY(overlay);
        auto *snooze = button(reminder, "稍后 10 分钟再提醒");
        QVERIFY(snooze);
        QTRY_VERIFY(snooze->isEnabled());
        if (screen == "callScreen") {
            QVERIFY(QMetaObject::invokeMethod(overlay, "start"));
        } else {
            auto *assistant = engine.singletonInstance<AssistantVM *>("SmartGlasses", "AssistantVM");
            QVERIFY(assistant);
            assistant->ask("摔倒了，起不来");
        }
        QTRY_VERIFY(overlay->isVisible());
        auto *dismiss = button(overlay, cancel);
        QVERIFY(dismiss);
        QTRY_VERIFY(dismiss->isVisible() && dismiss->width() > 0);
        checkBackground(overlay);
        click(dismiss);
        QTRY_VERIFY(!overlay->isVisible() && reminder->isVisible());
        QVERIFY(!snooze->isEnabled());
        QTest::qWait(600);
        QVERIFY(!snooze->isEnabled());
        click(snooze);
        QCOMPARE(core->activeOccurrenceId(), id);
        QTRY_VERIFY_WITH_TIMEOUT(snooze->isEnabled(), 2000);
    }
    void snoozeAfterUnlock() {
        auto *snooze = button(reminder, "稍后 10 分钟再提醒");
        QVERIFY(snooze);
        click(snooze);
        QTRY_COMPARE(core->activeOccurrenceId(), 0);
        QVERIFY(!reminder->isVisible());
    }
    // 提醒页"已完成"一行：有看得见的"管理"按钮；点"撤销"不弹全屏提醒。
    void doneRowManageAndUndo() {
        QVERIFY(core->confirm(id));
        QVERIFY(QMetaObject::invokeMethod(window, "navigate", Q_ARG(QVariant, QString("reminders"))));
        QQuickItem *manage = nullptr;
        QTRY_VERIFY((manage = visual(window->contentItem(), "doneManage")) && manage->isVisible());
        auto *sheet = window->findChild<QQuickItem *>("manageSheet");
        auto *undo = visual(window->contentItem(), "doneUndo");
        QVERIFY(sheet && undo);
        QTest::qWait(500); // 等页面切换动画结束，坐标才稳定
        // 三档字号下两个按钮都不重叠、不出屏
        auto *theme = window->property("theme").value<QObject *>();
        QVERIFY(theme);
        const QVariant level = theme->property("scaleLevel");
        for (int i = 2; i >= 0; --i) {
            theme->setProperty("scaleLevel", i);
            QTest::qWait(100);
            const auto m = manage->mapRectToScene(manage->boundingRect());
            const auto u = undo->mapRectToScene(undo->boundingRect());
            QVERIFY(m.left() > 0 && m.right() <= u.left() && u.right() <= window->width());
            if (const auto shot = qEnvironmentVariable("YIBAN_TEST_SHOT"); !shot.isEmpty())
                window->grabWindow().save(shot.arg(i));
        }
        theme->setProperty("scaleLevel", level);
        QTest::qWait(100);
        click(manage);
        QTRY_VERIFY(sheet->isVisible());
        QVERIFY(QMetaObject::invokeMethod(sheet, "close"));
        QTRY_VERIFY(!sheet->isVisible());
        click(undo);
        QTRY_VERIFY(!visual(window->contentItem(), "doneUndo"));
        QTest::qWait(300);
        QCOMPARE(core->activeOccurrenceId(), 0);
        QVERIFY(!reminder->isVisible());
    }
    void sosInterruptsConfirmation_data() {
        QTest::addColumn<bool>("voice");
        QTest::newRow("voice") << true;
        QTest::newRow("button") << false;
    }
    void sosInterruptsConfirmation() {
        QFETCH(bool, voice);
        core->setProfile("王奶奶", "小王", "13800000000");
        auto *assistant = engine.singletonInstance<AssistantVM *>("SmartGlasses", "AssistantVM");
        auto *call = window->findChild<QQuickItem *>("callScreen");
        QVERIFY(assistant && call);
        const int cups = core->waterCups();
        assistant->ask("我喝了杯水");
        QVERIFY(assistant->confirmPending());
        QSignalSpy cancelled(assistant, &AssistantVM::planCancelled);
        if (voice)
            emit VoiceVM::instance()->sosWordHeard("救命救命");
        else
            QVERIFY(QMetaObject::invokeMethod(window, "startSos"));
        QTRY_VERIFY(call->isVisible());
        QVERIFY(QMetaObject::invokeMethod(call, "cancel"));
        const bool pending = assistant->confirmPending();
        assistant->confirmPlan();
        QVERIFY(!pending);
        QCOMPARE(core->waterCups(), cups);
        QVERIFY(cancelled.isEmpty());
    }

    void failedSosCanRetry() {
        // Desktop platform stubs refuse both channels. Never exercise the emergency dialer.
        core->setProfile("王奶奶", "小王", "13800000000");
        auto *call = window->findChild<QQuickItem *>("callScreen");
        auto *device = engine.singletonInstance<DeviceVM *>("SmartGlasses", "DeviceVM");
        QVERIFY(call && device);
        QSignalSpy status(device, &DeviceVM::sosAttemptResult);
        QSignalSpy notices(device, &DeviceVM::toast);
        emit VoiceVM::instance()->sosWordHeard("救命救命");
        QTRY_VERIFY(call->isVisible());
        QVERIFY(!call->property("emergency").toBool());
        call->setProperty("secondsLeft", 1);
        QTRY_COMPARE_WITH_TIMEOUT(status.size(), 1, 3000);
        QVERIFY(!status.first().first().toBool());
        QVERIFY(!call->property("requestStarted").toBool());
        QVERIFY(call->property("resultText").toString().contains("未能发起"));
        for (const auto &notice : notices)
            QVERIFY(!notice.first().toString().contains("已通知"));
        QVERIFY(QMetaObject::invokeMethod(call, "finish"));
        emit VoiceVM::instance()->sosWordHeard("救命救命");
        QTRY_VERIFY(call->isVisible());
        QVERIFY(call->property("resultText").toString().isEmpty());
        QVERIFY(QMetaObject::invokeMethod(call, "cancel"));
    }

    // 喊"救命救命"：危机问句还在时也要看得见倒计时、能取消；没联系人时走 120。
    void voiceSos_data() {
        QTest::addColumn<QString>("phone");
        QTest::addColumn<bool>("askedFirst");
        QTest::newRow("contact") << QString("13800000000") << false;
        QTest::newRow("contact, crisis asked") << QString("13800000000") << true;
        QTest::newRow("no contact") << QString() << false;
        QTest::newRow("no contact, crisis asked") << QString() << true;
    }
    // 开麦克风的说明很长：小屏大字号下说明可以滑到底，两个按钮一直在屏幕里、点得到。
    void longDialogScrolls() {
        if (core->activeOccurrenceId() > 0)      // 单独跑这一条时，提醒页还盖在上面
            QVERIFY(core->confirm(core->activeOccurrenceId()));
        QTRY_VERIFY(!reminder->isVisible());
        QTest::qWait(450);                       // 等过 navigate() 的连点保护
        QVERIFY(QMetaObject::invokeMethod(window, "navigate", Q_ARG(QVariant, QString("settings"))));
        checkLongDialog(QSize(360, 640), 2);
        if (!QTest::currentTestFailed())
            checkLongDialog(QSize(412, 915), 1);
    }
    // 连续对话的接线：哪些话念完接着听、什么时候算聊完。桌面没有识别引擎，
    // 看答满轮数那句会不会带上"想接着聊"来判断是不是还在聊。
    void chatWiring() {
        auto *assistant = engine.singletonInstance<AssistantVM *>("SmartGlasses", "AssistantVM");
        auto *voice = VoiceVM::instance();
        const bool wasEnabled = voice->enabled();
        const auto restore = qScopeGuard([&] { voice->setEnabled(wasEnabled); });
        voice->setEnabled(true);
        QSignalSpy spoken(voice, &VoiceVM::speechRequested);
        const auto last = [&](int column) { return spoken.last().at(column).toString(); };
        const auto chat = [&](int turns) {
            voice->handleWakeWord("小伴小伴");
            for (int i = 0; i < turns; ++i)
                emit assistant->replyReady("问", "答");
        };
        const QString hint = "想接着聊";

        chat(VoiceVM::kMaxChatTurns);
        QCOMPARE(last(1), QString("assistant-chat"));
        QVERIFY(last(0).contains(hint));

        chat(VoiceVM::kMaxChatTurns - 1);
        assistant->ask("不聊了");                 // chatEnded 要接到 VoiceVM
        QVERIFY(!last(0).contains(hint));

        chat(VoiceVM::kMaxChatTurns - 1);
        emit core->reminderDue({});               // 到点了，不管提醒页念不念都算聊完
        emit assistant->replyReady("问", "答");
        QVERIFY(!last(0).contains(hint));

        emit assistant->planConfirmed("记下了");
        QCOMPARE(last(1), QString("manual-chat"));
        emit assistant->planCancelled("那就不记了");
        QCOMPARE(last(1), QString("manual-chat"));
        emit assistant->planProposed("对吗？");
        QCOMPARE(last(1), QString("manual-ask"));
    }
    void voiceSos() {
        QFETCH(QString, phone);
        QFETCH(bool, askedFirst);
        core->setProfile("王奶奶", "小王", phone);
        auto *assistant = engine.singletonInstance<AssistantVM *>("SmartGlasses", "AssistantVM");
        auto *call = window->findChild<QQuickItem *>("callScreen");
        auto *crisis = window->findChild<QQuickItem *>("crisisConfirm");
        QVERIFY(assistant && call && crisis);
        if (askedFirst) {
            assistant->ask("摔倒了，起不来");
            QTRY_VERIFY(crisis->isVisible());
        }
        QSignalSpy spoken(VoiceVM::instance(), &VoiceVM::speechRequested);
        emit VoiceVM::instance()->sosWordHeard("救命救命");
        QTRY_VERIFY(call->isVisible());
        QCOMPARE(call->property("emergency").toBool(), phone.isEmpty());
        QVERIFY(!spoken.isEmpty());
        QCOMPARE(spoken.last().at(0).toString().contains("120"), phone.isEmpty());
        QVERIFY(!crisis->isVisible());
        QVERIFY(!assistant->crisisPending());
        auto *cancel = button(call, "取消呼救");
        QVERIFY(cancel);
        QTRY_VERIFY(cancel->isVisible() && cancel->width() > 0);
        QTest::qWait(450); // 上一行刚点过同一个按钮，等过 AppButton 的 400ms 去抖
        click(cancel);
        QTRY_VERIFY(!call->isVisible());
        QVERIFY(!crisis->isVisible());
    }
};

int main(int argc, char **argv)
{
    QTemporaryDir dir;
    if (!dir.isValid()) return 1;
    qputenv("YIBAN_APP_DB", dir.filePath("overlay.sqlite").toUtf8());
    QGuiApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName("OverlayTest");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, dir.path());
    OverlayTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "tst_overlay.moc"
