#include "assistant_vm.h"

#include "app_core.h"
#include "facade_errors.h"
#include "msgsender.h"
#include "plan_intent.h"
#include "care_phrase_pack.h"

#include <QCoreApplication>
#include <QQmlEngine>
#include <QTimer>
#include <QUrl>

namespace {

bool isHttpUrl(const QString &text)
{
    const QUrl url(text.trimmed());
    return url.isValid() && !url.host().isEmpty()
        && (url.scheme() == QLatin1String("http") || url.scheme() == QLatin1String("https"));
}

// W2-1 危机二次确认：判断老人对"要不要叫家人"的回答。
// 否定词必须先判——"不用""不要"里都含"要"，"不对"里含"对"，
// 先看肯定会把否定当成同意，直接拨号（评审 P0-2 的误拨风险）。
bool isCrisisYes(const QString &text)
{
    static const QStringList no {
        QStringLiteral("不用"), QStringLiteral("不要"), QStringLiteral("不必"),
        QStringLiteral("算了"), QStringLiteral("不需要"), QStringLiteral("别叫"),
        QStringLiteral("不用了"), QStringLiteral("没有"), QStringLiteral("不用叫")
    };
    for (const QString &word : no) {
        if (text.contains(word))
            return false;
    }
    static const QStringList yes {
        QStringLiteral("要"), QStringLiteral("好"), QStringLiteral("是"),
        QStringLiteral("嗯"), QStringLiteral("对"), QStringLiteral("叫"),
        QStringLiteral("打"), QStringLiteral("联系"), QStringLiteral("帮我")
    };
    for (const QString &word : yes) {
        if (text.contains(word))
            return true;
    }
    return false;
}

// W1-5 建计划确认：返回 1=肯定（对/好/是，执行）、-1=否定（不对/不用/取消，撤销）、
// 0=无关话（既不确认也不取消，保留等待）。否定词必须先判——"不对"里含"对"字，
// 先看肯定会把否定当成同意，误建计划（评审 B-6）。
int confirmVerdict(const QString &text)
{
    static const QStringList no {
        QStringLiteral("不对"), QStringLiteral("不用"), QStringLiteral("不要"),
        QStringLiteral("不必"), QStringLiteral("不是"), QStringLiteral("取消"),
        QStringLiteral("算了"), QStringLiteral("不需要"), QStringLiteral("不用了"),
        QStringLiteral("别建"), QStringLiteral("别设"), QStringLiteral("撤销"),
        QStringLiteral("错了"), QStringLiteral("改天"), QStringLiteral("删了")
    };
    for (const QString &word : no) {
        if (text.contains(word))
            return -1;
    }
    static const QStringList yes {
        QStringLiteral("对"), QStringLiteral("好"), QStringLiteral("是"),
        QStringLiteral("嗯"), QStringLiteral("行"), QStringLiteral("可以"),
        QStringLiteral("确认"), QStringLiteral("创建"), QStringLiteral("就这个"),
        QStringLiteral("没错"), QStringLiteral("确定"), QStringLiteral("ok")
    };
    for (const QString &word : yes) {
        if (text.contains(word))
            return 1;
    }
    return 0;
}

} // namespace

AssistantVM *AssistantVM::instance()
{
    static AssistantVM *vm = new AssistantVM(QCoreApplication::instance());
    return vm;
}

AssistantVM *AssistantVM::create(QQmlEngine *, QJSEngine *)
{
    AssistantVM *vm = instance();
    // 对象挂在 QCoreApplication 下，不能让 QML 引擎在退出时再删一次。
    QQmlEngine::setObjectOwnership(vm, QQmlEngine::CppOwnership);
    return vm;
}

AssistantVM::AssistantVM(QObject *parent)
    : QObject(parent)
    , m_sender(new MsgSender(this))
    , m_confirmTimer(new QTimer(this))
{
    // W1-5：10 秒没回应自动取消提案。单次触发，每次 proposePlan 重新 start。
    m_confirmTimer->setSingleShot(true);
    m_confirmTimer->setInterval(10000);
    connect(m_confirmTimer, &QTimer::timeout, this, &AssistantVM::onConfirmTimeout);

    // MsgSender 对每次 sendMessage 恰好给一个结果：成功是 responseReceived，
    // 失败是 errorOccurred（配置缺失这类问题会在 sendMessage 里当场同步发出）。
    connect(m_sender, &MsgSender::responseReceived, this, [this](const QString &reply) {
        const QString question = m_question;
        m_question.clear();
        remember(QStringLiteral("elder"), question);
        remember(QStringLiteral("agent"), reply);
        setBusy(false);
        emit replyReady(question, reply);
    });
    connect(m_sender, &MsgSender::errorOccurred, this, [this](const QString &error) {
        m_question.clear();
        setBusy(false);
        emit failed(error);
    });
    connect(AppCore::instance(), &AppCore::profileChanged,
            this, &AssistantVM::refreshSystemPrompt);
    refreshSystemPrompt();
}

void AssistantVM::refreshSystemPrompt()
{
    AppCore *core = AppCore::instance();
    QString profile = QStringLiteral("姓名：%1；家人联系人：%2 %3；饮水目标：每天 %4 杯。")
                          .arg(core->elderName().isEmpty() ? QStringLiteral("（未填写）") : core->elderName(),
                               core->caregiverName(), core->caregiverPhone(),
                               QString::number(core->waterGoal()));
    if (!m_memory.isEmpty()) {
        QStringList recent;
        for (const QVariant &entry : std::as_const(m_memory)) {
            const QVariantMap item = entry.toMap();
            recent << QStringLiteral("%1：%2")
                      .arg(item.value(QStringLiteral("role")).toString() == QStringLiteral("agent")
                               ? QStringLiteral("颐伴") : QStringLiteral("长辈"),
                           item.value(QStringLiteral("text")).toString());
        }
        profile += QStringLiteral("\n最近对话（只用于理解上下文）：\n") + recent.join(QStringLiteral("\n"));
    }
    m_sender->setProfileContext(profile);
}

void AssistantVM::remember(const QString &role, const QString &text)
{
    if (text.trimmed().isEmpty())
        return;
    m_memory.append(QVariantMap {
        { QStringLiteral("role"), role },
        { QStringLiteral("text"), text.left(500) },
    });
    // 只保留最近 4 轮（8 条），避免 prompt 越滚越长。
    while (m_memory.size() > 8)
        m_memory.removeFirst();
    emit memoryChanged();
}

QVariantMap AssistantVM::parsePlanIntent(const QString &text) const
{
    return PlanIntent::toMap(PlanIntent::parse(text));
}

bool AssistantVM::isCrisisText(const QString &text) const
{
    return CarePhrase::isCrisis(text);
}

QVariantMap AssistantVM::proposePlan(const QString &text)
{
    // 已经在等一次确认时，不覆盖旧提案（避免连发两句把前一个挤掉）。
    if (m_confirmPending)
        return m_pendingPlan;

    const QVariantMap proposal = parsePlanIntent(text);
    // needsClarify（每周/每月没说清哪天）只能反问，不进入确认流程、不写库。
    if (!proposal.value(QStringLiteral("ok")).toBool()
        || proposal.value(QStringLiteral("needsClarify")).toBool())
        return proposal;

    m_pendingPlan = proposal;
    setConfirmPending(true);
    m_confirmTimer->start(); // 10 秒没回应自动取消

    // 大字卡片 + 播报："您是说……对吗？"。确认文案由最终规则生成，说的=存的。
    const QString reply = proposal.value(QStringLiteral("confirmText")).toString();
    emit planProposed(reply);
    return proposal;
}

void AssistantVM::confirmPlan()
{
    // 连点"对"只执行一次：第一下就清掉确认态并停表，后续调用直接返回。
    if (!m_confirmPending)
        return;
    const QVariantMap plan = m_pendingPlan;
    m_pendingPlan.clear();
    setConfirmPending(false); // 内部发 pendingPlanChanged，此时提案已清空
    m_confirmTimer->stop();

    // 写库：只有确认后到这里才真正创建计划。needsClarify 不会走到这。
    QString error;
    const QVariantMap toCreate {
        { QStringLiteral("title"), plan.value(QStringLiteral("title")) },
        { QStringLiteral("dose"), plan.value(QStringLiteral("dose")) },
        { QStringLiteral("note"), plan.value(QStringLiteral("note")) },
        { QStringLiteral("rule"), plan.value(QStringLiteral("rule")) },
        { QStringLiteral("windowMin"), 30 },
        { QStringLiteral("escalateAfterMin"), 15 },
        { QStringLiteral("allowLate"), true },
    };
    AppCore::instance()->createPlan(toCreate, &error);
    const QString whenText = plan.value(QStringLiteral("whenText")).toString();
    const QString title = plan.value(QStringLiteral("title")).toString();
    AppCore::instance()->logOperation(
        QStringLiteral("提醒"), QStringLiteral("对话确认创建：%1 %2").arg(whenText, title));
    emit planConfirmed(QStringLiteral("已设好：%1%2").arg(whenText, title));
}

void AssistantVM::cancelPlan()
{
    if (!m_confirmPending)
        return;
    m_pendingPlan.clear();
    setConfirmPending(false);
    m_confirmTimer->stop();
    // 取消不改任何计划数据；只播报一句安慰话。
    emit planCancelled(QStringLiteral("好的，那就不改了"));
}

void AssistantVM::handleConfirmAnswer(const QString &answer)
{
    const int verdict = confirmVerdict(answer);
    if (verdict > 0) {
        confirmPlan();
    } else if (verdict < 0) {
        cancelPlan();
    }
    // verdict == 0（无关话）：既不确认也不取消，保留提案等下一句 / 等超时。
    // 这一句绝不发给大模型（评审 B-6：等确认时下一句先给确认流程）。
}

void AssistantVM::onConfirmTimeout()
{
    // 10 秒没回应：按取消处理，和老人说"不用"走同一条路径。
    cancelPlan();
}

void AssistantVM::setConfirmPending(bool pending)
{
    if (m_confirmPending == pending)
        return;
    m_confirmPending = pending;
    emit confirmPendingChanged();
    emit pendingPlanChanged();
}

void AssistantVM::clearMemory()
{
    if (m_memory.isEmpty())
        return;
    m_memory.clear();
    refreshSystemPrompt();
    emit memoryChanged();
}

int AssistantVM::provider() const
{
    return int(m_sender->provider());
}

void AssistantVM::setProvider(int provider)
{
    const MsgSender::Provider next = provider == int(MsgSender::ProviderOllama)
        ? MsgSender::ProviderOllama : MsgSender::ProviderApi;
    if (m_sender->provider() == next)
        return;
    m_sender->setProvider(next);
    AppCore::instance()->logOperation(
        QStringLiteral("管理"),
        next == MsgSender::ProviderOllama ? QStringLiteral("AI 接入方式改为本地 Ollama")
                                          : QStringLiteral("AI 接入方式改为云端 API"));
    emit providerChanged();
    emit configuredChanged();
}

QString AssistantVM::apiBaseUrl() const { return m_sender->apiBaseUrl(); }
QString AssistantVM::apiKey() const { return m_sender->apiKey(); }
QString AssistantVM::apiModel() const { return m_sender->apiModelName(); }
QString AssistantVM::ollamaUrl() const { return m_sender->ollamaUrl(); }
QString AssistantVM::ollamaModel() const { return m_sender->ollamaModelName(); }

bool AssistantVM::configured() const
{
    if (m_sender->provider() == MsgSender::ProviderOllama)
        return !m_sender->ollamaUrl().isEmpty() && !m_sender->ollamaModelName().isEmpty();
    return !m_sender->apiBaseUrl().isEmpty() && !m_sender->apiKey().isEmpty()
        && !m_sender->apiModelName().isEmpty();
}

bool AssistantVM::saveApiConfig(const QString &baseUrl, const QString &apiKey, const QString &model)
{
    if (!isHttpUrl(baseUrl) || apiKey.trimmed().isEmpty() || model.trimmed().isEmpty()) {
        emit commandRejected(QStringLiteral("bad_ai_config"),
                             facadeErrorText(QStringLiteral("bad_ai_config")));
        return false;
    }
    m_sender->setApiConfig(baseUrl, apiKey, model);
    // 密钥不进操作日志。
    AppCore::instance()->logOperation(
        QStringLiteral("管理"),
        QStringLiteral("保存云端 API 设置：%1（模型 %2）").arg(baseUrl.trimmed(), model.trimmed()));
    emit configChanged();
    emit configuredChanged();
    return true;
}

bool AssistantVM::saveOllamaConfig(const QString &serverUrl, const QString &model)
{
    if (!isHttpUrl(serverUrl) || model.trimmed().isEmpty()) {
        emit commandRejected(QStringLiteral("bad_ai_config"),
                             facadeErrorText(QStringLiteral("bad_ai_config")));
        return false;
    }
    m_sender->setOllamaConfig(serverUrl, model);
    AppCore::instance()->logOperation(
        QStringLiteral("管理"),
        QStringLiteral("保存 Ollama 设置：%1（模型 %2）").arg(serverUrl.trimmed(), model.trimmed()));
    emit configChanged();
    emit configuredChanged();
    return true;
}

void AssistantVM::ask(const QString &text)
{
    const QString question = text.trimmed();
    if (question.isEmpty())
        return;

    // W1-5 等确认时，下一句先交给确认流程判断（否定词优先），绝不发给大模型。
    // 评审 §3 的路由顺序：正在等确认 → 危机 → 意图 → 闲聊。
    if (m_confirmPending) {
        handleConfirmAnswer(question);
        return;
    }

    // W2-1 危机二次确认：上一句命中危机、正在等老人回答"要不要叫家人"。
    // 这一步必须排在忙判断之前——否则模型还在思考时回答"要"会被 ai_busy 挡掉。
    if (m_crisisPending) {
        handleCrisisAnswer(question);
        return;
    }

    // 危机判断移到最前面（评审 P0-6）：即使模型在忙，危机话也要先被本地拦下，
    // 不能因为"请稍等"而漏掉呼救。命中不发第三方模型（ADR-0001），
    // 也**不写进记忆**（否则下一轮会随系统提示把危机原话再发给模型）。
    if (CarePhrase::isCrisis(question)) {
        const CarePhrase::Phrase phrase = CarePhrase::forInput(
            question, AppCore::instance()->elderName());
        setCrisisPending(true);
        // 只发一次：由 Main.qml 先问"要不要叫家人"，老人回答后再决定拨不拨号。
        emit crisisDetected(question, phrase.text);
        return;
    }

    if (m_busy) {
        emit commandRejected(QStringLiteral("ai_busy"), facadeErrorText(QStringLiteral("ai_busy")));
        return;
    }

    // 先置忙再发：出错的回调可能在 sendMessage 返回之前就到，它会把忙标志清回去。
    m_question = question;
    refreshSystemPrompt(); // 把最近几轮记忆带进本轮 prompt
    setBusy(true);
    ++m_sentRequestCount;
    emit sentRequestCountChanged();
    m_sender->sendMessage(m_question);
}

void AssistantVM::handleCrisisAnswer(const QString &answer)
{
    const bool yes = isCrisisYes(answer);
    setCrisisPending(false);
    // 肯定才进呼救；否定只取消。两种都只发一次。
    if (yes) {
        AppCore::instance()->logOperation(
            QStringLiteral("呼救"), QStringLiteral("老人确认呼救，进入 SOS 流程"));
        emit crisisConfirmed();
    } else {
        emit crisisCancelled();
    }
}

void AssistantVM::setCrisisPending(bool pending)
{
    if (m_crisisPending == pending)
        return;
    m_crisisPending = pending;
    emit crisisPendingChanged();
}

void AssistantVM::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged();
}
