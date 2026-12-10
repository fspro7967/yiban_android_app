#include "voice_vm.h"

#include "voice/keyword_spotter.h"
#include "voice/voice_config.h"
#include "voice/voice_text.h"
#include "platform/platform.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QQmlEngine>
#include <QTimer>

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
    // 平台层下一句 speak 时按 voiceId 选中文 Voice（见 DeviceVM）。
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
    Platform::stopVoiceListening();
    m_thinkTimer->stop();
    setState(QStringLiteral("speaking"));

    emit speakText(cleaned, tag.isEmpty() ? QStringLiteral("manual") : tag);

    const int durationMs = qBound(1500, cleaned.size() * 200, 15000);
    m_speakTimer->start(durationMs);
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

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const VoiceKeyword::Result hit = m_spotter->feed(text, now);

    // 呼救词：ADR-0001，本地直接进 SOS，不经过 agent。
    if (hit.kind == VoiceKeyword::Kind::Sos) {
        m_thinkTimer->stop();
        setState(QStringLiteral("idle"));
        emit sosWordHeard(hit.word);
        return true;
    }

    // 唤醒词命中，或这一轮是"按住说话"的对话模式：把整句话交给 AG1。
    if (hit.kind == VoiceKeyword::Kind::Wake || m_conversation) {
        m_conversation = false;
        setState(QStringLiteral("thinking"));
        // 先起兜底定时器再 emit：agent 未配置时会同步回 failed → say() → stop 定时器，
        // 反过来（先 emit 再 start）会让兜底定时器在播报开始后被重新拉起。
        m_thinkTimer->start(5000);
        emit utteranceRecognized(text);
        return true;
    }

    // 背景音里的无关话：什么都不做，继续听（误唤醒计数不增加）。
    return false;
}

void VoiceVM::onSpeakTimer()
{
    if (m_state == QStringLiteral("speaking"))
        setState(isListening() ? QStringLiteral("listening") : QStringLiteral("idle"));
}

void VoiceVM::onThinkTimeout()
{
    if (m_state == QStringLiteral("thinking"))
        say(QStringLiteral("嗯，我想想。"), QStringLiteral("manual"));
}
