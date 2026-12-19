#include "board_vm.h"

#include "app_core.h"
#include "ble_link.h"
#ifdef YIBAN_WIFI_BOARD
#include "wifi_link.h"
#endif
#include "facade_errors.h"
#include "platform.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlEngine>
#include <QTimer>

namespace {

// 灯色映射（B1-6 的 lightColorFor 还没合入，先按 R4-4 语义固定一版，
// 等 B1 的接口进来后改成调 B1 的纯函数，两边语义才不会分叉）。
QString lightColorFor(const QString &state)
{
    if (state == QLatin1String("cleared"))
        return QStringLiteral("off");
    if (state == QLatin1String("confirmed"))
        return QStringLiteral("green");
    if (state == QLatin1String("escalated") || state == QLatin1String("missed"))
        return QStringLiteral("red");
    if (state == QLatin1String("snoozed"))
        return QStringLiteral("breath");
    return QStringLiteral("yellow"); // pending：待确认
}

} // namespace

BoardVM *BoardVM::instance()
{
    static BoardVM *vm = new BoardVM(QCoreApplication::instance());
    return vm;
}

BoardVM *BoardVM::create(QQmlEngine *, QJSEngine *)
{
    BoardVM *vm = instance();
    // 对象挂在 QCoreApplication 下，不能让 QML 引擎在退出时再删一次。
    QQmlEngine::setObjectOwnership(vm, QQmlEngine::CppOwnership);
    return vm;
}

BoardVM::BoardVM(QObject *parent)
    : QObject(parent)
    , m_link(new BoardTransport(this))
{
#ifndef YIBAN_WIFI_BOARD
    connect(m_link, &BleLink::scanningChanged, this, &BoardVM::scanningChanged);
    connect(m_link, &BleLink::devicesChanged, this, &BoardVM::devicesChanged);
    connect(m_link, &BleLink::notice, this, &BoardVM::toast);
    connect(m_link, &BleLink::rejected, this, [this](const QString &code) {
        emit commandRejected(code, facadeErrorText(code));
    });

#endif
    m_transition.setSingleShot(true);
    m_transition.setTimerType(Qt::PreciseTimer);
    connect(&m_transition, &QTimer::timeout, this, &BoardVM::pushCurrentReminders);
#ifdef YIBAN_WIFI_BOARD
    connect(m_link, &WifiLink::radarExpired, this, [this] {
        m_presence.clear();
        emit presenceChanged();
    });
    m_link->handleAck = [this](const QJsonObject &p) {
        return handleAck(QStringLiteral("home/ack/S3"), p);
    };
#endif
    connect(m_link, &BoardTransport::detailChanged, this, &BoardVM::detailChanged);
    connect(m_link, &BoardTransport::countersChanged, this, &BoardVM::countersChanged);
    connect(m_link, &BoardTransport::stateChanged, this, [this]() {
        // 连上 / 断开各记一条操作日志；中间状态（正在连接、自动重连的每次尝试）不记。
        const bool nowReady = m_link->isUp();
        if (nowReady != m_wasReady) {
            if (nowReady) {
                m_readyName = m_link->deviceName();
#ifndef YIBAN_WIFI_BOARD
                Platform::startConnectionService();
#endif
                // 重连后只推当前状态，不补发历史提醒（B2-5 验收）。
                pushCurrentReminders();
            } else {
                m_activeId = 0;
                m_presence.clear();
                emit presenceChanged();
#ifndef YIBAN_WIFI_BOARD
                Platform::stopConnectionService();
#endif
            }
            AppCore::instance()->logOperation(
                QStringLiteral("管理"),
                (nowReady ? QStringLiteral("外设板已连接：%1")
                          : QStringLiteral("外设板连接断开：%1")).arg(m_readyName));
            m_wasReady = nowReady;
        }
        emit linkChanged();
    });

    connect(m_link, &DeviceLink::received, this,
            [this](const QString &topic, const QJsonObject &payload) {
        m_lastMessage = QString::fromUtf8(DeviceLink::encodeLine(topic, payload)).trimmed();
        m_lastMessageTs = QDateTime::currentMSecsSinceEpoch();
        emit messageReceived();
        if (topic == QLatin1String(BoardLinkProtocol::kPresenceTopic)) {
            m_presence = payload.toVariantMap();
            emit presenceChanged();
            return;
        }
#ifndef YIBAN_WIFI_BOARD
        if (topic.startsWith(QLatin1String(BoardLinkProtocol::kAckTopicPrefix))) {
            handleAck(topic, payload);
            return;
        }
#endif
        if (topic == QLatin1String(BoardLinkProtocol::kAlarmTopic)) {
            // 按板子呼救键：发信号让 DeviceVM 走和手动 SOS 完全一样的路径。
            emit boardSosRequested();
            AppCore::instance()->logOperation(QStringLiteral("提醒"),
                                              QStringLiteral("板子呼救键"));
            return;
        }
    });
    connect(m_link, &DeviceLink::malformed, this, [this](const QByteArray &line) {
        // 不是合法消息的行也给联调的人看一眼，多半是固件的调试打印混进来了。
        m_lastMessage = QStringLiteral("（看不懂的一行）") + QString::fromUtf8(line.left(200));
        m_lastMessageTs = QDateTime::currentMSecsSinceEpoch();
        emit messageReceived();
    });

    // 同一轮事件中也要立即使旧按键目标失效，不能等到下一轮刷新。
    connect(AppCore::instance(), &AppCore::activeOccurrenceChanged,
            this, &BoardVM::pushCurrentReminders);
    // 提醒状态变化（弹出/确认/稍后/升级/错过）时推灯板：只发还亮着的当前状态。
    // QueuedConnection：不要在 AppCore 的信号栈帧里同步写 BLE。
    connect(AppCore::instance(), &AppCore::occurrencesChanged, this,
            [this] { QTimer::singleShot(0, this, &BoardVM::pushCurrentReminders); });

    connect(AppCore::instance(), &AppCore::escalationChanged, this,
            [this] { QTimer::singleShot(0, this, &BoardVM::pushCurrentReminders); });

    // 之前绑过板就悄悄连回去；没绑过什么也不做。
    m_link->resume();
}

bool BoardVM::wifiMode() const
{
#ifdef YIBAN_WIFI_BOARD
    return true;
#else
    return false;
#endif
}

bool BoardVM::panelReady() const {
#ifdef YIBAN_WIFI_BOARD
    return m_link->panelUp();
#else
    return false;
#endif
}
bool BoardVM::demoEnabled() const {
#ifdef YIBAN_WIFI_BOARD
    return m_link->demoEnabled();
#else
    return false;
#endif
}
void BoardVM::setDemo(bool enabled) {
#ifdef YIBAN_WIFI_BOARD
    m_link->setDemo(enabled);
#else
    Q_UNUSED(enabled);
#endif
}
bool BoardVM::scanning() const { return m_link->scanning(); }
QVariantList BoardVM::devices() const { return m_link->devices(); }
QString BoardVM::linkState() const { return m_link->state(); }
bool BoardVM::ready() const { return m_link->isUp(); }
bool BoardVM::bound() const { return m_link->bound(); }
QString BoardVM::deviceName() const { return m_link->deviceName(); }
QString BoardVM::detail() const { return m_link->detail(); }
int BoardVM::sentCount() const { return m_link->sentCount(); }
int BoardVM::receivedCount() const { return m_link->receivedCount(); }
DeviceLink *BoardVM::link() const { return m_link; }

bool BoardVM::connected() const
{
    const QString state = m_link->state();
    return state == QStringLiteral("discovering") || state == QStringLiteral("ready")
        || state == QStringLiteral("unsupported");
}

QString BoardVM::statusText() const
{
    const QString state = m_link->state();
    const QString name = m_link->deviceName();
    if (wifiMode())
        return !bound() ? (detail().isEmpty() ? QStringLiteral("监听已关闭") : QStringLiteral("监听失败")) :
            QStringLiteral("S3 %1 · C3 %2").arg(ready() ? "在线" : "离线", panelReady() ? "在线" : "离线");
    if (state == QStringLiteral("connecting"))
        return QStringLiteral("正在连接 %1…").arg(name);
    if (state == QStringLiteral("discovering"))
        return QStringLiteral("已连上 %1，正在识别…").arg(name);
    if (state == QStringLiteral("ready"))
        return QStringLiteral("已连接 %1").arg(name);
    if (state == QStringLiteral("unsupported"))
        return QStringLiteral("%1 不能当外设板用：%2").arg(name, m_link->problem());
    if (m_link->bound())
        return QStringLiteral("%1 不在线，会自动重连").arg(name);
    return QStringLiteral("未连接");
}

void BoardVM::startScan() { m_link->startScan(); }
void BoardVM::stopScan() { m_link->stopScan(); }
void BoardVM::connectDevice(const QString &id) { m_link->connectDevice(id); }

void BoardVM::sendReminder(qint64 occurrenceId, const QString &title,
                           const QString &state, qint64 dueTs)
{
    if (!m_link->isUp())
        return; // 不在线不排队；重连后由 pushCurrentReminders 只发当前状态
    const QString device = m_link->deviceName().trimmed().isEmpty()
        ? QStringLiteral("board") : m_link->deviceName();
    const QJsonObject payload {
        { QStringLiteral("occurrence_id"), occurrenceId },
        { QStringLiteral("title"), title },
        { QStringLiteral("state"), state },
        { QStringLiteral("light_color"), lightColorFor(state) },
        { QStringLiteral("due_ts"), dueTs },
    };
    m_link->send(QString::fromLatin1(BoardLinkProtocol::kReminderTopicPrefix) + device, payload);
}

QString BoardVM::handleAck(const QString &topic, const QJsonObject &payload)
{
    auto *core = AppCore::instance();
    const qint64 id = payload.value("occurrence_id").toInteger();
    const auto action = payload.value("action").toString();
    const bool legacyConfirm = !payload.contains("action") || (payload.value("action").isString() && action.isEmpty());
    QString error;
    if (!ready() || id <= 0 || id != m_activeId || id != core->activeOccurrenceId()
        || topic != QLatin1String(BoardLinkProtocol::kAckTopicPrefix) + m_readyName) {
        error = "stale_reminder";
    } else if (action == "snooze") {
        core->snooze(id, &error);
    } else if (action == "confirm" || legacyConfirm) {
        core->confirm(id, &error);
    } else {
        error = "invalid_action";
    }
    if (!error.isEmpty()) {
        core->logOperation("提醒", QStringLiteral("拒绝板子按键：%1（%2）").arg(id).arg(error));
        if (error == "snooze_limit") emit commandRejected(error, facadeErrorText(error));
    }
    return error;
}

void BoardVM::pushCurrentReminders()
{
    if (!ready() || m_transition.isActive()) return;
    auto *core = AppCore::instance();
    const auto id = core->activeOccurrenceId();
    if (m_activeId && m_activeId != id) {
        QString feedback = "cleared";
        for (const auto &entry : core->occurrencesToday()) {
            const auto row = entry.toMap();
            if (row.value("occurrenceId").toLongLong() != m_activeId || row.value("paused").toBool())
                continue;
            const auto state = row.value("state").toString();
            if (state == "confirmed" || state == "missed" || state == "snoozed")
                feedback = state;
            break;
        }
        m_activeId = 0;
        m_transition.start(3000);
        sendReminder(0, {}, feedback, 0);
        return;
    }
    if (!id) {
        for (const auto &entry : core->occurrencesToday()) {
            const auto row = entry.toMap();
            if (!row.value("paused").toBool() && row.value("state").toString() == "snoozed") {
                sendReminder(0, {}, "snoozed", 0);
                return;
            }
        }
        sendReminder(0, {}, "cleared", 0);
        return;
    }
    const auto item = core->currentOccurrence();
    if (item.value("occurrenceId").toLongLong() != id) return;
    auto state = item.value("state").toString();
    if (item.value("escalationLevel").toInt() >= 2) state = "escalated";
    m_activeId = id;
    sendReminder(id, item.value("title").toString(), state, item.value("dueTs").toLongLong());
}

void BoardVM::forget()
{
    m_transition.stop();
    const QString name = m_link->deviceName();
    const bool wasBound = m_link->bound();
    m_link->forget();
    if (wasBound && !wifiMode()) {
        AppCore::instance()->logOperation(QStringLiteral("管理"),
                                          QStringLiteral("解除外设板绑定：%1").arg(name));
    }
}
