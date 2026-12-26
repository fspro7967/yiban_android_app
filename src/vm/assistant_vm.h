#pragma once

#include "local_intent.h"
#include "plan_intent.h"

#include <QJsonArray>
#include <QList>
#include <QObject>
#include <QString>
#include <QVariantList>
#include <QVariantMap>
#include <QtQml/qqmlregistration.h>

class QTimer;

class MsgSender;
class QJSEngine;
class QQmlEngine;
class TestAssistantVm; // 单测友元：构造"模型忙"状态验证危机判断优先

// AI 助手 facade：把一句话发给大模型，拿回一句回复。
//
// 底下是 include/msgsender.h 的 MsgSender，支持两种接入：OpenAI 兼容的云端 API，
// 和局域网里的 Ollama。配置由 MsgSender 存进 QSettings，重启后还在。
//
// 对话与执行分层（R6-6）：大模型只聊天，或者用工具提出"新建 / 改时间 / 删除提醒"；
// PlanTools 检查后由这里念给老人核对，老人同意了才写库。模型自己改不了任何数据。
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
    // W3 多轮记忆：最近 10 轮 [{role,text}]，只留在内存里，重启不丢档案但丢闲聊。
    Q_PROPERTY(QVariantList memory READ memory NOTIFY memoryChanged)
    // W2-1：危机话命中后正在等老人回答"要不要叫家人"。QML 据此显示确认条。
    Q_PROPERTY(bool crisisPending READ crisisPending NOTIFY crisisPendingChanged)
    // 累计真正发给大模型的请求数（只增）。危机话必须为 0，单测据此验证 ADR-0001。
    Q_PROPERTY(int sentRequestCount READ sentRequestCount NOTIFY sentRequestCountChanged)
    // W1-5：正在等老人确认建计划提案。QML 据此显示大字确认卡并开始播报。
    Q_PROPERTY(bool confirmPending READ confirmPending NOTIFY confirmPendingChanged)
    // W1-5：当前待确认的提案（含 confirmText），点确认前绝不写库。
    // 本地解析的建提醒没有 action 字段；W2-2 的记录类带 action：done / water / sleep_start / sleep_end / activity；
    // 大模型听懂的带 create_plan / update_plan / delete_plan（见 PlanTools）。
    // 反问后还差一项的草稿：为真时下一句只用来补那一项。
    Q_PROPERTY(bool draftPending READ draftPending NOTIFY draftChanged)
    Q_PROPERTY(QVariantMap pendingPlan READ pendingPlan NOTIFY pendingPlanChanged)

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
    bool confirmPending() const { return m_confirmPending; }
    QVariantMap pendingPlan() const { return m_pendingPlan; }
    bool draftPending() const { return !m_draft.missing.isEmpty(); }

    // 保存并持久化；缺项或地址不是 http(s) 时返回 false 并发 commandRejected(bad_ai_config)。
    Q_INVOKABLE bool saveApiConfig(const QString &baseUrl, const QString &apiKey,
                                   const QString &model);
    Q_INVOKABLE bool saveOllamaConfig(const QString &serverUrl, const QString &model);
    // 异步。成功走 replyReady，失败走 failed；上一句没回完时再问会被拒绝（ai_busy）。
    // W2-2：查今天安排、说做完了、记喝水 / 睡觉 / 活动在本地办，不发模型，断网也能用；
    // 查询直接走 replyReady，写操作走和建计划相同的 planProposed → 确认。
    // 建提醒的话也在这里本地解析，语音和文字走同一条路。
    Q_INVOKABLE void ask(const QString &text);

    // W1 文字建计划：本地解析成"意图+槽位"，只返回提案，不写库。
    // QML 显示 confirmText，老人点"确认创建"后才调 PlanVM.createPlan()。
    Q_INVOKABLE QVariantMap parsePlanIntent(const QString &text) const;
    // W2-1：文字入口在建计划之前先判危机，避免"我摔倒了…叫我女儿八点过来"
    // 这类带时间的危机话被当成建计划（评审 P0-7）。命中应由 ask() 走呼救流程。
    Q_INVOKABLE bool isCrisisText(const QString &text) const;

    // W1-5：把一句话解析成建计划提案并进入确认态。点确认前绝不写库。
    // 返回提案 map（与 parsePlanIntent 相同）；ok=false 时不会进入确认态。
    Q_INVOKABLE QVariantMap proposePlan(const QString &text);
    // W1-5：确认执行——写库恰好一次并清掉确认态；重复调用无效（防连点）。
    Q_INVOKABLE void confirmPlan();
    // W1-5：取消——清掉确认态、数据不变，发 planCancelled("好的，那就不改了")。
    Q_INVOKABLE void cancelPlan();
    // 不补了：丢掉草稿，发 planCancelled。
    Q_INVOKABLE void cancelDraft();
    // R-4：全局危机确认层的两个按钮，不经过文字判断直接决断。
    Q_INVOKABLE void confirmCrisis();   // 点"叫家人/打120" → 进呼救
    Q_INVOKABLE void cancelCrisis();    // 点"不用" → 取消
    // 已经从按钮或呼救词进了呼救，清空普通对话：不再等回答、不重问，也不播报、不发确认/取消信号。
    Q_INVOKABLE void endCrisisForSos();
    // 问句念完、开始听回答时调：回答的时限从这时算起，不被念问句的几秒吃掉。
    void restartAnswerTimer();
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
    // 老人说"不聊了"或要睡了：语音那边念完下一句就不再接着听。总在那一句的信号之前发。
    void chatEnded();
    // 没聊成。message 是念给老人听的话，不含技术词；原因写进操作日志并走 failureDetail。
    void failed(const QString &message);
    // 技术原因，只给管理后台的看护人看，不播报。
    void failureDetail(const QString &detail);
    void commandRejected(const QString &code, const QString &message);
    void toast(const QString &text);
    // W2-1：危机话在发模型之前被本地规则拦下。text 是老人原话，reply 是"要不要叫家人"的问句。
    // 命中这句话不会发给第三方模型（ADR-0001），也不会写进记忆。
    // App 侧据此先问一句；老人回答后才发 crisisConfirmed / crisisCancelled。
    void crisisDetected(const QString &text, const QString &reply);
    // 老人对"要不要叫家人"的回答：肯定 → 进呼救；否定 → 取消。都只发一次。
    void crisisConfirmed();
    void crisisCancelled();

    // W1-5 建计划确认流程：
    // planProposed — 提案弹出，reply 是"您是说……对吗？"，App 据此大字显示 + 播报。
    // planConfirmed — 老人确认且已写库一次，message 用于播报"已设好……"。
    // planCancelled — 否定 / 超时 / 写库失败，message 用于播报"好的，那就不改了"。
    // planClarify — 有一处没听准，question 用于显示 + 播报。draftPending 为真时下一句只补那一项。
    void dialogInterrupted(); // 清除屏幕上的反问，不播报取消提示
    void planClarify(const QString &question);
    void planProposed(const QString &reply);
    void planConfirmed(const QString &message);
    void planCancelled(const QString &message);
    void confirmPendingChanged();
    void pendingPlanChanged();
    void draftChanged();

private:
    friend class ::TestAssistantVm;
    explicit AssistantVM(QObject *parent = nullptr);
    void setBusy(bool busy);
    void setCrisisPending(bool pending);
    void setConfirmPending(bool pending);
    void refreshSystemPrompt();
    void remember(const QString &role, const QString &text);
    void handleCrisisAnswer(const QString &answer);
    void resolveCrisis(int verdict);     // R-4：按决断结果进呼救/取消/（不用）留待重问
    void reaskCrisis();                  // R-3：听不懂/第一次超时时重问一次
    void onCrisisTimeout();              // R-3：无人回答的超时处理（重问→自动进倒计时）
    // W1-5：等确认时下一句先到这里判断（否定词优先），不写库就不发模型。
    void interruptLocalDialog();
    void handleConfirmAnswer(const QString &answer);
    // 把解析结果变成反问或待确认提案。
    QVariantMap acceptPlan(const PlanIntent::Result &result);
    QVariantMap answerDraft(const QString &answer);
    void setDraft(const PlanIntent::Result &draft); // 传空 Result = 清掉
    void onConfirmTimeout();
    // W2-2：本地能办的就地办掉并返回 true；返回 false 交给大模型闲聊。
    bool handleLocal(const QString &question);
    // 大模型提出要办的事：检查、问清是哪一条、进入确认。不经过老人同意绝不执行。
    void handleTools(const QJsonArray &calls);
    bool answerPlanChoice(const QString &answer);
    void askWhichPlan(const QList<QVariantMap> &choices);
    bool leaveToModel(const PlanIntent::Result &result) const;
    void storePlan(const QVariantMap &plan);
    bool handleDone(const LocalIntent::Result &said, const QString &question);
    bool answerDoneChoice(const QString &answer);
    QString todayText() const;
    void askWhichDone(const QVariantList &choices);
    void proposeDone(const QVariantMap &occurrence);
    void proposeAction(QVariantMap action, const QString &confirmText);
    void runAction(const QVariantMap &action); // 只从 confirmPlan() 进来

    MsgSender *m_sender = nullptr;
    QTimer *m_confirmTimer = nullptr;   // W1-5：10 秒没回应自动取消
    QTimer *m_crisisTimer = nullptr;    // R-3：危机问句无人回答的超时追问
    QTimer *m_draftTimer = nullptr;     // 反问后 30 秒没人答就作废
    QTimer *m_choiceTimer = nullptr;    // 问"是哪一条"后 30 秒没人答就作废
    bool m_busy = false;
    bool m_crisisPending = false;
    bool m_crisisAskedOnce = false;     // R-3：是否已经重问过一次
    int m_crisisUnclear = 0;            // 危机问句听不懂的次数
    bool m_confirmPending = false;
    int m_confirmReasks = 0;            // 确认问句听不懂、已重问的次数
    int m_sentRequestCount = 0;
    QString m_question;
    QString m_lastCrisisText;           // R-3：重问时复用的危机原话（不进记忆/不发模型）
    QVariantList m_memory;
    PlanIntent::Result m_draft;          // 反问后的草稿，missing 为空表示没有
    bool m_draftReasked = false;         // 答非所问只重问一次
    QVariantList m_doneChoices;         // 刚问过"是哪一条"的几条提醒，只管下一句
    QList<QVariantMap> m_planChoices;   // 改 / 删时问过"是哪一条"的几个提案，只管下一句
    bool m_toolsStale = false;          // 等大模型时进了呼救：它这次提的事不办了
    QVariantMap m_pendingPlan;           // W1-5：待确认提案，确认前绝不写库
};
