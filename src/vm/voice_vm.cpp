#include "voice_vm.h"

#include "voice/voice_engine.h"

#include <QCoreApplication>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QTimer>

namespace {

// 呼救词：命中就直接进 SOS，不经过 agent（ADR-0001）。
// 只放"一定会说"的词；宁可少，不可误——误触发会真的打电话给家人。
const char *const kSosWords[] = {"救命", "救救我", "我不行了"};

bool containsSosWord(const QString &text)
{
    for (const char *word : kSosWords) {
        if (text.contains(QString::fromUtf8(word)))
            return true;
    }
    return false;
}

} // namespace

VoiceVM *VoiceVM::instance()
{
    static VoiceVM *vm = new VoiceVM(QCoreApplication::instance());
    return vm;
}

VoiceVM *VoiceVM::create(QQmlEngine *, QJSEngine *)
{
    VoiceVM *vm = instance();
    // 对象挂在 QCoreApplication 下，不能让 QML 引擎在退出时再删一次。
    QQmlEngine::setObjectOwnership(vm, QQmlEngine::CppOwnership);
    return vm;
}

VoiceVM::VoiceVM(QObject *parent)
    : QObject(parent)
{
    m_engine = createVoiceEngine(this);
    connect(m_engine, &VoiceEngine::wakeWordDetected, this, [this](const QString &word) {
        handleWakeWord(word);
    });
    connect(m_engine, &VoiceEngine::utteranceDetected, this, [this](const QString &text) {
        handleUtterance(text);
    });
    connect(m_engine, &VoiceEngine::sosWordDetected, this, [this](const QString &word) {
        // 呼救不走 agent：先应一声，再交给 SOS
        say(QStringLiteral("我在，马上联系家人。"), QStringLiteral("sos"));
        emit sosWordHeard(word);
    });
    connect(m_engine, &VoiceEngine::errorOccurred, this,
            [this](const QString &code, const QString &message) {
                handleEngineError(code, message);
            });

    m_idleTimer = new QTimer(this);
    m_idleTimer->setSingleShot(true);
    connect(m_idleTimer, &QTimer::timeout, this, &VoiceVM::onIdleTimeout);

    m_state = m_engine->available() ? QStringLiteral("idle") : QStringLiteral("unavailable");
}

VoiceVM::~VoiceVM() = default;

QString VoiceVM::state() const
{
    return m_state;
}

bool VoiceVM::enabled() const
{
    return m_enabled;
}

bool VoiceVM::available() const
{
    return m_engine && m_engine->available();
}

QString VoiceVM::wakeWord() const
{
    return m_engine ? m_engine->wakeWord() : QString();
}

QString VoiceVM::lastUtterance() const
{
    return m_lastUtterance;
}

int VoiceVM::idleTimeoutSec() const
{
    return m_idleTimeoutSec;
}

bool VoiceVM::pauseListeningWhileSpeaking() const
{
    return m_pauseWhileSpeaking;
}

void VoiceVM::setEnabled(bool enabled)
{
    if (m_enabled == enabled)
        return;
    m_enabled = enabled;
    emit enabledChanged();
    syncEngineState();
}

void VoiceVM::setIdleTimeoutSec(int seconds)
{
    const int clamped = qBound(2, seconds, 60);
    if (m_idleTimeoutSec == clamped)
        return;
    m_idleTimeoutSec = clamped;
    emit configChanged();
}

void VoiceVM::setPauseListeningWhileSpeaking(bool pause)
{
    if (m_pauseWhileSpeaking == pause)
        return;
    m_pauseWhileSpeaking = pause;
    emit configChanged();
}

void VoiceVM::startListening()
{
    if (!m_enabled || !available()) {
        // 关着语音或没有后端：不报错，只把状态摆正，界面据此显示"语音不可用"
        setState(available() ? QStringLiteral("off") : QStringLiteral("unavailable"));
        return;
    }
    m_engine->startListening();
    setState(QStringLiteral("listening"));
}

void VoiceVM::stopListening()
{
    if (m_engine)
        m_engine->stopListening();
    m_idleTimer->stop();
    setState(available() ? (m_enabled ? QStringLiteral("idle") : QStringLiteral("off"))
                         : QStringLiteral("unavailable"));
}

void VoiceVM::say(const QString &text, const QString &tag)
{
    const QString spoken = cleanForSpeech(text);
    if (spoken.isEmpty())
        return;
    if (m_pauseWhileSpeaking && m_state == QLatin1String("listening") && m_engine)
        m_engine->stopListening();     // 播报期间暂停监听，避免自己的声音被当成用户说话
    m_speaking = true;
    setState(QStringLiteral("speaking"));
    emit speechRequested(spoken, tag);
}

void VoiceVM::cancelSpeech()
{
    if (!m_speaking)
        return;
    m_speaking = false;
    emit speechCancelled();
    syncEngineState();
}

void VoiceVM::handleWakeWord(const QString &word)
{
    if (!m_enabled)
        return;
    m_lastUtterance.clear();
    emit utteranceChanged();
    setState(QStringLiteral("thinking"));
    restartIdleTimer();
    say(QStringLiteral("我在，您说。"), QStringLiteral("wake"));
}

void VoiceVM::handleUtterance(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !m_enabled)
        return;
    m_idleTimer->stop();
    m_lastUtterance = trimmed;
    emit utteranceChanged();

    if (containsSosWord(trimmed)) {
        say(QStringLiteral("我在，马上联系家人。"), QStringLiteral("sos"));
        emit sosWordHeard(trimmed);
    } else {
        emit utteranceRecognized(trimmed);
    }
    syncEngineState();
}

void VoiceVM::handleSpeechStarted()
{
    m_speaking = true;
    setState(QStringLiteral("speaking"));
}

void VoiceVM::handleSpeechFinished()
{
    m_speaking = false;
    syncEngineState();
}

void VoiceVM::handleEngineError(const QString &code, const QString &message)
{
    emit failed(code, message);
}

void VoiceVM::onIdleTimeout()
{
    // 唤醒后一直没说话：回到待机，别一直开着麦克风
    m_lastUtterance.clear();
    emit utteranceChanged();
    syncEngineState();
}

void VoiceVM::setState(const QString &state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged();
}

void VoiceVM::restartIdleTimer()
{
    m_idleTimer->start(m_idleTimeoutSec * 1000);
}

void VoiceVM::syncEngineState()
{
    if (!m_engine)
        return;
    if (!available()) {
        m_idleTimer->stop();
        setState(QStringLiteral("unavailable"));
        return;
    }
    if (!m_enabled) {
        m_idleTimer->stop();
        m_engine->stopListening();
        setState(QStringLiteral("off"));
        return;
    }
    if (m_speaking) {
        setState(QStringLiteral("speaking"));
        return;
    }
    if (m_state == QLatin1String("thinking")) {
        setState(QStringLiteral("listening"));
        return;
    }
    if (m_state != QLatin1String("listening")) {
        m_engine->startListening();
    }
    setState(QStringLiteral("listening"));
}

QString VoiceVM::cleanForSpeech(const QString &text, int maxChars)
{
    QString out = text;

    // 1. 括号里的补充说明大多读出来是噪音：“（早上八点）”这种只在屏幕上有意义
    static const QRegularExpression brackets(
        QStringLiteral("（[^）]*）|\\([^)]*\\)|【[^】]*】|\\[[^\\]]*\\]"));
    out.remove(brackets);

    // 2. markdown 记号：**粗体**、*斜体*、`代码`、行首 # > - *
    static const QRegularExpression md(QStringLiteral("[*_`#>]+"));
    out.remove(md);

    // 3. 读不出来的符号换成停顿；连续标点压成一个逗号
    static const QRegularExpression punct(
        QStringLiteral("[。．.；;：:、,，\\s]+"));
    out.replace(punct, QStringLiteral("，"));
    out.remove(QRegularExpression(QStringLiteral("[~～\\^\\|\\\\/]+")));
    out.remove(QRegularExpression(QStringLiteral("^[，]+")));
    out.remove(QRegularExpression(QStringLiteral("[，]+$")));

    if (out.isEmpty())
        return out;

    // 4. 控长度：S5 要求 ≤2 句、≤40 字。超了就在最近的逗号处截断，别从词中间砍。
    if (maxChars > 0 && out.size() > maxChars) {
        const int cut = out.lastIndexOf(QStringLiteral("，"), maxChars);
        out = (cut > maxChars / 3) ? out.left(cut) : out.left(maxChars);
        out.remove(QRegularExpression(QStringLiteral("[，]+$")));
    }

    return out;
}
