#include "reminder_vm.h"

#include <QDateTime>

#include "app_core.h"
#include "facade_errors.h"

ReminderVM::ReminderVM(QObject *parent)
    : QObject(parent)
{
    AppCore *core = AppCore::instance();
    connect(core, &AppCore::occurrencesChanged, this, &ReminderVM::todayChanged);
    connect(core, &AppCore::occurrencesChanged, this, &ReminderVM::currentChanged);
    connect(core, &AppCore::currentChanged, this, &ReminderVM::currentChanged);
    connect(core, &AppCore::nowChanged, this, &ReminderVM::nowChanged);
    m_switchGuard.setSingleShot(true);
    m_switchGuard.setInterval(2000);
    m_switchGuard.setTimerType(Qt::PreciseTimer);
    connect(&m_switchGuard, &QTimer::timeout, this, &ReminderVM::actionsLockedChanged);
    connect(core, &AppCore::activeOccurrenceChanged, this,
            [this, previous = core->activeOccurrenceId()](qint64 id) mutable {
        if (id > 0 && previous > 0 && id != previous)
            guardReminderActions();
        else if (id <= 0 && actionsLocked()) {
            m_switchGuard.stop();
            emit actionsLockedChanged();
        }
        previous = id;
        emit activeOccurrenceChanged(id);
    });
    connect(core, &AppCore::reminderDue, this, &ReminderVM::reminderDue);
    connect(core, &AppCore::toast, this, &ReminderVM::toast);
    connect(core, &AppCore::escalationChanged, this, &ReminderVM::escalationChanged);
    // 等级变化也要刷新 current：QML 从 current.escalationLevel 读状态。
    connect(core, &AppCore::escalationChanged, this, &ReminderVM::currentChanged);
    connect(core, &AppCore::pausedChanged, this, &ReminderVM::pausedChanged);
}

void ReminderVM::guardReminderActions()
{
    if (activeOccurrenceId() <= 0)
        return;
    const bool wasLocked = actionsLocked();
    m_switchGuard.start();
    if (!wasLocked)
        emit actionsLockedChanged();
}

void ReminderVM::confirmActive(qint64 id)
{
    if (!actionsLocked() && id > 0 && id == activeOccurrenceId())
        confirm(id);
}

void ReminderVM::snoozeActive(qint64 id)
{
    if (!actionsLocked() && id > 0 && id == activeOccurrenceId())
        snooze(id);
}

QVariantList ReminderVM::today() const
{
    return AppCore::instance()->occurrencesToday();
}

qint64 ReminderVM::activeOccurrenceId() const
{
    return AppCore::instance()->activeOccurrenceId();
}

QVariantMap ReminderVM::current() const
{
    return AppCore::instance()->currentOccurrence();
}

QVariantMap ReminderVM::next() const
{
    return AppCore::instance()->nextUpcomingOccurrence();
}

QVariantList ReminderVM::upcoming() const
{
    return AppCore::instance()->upcomingOccurrences();
}

int ReminderVM::todayDone() const
{
    return AppCore::instance()->todayDone();
}

int ReminderVM::todayTotal() const
{
    return AppCore::instance()->todayTotal();
}

int ReminderVM::pendingCount() const
{
    return AppCore::instance()->pendingCount();
}

qint64 ReminderVM::nowMs() const
{
    return AppCore::instance()->nowMs();
}

int ReminderVM::snoozeRemaining() const
{
    const qint64 id = m_focusedId != 0
        ? m_focusedId
        : current().value(QStringLiteral("occurrenceId")).toLongLong();
    if (id == 0)
        return 3;
    for (const QVariant &entry : today()) {
        const QVariantMap occ = entry.toMap();
        if (occ.value(QStringLiteral("occurrenceId")).toLongLong() == id)
            return occ.value(QStringLiteral("snoozeRemaining")).toInt();
    }
    return 3;
}

bool ReminderVM::autoReminders() const
{
    return AppCore::instance()->autoReminders();
}

void ReminderVM::setAutoReminders(bool on)
{
    if (autoReminders() == on)
        return;
    AppCore::instance()->setAutoReminders(on);
    emit autoRemindersChanged();
}

void ReminderVM::confirm(qint64 occurrenceId)
{
    QString error;
    if (!AppCore::instance()->confirm(occurrenceId, &error))
        emit commandRejected(error, facadeErrorText(error));
}

void ReminderVM::snooze(qint64 occurrenceId)
{
    QString error;
    if (!AppCore::instance()->snooze(occurrenceId, &error))
        emit commandRejected(error, facadeErrorText(error));
}

void ReminderVM::undo(qint64 occurrenceId)
{
    QString error;
    if (!AppCore::instance()->undoOccurrence(occurrenceId, &error))
        emit commandRejected(error, facadeErrorText(error));
}

void ReminderVM::focus(qint64 occurrenceId)
{
    if (m_focusedId == occurrenceId)
        return;
    m_focusedId = occurrenceId;
    emit currentChanged();
}

void ReminderVM::escalate(qint64 occurrenceId)
{
    QString error;
    if (!AppCore::instance()->escalate(occurrenceId, &error))
        emit commandRejected(error, facadeErrorText(error));
}

void ReminderVM::sos()
{
    AppCore::instance()->sos();
}

void ReminderVM::triggerDemoReminder()
{
    AppCore::instance()->triggerDemoReminder();
}

bool ReminderVM::paused() const
{
    return AppCore::instance()->paused();
}

qint64 ReminderVM::pauseUntilMs() const
{
    return AppCore::instance()->pauseUntilMs();
}

QString ReminderVM::pauseUntilText() const
{
    const qint64 until = AppCore::instance()->pauseUntilMs();
    if (until <= 0)
        return QString();
    return QDateTime::fromMSecsSinceEpoch(until).toString(QStringLiteral("MM-dd HH:mm"));
}

bool ReminderVM::pauseUntil(qint64 untilMs)
{
    return AppCore::instance()->pauseUntil(untilMs);
}

bool ReminderVM::pauseForMinutes(int minutes)
{
    return AppCore::instance()->pauseForMinutes(minutes);
}

bool ReminderVM::resumeReminders()
{
    return AppCore::instance()->resumeReminders();
}
