#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class MsgSender;
class QJSEngine;
class QQmlEngine;
class TestAssistantVm; // 单测友元：构造"模型忙"状态验证危机判断优先

// AI 助手 facade：把一句话发给大模型，拿回一句回复。
//
// 底下是 include/msgsender.h 的 MsgSender，支持两种接入：OpenAI 兼容的云端 API，
// 和局域网里的 Ollama。配置由 MsgSender 存进 QSettings，重启后还在。
//
// 这一层只管「问一句、答一句」，不碰提醒状态——对话与执行分层（R6-6）：
// 以后语音链路接进来，也是 ASR 文本 → ask() → replyReady → TTS，
// 要改提醒必须另走 ReminderVM 的受控动作，不能从这里绕过去。
class AssistantVM : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    QML_SINGLETON

    // 0 = OpenAI 兼容 API，1 = 本地 Ollama（与 MsgSender::Provider 一致）
    // 切接入方式单独通知：只发 configChanged 的话，界面上绑定着地址/密钥的输入框会被
    // 一起刷新，没保存的输入就丢了。
    Q_PROPERTY(int provider READ provider WRITE setProvider NOTIFY providerChanged)
    Q_PROPERTY(QString apiBaseUrl READ apiBaseUrl NOTIFY configChanged)
    Q_PROPERTY(QString apiKey READ apiKey NOTIFY configChanged)
    Q_PROPERTY(QString apiModel READ apiModel NOTIFY configChanged)
    Q_PROPERTY(QString ollamaUrl READ ollamaUrl NOTIFY configChanged)
    Q_PROPERTY(QString ollamaModel READ ollamaModel NOTIFY configChanged)
    // 当前接入方式需要的几项是否都填了（只查有没有填，不查能不能连上）。
    Q_PROPERTY(bool configured READ configured NOTIFY configuredChanged)
    // 有一句话发出去了还没回来。
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // W3 多轮记忆：最近 4 轮 [{role,text}]，只留在内存里，重启不丢档案但丢闲聊。
    Q_PROPERTY(QVariantList memory READ memory NOTIFY memoryChanged)
    // W2-1：危机话命中后正在等老人回答"要不要叫家人"。QML 据此显示确认条。
    Q_PROPERTY(bool crisisPending READ crisisPending NOTIFY crisisPendingChanged)
    // 累计真正发给大模型的请求数（只增）。危机话必须为 0，单测据此验证 ADR-0001。
    Q_PROPERTY(int sentRequestCount READ sentRequestCount NOTIFY sentRequestCountChanged)

public:
    // C++ 侧与 QML 用的是同一个对象。
    static AssistantVM *instance();
    static AssistantVM *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    int provider() const;
    void setProvider(int provider);
    QString apiBaseUrl() const;
    QString apiKey() const;
    QString apiModel() const;
    QString ollamaUrl() const;
    QString ollamaModel() const;
    bool configured() const;
    bool busy() const { return m_busy; }
    QVariantList memory() const { return m_memory; }
    bool crisisPending() const { return m_crisisPending; }
    int sentRequestCount() const { return m_sentRequestCount; }

    // 保存并持久化；缺项或地址不是 http(s) 时返回 false 并发 commandRejected(bad_ai_config)。
    Q_INVOKABLE bool saveApiConfig(const QString &baseUrl, const QString &apiKey,
                                   const QString &model);
    Q_INVOKABLE bool saveOllamaConfig(const QString &serverUrl, const QString &model);
    // 异步。成功走 replyReady，失败走 failed；上一句没回完时再问会被拒绝（ai_busy）。
    Q_INVOKABLE void ask(const QString &text);

    // W1 文字建计划：本地解析成"意图+槽位"，只返回提案，不写库。
    // QML 显示 confirmText，老人点"确认创建"后才调 PlanVM.createPlan()。
    Q_INVOKABLE QVariantMap parsePlanIntent(const QString &text) const;
    // W2-1：文字入口在建计划之前先判危机，避免"我摔倒了…叫我女儿八点过来"
    // 这类带时间的危机话被当成建计划（评审 P0-7）。命中应由 ask() 走呼救流程。
    Q_INVOKABLE bool isCrisisText(const QString &text) const;
    // 清空最近几轮记忆（不碰陪伴记录 / 档案）。
    Q_INVOKABLE void clearMemory();

signals:
    void providerChanged();
    void configChanged();
    void configuredChanged();
    void busyChanged();
    void memoryChanged();
    void crisisPendingChanged();
    void sentRequestCountChanged();
    void replyReady(const QString &question, const QString &reply);
    void failed(const QString &message);
    void commandRejected(const QString &code, const QString &message);
    void toast(const QString &text);
    // W2-1：危机话在发模型之前被本地规则拦下。text 是老人原话，reply 是"要不要叫家人"的问句。
    // 命中这句话不会发给第三方模型（ADR-0001），也不会写进记忆。
    // App 侧据此先问一句；老人回答后才发 crisisConfirmed / crisisCancelled。
    void crisisDetected(const QString &text, const QString &reply);
    // 老人对"要不要叫家人"的回答：肯定 → 进呼救；否定 → 取消。都只发一次。
    void crisisConfirmed();
    void crisisCancelled();

private:
    friend class ::TestAssistantVm;
    explicit AssistantVM(QObject *parent = nullptr);
    void setBusy(bool busy);
    void setCrisisPending(bool pending);
    void refreshSystemPrompt();
    void remember(const QString &role, const QString &text);
    void handleCrisisAnswer(const QString &answer);

    MsgSender *m_sender = nullptr;
    bool m_busy = false;
    bool m_crisisPending = false;
    int m_sentRequestCount = 0;
    QString m_question;
    QVariantList m_memory;
};
