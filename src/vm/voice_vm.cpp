#include "voice_vm.h"

#include "voice/keyword_spotter.h"
#include "voice/voice_config.h"
#include "voice/voice_text.h"
#include "platform/platform.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QQmlEngine>
#include <QTimer>

namespace {
// 陪伴记录上云：对齐云端字段上限（dialogs ≤200 条、单句 ≤2000 字）。
// 列表按条数保留"最近的"——云端文档 §7 的坑：dialogs[-200:] 而非 [:200]。
constexpr int kMaxDialogs = 200;
constexpr int kMaxDialogChars = 2000;
const char *const kDialogsKey = "voice/dialogs";
} // namespace

VoiceVM *VoiceVM::instance()
{
    static VoiceVM *vm = new VoiceVM(QCoreApplication::instance());
    return vm;
}

VoiceVM *VoiceVM::create(QQmlEngine *qmlEngine, QJSEngine *)
{
    VoiceVM *vm = instance();
    QQmlEngine::setObjectOwnership(vm, QQmlEngine::CppOwnership);
    Q_UNUSED(qmlEngine)
    return vm;
}

VoiceVM::VoiceVM(QObject *parent)
    : QObject(parent)
    , m_config(VoiceConfig::instance())
    , m_spotter(new VoiceKeyword::Spotter())
{
    m_spotter->setWakeWord(m_config->wakeWord());

    m_speakTimer = new QTimer(this);
    m_speakTimer->setSingleShot(true);
    connect(m_speakTimer, &QTimer::timeout, this, &VoiceVM::onSpeakTimer);

    // 模型超过 5 秒没回：先念一句"嗯，我想想"（§9 DeepSeek 超时的砍法）。
    m_thinkTimer = new QTimer(this);
    m_thinkTimer->setSingleShot(true);
    connect(m_thinkTimer, &QTimer::timeout, this, &VoiceVM::onThinkTimeout);

    loadDialogs();
}

VoiceVM::~VoiceVM()
{
    delete m_spotter;
    m_spotter = nullptr;
}

void VoiceVM::setState(const QString &state)
{
    if (m_state == state)
        return;
    m_state = state;
    emit stateChanged();
    emit voiceStateForBoard(state);  // W2：灯板同步点（HW2 订阅）
}

void VoiceVM::setLastRecognized(const QString &text)
{
    if (m_lastRecognized == text)
        return;
    m_lastRecognized = text;
    emit lastRecognizedChanged();
}

// ---- 陪伴记录留痕（AG2 只负责攒数据，上云由 AG1 的 SyncVM 做）----

void VoiceVM::appendDialog(const QString &role, const QString &text)
{
    const QString body = text.trimmed();
    if (body.isEmpty())
        return;

    QVariantMap item;
    // 云端要求 dialogs[].ts 为毫秒；0 表示不知道，这里总能给出真实时刻。
    item.insert(QStringLiteral("ts"), QDateTime::currentMSecsSinceEpoch());
    item.insert(QStringLiteral("role"), role);
    item.insert(QStringLiteral("text"), body.left(kMaxDialogChars));

    m_dialogs.append(item);
    while (m_dialogs.size() > kMaxDialogs)
        m_dialogs.removeFirst();  // 保留最近的 200 条，不是最早

    persistDialogs();
    emit dialogsChanged();
}

void VoiceVM::appendDialogAgent(const QString &text)
{
    appendDialog(QStringLiteral("agent"), text);
}

void VoiceVM::loadDialogs()
{
    QSettings settings;
    const QByteArray raw = settings.value(QLatin1String(kDialogsKey)).toByteArray();
    if (raw.isEmpty())
        return;

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return;

    const QJsonArray arr = doc.array();
    for (int i = 0; i < arr.size() && m_dialogs.size() < kMaxDialogs; ++i) {
        const QJsonObject o = arr.at(i).toObject();
        QVariantMap item;
        item.insert(QStringLiteral("ts"), o.value(QStringLiteral("ts")).toVariant().toLongLong());
        item.insert(QStringLiteral("role"), o.value(QStringLiteral("role")).toString());
        item.insert(QStringLiteral("text"), o.value(QStringLiteral("text")).toString());
        m_dialogs.append(item);
    }
}

void VoiceVM::persistDialogs()
{
    QJsonArray arr;
    for (const QVariant &v : std::as_const(m_dialogs))
        arr.append(QJsonValue::fromVariant(v));
    QSettings settings;
    settings.setValue(QLatin1String(kDialogsKey),
                      QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

void VoiceVM::clearDialogs()
{
    if (m_dialogs.isEmpty())
        return;
    m_dialogs.clear();
    persistDialogs();
    emit dialogsChanged();
}

QString VoiceVM::wakeWord() const
{
    return m_config->wakeWord();
}

void VoiceVM::setWakeWord(const QString &word)
{
    if (word == wakeWord())
        return;
    m_config->setWakeWord(word);
    m_spotter->setWakeWord(m_config->wakeWord());
    emit configChanged();
}

QString VoiceVM::voiceId() const
{
    const QStringList candidates = VoiceConfig::voiceCandidates();
    const int id = m_config->voiceId();
    return (id >= 0 && id < candidates.size()) ? candidates.at(id) : candidates.first();
}

void VoiceVM::setVoiceId(const QString &voiceId)
{
    const QStringList candidates = VoiceConfig::voiceCandidates();
    const int id = candidates.indexOf(voiceId);
    if (id < 0 || id == m_config->voiceId())
        return;
    m_config->setVoiceId(id);
    // W3：切换发音人立即生效（原来只存不应用，设置卡改了没反应）。
    Platform::setVoiceId(VoiceConfig::voiceSid(id));
    emit configChanged();
}

double VoiceVM::speechRate() const
{
    return m_config->speechRate();
}

void VoiceVM::setSpeechRate(double rate)
{
    if (qFuzzyCompare(rate, speechRate()))
        return;
    m_config->setSpeechRate(rate);
    Platform::setSpeechRate(m_config->speechRate());
    emit configChanged();
}

void VoiceVM::say(const QString &text, const QString &tag)
{
    const QString cleaned = VoiceText::clean(text);
    if (cleaned.isEmpty())
        return;

    // 播报时不监听：避免把 TTS 自己的声音当成用户说话。
    // W1：播完由 onSpeakTimer() 恢复监听（原来只停不启，"一直听"只听一句）。
    Platform::stopVoiceListening();
    m_thinkTimer->stop();
    setState(QStringLiteral("speaking"));

    emit speakText(cleaned, tag.isEmpty() ? QStringLiteral("manual") : tag);

    const int durationMs = qBound(1500, cleaned.size() * 200, 15000);
    m_speakTimer->start(durationMs);
}

void VoiceVM::resumeListening()
{
    // W1：只要总开关还开着，播报/思考结束后就把识别重新拉起来。
    // 系统 SpeechRecognizer 每次只识别一句，必须在这里重新 start，否则
    // "持续监听"实际只听第一句。
    if (!m_config->alwaysListening())
        return;
    if (Platform::isAndroid()
            && !Platform::hasPermission(Platform::Permission::Microphone))
        return;
    Platform::startVoiceListening();
    setState(QStringLiteral("listening"));
}

void VoiceVM::cancelSpeech()
{
    m_speakTimer->stop();
    emit cancelSpeechRequested();
    setState(isListening() ? QStringLiteral("listening") : QStringLiteral("idle"));
}

void VoiceVM::startListening()
{
    if (Platform::isAndroid()
            && !Platform::hasPermission(Platform::Permission::Microphone)) {
        Platform::requestPermission(Platform::Permission::Microphone);
        emit toast(QStringLiteral("要先允许使用麦克风，才能一直听着"));
        return;
    }
    if (!Platform::canListen()) {
        emit toast(QStringLiteral("这台设备暂时不能一直听，可以用按住说话"));
        return;
    }
    m_config->setAlwaysListening(true);
    Platform::startListenService();
    Platform::startVoiceListening();
    setState(QStringLiteral("listening"));
}

void VoiceVM::stopListening()
{
    m_config->setAlwaysListening(false);
    Platform::stopVoiceListening();
    Platform::stopListenService();
    m_conversation = false;
    m_thinkTimer->stop();
    setState(QStringLiteral("off"));
}

void VoiceVM::startConversation()
{
    // 按住说话 → agent → 朗读（W2）：这一轮整句话都交给 AG1。
    m_conversation = true;
    if (Platform::isAndroid()
            && !Platform::hasPermission(Platform::Permission::Microphone)) {
        Platform::requestPermission(Platform::Permission::Microphone);
        emit toast(QStringLiteral("要先允许使用麦克风，才能说话"));
        return;
    }
    if (!Platform::canListen()) {
        emit toast(QStringLiteral("这台设备暂时不能听，请打字"));
        return;
    }
    Platform::stopSpeaking();
    Platform::startVoiceListening();
    setState(QStringLiteral("listening"));
}

QStringList VoiceVM::wakeWordCandidates() const
{
    return VoiceConfig::wakeWordCandidates();
}

QStringList VoiceVM::voiceCandidates() const
{
    return VoiceConfig::voiceCandidates();
}

bool VoiceVM::compliant(const QString &text) const
{
    return VoiceText::compliant(text);
}

QString VoiceVM::cleanText(const QString &text) const
{
    return VoiceText::clean(text);
}

bool VoiceVM::available() const
{
    return Platform::canListen();
}

bool VoiceVM::onRecognized(const QString &text)
{
    if (text.trimmed().isEmpty())
        return false;

    // W1：识别到的文字上屏（设置卡/主界面绑 VoiceVM.lastRecognized）。
    setLastRecognized(text.trimmed());

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const VoiceKeyword::Result hit = m_spotter->feed(text, now);

    // 呼救词：ADR-0001，本地直接进 SOS，不经过 agent。
    if (hit.kind == VoiceKeyword::Kind::Sos) {
        m_thinkTimer->stop();
        m_speakTimer->stop();
        // 呼救是最高优先级：灯板立刻切 sos 图案（ADR-0001 永远不砍）。
        emit voiceStateForBoard(QStringLiteral("sos"));
        emit sosWordHeard(hit.word);
        // 呼救播报由 DeviceVM 走 sos 播报，之后恢复监听。
        if (m_config->alwaysListening())
            QTimer::singleShot(0, this, [this] { resumeListening(); });
        else
            setState(QStringLiteral("idle"));
        return true;
    }

    // 唤醒词命中，或这一轮是"按住说话"的对话模式：把整句话交给 AG1。
    if (hit.kind == VoiceKeyword::Kind::Wake || m_conversation) {
        m_conversation = false;
        // 陪伴记录：老人说的这一句留痕（role=elder）。整句保留，便于家属看板还原语境。
        appendDialog(QStringLiteral("elder"), text);
        setState(QStringLiteral("thinking"));
        // W2：角色卡要求超 3 秒就念"嗯，我想想"（原来 5 秒）。
        // 先起兜底定时器再 emit：agent 未配置时会同步回 failed → say() → stop 定时器，
        // 反过来（先 emit 再 start）会让兜底定时器在播报开始后被重新拉起。
        m_thinkTimer->start(3000);
        emit utteranceRecognized(text);
        return true;
    }

    // 背景音里的无关话：不动作，但系统识别器已经停了，必须重新拉起（W1 持续监听）。
    if (m_config->alwaysListening())
        QTimer::singleShot(0, this, [this] { resumeListening(); });
    return false;
}

void VoiceVM::onSpeakTimer()
{
    if (m_state != QStringLiteral("speaking"))
        return;
    // 播完恢复监听：全双工模式下继续听下一句（W1 闸门）。
    if (m_config->alwaysListening())
        resumeListening();
    else
        setState(QStringLiteral("idle"));
}

void VoiceVM::onThinkTimeout()
{
    if (m_state == QStringLiteral("thinking"))
        // W2：角色卡要求超 3 秒就念"嗯，我想想"，原来是 5 秒。
        say(QStringLiteral("嗯，我想想。"), QStringLiteral("manual"));
}
