#include "voice_vm.h"

#include "platform.h"
#include "voice/kws_logic.h"
#include "voice/number_range.h"
#include "voice/voice_engine.h"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QQmlEngine>
#include <QRegularExpression>
#include <QSettings>
#include <QTimer>

// 呼救词表只有一份，在 src/voice/kws_logic.cpp：KWS 命中的显示词和这里
// 识别出来的整句必须用同一份表，否则会出现"喊了救命、KWS 当唤醒词、整句又当呼救"
// 两边不一致的情况（审计 P0-1）。

namespace {
// 提醒页"说话确认"：3 秒没人开口就退回按钮（接口冻结清单 §4.5 规则 2）。
constexpr int kConfirmNoSpeechMs = 3000;
// 开口之后最长说 9 秒，再加首次加载模型和识别的时间；只用来兜底。
constexpr int kUtteranceSlackMs = 15000;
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
    : VoiceVM(createVoiceEngine(), parent)
{
}

VoiceVM *VoiceVM::createForTest(VoiceEngine *engine)
{
    return new VoiceVM(engine, nullptr);
}

VoiceVM::VoiceVM(VoiceEngine *engine, QObject *parent)
    : QObject(parent)
{
    m_engine = engine;
    if (m_engine && !m_engine->parent())
        m_engine->setParent(this);
    // 通知栏「关闭」按钮：关掉「叫一声就应」开关（会停采集、停前台服务并写回 QSettings）
    Platform::setListenStopListener([this] { setEnabled(false); });
    connect(m_engine, &VoiceEngine::wakeWordDetected, this, [this](const QString &word) {
        handleWakeWord(word);
    });
    connect(m_engine, &VoiceEngine::utteranceDetected, this, [this](const QString &text) {
        handleUtterance(text);
    });
    connect(m_engine, &VoiceEngine::utteranceUnavailable, this, [this](const QString &reason) {
        handleUtteranceUnavailable(reason);
    });
    // 开口晚的也要给足时间说完
    connect(m_engine, &VoiceEngine::utteranceStarted, this, [this] {
        if (m_listeningUtterance)
            emit utteranceListening();
    });
    connect(m_engine, &VoiceEngine::sosWordDetected, this, [this](const QString &word) {
        // 关掉开关后，队列里迟到的命中不能再呼救（审计 B-5）。
        // 注意不能判断 m_listening——播报期间暂停了采集，排队的真实呼救会丢。
        if (!m_enabled)
            return;
        // 不在这里播报"马上联系家人"：可能被冷却丢掉、或根本没填联系人，
        // 说了却没联系最危险；"正在通知家人"由呼救倒计时页来说（审计第二轮 P1-1 / t05）。
        emit sosWordHeard(word);
    });
    connect(m_engine, &VoiceEngine::errorOccurred, this,
            [this](const QString &code, const QString &message) {
                handleEngineError(code, message);
            });
    // 后端在后台加载模型，加载完（或失败）会发 readyChanged；这里刷新 state，
    // 否则启动后 state 会一直停在 unavailable（审计 P1-2）。
    connect(m_engine, &VoiceEngine::readyChanged, this, [this] { syncEngineState(); });

    m_idleTimer = new QTimer(this);
    m_idleTimer->setSingleShot(true);
    connect(m_idleTimer, &QTimer::timeout, this, &VoiceVM::onIdleTimeout);

    // 开麦失败后一直重试到成功为止：常亮主控停在前台，没有"回前台"这类时机来恢复，
    // 不重试就会一直喊不醒，语音呼救也没用（真机 12-20：识别报错后开麦失败，直到重启才恢复）。
    m_micRetryTimer = new QTimer(this);
    m_micRetryTimer->setSingleShot(true);
    m_micRetryTimer->setInterval(5000);
    connect(m_micRetryTimer, &QTimer::timeout, this, &VoiceVM::retryMic);

    // B-6：切到后台 15 秒后停止麦克风采集，回到前台再恢复。
    // 不立刻停：系统权限弹窗、下拉通知栏也会让 App 短暂失去焦点。
    m_bgTimer = new QTimer(this);
    m_bgTimer->setSingleShot(true);
    connect(m_bgTimer, &QTimer::timeout, this, [this] {
        m_inBackground = true;
        endChat();
        finishConfirm(QString());
        if (m_listeningUtterance) {
            m_engine->stopUtterance();
            m_listeningUtterance = false;
        }
        if (m_engine)
            m_engine->stopListening();
        syncEngineState();
    });
    if (auto *gui = qobject_cast<QGuiApplication *>(QCoreApplication::instance())) {
        connect(gui, &QGuiApplication::applicationStateChanged, this,
                [this](Qt::ApplicationState state) {
                    if (state == Qt::ApplicationActive) {
                        m_bgTimer->stop();
                        const bool wasBackground = m_inBackground;
                        m_inBackground = false;
                        if (wasBackground)
                            syncEngineState();
                    } else {
                        m_bgTimer->start(15000);
                    }
                });
    }

    // 常开麦克风默认关闭，必须由用户在设置里明确打开（审计 P1-4）。
    m_enabled = QSettings().value(QStringLiteral("voice/listenEnabled"), false).toBool();
    // 上次已经打开过开关：启动时就在后台加载模型（否则要等用户重新点一次）。
    // prepare() 要在算 state 之前调，否则重启时加载期间会显示 unavailable（审计第二轮 P2-6）。
    if (m_enabled && m_engine && !m_engine->available())
        m_engine->prepare();
    if (!m_engine->available())
        m_state = (m_enabled && m_engine->preparing()) ? QStringLiteral("preparing")
                                                       : QStringLiteral("unavailable");
    else
        m_state = m_enabled ? QStringLiteral("idle") : QStringLiteral("off");
}

VoiceVM::~VoiceVM()
{
    Platform::setListenStopListener(nullptr);
    if (m_serviceOn)
        Platform::stopListenService();
}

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
    QSettings().setValue(QStringLiteral("voice/listenEnabled"), enabled);
    if (enabled) {
        // 打开开关时先申请麦克风权限（没有结果回调；授权回来后由
        // DeviceVM::refreshPermissions 调 retryListening，审计 A-2）。
        if (Platform::isAndroid()
                && !Platform::hasPermission(Platform::Permission::Microphone)) {
            Platform::requestPermission(Platform::Permission::Microphone);
        }
        // 按需加载唤醒词模型：只在用户真正打开开关时才提取/加载（审计 B-2）。
        if (m_engine && !m_engine->available())
            m_engine->prepare();
    } else {
        // 关掉开关：停止"听一句"、唤醒词采集，以及前台服务通知（审计第二轮 P1-7）
        endChat();
        if (m_listeningUtterance) {
            m_engine->stopUtterance();
            m_listeningUtterance = false;
        }
        if (m_engine)
            m_engine->stopListening();
        if (m_serviceOn) {
            Platform::stopListenService();
            m_serviceOn = false;
        }
    }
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
    if (m_pauseCount > 0) {
        setState(QStringLiteral("paused"));
        return;
    }
    if (!m_engine->startListening()) {
        // 没权限 / 麦克风被占用：进入 no_mic，定时重试（审计 A-2）
        enterNoMic();
        return;
    }
    ensureListenService();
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

void VoiceVM::retryListening()
{
    syncEngineState();
}

void VoiceVM::pauseListening()
{
    ++m_pauseCount;
    finishConfirm(QString());        // 呼救页等更要紧的事要用麦克风
    // 暂停期间如果在"听一句"，把它也停掉（审计 P1-6）
    endChat();
    if (m_listeningUtterance) {
        m_engine->stopUtterance();
        m_listeningUtterance = false;
    }
    if (m_engine)
        m_engine->stopListening();
    m_idleTimer->stop();
    if (m_state == QLatin1String("listening"))
        setState(QStringLiteral("paused"));
}

void VoiceVM::resumeListening()
{
    if (m_pauseCount == 0)
        return;
    --m_pauseCount;
    if (m_pauseCount == 0)
        syncEngineState();
}

bool VoiceVM::canRecognize() const
{
    return m_engine && m_engine->canRecognize();
}

void VoiceVM::prepareRecognizer()
{
    if (m_engine)
        m_engine->prepareRecognizer();
}

bool VoiceVM::startConfirmListening()
{
    if (!canRecognize())
        return false;
    stopConfirmListening();
    pauseListening();                // 停掉唤醒词和正在听的那一句
    m_confirmListening = true;
    m_engine->listenUtterance(kConfirmNoSpeechMs);
    m_idleTimer->start(kConfirmNoSpeechMs + kUtteranceSlackMs);
    return true;
}

void VoiceVM::stopConfirmListening()
{
    if (!m_confirmListening)
        return;
    m_confirmListening = false;
    m_idleTimer->stop();
    m_engine->stopUtterance();
    resumeListening();
}

void VoiceVM::finishConfirm(const QString &text)
{
    if (!m_confirmListening)
        return;
    stopConfirmListening();
    emit confirmHeard(text);
}

void VoiceVM::ensureListenService()
{
    // 前台服务只跟着"开关 + 真的在听"起停，不要跟着每次暂停采集一起停
    // （否则播一次'我在'就把灭屏保活关掉了，审计第二轮 P1-2）。
    if (m_serviceOn || !Platform::isAndroid())
        return;
    Platform::startListenService();
    m_serviceOn = true;
}

void VoiceVM::stopListenServiceIfOn()
{
    if (!m_serviceOn || !Platform::isAndroid())
        return;
    Platform::stopListenService();
    m_serviceOn = false;
}

void VoiceVM::say(const QString &text, const QString &tag)
{
    // 到点提醒不截断：剂量写在最后，截掉就念不全了
    const bool reminder = tag.startsWith(QLatin1String("reminder"))
        || tag == QLatin1String("manual-reminder");
    // 问句也不截断："改到几点""对吗"都在最后，截掉了老人答应的就是没听到的事
    const bool whole = reminder || tag.endsWith(QLatin1String("-ask"));
    QString spoken = whole ? cleanForSpeech(text, 0) : cleanForSpeech(text);
    if (spoken.isEmpty())
        return;
    finishConfirm(QString());        // 要出声了，别把播报录进去
    // 不是唤醒应答的播报（例如播「我在」时正好到点提醒）说明这次唤醒被打断了：
    // 别再在播完后转去"听一句"，否则老人说"吃了"会被当成问助手（审计第三轮 S-5）。
    // 问句（tag 以 -ask 结尾）播完直接听回答，不用老人再喊一次唤醒词（J-1）。
    // 聊天里的回话（-chat）播完接着听下一句，聊满轮数为止。
    if (tag != QLatin1String("manual-wake")) {
        m_idleTimer->stop();         // 唤醒时起的计时别在念长回答时到点，把对话掐断
        const bool ask = tag.endsWith(QLatin1String("-ask"));
        const bool chat = m_chatting && tag.endsWith(QLatin1String("-chat"));
        if (chat && ++m_chatTurns >= kMaxChatTurns) {
            // 不说一声，老人会对着已经不听的手机接着讲
            static const QRegularExpression ended(QStringLiteral("[。？！?!]$"));
            if (!spoken.contains(ended))
                spoken += QStringLiteral("。");
            spoken += QStringLiteral("想接着聊，再喊我一声。");
            endChat();
        } else if (!ask && !chat) {
            endChat();
        } else {
            m_awaitingUtterance = m_enabled && available();
        }
    }
    // 如果正在"听一句"，先停掉：否则播报的声音会被识别成老人说的话（P2-7）
    if (m_listeningUtterance) {
        m_engine->stopUtterance();
        m_listeningUtterance = false;
    }
    // 播报期间必须暂停真正的采集，不只是切状态：不然 AudioRecord 一直在录，
    // Android 12+ 状态栏麦克风绿点常亮（审计 P1-5）。thinking/off 状态下停也只是无害空操作。
    if (m_pauseWhileSpeaking && m_engine && m_state != QLatin1String("speaking"))
        m_engine->stopListening();
    m_speaking = true;
    setState(QStringLiteral("speaking"));
    emit speechRequested(spoken, tag);
}

void VoiceVM::cancelSpeech()
{
    if (!m_speaking)
        return;
    endChat();
    m_speaking = false;
    emit speechCancelled();
    syncEngineState();
}

void VoiceVM::endChat()
{
    m_chatting = false;
    m_chatTurns = 0;
    m_awaitingUtterance = false;
}

void VoiceVM::interruptChat()
{
    endChat();
    if (m_listeningUtterance) {
        m_idleTimer->stop();
        m_engine->stopUtterance();
        m_listeningUtterance = false;
        syncEngineState();
    }
}

void VoiceVM::handleWakeWord(const QString &word)
{
    if (!m_enabled)
        return;
    m_lastUtterance.clear();
    emit utteranceChanged();
    setState(QStringLiteral("thinking"));
    restartIdleTimer();
    // manual 前缀：唤醒是老人主动喊的，夜间安静和 20 秒去重都不该拦（见 DeviceVM::doSpeak）
    // 应答完（handleSpeechFinished）就切到"听一句"（listenUtterance）。
    m_awaitingUtterance = true;
    m_chatting = true;
    m_chatTurns = 0;
    say(QStringLiteral("我在"), QStringLiteral("manual-wake"));
}

void VoiceVM::handleUtterance(const QString &text)
{
    if (m_confirmListening) {
        finishConfirm(text);
        return;
    }
    m_idleTimer->stop();
    m_listeningUtterance = false;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || !m_enabled) {
        // 没听清 / 一直没人说话：聊天结束，回到待机继续听唤醒词
        endChat();
        syncEngineState();
        return;
    }
    m_lastUtterance = trimmed;
    emit utteranceChanged();

    if (KwsLogic::containsSosWord(trimmed)) {
        // 呼救不再直接播报+拨号：交给 DeviceVM → Main.qml 的 5 秒可取消倒计时（审计 PR #18 A-1）
        endChat();
        emit sosWordHeard(trimmed);
    } else {
        emit utteranceRecognized(trimmed);
    }
    syncEngineState();
}

void VoiceVM::handleUtteranceUnavailable(const QString &reason)
{
    const QString message = QStringLiteral("语音识别暂时用不了（%1）").arg(reason);
    if (m_confirmListening) {
        emit failed(QStringLiteral("asr_unavailable"), message);
        finishConfirm(QString());
        return;
    }
    if (!m_listeningUtterance)
        return;      // 已经超时 / 暂停 / 关掉开关：迟到的通知不管
    m_idleTimer->stop();
    m_listeningUtterance = false;
    if (!m_enabled) {
        syncEngineState();
        return;
    }
    emit failed(QStringLiteral("asr_unavailable"), message);
    // manual 前缀：这是老人主动喊醒后的回应，夜间安静和 20 秒去重都不该拦。
    // 播完由 handleSpeechFinished 恢复唤醒词监听。
    say(QStringLiteral("这台手机现在听不了后面的话，请点屏幕操作"), QStringLiteral("manual-asr"));
}

void VoiceVM::handleSpeechStarted()
{
    m_speaking = true;
    setState(QStringLiteral("speaking"));
}

void VoiceVM::handleSpeechFinished()
{
    m_speaking = false;
    if (m_awaitingUtterance && m_enabled && m_pauseCount == 0 && !m_inBackground && !m_speaking) {
        // 唤醒应答、问句或聊天里的回话播完：切到"听一句"。
        // 关掉开关/进了呼救页的话不能再起识别（审计第二轮 P1-6 / t02 t03）。
        m_awaitingUtterance = false;
        setState(QStringLiteral("thinking"));
        if (m_engine) {
            m_listeningUtterance = true;
            m_engine->listenUtterance(m_idleTimeoutSec * 1000);
            emit utteranceListening();
            m_idleTimer->start(m_idleTimeoutSec * 1000 + kUtteranceSlackMs);
            return;
        }
    }
    m_awaitingUtterance = false;
    syncEngineState();
}

void VoiceVM::handleEngineError(const QString &code, const QString &message)
{
    if (code == QLatin1String("mic_lost") || code == QLatin1String("mic_unavailable")) {
        enterNoMic();
        if (m_micRetrying)
            return;      // 自动重试又失败：第一次已经提示过了
    }
    emit failed(code, message);
}

void VoiceVM::onIdleTimeout()
{
    // 引擎自己会收尾，走到这里说明它没回结果：兜底回到待机，别一直开着麦克风
    if (m_confirmListening) {
        finishConfirm(QString());
        return;
    }
    m_lastUtterance.clear();
    emit utteranceChanged();
    endChat();
    if (m_listeningUtterance) {
        // 还在等识别结果：停掉它，不然它晚到的结果会被当成下一轮输入（审计第二轮 P2-1）
        m_engine->stopUtterance();
        m_listeningUtterance = false;
    }
    syncEngineState();
}

void VoiceVM::enterNoMic()
{
    // 打不开麦克风：前台服务也别显示"正在听"（审计 P1-7）
    stopListenServiceIfOn();
    setState(QStringLiteral("no_mic"));
    m_micRetryTimer->start();
}

void VoiceVM::retryMic()
{
    if (!m_enabled || m_state != QLatin1String("no_mic"))
        return;
    m_micRetrying = true;
    syncEngineState();
    m_micRetrying = false;
}

void VoiceVM::setMicRetryIntervalForTest(int ms)
{
    m_micRetryTimer->setInterval(ms);
}

void VoiceVM::setState(const QString &state)
{
    if (state != QLatin1String("no_mic"))
        m_micRetryTimer->stop();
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
        stopListenServiceIfOn();
        // 模型正在后台加载 / 加载失败要分得开（审计 A-2、B-2）
        setState(m_enabled && m_engine->preparing() ? QStringLiteral("preparing")
                                                     : QStringLiteral("unavailable"));
        return;
    }
    if (!m_enabled) {
        m_idleTimer->stop();
        m_engine->stopListening();
        stopListenServiceIfOn();
        setState(QStringLiteral("off"));
        return;
    }
    if (m_speaking) {
        setState(QStringLiteral("speaking"));
        return;
    }
    if (m_pauseCount > 0) {
        m_idleTimer->stop();
        m_engine->stopListening();
        setState(QStringLiteral("paused"));
        return;
    }
    if (m_inBackground) {
        // 后台超过 15 秒：停采集（B-6），回前台再恢复
        m_idleTimer->stop();
        m_engine->stopListening();
        setState(QStringLiteral("paused"));
        return;
    }
    if (m_listeningUtterance) {
        // 正在"听一句"：重开唤醒词会把麦克风抢走，这一句就丢了
        setState(QStringLiteral("thinking"));
        return;
    }
    // KwsEngine::startListening 是幂等的：已经在听时直接返回 true
    if (!m_engine->startListening()) {
        enterNoMic();
        return;
    }
    ensureListenService();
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

    // 3. 数字旁边的点、冒号、斜杠不是停顿，先换成念法：
    //    8:30 → 8点30分，1.5片 → 1点5片，1/2片 → 半片（直接删斜杠会念成 12 片）
    static const QRegularExpression listNo(
        QStringLiteral("(^|[\\n。；;！!？?])(\\s*\\d{1,2})[.．](?!\\d)"));
    out.replace(listNo, QStringLiteral("\\1\\2，"));
    static const QRegularExpression date(
        QStringLiteral("(?<!\\d)(\\d{4})[.．/](\\d{1,2})[.．/](\\d{1,2})(?!\\d)"));
    out.replace(date, QStringLiteral("\\1年\\2月\\3日"));
    static const QRegularExpression half(QStringLiteral(
        "(?<![\\d.．/])1\\s*[/／]\\s*2(?=\\s*[片粒个颗杯包支瓶勺碗滴盒丸袋块条份])"));
    out.replace(half, QStringLiteral("半"));
    static const QRegularExpression fraction(QStringLiteral(
        "(?<![\\d.．/])(\\d)\\s*[/／]\\s*(\\d)(?=\\s*[片粒个颗杯包支瓶勺碗滴盒丸袋块条份])"));
    out.replace(fraction, QStringLiteral("\\2分之\\1"));
    static const QRegularExpression slash(QStringLiteral("(?<=\\d)\\s*[/／]\\s*(?=\\d)"));
    out.replace(slash, QStringLiteral("，"));
    static const QRegularExpression oclock(
        QStringLiteral("(?<![\\d:：])(\\d{1,2})[:：]00(?![\\d:：])"));
    out.replace(oclock, QStringLiteral("\\1点"));
    static const QRegularExpression clock(
        QStringLiteral("(?<![\\d:：])(\\d{1,2})[:：]([0-5]\\d)(?![\\d:：])"));
    out.replace(clock, QStringLiteral("\\1点\\2分"));
    static const QRegularExpression decimal(QStringLiteral("(?<=\\d)[.．](?=\\d)"));
    out.replace(decimal, QStringLiteral("点"));

    // "1~2片""8点-9点"是区间：波浪线后面会被当噪音删掉，剂量就成了"12片"
    out = NumberRange::toWords(out);
    // 剩下的横线：行首的是列表记号，两边有空格的是停顿
    static const QRegularExpression bullet(
        QStringLiteral("^[ \\t]*[-•][ \\t]+"), QRegularExpression::MultilineOption);
    out.remove(bullet);
    static const QRegularExpression spacedDash(QStringLiteral("[ \\t]+[-–—]+[ \\t]+"));
    out.replace(spacedDash, QStringLiteral("，"));

    // "1 片"的空格不是停顿，别念成"1，片"
    static const QRegularExpression numberGap(QStringLiteral(
        "(?<=\\d)[ \\t]+(?=\\p{Han})|(?<=\\p{Han})[ \\t]+(?=\\d)"));
    out.remove(numberGap);

    // 4. 连续标点压成一个：里面有句末标点或换行就是句号，否则是逗号。
    //    句号必须留着，全换成逗号的话系统 TTS 每句都按"没说完"来念。
    static const QRegularExpression afterEnd(
        QStringLiteral("(?<=[？！?!])[。．.；;：:、,，\\s]+"));
    out.remove(afterEnd);
    static const QRegularExpression stop(
        QStringLiteral("[：:、,，\\s]*[。．.；;\\n][。．.；;：:、,，\\s]*"));
    out.replace(stop, QStringLiteral("。"));
    static const QRegularExpression pause(QStringLiteral("[：:、,，\\s]+"));
    out.replace(pause, QStringLiteral("，"));
    // 剩下的符号删掉；夹在两个数字中间的留个停顿，不然两个数会连成一个
    static const QRegularExpression between(
        QStringLiteral("(?<=\\d)[~～\\^\\|\\\\/]+(?=\\d)"));
    out.replace(between, QStringLiteral("，"));
    out.remove(QRegularExpression(QStringLiteral("[~～\\^\\|\\\\/]+")));
    out.remove(QRegularExpression(QStringLiteral("^[，。]+")));
    out.remove(QRegularExpression(QStringLiteral("[，]+$")));

    if (out.isEmpty())
        return out;

    // 5. 控长度：S5 要求 ≤2 句、≤40 字。超了先退到最近的整句，
    //    整句太短或没有整句才退到逗号，别从词中间砍。句尾标点不算字数。
    static const QRegularExpression tail(QStringLiteral("[。？！?!]+$"));
    if (maxChars > 0 && QString(out).remove(tail).size() > maxChars) {
        static const QRegularExpression sentenceEnd(QStringLiteral("[。？！?!]"));
        const qsizetype end = out.lastIndexOf(sentenceEnd, maxChars);
        const qsizetype comma = out.lastIndexOf(QStringLiteral("，"), maxChars);
        if (end > maxChars / 2)
            out = out.left(end + 1);
        else
            out = (comma > maxChars / 3) ? out.left(comma) : out.left(maxChars);
        out.remove(QRegularExpression(QStringLiteral("[，]+$")));
    }

    return out;
}
