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

// 把一句话清洗成"用于精确判断"的形式：去掉标点和语气词。
// 评审 R-2/R-3：肯定/否定都只认整句，不能用"句子里含某个字"来猜——
// "不行"含"行"、"疼死我了"含"死"、"今天天气好不好"含"好"，子串判断全错。
QString cleanVerdict(const QString &text)
{
    QString s = text.trimmed();
    // 标点（中英文）
    static const QList<QChar> punct { QChar(QChar::Space), QLatin1Char(' '), QLatin1Char(','),
        QLatin1Char(','), QLatin1Char('.'), QChar(0xFF0C), QChar(0x3002), QChar(0xFF01),
        QChar(0xFF1F), QChar(0xFF1A), QLatin1Char('!'), QLatin1Char('?') };
    for (const QChar &ch : punct)
        s.remove(ch);
    // 句末语气词：啊/呀/呢/吧/嘛/哦/啦/呗，只剥尾部的
    while (!s.isEmpty()) {
        const QChar last = s.at(s.size() - 1);
        if (last == QChar(0x554A) || last == QChar(0x544A) || last == QChar(0x5462)
            || last == QChar(0x5427) || last == QChar(0x55B1) || last == QChar(0x54E6)
            || last == QChar(0x5566) || last == QChar(0x5450)) // 啊呀呢吧嘛哦啦呗
            s.chop(1);
        else
            break;
    }
    return s;
}

// 危机二次确认的回答判断（评审 R-3）。
// 返回 1=进呼救，-1=明确拒绝取消，0=听不懂（重问一次，不猜）。
// 只有明确拒绝才取消；明确同意或再次求救进呼救；其余一律重问，绝不把
// "疼死我了""快点""今天天气好不好"当成拒绝。
int crisisVerdict(const QString &answer)
{
    const QString s = cleanVerdict(answer);
    // 明确拒绝：整句等于这些词才算（"不用了""别打了"也算）。
    static const QStringList no {
        QStringLiteral("不用"), QStringLiteral("不用了"), QStringLiteral("不要"),
        QStringLiteral("不用叫"), QStringLiteral("不需要"), QStringLiteral("不必"),
        QStringLiteral("别打"), QStringLiteral("别打了"), QStringLiteral("别叫"),
        QStringLiteral("算了"), QStringLiteral("没有"), QStringLiteral("没事"),
        QStringLiteral("没事了"), QStringLiteral("不用叫了")
    };
    if (no.contains(s))
        return -1;
    // 明确同意：整句等于这些词，或短语里有清楚的"叫/打/联系"动作。
    static const QStringList yes {
        QStringLiteral("要"), QStringLiteral("好"), QStringLiteral("好的"),
        QStringLiteral("是"), QStringLiteral("是的"), QStringLiteral("嗯"),
        QStringLiteral("对"), QStringLiteral("行"), QStringLiteral("可以"),
        QStringLiteral("叫"), QStringLiteral("叫吧"), QStringLiteral("打"),
        QStringLiteral("打吧"), QStringLiteral("联系"), QStringLiteral("帮我叫"),
        QStringLiteral("通知我女儿"), QStringLiteral("通知家人"), QStringLiteral("快来")
    };
    if (yes.contains(s))
        return 1;
    // 再次求救："快点""家里没人快来""要，没力气说话了"等带紧迫/求救语义的，
    // 不是拒绝，按同意处理（评审 R-3 表里的误判全部要翻过来）。
    static const QStringList urgent {
        QStringLiteral("快点"), QStringLiteral("快叫"), QStringLiteral("快来"), QStringLiteral("救命"),
        QStringLiteral("来人"), QStringLiteral("没人"), QStringLiteral("没力气"),
        QStringLiteral("没有力气"), QStringLiteral("没有人"),
        QStringLiteral("动不了"), QStringLiteral("疼死"), QStringLiteral("难受到了"),
        QStringLiteral("帮我叫"), QStringLiteral("帮我打"), QStringLiteral("帮我联系")
    };
    for (const QString &word : urgent) {
        if (s.contains(word))
            return 1;
    }
    return 0; // 听不懂：重问，不猜
}

// W1-5 建计划确认（评审 R-2）：只认整句精确匹配。
// 返回 1=肯定（执行）、-1=否定（撤销）、0=无关话（再问一遍，不猜）。
// "不行/不好/不确定/改成九点行吗/今天天气好不好"都不能当成同意。
int confirmVerdict(const QString &text)
{
    const QString s = cleanVerdict(text);
    // 否定优先：整句等于这些词，或含明确的否定/改动词。
    static const QStringList noExact {
        QStringLiteral("不对"), QStringLiteral("不用"), QStringLiteral("不要"),
        QStringLiteral("不必"), QStringLiteral("不是"), QStringLiteral("不行"),
        QStringLiteral("不好"), QStringLiteral("不可以"), QStringLiteral("没对"),
        QStringLiteral("不确定"), QStringLiteral("取消"), QStringLiteral("算了"),
        QStringLiteral("不需要"), QStringLiteral("不用了"), QStringLiteral("别建"),
        QStringLiteral("别设"), QStringLiteral("撤销"), QStringLiteral("错了"),
        QStringLiteral("改天"), QStringLiteral("删了"), QStringLiteral("别"),
        QStringLiteral("先别"), QStringLiteral("等一下"), QStringLiteral("错")
    };
    if (noExact.contains(s))
        return -1;
    // "不/别/没/错/改"出现在任何位置都按否定处理（"改成九点行吗""不确定"）。
    // 注意"没错"是肯定，先单独放行。
    if (s == QStringLiteral("没错") || s == QStringLiteral("不错"))
        return 1;
    for (const QChar &ch : QStringLiteral("不别没错改")) {
        if (s.contains(ch))
            return -1;
    }
    // 肯定只认整句。
    static const QStringList yes {
        QStringLiteral("对"), QStringLiteral("好"), QStringLiteral("好的"),
        QStringLiteral("是"), QStringLiteral("是的"), QStringLiteral("嗯"),
        QStringLiteral("行"), QStringLiteral("可以"), QStringLiteral("确认"),
        QStringLiteral("创建"), QStringLiteral("就这个"), QStringLiteral("确定"),
        QStringLiteral("ok"), QStringLiteral("OK")
    };
    if (yes.contains(s))
        return 1;
    return 0; // 其他情况再问一遍，不要猜（"我女儿是谁""应该是晚上八点"）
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
    , m_crisisTimer(new QTimer(this))
{
    // W1-5：10 秒没回应自动取消提案。单次触发，每次 proposePlan 重新 start。
    m_confirmTimer->setSingleShot(true);
    m_confirmTimer->setInterval(10000);
    connect(m_confirmTimer, &QTimer::timeout, this, &AssistantVM::onConfirmTimeout);

    // R-3：危机问句无人回答时，超时先重问一次，再超时自动进可取消的呼救倒计时。
    m_crisisTimer->setSingleShot(true);
    m_crisisTimer->setInterval(10000);
    connect(m_crisisTimer, &QTimer::timeout, this, &AssistantVM::onCrisisTimeout);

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

    // R-1（评审 §4，以第二份为准）：任何状态下先判危机，排在最前面。
    // 即使正在等确认、等危机回答、模型在忙，危机话都必须先被本地拦下，
    // 不能因为"正在确认/请稍等"而漏掉呼救（R-1 实测：等确认时说"胸口疼"没反应、
    // 说"我胸口好疼"因含"好"被建成计划）。命中不发第三方模型（ADR-0001），
    // 也**不写进记忆**（否则下一轮会随系统提示把危机原话再发给模型）。
    if (CarePhrase::isCrisis(question)) {
        // 等危机回答时又出现危机话（"疼死我了""家里没人，快来"）= 再次求救，
        // 直接进呼救，不再重复问一遍（R-3：明确同意或再次求救就进呼救）。
        if (m_crisisPending) {
            resolveCrisis(1);
            return;
        }
        // 命中时先取消当前建计划提案，避免危机话被当成"对/好"写库（R-1）。
        if (m_confirmPending)
            cancelPlan();
        const CarePhrase::Phrase phrase = CarePhrase::forInput(
            question, AppCore::instance()->elderName(),
            !AppCore::instance()->caregiverPhone().isEmpty());
        setCrisisPending(true);
        m_lastCrisisText = question;    // 供重问时复用（不进记忆、不发模型）
        m_crisisAskedOnce = false;      // 新一轮危机，重新开始追问计数
        m_crisisTimer->start();         // 无人回答时按评审建议超时追问
        // 只发一次：由 Main.qml 先问"要不要叫家人"，老人回答后再决定拨不拨号。
        emit crisisDetected(question, phrase.text);
        return;
    }

    // W1-5 等确认时，下一句交给确认流程判断（否定优先），绝不发给大模型。
    if (m_confirmPending) {
        handleConfirmAnswer(question);
        return;
    }

    // W2-1 危机二次确认：上一句命中危机、正在等老人回答"要不要叫家人"。
    // 排在忙判断之前——模型还在思考时回答"要"不能被 ai_busy 挡掉。
    if (m_crisisPending) {
        handleCrisisAnswer(question);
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
    resolveCrisis(crisisVerdict(answer));
}

void AssistantVM::resolveCrisis(int verdict)
{
    if (verdict > 0) {
        // 明确同意或再次求救 → 进呼救。
        setCrisisPending(false);
        m_crisisTimer->stop();
        AppCore::instance()->logOperation(
            QStringLiteral("呼救"), QStringLiteral("老人确认呼救，进入 SOS 流程"));
        emit crisisConfirmed();
    } else if (verdict < 0) {
        // 只有明确拒绝（不用/不要/别打/没事）才取消。
        setCrisisPending(false);
        m_crisisTimer->stop();
        emit crisisCancelled();
    } else {
        // 听不懂：重问一次，不猜成同意也不猜成拒绝（评审 R-3）。
        reaskCrisis();
    }
}

void AssistantVM::confirmCrisis()
{
    if (!m_crisisPending)
        return;
    resolveCrisis(1); // 按钮直接确认，不过文字判断（R-4）
}

void AssistantVM::cancelCrisis()
{
    if (!m_crisisPending)
        return;
    resolveCrisis(-1); // 按钮直接取消，不过文字判断（R-4）
}

void AssistantVM::reaskCrisis()
{
    // 重问时把问句再说一遍（QML 的大字确认层据此刷新），并重置计时。
    // 第二遍仍无人答会在 onCrisisTimeout 里自动进入可取消的呼救倒计时。
    const CarePhrase::Phrase phrase = CarePhrase::forInput(
        m_lastCrisisText, AppCore::instance()->elderName(),
        !AppCore::instance()->caregiverPhone().isEmpty());
    emit crisisDetected(m_lastCrisisText, phrase.text);
    m_crisisTimer->start();
}

void AssistantVM::onCrisisTimeout()
{
    if (!m_crisisPending)
        return;
    if (!m_crisisAskedOnce) {
        // 第一遍没人答（或听不懂）：重问一次，给第二次机会。
        m_crisisAskedOnce = true;
        reaskCrisis();
        return;
    }
    // 第二遍仍无人答：按评审建议自动进入"可取消的呼救倒计时"，
    // 仍允许老人说"不用/没事"取消（Main.qml 的 CallScreen 倒计时可取消）。
    setCrisisPending(false);
    AppCore::instance()->logOperation(
        QStringLiteral("呼救"), QStringLiteral("两次询问无人回答，按预设自动进入 SOS 倒计时"));
    emit crisisConfirmed();
}

void AssistantVM::setCrisisPending(bool pending)
{
    if (m_crisisPending == pending)
        return;
    m_crisisPending = pending;
    if (!pending && m_crisisTimer)
        m_crisisTimer->stop();
    emit crisisPendingChanged();
}

void AssistantVM::setBusy(bool busy)
{
    if (m_busy == busy)
        return;
    m_busy = busy;
    emit busyChanged();
}
