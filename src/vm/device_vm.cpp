#include "device_vm.h"

#include "app_core.h"
#include "assistant_vm.h"
#include "board_vm.h"
#include "connection_probe.h"
#include "app_settings.h"
#include "facade_errors.h"
#include "http_client.h"
#include "platform.h"
#include "voice_intent.h"
#include "voice_vm.h"
#ifdef Q_OS_ANDROID
#include "alarm_tts.h"   // 离线播报渲染器（src/ 下，仅 Android 编译）
#endif

#include <QDateTime>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QMetaObject>
#include <QSettings>
#include <QSharedPointer>
#include <QNetworkInformation>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QMetaObject>
#include <QRegularExpression>
#include <QTextToSpeech>
#include <QTime>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <limits>

namespace {

// 通知 id 与 Android 侧保持同一套算法（AlarmReceiver::notificationId）：
// 同一个 occurrence 无论从闹钟来还是从进程内来，都覆盖同一条通知。
int notificationIdFor(qint64 occurrenceId)
{
    // 与 AlarmReceiver.notificationId 保持一致
    return static_cast<int>(occurrenceId % std::numeric_limits<int>::max());
}

QString occText(const QVariantMap &occ)
{
    QString text = occ.value(QStringLiteral("dose")).toString();
    const QString note = occ.value(QStringLiteral("note")).toString();
    if (!note.isEmpty())
        text = text.isEmpty() ? note : text + QStringLiteral(" · ") + note;
    if (text.isEmpty())
        text = QStringLiteral("到点该做了");
    return text;
}

#ifdef Q_OS_ANDROID
// 到点播报念的整句：标题 + 剂量
QString alarmAnnouncement(const QVariantMap &occ)
{
    const QString title = occ.value(QStringLiteral("title")).toString();
    const QString body = occText(occ);
    return body.isEmpty() ? title : title + QStringLiteral("。") + body;
}
#endif

} // namespace

DeviceVM::DeviceVM(QObject *parent)
    : QObject(parent)
{
    AppSettings *settings = AppSettings::instance();
    m_voiceEnabled = settings->voiceEnabled();
    m_nightQuiet = settings->nightQuiet();
    m_speechRate = settings->speechRate();
    m_speechPitch = settings->speechPitch();
    // TTS 可能在 Java 侧先初始化（闹钟服务），这里把持久化的语速/音调同步下去。
    Platform::setSpeechRate(m_speechRate);
    Platform::setSpeechPitch(m_speechPitch);
    m_paired = settings->paired();
    m_role = settings->role();
    m_serverUrl = settings->serverUrl();
    m_hasToken = !settings->token().trimmed().isEmpty();

    m_http = new NetworkHttpClient(this);
    connect(m_http, &HttpClient::reply, this,
            [this](quint64 id, int status, const QJsonObject &body) {
                if (id != 0 && id == m_testRequestId) {
                    handleTestReply(id, status, body);
                    return;
                }
                handlePairReply(id, status, body);
            });
    connect(m_http, &HttpClient::failed, this, [this](quint64 id, const QString &code) {
        if (id != 0 && id == m_testRequestId) {
            handleTestFailed(id, code);
            return;
        }
        handlePairFailed(id, code);
    });

    // Android 上不建 qtts：多数国产 ROM 上 availableEngines() 是空的。
    // Android 用自带的声音（m_alarmTts），用不了时才走系统 TTS（Platform::speak）。
    if (!Platform::isAndroid()) {
        m_tts = new QTextToSpeech(this);
        connect(m_tts, &QTextToSpeech::stateChanged, this, [this](QTextToSpeech::State) {
            emit audioChanged();
        });
        if (!m_tts->availableEngines().isEmpty()) {
            m_tts->setLocale(QLocale(QLocale::Chinese, QLocale::China));
            m_tts->setRate(m_speechRate - 1.0); // B2-7：0.9 → -0.1，与 Android 倍率对齐
        }
    }

    m_speakTimer = new QTimer(this);
    m_speakTimer->setSingleShot(true);
    connect(m_speakTimer, &QTimer::timeout, this, [this] {
        // 还在念：再等等。念完会开麦听回答，早了会听到自己的声音。
        // 上限是兜底：系统 TTS 没有引擎时会一直说"在念"；自带声音能准确知道念完没有，放宽些。
        const bool talking = Platform::isSpeaking();
        if (talking && m_speakClock.elapsed() < (m_ownVoice ? 60000 : 20000)) {
            m_speakTimer->start(150);
            return;
        }
        if (talking && m_ownVoice) {
            stopSpeaking();
            return;
        }
        m_ownVoice = false;
        m_speaking = false;
        emit audioChanged();
    });

    // 语音呼救的"来源"标记 15 秒后清掉；每次重新喊都会 restart，不会被上一轮的定时器提前清（S-4）
    m_pendingVoiceSosTimer = new QTimer(this);
    m_pendingVoiceSosTimer->setSingleShot(true);
    connect(m_pendingVoiceSosTimer, &QTimer::timeout, this, [this] {
        m_pendingVoiceSos = false;
    });

    AppCore *core = AppCore::instance();
    connect(core, &AppCore::toast, this, &DeviceVM::toast);
    connect(core, &AppCore::demoModeChanged, this, &DeviceVM::demoModeChanged);
    connect(core, &AppCore::reminderDue, this, &DeviceVM::onReminderDue);
    // 计划/状态一变就重排闹钟：确认、推迟、删除、新增都要让系统里的闹钟跟着变，
    // 否则会出现"已经确认了，锁屏十点还是响"。
    connect(core, &AppCore::occurrencesChanged, this,
            [this] { QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms); });
    connect(core, &AppCore::plansChanged, this,
            [this] { QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms); });
    // X-1（方案 B）：升级链由 B2 的 DeviceVM 订阅，不依赖提醒页是否打开。
    // AppCore::advanceEscalation 只在等级真正变化时 emit，escalate(id) 本身不再 emit，
    // 因此这里只认 level==3 且只调用一次 sos(3)；QML 按约定不调，避免拨两次。
    connect(core, &AppCore::escalationChanged, this, [this](qint64, int level) {
        if (level == 3)
            QTimer::singleShot(0, this, [this] { sos(3); });
    });
    // B2-6：板子呼救键和手动 SOS 走同一条路径（拨号/短信/云端 escalate）。
    connect(BoardVM::instance(), &BoardVM::boardSosRequested, this,
            [this] { sos(1); });

    m_permissionCache = Platform::grantedLabels();
    m_permissionDiagnostics = Platform::permissionDiagnostics();
    // 联网状态直接听系统的：Android 上是 ConnectivityManager，桌面是 NetworkManager。
    // 后端加载不了（极少数定制系统、无 NetworkManager 的桌面）时保持 unknown，不假装在线。
    m_networkInfoReady = QNetworkInformation::loadBackendByFeatures(
                             QNetworkInformation::Feature::Reachability)
                         || QNetworkInformation::loadDefaultBackend();
    if (QNetworkInformation *info = m_networkInfoReady ? QNetworkInformation::instance() : nullptr) {
        connect(info, &QNetworkInformation::reachabilityChanged, this, &DeviceVM::networkChanged);
        connect(info, &QNetworkInformation::transportMediumChanged, this, &DeviceVM::networkChanged);
        connect(info, &QNetworkInformation::isBehindCaptivePortalChanged,
                this, &DeviceVM::networkChanged);
    }

    // 进出安静时段时要通知界面，并打断正在进行的播报。
    m_quietActive = nightQuietNow();

    m_tickTimer = new QTimer(this);
    m_tickTimer->setInterval(2000);
    connect(m_tickTimer, &QTimer::timeout, this, &DeviceVM::tick);
    m_tickTimer->start();

    // B2-9：VoiceVM 把"说话确认"听到的原始文本送回，这里做意图判定和业务动作。
    connect(VoiceVM::instance(), &VoiceVM::confirmHeard, this, &DeviceVM::onVoiceResult);

    // AG2 第二阶段：所有出声先走 VoiceVM.say() 清洗，再经 speechRequested 回到 doSpeak() 真正出声。
    // 这样提醒播报、关怀话术、助手回复共用同一套"≤2句≤40字、不念符号"的口径。
    connect(VoiceVM::instance(), &VoiceVM::speechRequested, this,
            [this](const QString &text, const QString &tag) {
                doSpeak(text, tag);
                // 夜间安静 / 语音关闭等被拦下时没真正出声，别让 VoiceVM 停在 speaking。
                if (!m_speaking)
                    VoiceVM::instance()->handleSpeechFinished();
            });
    connect(VoiceVM::instance(), &VoiceVM::speechCancelled,
            this, &DeviceVM::stopSpeaking);
    // 语音后端准备失败 / 麦克风打不开：写操作日志，同一个错误只弹一次提示（审计 B-8）。
    connect(VoiceVM::instance(), &VoiceVM::failed, this,
            [this](const QString &code, const QString &message) {
                AppCore::instance()->logOperation(QStringLiteral("语音"), message);
                if (m_lastVoiceFailure == code)
                    return;
                m_lastVoiceFailure = code;
                emit toast(message);
            });
    // 语音恢复在听了：同一种错误下次还可以再提示一次（审计第二轮 P2-9：m_lastVoiceFailure 永不重置）
    connect(VoiceVM::instance(), &VoiceVM::stateChanged, this, [this] {
        if (VoiceVM::instance()->state() == QLatin1String("listening"))
            m_lastVoiceFailure.clear();
    });
    // 播报结束（m_speakTimer 估算时长后复位 speaking）同步告诉 VoiceVM，恢复监听状态。
    // 不再用 state() == "speaking" 判断：播报中关掉开关时状态会先变，播完就再也不复位（审计 B-4）。
    connect(this, &DeviceVM::audioChanged, this, [this] {
        if (!m_speaking)
            VoiceVM::instance()->handleSpeechFinished();
    });

    // AG1 × AG2 对话闭环（原交接点，此处接通）：
    //   AG2 听懂的一句 → AssistantVM.ask() → replyReady → VoiceVM.say() 清洗 → TTS。
    // 只连信号，不改 AG1 的 AssistantVM 文件；两侧 facade 的冻结签名都不动。
    // W2 延迟实测：记下发出到回复的真实耗时，不再靠脚本模拟的"≤3s 3/3"。
    // QElapsedTimer 不接受 parent，用 shared_ptr 让两个 lambda 共享同一实例。
    auto askedAt = QSharedPointer<QElapsedTimer>::create();
    connect(VoiceVM::instance(), &VoiceVM::utteranceRecognized, this,
            [this, askedAt](const QString &text) {
                askedAt->restart();
                // 陪伴记录：老人说的这一句留痕（role=elder）。
                AppCore::instance()->appendCompanionDialog(QStringLiteral("elder"), text);
                m_askingByVoice = true;
                AssistantVM::instance()->ask(text);
                m_askingByVoice = false;
            });
    // 上一句大模型还没回完：打字的看弹出提示就行，说话的要念出来，不然像没听见。
    connect(AssistantVM::instance(), &AssistantVM::commandRejected, this,
            [this](const QString &code, const QString &message) {
                if (m_askingByVoice && code == QLatin1String("ai_busy"))
                    VoiceVM::instance()->say(message, QStringLiteral("assistant-chat"));
            });
    connect(VoiceVM::instance(), &VoiceVM::utteranceListening,
            AssistantVM::instance(), &AssistantVM::restartAnswerTimer);
    connect(AssistantVM::instance(), &AssistantVM::replyReady, this,
            [askedAt](const QString &, const QString &reply) {
                const qint64 ms = askedAt->isValid() ? askedAt->elapsed() : -1;
                AppCore::instance()->logOperation(
                    QStringLiteral("语音"),
                    QStringLiteral("Agent 响应耗时 %1ms（目标 ≤3000ms）").arg(ms));
                // 陪伴记录：助手这一句留痕（role=agent），与上面的 elder 成对。
                // 只记成功回复；failed（未配置/网络错）是错误提示，不是对话。
                AppCore::instance()->appendCompanionDialog(QStringLiteral("agent"), reply);
                // -chat：喊醒后聊的，念完接着听下一句；打字问的不会开麦。
                VoiceVM::instance()->say(reply, QStringLiteral("assistant-chat"));
            });
    // 老人道别了：先结束连续对话，随后的 replyReady 念完就不再听。
    connect(AssistantVM::instance(), &AssistantVM::chatEnded,
            VoiceVM::instance(), &VoiceVM::endChat);
    // 失败（未配置 / 网络错）也念出来，否则会一直停在 thinking 等 5 秒兜底。
    // 念完不接着听：下一句多半还是失败，免得反复报错。
    connect(AssistantVM::instance(), &AssistantVM::failed, this,
            [](const QString &message) {
                VoiceVM::instance()->say(message, QStringLiteral("assistant"));
            });

    // 呼救词走 Main.qml 的 startCrisisSos()，保留 5 秒可取消倒计时。
    // 上次电话或短信请求获平台受理后冷却 60 秒，调系统时间不影响计时。
    connect(VoiceVM::instance(), &VoiceVM::sosWordHeard, this, [this](const QString &word) {
        if (m_voiceSosCooldown.isValid() && m_voiceSosCooldown.elapsed() < 60000) {
            AppCore::instance()->logOperation(
                QStringLiteral("呼救"),
                QStringLiteral("60 秒内重复的语音呼救「%1」，已忽略").arg(word));
            return;
        }
        // 没填紧急联系人也要帮到底：Main.qml 会改走 120 倒计时（和危机问答一致），并念出来。
        const bool hasContact = !AppCore::instance()->caregiverPhone().trimmed().isEmpty();
        m_voiceSosWord = word;
        m_pendingVoiceSos = true;
        // 兜底：如果 startSos() 因为倒计时已开等原因直接返回，15 秒后清掉来源标记，
        // 否则下一次按钮呼救的短信会写成"手机听到…喊救命"（审计第二轮 P1-4）。
        // 用成员定时器 restart，重新喊时不会被上一轮提前清掉（第三轮 S-4）。
        m_pendingVoiceSosTimer->start(15000);
        AppCore::instance()->logOperation(
            QStringLiteral("呼救"), (hasContact ? QStringLiteral("识别到呼救词「%1」，进入呼救倒计时")
                                                  : QStringLiteral("识别到呼救词「%1」，没有紧急联系人，进入拨打 120 倒计时"))
                                          .arg(word));
        emit voiceSosRequested(word);
        // 灭屏 / 切到后台时用户看不到倒计时也取消不了：用全屏通知把倒计时页拉到前台
        // （审计 PR #18 第二轮 P1-3）。前台时不发，免得平白多一条通知。
        QGuiApplication *gui = qobject_cast<QGuiApplication *>(QCoreApplication::instance());
        if (!gui || gui->applicationState() != Qt::ApplicationActive) {
            Platform::notify(9002, QStringLiteral("紧急呼救"),
                             hasContact ? QStringLiteral("听到呼救词，5 秒后联系家人，点开可取消")
                                        : QStringLiteral("听到呼救词，5 秒后打开 120 拨号，点开可取消"),
                             true);
        }
    });

    // 陪伴记录上云：对话由上面两根线攒进 AppCore，SyncVM 防抖上传、成功后清空。
    // 待传对话持久化在 QSettings，App 被杀后重启还能补传；AppCore 本身不碰 QSettings。
    {
        const QByteArray raw = QSettings().value(QStringLiteral("companion/dialogs")).toByteArray();
        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        if (doc.isArray())
            AppCore::instance()->setCompanionDialogs(doc.array().toVariantList());
    }
    connect(AppCore::instance(), &AppCore::companionDialogsChanged, this, [] {
        const QVariantList dialogs = AppCore::instance()->companionDialogs();
        QSettings settings;
        if (dialogs.isEmpty())
            settings.remove(QStringLiteral("companion/dialogs"));
        else
            settings.setValue(QStringLiteral("companion/dialogs"),
                              QJsonDocument(QJsonArray::fromVariantList(dialogs))
                                  .toJson(QJsonDocument::Compact));
    });
    // 上传成功后如实记一行日志（AG2 的 VoiceVM 在 main 上已无 dialogs()，取 main 侧）。
    connect(AppCore::instance(), &AppCore::companionUploaded, this, [](const QString &storedAt) {
        AppCore::instance()->logOperation(
            QStringLiteral("陪伴记录"),
            QStringLiteral("已归档到云端（%1），本地保留最近对话").arg(storedAt));
    });

    // 启动后先排一次今天剩下的闹钟（AppCore 的 occurrence 是构造完才有的）
    QTimer::singleShot(1500, this, &DeviceVM::rescheduleAlarms);

    // Android 13+ 通知权限：第一次启动问一次，不问就永远收不到到点提醒
    if (Platform::isAndroid() && !Platform::hasPermission(Platform::Permission::Notifications)) {
        QTimer::singleShot(2500, this, &DeviceVM::requestNotificationPermission);
    }

    // 启动时打一行诊断：真机上"闹钟不响"九成能从这行看出原因
    if (Platform::isAndroid()) {
        qInfo().noquote() << "[平台诊断]" << Platform::diagnostics();
    }

    // 自带的声音：把仓库里的模型提取出来加载，给每条提醒预渲染播报 WAV，
    // 助手回话、"再听一遍"这些也用它现场说。不依赖手机装了什么语音引擎。
    // 仅 Android 编译（桌面没有 sherpa 库，见 CMakeLists 的 SPEECH_SOURCES）。
#ifdef Q_OS_ANDROID
    m_alarmTts = new AlarmTtsRenderer(this);
    connect(m_alarmTts, &AlarmTtsRenderer::rendered, this,
            [](qint64 id, const QString &path) {
                qDebug().noquote() << "AlarmTts: 提醒" << id
                                   << (path.isEmpty() ? "渲染失败（到点走系统 TTS 兜底）"
                                                      : "已渲染 " + path);
            });
    connect(m_alarmTts, &AlarmTtsRenderer::speechPcm, this,
            [this](const QByteArray &pcm, int sampleRate) {
                if (!m_ownVoice)
                    return;      // 播放端已经被别的声音顶掉了
                m_ownVoiceHeard = true;
                Platform::writeVoice(pcm, sampleRate);
            });
    connect(m_alarmTts, &AlarmTtsRenderer::speechDone, this, [this](bool ok) {
        if (!m_ownVoice)
            return;
        if (ok || m_ownVoiceHeard) {
            Platform::endVoice();
            return;
        }
        // 一点声音都没出来：换系统 TTS 重说，呼救这类话不能哑掉
        qWarning() << "自带的声音合成失败，改用系统 TTS";
        m_ownVoice = false;
        Platform::stopSpeaking();
        if (Platform::canSpeak()) {
            Platform::speak(m_ownVoiceText);
            startSpeakTimer(m_ownVoiceText);
        }
    });
    // 就绪后管理页的"没找到中文语音引擎"提示要收起来
    connect(m_alarmTts, &AlarmTtsRenderer::readyChanged, this, [this] {
        emit voiceChanged();
    });
    m_alarmTts->start();
#endif
}

// ---------------------------------------------------------------- 周期检查

void DeviceVM::tick()
{
    const bool quiet = nightQuietNow();
    if (quiet != m_quietActive) {
        m_quietActive = quiet;
        if (quiet)
            stopSpeaking();
        emit voiceChanged();
    }
    refreshPermissions();
    refreshToken();
    // 联网状态不用轮询：QNetworkInformation 的信号直接接到 networkChanged（见构造函数）

    // 网络日志：2 秒同步一次就够看，管理页打开时不会漏掉任何一次交换
    const QStringList log = NetworkLog::recent();
    if (log != m_networkLog) {
        m_networkLog = log;
        emit networkLogChanged();
    }
}

void DeviceVM::refreshPermissions()
{
    const QStringList current = Platform::grantedLabels();
    const QVariantList diagnostics = Platform::permissionDiagnostics();
    if (current == m_permissionCache && diagnostics == m_permissionDiagnostics)
        return;
    m_permissionCache = current;
    m_permissionDiagnostics = diagnostics;

    // AG2：麦克风从"没授权"变成"已授权"时，让 VoiceVM 重试开麦（审计 PR #18 A-2）。
    // 系统申请权限没有结果回调，这里是最可靠的发现点。
    const bool micGranted = Platform::hasPermission(Platform::Permission::Microphone);
    const bool justGranted = micGranted && !m_micGranted;
    m_micGranted = micGranted;

    emit permissionChanged();
    // B2-9：麦克风权限变化会改变 voiceAvailable，通知 QML 重算绑定。
    emit voiceChanged();
    if (justGranted && VoiceVM::instance()->enabled())
        QMetaObject::invokeMethod(VoiceVM::instance(), "retryListening", Qt::QueuedConnection);
}

void DeviceVM::refreshToken()
{
    const bool hasToken = !AppSettings::instance()->token().trimmed().isEmpty();
    if (hasToken == m_hasToken)
        return;
    m_hasToken = hasToken;
    emit tokenChanged();
}

// ---------------------------------------------------------------- 属性

bool DeviceVM::audioReady() const
{
#ifdef Q_OS_ANDROID
    if (m_alarmTts && m_alarmTts->isReady())
        return true;
#endif
    if (Platform::isAndroid())
        return Platform::canSpeak();
    return m_tts && !m_tts->availableEngines().isEmpty();
}

bool DeviceVM::speaking() const
{
    if (Platform::isAndroid())
        return m_speaking;
    return m_tts && m_tts->state() == QTextToSpeech::Speaking;
}

QStringList DeviceVM::permissions() const
{
    return m_permissionCache;
}

bool DeviceVM::nightQuietNow() const
{
    const int hour = QTime::currentTime().hour();
    return m_nightQuiet && (hour >= 22 || hour < 7);
}

void DeviceVM::setVoiceEnabled(bool on)
{
    if (m_voiceEnabled == on)
        return;
    m_voiceEnabled = on;
    AppSettings::instance()->setVoiceEnabled(on);
    if (!on)
        stopSpeaking();
    AppCore::instance()->logOperation(QStringLiteral("设置"),
                                      on ? QStringLiteral("打开语音播报") : QStringLiteral("关闭语音播报"));
    emit voiceChanged();
    // 已经排进系统的闹钟还带着旧的"要不要播报"标记，重排一遍才生效
    QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms);
}

void DeviceVM::setSpeechRate(double rate)
{
    if (rate < 0.5 || rate > 2.0 || qFuzzyCompare(m_speechRate, rate))
        return;
    m_speechRate = rate;
    AppSettings::instance()->setSpeechRate(rate);
    Platform::setSpeechRate(rate); // Android 已初始化的 TTS 立即变速
    if (m_tts)
        m_tts->setRate(rate - 1.0); // 桌面 QTextToSpeech 的 rate 是 -1.0~1.0
    AppCore::instance()->logOperation(QStringLiteral("设置"),
                                      QStringLiteral("播报语速改为 %1").arg(rate));
    emit voiceChanged();
    // 到点播报走预渲染的离线 WAV，语速变了要重新渲染才能"下一条立即生效"。
    QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms);
}

void DeviceVM::setSpeechPitch(double pitch)
{
    if (pitch < 0.5 || pitch > 2.0 || qFuzzyCompare(m_speechPitch, pitch))
        return;
    m_speechPitch = pitch;
    AppSettings::instance()->setSpeechPitch(pitch);
    Platform::setSpeechPitch(pitch);
    AppCore::instance()->logOperation(QStringLiteral("设置"),
                                      QStringLiteral("播报音调改为 %1").arg(pitch));
    emit voiceChanged();
    QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms);
}

QStringList DeviceVM::chineseVoices() const
{
    return Platform::chineseVoices();
}

bool DeviceVM::deviceOwner() const
{
    return Platform::isDeviceOwner();
}

bool DeviceVM::chineseVoiceMissing() const
{
#ifdef Q_OS_ANDROID
    // 有自带的声音就用不着系统引擎
    if (m_alarmTts && m_alarmTts->isReady())
        return false;
#endif
    return Platform::chineseVoiceMissing();
}

void DeviceVM::setNightQuiet(bool on)
{
    if (m_nightQuiet == on)
        return;
    m_nightQuiet = on;
    AppSettings::instance()->setNightQuiet(on);
    m_quietActive = nightQuietNow();
    if (m_quietActive)
        stopSpeaking();
    AppCore::instance()->logOperation(QStringLiteral("设置"),
                                      on ? QStringLiteral("打开夜间安静") : QStringLiteral("关闭夜间安静"));
    emit voiceChanged();
    // 夜间安静的"只亮屏"标记要写进每条闹钟里，开关一变就必须重排
    QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms);

    // 白天打开这个开关时界面上看不出任何变化，容易被当成"开关没用"。
    // 这里明说一句什么时候生效，省掉一次"夜间安静无效"的误报。
    if (on && !m_quietActive) {
        emit toast(QStringLiteral("夜间安静已打开，22:00 起自动生效"));
    } else if (on) {
        emit toast(QStringLiteral("夜间安静已生效：到点只亮屏，不出声"));
    }
}

bool DeviceVM::demoMode() const
{
    return AppCore::instance()->demoMode();
}

void DeviceVM::setDemoMode(bool on)
{
    AppCore::instance()->setDemoMode(on);
    QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms);
}

QString DeviceVM::networkStatus() const
{
    const QNetworkInformation *info = m_networkInfoReady ? QNetworkInformation::instance() : nullptr;
    if (!info)
        return QStringLiteral("unknown");
    switch (info->reachability()) {
    case QNetworkInformation::Reachability::Online:
        return info->isBehindCaptivePortal() ? QStringLiteral("portal") : QStringLiteral("online");
    case QNetworkInformation::Reachability::Site:
    case QNetworkInformation::Reachability::Local:
        return info->isBehindCaptivePortal() ? QStringLiteral("portal") : QStringLiteral("limited");
    case QNetworkInformation::Reachability::Disconnected:
        return QStringLiteral("offline");
    case QNetworkInformation::Reachability::Unknown:
        break;
    }
    return QStringLiteral("unknown");
}

QString DeviceVM::networkType() const
{
    const QNetworkInformation *info = m_networkInfoReady ? QNetworkInformation::instance() : nullptr;
    if (!info || !info->supports(QNetworkInformation::Feature::TransportMedium))
        return QString();
    switch (info->transportMedium()) {
    case QNetworkInformation::TransportMedium::WiFi:
        return QStringLiteral("Wi-Fi");
    case QNetworkInformation::TransportMedium::Cellular:
        return QStringLiteral("移动数据");
    case QNetworkInformation::TransportMedium::Ethernet:
        return QStringLiteral("有线网络");
    case QNetworkInformation::TransportMedium::Bluetooth:
        return QStringLiteral("蓝牙");
    case QNetworkInformation::TransportMedium::Unknown:
        break;
    }
    return QString();
}

bool DeviceVM::saveNetwork(const QString &serverUrl)
{
    const QString trimmed = normalizeServerUrl(serverUrl);
    if (trimmed.isEmpty()) {
        emit commandRejected(QStringLiteral("bad_server_url"),
                             QStringLiteral("服务器地址要以 http:// 或 https:// 开头，且长度在 12–200 之间"));
        return false;
    }

    m_serverUrl = trimmed;
    AppCore::instance()->logOperation(QStringLiteral("管理"),
                                      QStringLiteral("保存服务器地址：%1").arg(trimmed));
    AppSettings::instance()->setServerUrl(trimmed);
    emit networkChanged();
    emit toast(QStringLiteral("服务器地址已保存：") + trimmed);
    return true;
}

bool DeviceVM::saveToken(const QString &token)
{
    const QString trimmed = token.trimmed();
    if (trimmed.isEmpty()) {
        AppSettings::instance()->clearToken();
        AppSettings::instance()->setPairing(false, QString());
        m_hasToken = false;
        emit tokenChanged();
        emit pairingChanged();
        emit toast(QStringLiteral("令牌已清除，请重新配对"));
        return true;
    }
    if (trimmed.length() < 8 || trimmed.length() > 256) {
        emit commandRejected(QStringLiteral("bad_token"),
                             QStringLiteral("令牌长度不对，请复制完整的 ses-… 令牌"));
        return false;
    }

    AppSettings::instance()->setToken(trimmed);
    // 新令牌 = 新会话：游标归零，下一轮全量重拉，避免旧游标漏数据。
    AppSettings::instance()->setStateSeq(0);
    AppSettings::instance()->setPlansSeq(0);
    AppSettings::instance()->setLastSyncTs(0);
    AppSettings::instance()->setPairing(true, m_role);
    m_paired = true;
    m_hasToken = true;
    emit tokenChanged();
    emit pairingChanged();
    emit toast(QStringLiteral("令牌已保存，点\"测试连接\"确认能不能收到数据"));
    return true;
}

bool DeviceVM::testingConnection() const
{
    return (m_probe && m_probe->busy()) || m_testRequestId != 0;
}

void DeviceVM::finishTest(bool ok, const QString &message)
{
    AppCore::instance()->logOperation(
        QStringLiteral("管理"), QStringLiteral("测试连接 %1：%2").arg(m_probeUrl, message));
    emit connectionTested(ok, message);
}

void DeviceVM::testConnection(const QString &serverUrl)
{
    if (testingConnection())
        return;

    const QString trimmed = serverUrl.trimmed();
    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty()
        || (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http"))) {
        emit connectionTested(false,
                              QStringLiteral("服务器地址要以 http:// 或 https:// 开头，后面跟上域名或 IP"));
        return;
    }

    if (!m_probe) {
        m_probe = new ConnectionProbe(this);
        connect(m_probe, &ConnectionProbe::busyChanged, this, &DeviceVM::testingConnectionChanged);
        connect(m_probe, &ConnectionProbe::finished, this,
                [this](bool reachable, int, int elapsedMs, const QString &, const QString &message) {
            if (!reachable) {
                finishTest(false, message);
                return;
            }
            // 第二步：测的就是同步用的地址、手上又有令牌，就带令牌拉一次 /state。
            // 只探连通的话，令牌过期也会报"连接正常"，联调时分不清是没发出去还是被拒了。
            if (m_http && m_hasToken && normalizeServerUrl(m_probeUrl) == m_serverUrl) {
                QUrlQuery query;
                query.addQueryItem(QStringLiteral("since"), QStringLiteral("0"));
                m_testRequestId = m_http->getJson(QStringLiteral("/state"), query);
                if (m_testRequestId != 0) {
                    emit testingConnectionChanged();
                    return;
                }
            }
            finishTest(true, QStringLiteral("%1，用时 %2 毫秒").arg(message).arg(elapsedMs));
        });
    }
    m_probeUrl = trimmed;
    m_probe->start(url);
}

void DeviceVM::handleTestReply(quint64 requestId, int status, const QJsonObject &body)
{
    if (requestId != m_testRequestId)
        return;
    m_testRequestId = 0;
    emit testingConnectionChanged();

    if (status >= 200 && status < 300) {
        const int count = body.value(QStringLiteral("occurrences")).toArray().size();
        finishTest(true,
                   QStringLiteral("连接正常：服务器可达、令牌有效，下发 %1 条提醒状态").arg(count));
        return;
    }
    if (status == 401) {
        finishTest(false, QStringLiteral("服务器可达，但令牌无效：请重新配对或换一个令牌"));
        return;
    }
    const QString detail = body.value(QStringLiteral("detail")).toString();
    finishTest(false,
               QStringLiteral("服务器可达，但同步接口返回 %1%2")
                   .arg(status)
                   .arg(detail.isEmpty() ? QString() : QStringLiteral("：") + detail));
}

void DeviceVM::handleTestFailed(quint64 requestId, const QString &code)
{
    if (requestId != m_testRequestId)
        return;
    m_testRequestId = 0;
    emit testingConnectionChanged();
    finishTest(false,
               code == QStringLiteral("offline")
                   ? QStringLiteral("服务器可达，但同步请求没发出去：设备显示离线")
                   : QStringLiteral("服务器可达，但同步请求失败：地址/端口不对或请求超时"));
}

// ---------------------------------------------------------------- 配对

void DeviceVM::pair(const QString &code, const QString &role)
{
    static const QRegularExpression sixDigits(QStringLiteral("\\d{6}"));
    if (!sixDigits.match(code.trimmed()).hasMatch()) {
        emit commandRejected(QStringLiteral("bad_pair_code"),
                             facadeErrorText(QStringLiteral("bad_pair_code")));
        return;
    }
    if (m_pairing || m_paired)
        return;

    const QString targetRole = role.isEmpty() ? QStringLiteral("elder") : role;

    // 后端还没部署时也要能演示：先按本机配对，联网后再补传。
    if (!m_http || !m_http->isOnline()) {
        m_role = targetRole;
        finishPair(true, targetRole, QStringLiteral("offline"));
        return;
    }

    QJsonObject body;
    // CareMate 后端读 pair_code，参考服务端读 code：两个键都带上，双端兼容
    body.insert(QStringLiteral("pair_code"), code.trimmed());
    body.insert(QStringLiteral("code"), code.trimmed());
    body.insert(QStringLiteral("role"), targetRole);
    body.insert(QStringLiteral("device_id"), AppSettings::instance()->deviceId());

    m_pairing = true;
    m_pairRequestId = m_http->postJson(QStringLiteral("/pair"), body);

    // 兜底：请求万一没回来（代理吞包、服务端挂住），20 秒后解除"配对中"，
    // 让人还能再试一次，而不是一直没反应。
    const quint64 pending = m_pairRequestId;
    QTimer::singleShot(20000, this, [this, pending] {
        if (m_pairing && m_pairRequestId == pending) {
            m_pairing = false;
            m_pairRequestId = 0;
            emit commandRejected(QStringLiteral("offline"),
                                 QStringLiteral("网络不给力，配对没成功，请再试一次"));
        }
    });
}

void DeviceVM::handlePairReply(quint64 requestId, int status, const QJsonObject &body)
{
    if (requestId == 0 || requestId != m_pairRequestId)
        return;

    if (status < 200 || status >= 300) {
        if (status == 429) {
            // CareMate 配对限速：同一来源 10 分钟最多 10 次
            finishPair(false, m_role,
                       QStringLiteral("配对尝试太频繁，请 10 分钟后再试"));
            return;
        }
        const QString detail = body.value(QStringLiteral("detail")).toString();
        if (status == 404 && detail.contains(QStringLiteral("pair_code"))) {
            finishPair(false, m_role,
                       QStringLiteral("配对码不存在，请找管理员要新的 6 位配对码"));
            return;
        }
        // 401/404/409 对用户来说都是"这个码配不上"，但带上服务端原因好排查。
        finishPair(false, m_role,
                   detail.isEmpty() ? facadeErrorText(QStringLiteral("bad_pair_code"))
                                    : detail);
        return;
    }

    const QString token = body.value(QStringLiteral("token")).toString();
    if (token.trimmed().isEmpty()) {
        // 200 却没给令牌：不能标记配对成功，否则之后每次同步都是 401。
        finishPair(false, m_role, QStringLiteral("服务器没有返回令牌，请稍后重试"));
        return;
    }
    AppSettings::instance()->setToken(token);
    m_hasToken = true;
    emit tokenChanged();

    // 新令牌 = 新会话：游标归零，下一轮从服务端全量拉计划与状态
    AppSettings::instance()->setStateSeq(0);
    AppSettings::instance()->setPlansSeq(0);
    AppSettings::instance()->setLastSyncTs(0);

    // 云端带回的老人/家属档案：写进 AppCore，QML 三个页面都读它
    AppCore::instance()->setProfile(
        body.value(QStringLiteral("elder_name")).toString(),
        body.value(QStringLiteral("caregiver_name")).toString(),
        body.value(QStringLiteral("caregiver_phone")).toString());

    const QString role = body.value(QStringLiteral("role")).toString();
    finishPair(true, role.isEmpty() ? m_role : role, QString());
}

void DeviceVM::handlePairFailed(quint64 requestId, const QString &code)
{
    if (requestId == 0 || requestId != m_pairRequestId)
        return;

    if (code == QStringLiteral("offline")) {
        // 演示路径：没网也让人能走完配对流程，界面不该卡在"配对中"
        finishPair(true, m_role, QStringLiteral("offline"));
        return;
    }
    finishPair(false, m_role, facadeErrorText(QStringLiteral("bad_pair_code")));
}

void DeviceVM::finishPair(bool ok, const QString &role, const QString &reason)
{
    m_pairing = false;
    m_pairRequestId = 0;

    if (!ok) {
        emit commandRejected(QStringLiteral("bad_pair_code"),
                             reason.isEmpty() ? facadeErrorText(QStringLiteral("bad_pair_code"))
                                              : reason);
        return;
    }

    m_paired = true;
    if (!role.isEmpty())
        m_role = role;
    AppSettings::instance()->setPairing(true, m_role);
    AppCore::instance()->logOperation(QStringLiteral("设置"), QStringLiteral("完成配对"));
    emit pairingChanged();

    const QString name = AppCore::instance()->caregiverName();
    const QString who = name.isEmpty() ? QStringLiteral("家人") : name;
    if (reason == QStringLiteral("offline")) {
        emit toast(QStringLiteral("已在本机配对（离线），联网后自动补传"));
    } else {
        emit toast(QStringLiteral("已和 %1 配对").arg(who));
    }

    // 配对是这个应用唯一的"初始化"时刻：在这里要电话/短信权限最自然，
    // 也避免老人第一次按呼救时才弹框（那时候已经来不及解释了）。
    if (Platform::isAndroid()) {
        if (!Platform::hasPermission(Platform::Permission::Phone)) {
            QTimer::singleShot(600, this, [this] {
                Platform::requestPermission(Platform::Permission::Phone);
            });
        }
        if (!Platform::hasPermission(Platform::Permission::Sms)) {
            // 系统一次只处理一个权限弹窗，错开一点，否则第二个请求会被丢掉
            QTimer::singleShot(1600, this, [this] {
                Platform::requestPermission(Platform::Permission::Sms);
            });
        }
    }
}

void DeviceVM::unpair()
{
    if (!m_paired)
        return;
    m_paired = false;
    AppCore::instance()->logOperation(QStringLiteral("设置"), QStringLiteral("取消配对"));
    m_role = QStringLiteral("elder");
    AppSettings::instance()->setPairing(false, m_role);
    AppSettings::instance()->clearToken();
    emit pairingChanged();
    emit toast(QStringLiteral("已取消配对"));
}

// ---------------------------------------------------------------- 语音

namespace {
// AG2：用户主动触发的应答（唤醒"我在"、呼救、助手回复）不受"语音播报"开关限制。
// 关掉播报只应该管到点自动提醒，否则喊醒没声音，用户以为坏了（审计 PR #18 A-3）。
bool isInteractiveTag(const QString &tag)
{
    return tag.startsWith(QStringLiteral("manual"))
            || tag.startsWith(QStringLiteral("sos"))
            || tag.startsWith(QStringLiteral("assistant"));
}
} // namespace

void DeviceVM::speak(const QString &text, const QString &tag)
{
    if (text.trimmed().isEmpty())
        return;
    if (!m_voiceEnabled && !isInteractiveTag(tag))
        return;
    // AG2 第二阶段：统一出声出口。夜间安静 / 重复抑制的判定留在这里，
    // 风格清洗和"播报时不监听"在 VoiceVM.say() 里做一次。
    VoiceVM::instance()->say(text, tag);
}

void DeviceVM::doSpeak(const QString &text, const QString &tag)
{
    if (text.trimmed().isEmpty())
        return;
    if (!m_voiceEnabled && !isInteractiveTag(tag))
        return;
    // 桌面（CI 没有音频，QTextToSpeech 在 speech-dispatcher 上会卡住）仍遵守"语音播报"开关；
    // A-3 的"交互类不出声也要播"只针对 Android（那边走 Platform::speak）。
    // 注意要复位 VoiceVM 的 speaking，否则 say() 之后状态会卡在 speaking。
    if (!Platform::isAndroid() && !m_voiceEnabled) {
        if (VoiceVM::instance()->state() == QLatin1String("speaking"))
            VoiceVM::instance()->handleSpeechFinished();
        return;
    }

    const bool manual = tag.startsWith(QStringLiteral("manual"));
    const bool emergency = tag.startsWith(QStringLiteral("sos"));
    const bool assistant = tag.startsWith(QStringLiteral("assistant"));
    // 夜间安静只拦"到点自动播报"：用户主动点的和呼救播报必须出声，
    // 否则半夜发病按呼救反而没声音，这是安全事故。
    // 助手回复也是用户问出来的（夜里能喊醒，就该听得到回答，审计第二轮 P2-4）。
    if (nightQuietNow() && !manual && !emergency && !assistant)
        return;

    if (Platform::isAndroid()) {
        // 闹钟服务已经念过这句了（全屏界面被顶起来时 QML 会再调一次 speak），
        // 20 秒内不重复，否则同一句话连念两遍像卡带。用户主动点的、呼救播报和
        // 助手回复不受限制（审计 A-3：连续喊两次"小伴小伴"，第二次不能被拦）。
        // 2 级的"再次提醒您"闹钟服务不念，也不能拦：聊天时刚说过话，一拦就漏了。
        if (!manual && !emergency && !assistant && tag != QLatin1String("reminder-escalate")
                && Platform::wasSpokenRecently(20000))
            return;
#ifdef Q_OS_ANDROID
        // 先占住播放器再合成：从现在起就算"正在说话"，闹钟会让路
        m_ownVoice = m_alarmTts && m_alarmTts->isReady();
        if (m_ownVoice) {
            m_ownVoiceText = text;
            m_ownVoiceHeard = false;
            Platform::beginVoice();
            m_ownVoice = m_alarmTts->speak(text);
            if (!m_ownVoice)
                Platform::stopSpeaking();
        }
#endif
        if (!m_ownVoice) {
            // 模型还在加载（刚打开 App 的几秒）或没加载起来：系统 TTS 顶上
            if (!Platform::canSpeak()) {
                emit commandRejected(QStringLiteral("audio_unavailable"),
                                     facadeErrorText(QStringLiteral("audio_unavailable")));
                return;
            }
            Platform::speak(text);
        }
        m_speaking = true;
        emit audioChanged();
        startSpeakTimer(text);
        return;
    }

    if (!audioReady()) {
        emit commandRejected(QStringLiteral("audio_unavailable"),
                             facadeErrorText(QStringLiteral("audio_unavailable")));
        return;
    }
    m_tts->stop();
    m_tts->say(text);
}

// 多久以后开始问"念完没有"。念完就复位 speaking，既不会还在念就开麦，
// 也不会念完了还让老人干等。
void DeviceVM::startSpeakTimer(const QString &text)
{
    m_speakClock.start();
    if (m_ownVoice) {
        m_speakTimer->start(300);
        return;
    }
    // 系统 TTS 刚开口时可能还答"没在念"，先按字数估时长（200ms/字，最长 20s），
    // 到六成再问。语速慢的时候每个字占的时间更长：0.75 倍速 → 约 267ms/字
    // （审计 PR #18 B-7）。
    const double msPerChar = 200.0 / qBound(0.5, m_speechRate, 2.0);
    m_speakTimer->start(qBound(900, int(text.length() * msPerChar * 0.6), 20000));
}

void DeviceVM::stopSpeaking()
{
    if (Platform::isAndroid()) {
#ifdef Q_OS_ANDROID
        if (m_alarmTts)
            m_alarmTts->stopSpeaking();
#endif
        m_ownVoice = false;
        Platform::stopSpeaking();
        if (m_speaking) {
            m_speaking = false;
            if (m_speakTimer)
                m_speakTimer->stop();
            emit audioChanged();
        }
        return;
    }
    if (m_tts)
        m_tts->stop();
}

// ---------------------------------------------------------------- 语音确认（B2-9）

bool DeviceVM::voiceAvailable() const
{
    return VoiceVM::instance()->canRecognize()
        && Platform::hasPermission(Platform::Permission::Microphone);
}

void DeviceVM::startVoiceConfirm(qint64 occurrenceId)
{
    m_voiceOccurrenceId = occurrenceId;

    // 无麦克风权限：先申请，不启动识别、不崩（验收标准最后一条）。
    if (Platform::isAndroid()
            && !Platform::hasPermission(Platform::Permission::Microphone)) {
        Platform::requestPermission(Platform::Permission::Microphone);
        emit toast(QStringLiteral("需要先允许使用麦克风，才能说话确认"));
        return;
    }
    if (!voiceAvailable()) {
        // 桌面构建没有识别：提示一次，提醒页按钮照常可点。
        emit toast(QStringLiteral("这台设备暂时不能用语音确认，请点下面的按钮"));
        return;
    }

    // 先停播报再开麦，否则录到的是自己的声音。唤醒词由 VoiceVM 暂停和恢复。
    // 铃声也要停，不然会盖住老人说的话。
    stopSpeaking();
    // 同时到点的别的提醒先等着，听完再念。
    Platform::dismissAlarm(occurrenceId);
    if (!VoiceVM::instance()->startConfirmListening())
        return;
    Platform::holdAlarm(true);
    m_voiceListening = true;
    emit voiceListeningChanged();
}

void DeviceVM::stopVoiceConfirm()
{
    m_voiceOccurrenceId = 0;
    if (!m_voiceListening)
        return;
    m_voiceListening = false;
    emit voiceListeningChanged();
    Platform::holdAlarm(false);
    VoiceVM::instance()->stopConfirmListening();
}

void DeviceVM::clearPendingVoiceSos()
{
    m_pendingVoiceSos = false;
    if (m_pendingVoiceSosTimer)
        m_pendingVoiceSosTimer->stop();
    Platform::cancelNotification(9002);   // 清掉上面那条全屏呼救通知（审计第二轮 P1-3）
}

void DeviceVM::onVoiceResult(const QString &text)
{
    // 不是本次语音确认的结果（例如听一句被呼救页打断后迟到的）：直接忽略，
    // 不能多恢复一次把呼救页的暂停给解掉（审计第三轮 S-3）。
    if (!m_voiceListening)
        return;

    m_voiceListening = false;
    emit voiceListeningChanged();
    Platform::holdAlarm(false);

    const VoiceIntent::Intent intent = VoiceIntent::classify(text);

    // 意图⑧：说慢点 / 大声点。这是播报控制，不是提醒动作，单独处理。
    if (intent == VoiceIntent::Intent::SpeakSlow) {
        setSpeechRate(0.75);
        emit toast(QStringLiteral("好的，我说慢一点"));
        speak(QStringLiteral("好的，我说慢一点"), QStringLiteral("manual"));
        return;
    }
    if (intent == VoiceIntent::Intent::SpeakLoud) {
        // 平台层没有独立的 TTS 音量 API（音量走系统媒体音量），
        // 用一次 manual 播报把声音带出来，并提示老人按音量键。
        emit toast(QStringLiteral("按手机侧面的音量键可以调大声音"));
        speak(QStringLiteral("好的，声音大一点"), QStringLiteral("manual"));
        return;
    }
    const qint64 occurrenceId = m_voiceOccurrenceId;
    m_voiceOccurrenceId = 0; // 一次性：连点/迟到的结果不再触发第二次

    if (intent == VoiceIntent::Intent::Unknown || occurrenceId <= 0) {
        // 认不出话是常态，只提示、不动作，绝不把"今天天气不错"当成确认。
        if (!text.trimmed().isEmpty() || occurrenceId <= 0)
            emit toast(QStringLiteral("没听清，请再说一遍，或直接点下面的按钮"));
        return;
    }

    AppCore *core = AppCore::instance();
    QString error;
    if (intent == VoiceIntent::Intent::Confirm) {
        if (!core->confirm(occurrenceId, &error))
            emit toast(error.isEmpty() ? QStringLiteral("这条已经确认过了") : error);
        else
            emit toast(QStringLiteral("已记下：完成"));
    } else {
        if (!core->snooze(occurrenceId, &error))
            emit toast(error.isEmpty() ? QStringLiteral("这条暂时不能推迟") : error);
        else
            emit toast(QStringLiteral("好的，稍后再提醒"));
    }
}

// ---------------------------------------------------------------- 呼救

void DeviceVM::sos(int level)
{
    AppCore *core = AppCore::instance();
    core->sos(); // 先记事件：即使下面拨号失败，日志里也要有这次呼救

    const bool fromVoice = m_pendingVoiceSos;
    m_pendingVoiceSos = false;   // 一次性：这次呼救的来源（决定短信文案）

    const QString phone = core->caregiverPhone();
    const QString name = core->elderName().isEmpty() ? QStringLiteral("老人")
                                                     : core->elderName();

    bool dialed = false;
    bool smsed = false;
    if (!phone.isEmpty()) {
        // 电话和短信**同时**走，不是二选一：
        //   * 老人可能接通后一句话说不清病情，家属需要一条文字留痕；
        //   * 电话拨出去了但没人接时，短信已经先到了，不会两头落空。
        // 组里 review 的第一版是"拨通就不再发短信"，这里改成并行。
        if (Platform::hasPermission(Platform::Permission::Phone)) {
            dialed = Platform::call(phone);
        } else {
            Platform::requestPermission(Platform::Permission::Phone);
        }
        if (Platform::hasPermission(Platform::Permission::Sms)) {
            // 语音触发的呼救，短信要写清是"听到"，别让家属以为老人自己按了（审计 B-10）
            const QString text = fromVoice
                    ? QStringLiteral("【颐伴】手机听到 %1 喊「%2」，请立刻联系确认。")
                              .arg(name, m_voiceSosWord)
                    : QStringLiteral("【颐伴】%1 刚刚按下了紧急呼救，请立刻联系。").arg(name);
            smsed = Platform::sendSms(phone, text);
        } else {
            Platform::requestPermission(Platform::Permission::Sms);
        }
    }

    // 平台返回的是请求是否受理，无法据此判断电话接通或短信送达。
    const bool started = dialed || smsed;
    if (fromVoice && started)
        m_voiceSosCooldown.start();

    QString message;
    if (!started)
        message = QStringLiteral("电话和短信都未能发起，请重试或手动拨打 120");
    else if (!smsed)
        message = QStringLiteral("已请求拨号，短信未能发起");
    else if (!dialed)
        message = QStringLiteral("已提交短信请求，电话未能拨出");
    else
        message = QStringLiteral("已请求拨号并提交短信");
    Platform::notify(9001, QStringLiteral("紧急呼救"), message, false);
    emit sosAttemptResult(started, message);
    emit toast(message);
    emit sosTriggered(level);
}

// ---------------------------------------------------------------- 老人机模式

void DeviceVM::enterKiosk()
{
    if (m_kioskActive)
        return;
    m_kioskActive = true;
    AppCore::instance()->logOperation(QStringLiteral("设置"), QStringLiteral("进入老人机模式"));
    Platform::enterKiosk();
    emit kioskChanged();
}

void DeviceVM::exitKiosk()
{
    if (!m_kioskActive)
        return;
    m_kioskActive = false;
    AppCore::instance()->logOperation(QStringLiteral("设置"), QStringLiteral("退出老人机模式"));
    Platform::exitKiosk();
    emit kioskChanged();
}

// ---------------------------------------------------------------- 闹钟

void DeviceVM::rescheduleAlarms()
{
    if (!Platform::isAndroid())
        return;

    dismissHandledAlarms();
    m_alarmDue.clear();

    // 全清再重排：确认/推迟/删除都会走到这里，增量维护容易漏，重排最稳。
    Platform::cancelAllAlarms();

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QVariantList today = AppCore::instance()->occurrencesToday();

    for (const QVariant &entry : today) {
        const QVariantMap occ = entry.toMap();
        const QString state = occ.value(QStringLiteral("state")).toString();
        // 已经确认/错过/已通知/已升级的不用再响
        if (state == QStringLiteral("confirmed") || state == QStringLiteral("missed")
            || state == QStringLiteral("notified") || state == QStringLiteral("escalated")) {
            continue;
        }
        // 暂停期间到点的不注册系统闹钟：前台 onTick 的跳过管不到 App 被杀/在后台时
        // 由 AlarmManager 直接触发的响铃，不在这里拦就等于 R1-7 的"不弹"没做。
        if (occ.value(QStringLiteral("paused")).toBool())
            continue;

        qint64 due = occ.value(QStringLiteral("dueTs")).toLongLong();
        if (state == QStringLiteral("snoozed")) {
            const qint64 snoozeUntil = occ.value(QStringLiteral("snoozeUntilTs")).toLongLong();
            if (snoozeUntil > 0)
                due = snoozeUntil;
        }
        // 先记下来：离到点不足 1 秒时这里不排闹钟，要靠 onReminderDue 来响
        m_alarmDue.insert(occ.value(QStringLiteral("occurrenceId")).toLongLong(), due);
        if (due <= now + 1000)
            continue; // 已经过点的不补闹钟，交给状态机标 missed

        // 夜间安静按**触发时刻**判断，不是按排程时刻：
        // 白天排好的 23:00 提醒，到点也不该响。
        const qint64 occurrenceId =
            occ.value(QStringLiteral("occurrenceId")).toLongLong();
        const int hour = QDateTime::fromMSecsSinceEpoch(due).time().hour();
        const bool quietAtDue = m_nightQuiet && (hour >= 22 || hour < 7);

        // 离线播报：把这一条的播报文案预渲染成 WAV。渲染是异步的，排程先照常
        // 进行并带上目标路径——到点通常在几十分钟后，届时文件早已写好；
        // 万一没写好，AlarmService 会退回系统 TTS，不至于哑掉。
        QString audioPath;
#ifdef Q_OS_ANDROID
        if (m_voiceEnabled && !quietAtDue && m_alarmTts) {
            const QString text = alarmAnnouncement(occ);
            m_alarmTts->render(occurrenceId, text);
            audioPath = AlarmTtsRenderer::wavPath(occurrenceId, text);
        }
#endif

        Platform::scheduleAlarm(occurrenceId, due,
                                occ.value(QStringLiteral("title")).toString(), occText(occ),
                                quietAtDue, m_voiceEnabled, audioPath);
    }

    // 精确闹钟权限没开时，闹钟会退化成非精确（可能晚几分钟），只在第一次提醒
    if (!m_warnedExactAlarm && !Platform::canScheduleExactAlarms()) {
        m_warnedExactAlarm = true;
        emit toast(QStringLiteral("请允许“闹钟和提醒”，否则提醒可能晚几分钟"));
        Platform::openExactAlarmSettings();
    }
    // Android 14+ 的"全屏通知"没开时，锁屏只会响不会亮屏
    if (!m_warnedFullScreen && !Platform::canUseFullScreenIntent()) {
        m_warnedFullScreen = true;
        emit toast(QStringLiteral("锁屏提醒未开启，锁屏时可能只响不亮"));
    }
}

// 完成、推迟、删除、暂停之后，把还在响的铃声和播报停掉
void DeviceVM::dismissHandledAlarms()
{
    QSet<qint64> waiting;
    QSet<qint64> handled;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const QVariantList today = AppCore::instance()->occurrencesToday();
    for (const QVariant &entry : today) {
        const QVariantMap occ = entry.toMap();
        const qint64 id = occ.value(QStringLiteral("occurrenceId")).toLongLong();
        const QString state = occ.value(QStringLiteral("state")).toString();
        if ((state == QStringLiteral("notified") || state == QStringLiteral("escalated"))
            && !occ.value(QStringLiteral("paused")).toBool()) {
            waiting.insert(id);
        } else if (state == QStringLiteral("confirmed")
                   || (state == QStringLiteral("snoozed")
                       && occ.value(QStringLiteral("snoozeUntilTs")).toLongLong() > now)) {
            // 系统闹钟会比 onReminderDue 先响（最多差一秒），这时就点了完成的不在
            // m_ringing 里，也要停。没在响的，AlarmService 会忽略。
            handled.insert(id);
        }
    }
    const QSet<qint64> gone = m_ringing - waiting;
    handled += gone;
    for (qint64 id : std::as_const(handled))
        Platform::dismissAlarm(id);
    // 通知通道自带闹铃音，由系统播放，AlarmService 管不到，撤掉通知才会停
    for (qint64 id : gone)
        Platform::cancelNotification(notificationIdFor(id));
    m_ringing -= gone;
}

void DeviceVM::onReminderDue(const QVariantMap &occurrence)
{
    const qint64 occurrenceId = occurrence.value(QStringLiteral("occurrenceId")).toLongLong();
    // 不能指望提醒页念出来时顺带结束聊天：关了语音播报、或前一条还开着时它不念，
    // 铃声和药名就会被录进去。危机问句除外，"要不要叫家人"的回答不能被打断。
    if (!AssistantVM::instance()->crisisPending())
        VoiceVM::instance()->interruptChat();
    if (!Platform::isAndroid())
        return;

    // 响铃和播报都交给 AlarmService，不能只取消闹钟：提醒页一次只念当前那一条，
    // 推迟到点的、同一分钟的第二条就没声音了。系统闹钟已经响过的不会再响一遍。
    m_ringing.insert(occurrenceId);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 due = m_alarmDue.value(
        occurrenceId, occurrence.value(QStringLiteral("dueTs")).toLongLong());
    if (qAbs(now - due) < 90 * 1000) {
        const int hour = QDateTime::fromMSecsSinceEpoch(due).time().hour();
        const bool quiet = m_nightQuiet && (hour >= 22 || hour < 7);
        QString audioPath;
#ifdef Q_OS_ANDROID
        if (m_voiceEnabled && !quiet)
            audioPath = AlarmTtsRenderer::wavPath(occurrenceId, alarmAnnouncement(occurrence));
#endif
        Platform::ringAlarmNow(occurrenceId,
                               occurrence.value(QStringLiteral("title")).toString(),
                               occText(occurrence), quiet, m_voiceEnabled, audioPath);
    } else {
        // 早就过点了（刚打开 App 补弹的）：闹钟当时已经响过，只弹提醒页
        // 并补一条通知。上面那种情况通知由 AlarmService 发，这里再发会多响一声，
        // 夜间安静时也会出声。
        Platform::cancelAlarm(occurrenceId);
        Platform::notify(notificationIdFor(occurrenceId),
                         occurrence.value(QStringLiteral("title")).toString(),
                         occText(occurrence), false, nightQuietNow());
    }

    if (voiceAvailable()) // 提前加载，老人点"说话确认"时不用等
        VoiceVM::instance()->prepareRecognizer();
}

// ---------------------------------------------------------------- 权限 / 演示

void DeviceVM::requestNotificationPermission()
{
    if (!Platform::isAndroid())
        return;
    if (!Platform::hasPermission(Platform::Permission::Notifications))
        Platform::requestPermission(Platform::Permission::Notifications);
}

void DeviceVM::requestExactAlarmPermission()
{
    if (!Platform::isAndroid())
        return;
    Platform::requestPermission(Platform::Permission::ExactAlarm);
    emit toast(QStringLiteral("请在设置里允许“闹钟和提醒”，到点才能准时亮屏"));
}

bool DeviceVM::openSystemSettings(const QString &key)
{
    const bool ok = Platform::openSystemSettings(key);
    if (!ok)
        emit toast(QStringLiteral("这一项在本机没有可跳转的设置页"));
    return ok;
}

void DeviceVM::requestFullScreenPermission()
{
    if (!Platform::isAndroid())
        return;
    if (Platform::canUseFullScreenIntent()) {
        emit toast(QStringLiteral("锁屏全屏提醒已开启"));
        return;
    }
    Platform::requestPermission(Platform::Permission::FullScreenIntent);
    emit toast(QStringLiteral("请在“全屏通知”里允许颐伴，锁屏时才会亮屏"));
}

void DeviceVM::clearNetworkLog()
{
    NetworkLog::clear();
    m_networkLog.clear();
    emit networkLogChanged();
}

void DeviceVM::resetDemo()
{
    AppCore::instance()->resetDemo();
    Platform::cancelAllAlarms();
    // 配对是设备级状态、不是演示数据：恢复演示数据时不动它，
    // 否则演示完一关，真实环境里的配对关系就被悄悄抹掉了。
    m_kioskActive = false;
    emit kioskChanged();
    QTimer::singleShot(0, this, &DeviceVM::rescheduleAlarms);
}
