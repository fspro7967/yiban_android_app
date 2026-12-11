#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <QtGlobal>
#include <QtQml/qqmlregistration.h>

class QJSEngine;
class QQmlEngine;
class QTimer;
class VoiceConfig;
namespace VoiceKeyword { class Spotter; }

// 语音 facade（AG2 所有，第二阶段新增；接口按 §3.1 冻结，只许追加）。
//
// 分工线：AG2 交出"一句识别好的文字"，AG1 交回"一句要念的文字"。
//   AG2 ──utteranceRecognized──▶ AG1 ──replyReady/say──▶ AG2
//
// 所有出声都走 say()：风格清洗（S5）和"播报时不监听"只在这一处实现。
// DeviceVM.speak() 已经改成委托到这里，再由 speakText 回到 DeviceVM 真正出声，
// 因此提醒播报、关怀话术、助手回复的口径完全一致。
//
// 呼救词是例外：sosWordHeard 直接进 SOS 流程（ADR-0001），不经过 agent。
class VoiceVM : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // idle / listening / thinking / speaking / off
    Q_PROPERTY(QString state READ state NOTIFY stateChanged)
    Q_PROPERTY(QString wakeWord READ wakeWord WRITE setWakeWord NOTIFY configChanged)
    // 4 个候选的角色名（温和女声 / 沉稳男声 / 明亮女声 / 亲切男声）。
    Q_PROPERTY(QString voiceId READ voiceId WRITE setVoiceId NOTIFY configChanged)
    Q_PROPERTY(double speechRate READ speechRate WRITE setSpeechRate NOTIFY configChanged)
    Q_PROPERTY(bool listening READ isListening NOTIFY stateChanged)
    // W1：识别到的文字上屏（设置卡/主界面绑定这一属性，满足"屏幕出现识别文字"）。
    Q_PROPERTY(QString lastRecognized READ lastRecognized NOTIFY lastRecognizedChanged)
    // 陪伴记录上云（给 AG1）：本机攒下的对话 [{ts,role,text}, ...]，毫秒时间戳。
    // AG1 的 AppCore::companionSnapshot() 直接读这个属性组装 dialogs 字段。
    Q_PROPERTY(QVariantList dialogs READ dialogs NOTIFY dialogsChanged)

public:
    static VoiceVM *instance();
    static VoiceVM *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    QString state() const { return m_state; }
    QString wakeWord() const;
    void setWakeWord(const QString &word);
    QString voiceId() const;
    void setVoiceId(const QString &voiceId);
    double speechRate() const;
    void setSpeechRate(double rate);
    bool isListening() const { return m_state == QStringLiteral("listening"); }
    QString lastRecognized() const { return m_lastRecognized; }
    QVariantList dialogs() const { return m_dialogs; }

    // 统一播报出口：清洗 → TTS；播报期间暂停监听。
    Q_INVOKABLE void say(const QString &text, const QString &tag = QStringLiteral("manual"));
    Q_INVOKABLE void cancelSpeech();

    // 全双工入口（W3）：打开后麦克风前台服务常驻，唤醒词/呼救词本地检测。
    Q_INVOKABLE void startListening();
    Q_INVOKABLE void stopListening();
    // 对话模式：按住说话后，识别出的整句话交给 AG1（不是提醒确认）。
    Q_INVOKABLE void startConversation();

    // 陪伴记录：助手回复由 DeviceVM 在 replyReady 处转进来（role 由 AG2 内部填）。
    void appendDialogAgent(const QString &text);
    // AG1 上传成功后调 clearDialogs() 清掉已归档的对话。
    Q_INVOKABLE void clearDialogs();

    Q_INVOKABLE QStringList wakeWordCandidates() const;
    Q_INVOKABLE QStringList voiceCandidates() const;
    // 播报风格自动检查（§7 用）。
    Q_INVOKABLE bool compliant(const QString &text) const;
    Q_INVOKABLE QString cleanText(const QString &text) const;
    Q_INVOKABLE bool available() const;

    // 由 DeviceVM 的平台识别回调转发进来（已经在主线程）。
    // 返回 true 表示这句话已被语音链路消费（呼救词或唤醒词/对话模式）。
    bool onRecognized(const QString &text);

signals:
    void stateChanged();
    // W2：给 HW2 灯板用的语义化状态（idle/listening/thinking/speaking/off）。
    // HW2 直接 connect 这个信号驱动灯板图案，不必解析 Q_PROPERTY。
    void voiceStateForBoard(const QString &state);
    void configChanged();
    void lastRecognizedChanged();
    void dialogsChanged();
    // §3.1 冻结签名
    void utteranceRecognized(const QString &text);
    void sosWordHeard(const QString &word);
    // AG2 内部：DeviceVM 收到后走既有 TTS 通路（含夜间安静/重复抑制）。
    void speakText(const QString &text, const QString &tag);
    void cancelSpeechRequested();
    void toast(const QString &text);

private:
    explicit VoiceVM(QObject *parent = nullptr);
    ~VoiceVM() override;
    void setState(const QString &state);
    void onSpeakTimer();
    void onThinkTimeout();
    void resumeListening();  // W1：一句识别/播报结束后重新拉起监听
    void setLastRecognized(const QString &text);
    void appendDialog(const QString &role, const QString &text);  // 陪伴记录留痕
    void loadDialogs();
    void persistDialogs();

    VoiceConfig *m_config = nullptr;
    VoiceKeyword::Spotter *m_spotter = nullptr;
    QTimer *m_speakTimer = nullptr;
    QTimer *m_thinkTimer = nullptr;
    QString m_lastRecognized;
    QVariantList m_dialogs;  // 最多 200 条，保留最近的
    QString m_state = QStringLiteral("idle");
    bool m_conversation = false;
    qint64 m_lastWakeMs = -1;
};
