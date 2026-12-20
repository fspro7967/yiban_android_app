#include "assistant_vm.h"

#include "app_core.h"
#include "facade_errors.h"
#include "msgsender.h"
#include "plan_intent.h"
#include "care_phrase_pack.h"

#include <QHash>
#include <QRegularExpression>
#include <QCoreApplication>
#include <QDateTime>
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
    QString s = text;
    static const QRegularExpression punct(QStringLiteral("[\\s\\p{P}]+"),
                                          QRegularExpression::UseUnicodePropertiesOption);
    s.remove(punct);
    // 只剥句末的语气词
    static const QRegularExpression particles(QStringLiteral("[啊呀呢吧嘛哦啦呗]+$"));
    s.remove(particles);
    return s;
}

// 危机二次确认的回答判断（评审 R-3）。
// 返回 1=进呼救，-1=明确拒绝取消，0=听不懂（重问一次，不猜）。
// 做法：先摘掉"不用帮我叫人""别打120"这类拒绝短语，再看剩下的话：
//   还有求救 → 进呼救（"别打电话了，快来人"）；
//   只剩"我/了/谢谢"这类虚词 → 拒绝；
//   还有别的内容 → 重问（"不是没事""不叫不行"）。
// 必须先摘再判：否则"不用帮我叫人"会命中"帮我叫"，"不用打120"会命中危机词"打120"。
int crisisVerdict(const QString &answer)
{
    const QString s = cleanVerdict(answer);

    // "没有"单说是拒绝，但"没有人""没有力气"是求救，所以只认整句。
    if (s == QStringLiteral("没有"))
        return -1;

    static const QRegularExpression refusal(QStringLiteral(
        "(?:不用|不要|不必|不需要|用不着|别|甭|不想|不)再?(?:麻烦)?(?:你|您)?(?:帮我|给我)?"
        "(?:叫|打|联系|通知|喊|找|来)"
        "|不用|不要|不必|不需要|用不着|算了"
        "|没有?(?:摔倒?|跌倒|滑倒|晕倒?|不舒服|难受|疼)|没问题|好着|挺好的?"
        "|没什么事|没啥事|没大事|没事儿?|不要紧|没关系|好多了|好些了|不疼了|不难受了|缓过来了"));
    QString rest = s;
    rest.replace(refusal, QStringLiteral(" ")); // 留空格，免得前后两段拼出新词
    const bool refused = rest != s;

    // 明确同意：整句等于这些词才算。
    static const QStringList yes {
        QStringLiteral("要"), QStringLiteral("好"), QStringLiteral("好的"),
        QStringLiteral("是"), QStringLiteral("是的"), QStringLiteral("嗯"),
        QStringLiteral("对"), QStringLiteral("行"), QStringLiteral("可以"),
        QStringLiteral("叫"), QStringLiteral("打"), QStringLiteral("联系"),
        QStringLiteral("通知我女儿"), QStringLiteral("通知家人")
    };
    if (yes.contains(s))
        return 1;

    // 再次求救：带紧迫/求救语义的，即使同一句里有拒绝也进呼救。
    static const QStringList urgent {
        QStringLiteral("快点"), QStringLiteral("快叫"), QStringLiteral("快打"),
        QStringLiteral("快来"), QStringLiteral("救命"), QStringLiteral("来人"),
        QStringLiteral("没人"), QStringLiteral("没有人"), QStringLiteral("没力气"),
        QStringLiteral("没有力气"), QStringLiteral("动不了"), QStringLiteral("疼死"),
        QStringLiteral("不行了")
    };
    for (const QString &word : urgent) {
        if (rest.contains(word))
            return 1;
    }

    if (refused) {
        static const QRegularExpression filler(QStringLiteral(
            "电话|一二零|120|救护车|家里人|家人|女儿|闺女|儿子|孩子|老伴|他们|她们|人"
            "|谢谢|真的|现在|已经|管|麻烦|操心|担心|自己|能|可以|起来|先|给|我|你|您|他|她|了|的|啊|呀|呢|吧|嘛|哦|啦|呗|\\s"));
        rest.remove(filler);
        return rest.isEmpty() ? -1 : 0;
    }

    // 没有拒绝，又说了一遍危机话 = 再次求救。
    if (CarePhrase::isCrisis(answer))
        return 1;
    // "帮我叫人"：前面带否定的（"没让你帮我叫人"）不算，重问。
    static const QRegularExpression askHelp(QStringLiteral("^[^不别没甭]*帮我(?:叫|打|联系|通知)"));
    return askHelp.match(s).hasMatch() ? 1 : 0;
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
    // "是嘛"是疑问，不是同意；语气词已被剥掉，只能回头看原话。
    if (s == QStringLiteral("是") && text.contains(QStringLiteral("是嘛")))
        return 0;
    // 肯定只认整句。
    static const QStringList yes {
        QStringLiteral("对"), QStringLiteral("对的"), QStringLiteral("好"),
        QStringLiteral("好的"), QStringLiteral("是"), QStringLiteral("是的"),
        QStringLiteral("嗯"), QStringLiteral("行"), QStringLiteral("可以"),
        QStringLiteral("确认"),
        QStringLiteral("创建"), QStringLiteral("就这个"), QStringLiteral("确定"),
        QStringLiteral("ok"), QStringLiteral("OK")
    };
    if (yes.contains(s))
        return 1;
    return 0; // 其他情况再问一遍，不要猜（"我女儿是谁""应该是晚上八点"）
}

// 日志如实写接下来做什么：没有联系人时走的是 120，不是通知家人（评审 R-4）。
QString crisisNextStep()
{
    return AppCore::instance()->caregiverPhone().isEmpty()
        ? QStringLiteral("没有紧急联系人，进入拨打 120 倒计时")
        : QStringLiteral("进入 SOS 倒计时");
}

// 念给老人听的失败说明（W2-3）：不出现技术词，并说清哪些还能用。
QString failureText(const QString &question, bool configured)
{
    static const QRegularExpression planWords(QStringLiteral("改到|改成|取消.*提醒|提醒.*取消"));
    if (PlanIntent::looksLikeCreate(question) || question.contains(planWords))
        return QStringLiteral("提醒这件事我现在办不了，没有改动。等网好了您再说一遍。");
    if (!configured)
        return QStringLiteral("我还不会聊天，得请家里人先帮忙弄好。提醒和记喝水照常能用。");
    return QStringLiteral("我这会儿连不上，聊不了天。提醒照常会响，喝水吃药也能跟我说。");
}

QString occurrenceText(const QVariantMap &occ) // "早上8点吃降压药"
{
    const QTime due = QDateTime::fromMSecsSinceEpoch(
                          occ.value(QStringLiteral("dueTs")).toLongLong()).time();
    return PlanIntent::clockText(due.hour(), due.minute())
        + occ.value(QStringLiteral("title")).toString();
}

bool isConfirmed(const QVariantMap &occ)
{
    return occ.value(QStringLiteral("state")).toString() == QStringLiteral("confirmed");
}

// 离到点超过这么久就不提前记：晚上的药不能在中午记成吃过了。
constexpr qint64 kEarlyDoneMs = 60 * 60 * 1000;

// 编辑计划后同一天同一序号可能复用 occurrenceId。只比较事项内容，允许正常响铃、升级。
QVariantMap doneTarget(const QVariantMap &occ)
{
    QVariantMap target;
    for (const auto *key : {"occurrenceId", "dueTs", "title", "dose", "note"})
        target.insert(key, occ.value(key));
    return target;
}

QHash<qint64, QVariantMap> confirmableTargets()
{
    auto *core = AppCore::instance();
    QHash<qint64, QVariantMap> targets;
    for (const auto &entry : core->occurrencesToday()) {
        const auto occ = entry.toMap();
        if (occ.value("canConfirm").toBool()
            && occ.value("dueTs").toLongLong() <= core->nowMs() + kEarlyDoneMs)
            targets.insert(occ.value("occurrenceId").toLongLong(), doneTarget(occ));
    }
    return targets;
}

const QString changedReminder = QStringLiteral("刚才的提醒有变化，这次没有记。请重新说一下。");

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
    , m_draftTimer(new QTimer(this))
{
    // W1-5：10 秒没回应自动取消提案。单次触发，每次 proposePlan 重新 start。
    m_confirmTimer->setSingleShot(true);
    m_confirmTimer->setInterval(10000);
    connect(m_confirmTimer, &QTimer::timeout, this, &AssistantVM::onConfirmTimeout);

    connect(AppCore::instance(), &AppCore::demoModeChanged, this, [this] {
        m_doneChoices.clear();
        if (m_confirmPending)
            cancelPlan();
        setDraft({});
    });

    // 反问本身念完就要 5～8 秒，所以比确认的 10 秒长。
    m_draftTimer->setSingleShot(true);
    m_draftTimer->setInterval(30000);
    connect(m_draftTimer, &QTimer::timeout, this, &AssistantVM::cancelDraft);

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
        const QString question = m_question;
        m_question.clear();
        setBusy(false);
        // 日志只写原因，不写老人说的话。
        AppCore::instance()->logOperation(
            QStringLiteral("语音"), QStringLiteral("大模型没有回复：%1").arg(error));
        emit failureDetail(error);
        emit failed(failureText(question, configured()));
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
    // 正在等"要不要叫家人"的回答：这句要交给 ask()，不能插进来建计划。
    if (m_crisisPending)
        return {};

    return draftPending() ? answerDraft(text) : acceptPlan(PlanIntent::parse(text));
}

QVariantMap AssistantVM::acceptPlan(const PlanIntent::Result &result)
{
    const QVariantMap proposal = PlanIntent::toMap(result);
    if (!result.ok)
        return proposal;
    m_doneChoices.clear(); // 新建提醒已接管对话，旧的选项不再有效。
    // needsClarify（有一处没听准）只能反问，不进入确认流程、不写库。
    // 只差一项的留作草稿，下一句补上就行；其余的要整句重说。
    if (result.needsClarify) {
        setDraft(result.missing.isEmpty() ? PlanIntent::Result() : result);
        emit planClarify(result.clarifyText);
        return proposal;
    }

    setDraft({});
    m_pendingPlan = proposal;
    setConfirmPending(true);
    m_confirmTimer->start(); // 10 秒没回应自动取消

    // 大字卡片 + 播报："您是说……对吗？"。确认文案由最终规则生成，说的=存的。
    const QString reply = proposal.value(QStringLiteral("confirmText")).toString();
    emit planProposed(reply);
    return proposal;
}

QVariantMap AssistantVM::answerDraft(const QString &answer)
{
    const QString said = cleanVerdict(answer);
    static const QStringList giveUp {
        QStringLiteral("不用"), QStringLiteral("不用了"), QStringLiteral("不要"), QStringLiteral("不要了"),
        QStringLiteral("算了"), QStringLiteral("取消"), QStringLiteral("不需要"), QStringLiteral("没事"),
        QStringLiteral("没事了"), QStringLiteral("不设了"), QStringLiteral("别设了"), QStringLiteral("不建了"),
        QStringLiteral("不提醒了")
    };
    // ok=true 表示这句已在本地处理，调用方不要再发给大模型。
    const QVariantMap handled { { QStringLiteral("ok"), true } };
    if (giveUp.contains(said)) {
        cancelDraft();
        return handled;
    }

    const PlanIntent::Result fresh = PlanIntent::parse(answer);
    if (fresh.ok && !fresh.needsClarify) // 说了完整的新提醒，用新的
        return acceptPlan(fresh);
    const PlanIntent::Result filled = PlanIntent::fillDraft(m_draft, answer);
    if (filled.ok)
        return acceptPlan(filled);
    if (fresh.ok)                        // 新的一句，只是也没说全
        return acceptPlan(fresh);

    // 答非所问：重问一次，还不对就放弃，不猜。
    if (!m_draftReasked) {
        m_draftReasked = true;
        m_draftTimer->start();
        emit planClarify(m_draft.clarifyText);
        return handled;
    }
    setDraft({});
    emit planCancelled(QStringLiteral("我没听明白，这条先不设了。请把时间和事情一起再说一遍"));
    return handled;
}

void AssistantVM::setDraft(const PlanIntent::Result &draft)
{
    const bool had = draftPending();
    m_draft = draft;
    m_draftReasked = false;
    if (draftPending())
        m_draftTimer->start();
    else
        m_draftTimer->stop();
    if (had || draftPending())
        emit draftChanged();
}

void AssistantVM::cancelDraft()
{
    if (!draftPending())
        return;
    setDraft({});
    emit planCancelled(QStringLiteral("好的，这条提醒先不设了"));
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

    if (plan.contains(QStringLiteral("action"))) {
        runAction(plan);
        return;
    }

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
    if (AppCore::instance()->createPlan(toCreate, &error) <= 0) {
        // 没写进库就不能说"已设好"，否则老人以为有提醒，实际不会响。
        AppCore::instance()->logOperation(
            QStringLiteral("提醒"), QStringLiteral("对话创建失败：%1").arg(error));
        emit planCancelled(QStringLiteral("这条提醒没有设好，请再说一遍"));
        return;
    }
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
    const bool isRecord = m_pendingPlan.contains(QStringLiteral("action"));
    m_pendingPlan.clear();
    setConfirmPending(false);
    m_confirmTimer->stop();
    // 取消不改任何数据；只播报一句安慰话。
    emit planCancelled(isRecord ? QStringLiteral("好的，那就不记了")
                                : QStringLiteral("好的，那就不改了"));
}

void AssistantVM::handleConfirmAnswer(const QString &answer)
{
    const int verdict = confirmVerdict(answer);
    if (verdict > 0) {
        confirmPlan();
    } else if (verdict < 0) {
        cancelPlan();
    } else {
        // 听不懂：既不确认也不取消，把问句再问一遍并重新计时（评审 R-2）。
        // 这一句绝不发给大模型（评审 B-6：等确认时下一句先给确认流程）。
        m_confirmTimer->start();
        emit planProposed(m_pendingPlan.value(QStringLiteral("confirmText")).toString());
    }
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
    //
    // 唯一例外是正在等"要不要叫家人/打 120"的回答：这时先过 crisisVerdict()。
    // "不用打120""不要叫救护车"本身含危机词，直接判危机会把拒绝变成呼救；
    // 再次求救（"疼死我了"）由 crisisVerdict() 判成进呼救。
    // 排在忙判断之前——模型还在思考时回答"要"不能被 ai_busy 挡掉。
    if (m_crisisPending) {
        handleCrisisAnswer(question);
        return;
    }
    if (CarePhrase::isCrisis(question)) {
        interruptLocalDialog();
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

    // 反问之后的下一句先用来补草稿，不发给大模型。
    if (draftPending()) {
        answerDraft(question);
        return;
    }

    // W2-2 / W2-3：本地能办的不等模型，也不依赖网络。
    if (handleLocal(question))
        return;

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

// ---------------------------------------------------------------- W2-2 本地意图
//
// 这里的问答不写进多轮记忆：记忆会随下一句闲聊发给大模型，
// 而安排里有药名，没必要让第三方知道。

bool AssistantVM::handleLocal(const QString &question)
{
    if (!m_doneChoices.isEmpty() && answerDoneChoice(question))
        return true;

    AppCore *core = AppCore::instance();
    const LocalIntent::Result said = LocalIntent::parse(question);
    switch (said.kind) {
    case LocalIntent::Kind::None:
        return false;
    case LocalIntent::Kind::TodayQuery:
        emit replyReady(question, todayText());
        return true;
    case LocalIntent::Kind::MarkDone:
        return handleDone(said, question);
    case LocalIntent::Kind::Water: {
        const int room = core->waterGoal() - core->waterCups();
        if (room <= 0) { // 与记录页一致：喝够了不再加
            emit replyReady(question, QStringLiteral("今天的水已经喝够了，不用再记了。"));
            return true;
        }
        const int cups = qMin(said.amount, room);
        proposeAction({ { QStringLiteral("action"), QStringLiteral("water") },
                        { QStringLiteral("amount"), cups } },
                      cups < said.amount
                          ? QStringLiteral("再记%1杯就够今天的量了，给您记%1杯水，对吗？").arg(cups)
                          : QStringLiteral("给您记上%1杯水，对吗？").arg(cups));
        return true;
    }
    case LocalIntent::Kind::SleepStart:
        proposeAction({ { QStringLiteral("action"), QStringLiteral("sleep_start") } },
                      QStringLiteral("给您记上现在开始睡觉，对吗？"));
        return true;
    case LocalIntent::Kind::SleepEnd:
        proposeAction({ { QStringLiteral("action"), QStringLiteral("sleep_end") } },
                      QStringLiteral("给您记上现在起床，对吗？"));
        return true;
    case LocalIntent::Kind::Activity:
        proposeAction({ { QStringLiteral("action"), QStringLiteral("activity") },
                        { QStringLiteral("amount"), said.amount },
                        { QStringLiteral("activity"), said.activity } },
                      QStringLiteral("给您记上%1%2分钟，对吗？").arg(said.activity).arg(said.amount));
        return true;
    }
    return false;
}

// 播报最多 40 字（VoiceVM 会截断），所以只说件数和最近两件。
QString AssistantVM::todayText() const
{
    AppCore *core = AppCore::instance();
    QVariantList left;
    int total = 0, done = 0;
    bool paused = false;
    for (const QVariant &entry : core->occurrencesToday()) {
        const QVariantMap occ = entry.toMap();
        ++total;
        if (isConfirmed(occ))
            ++done;
        else if (occ.value(QStringLiteral("paused")).toBool())
            paused = true;
        else if (occ.value(QStringLiteral("canConfirm")).toBool())
            left.append(occ); // 过时不能补做的不算：说了也做不了
    }
    if (!left.isEmpty()) {
        QString text = QStringLiteral("今天还有%1件事：%2")
                           .arg(left.size()).arg(occurrenceText(left.first().toMap()));
        if (left.size() > 1)
            text += QStringLiteral("，") + occurrenceText(left.at(1).toMap());
        return text + (left.size() > 2 ? QStringLiteral("，后面的到时候我再提醒您。")
                                       : QStringLiteral("。"));
    }
    if (paused)
        return QStringLiteral("提醒现在暂停着，今天没有要做的事。");
    if (total == 0)
        return QStringLiteral("今天没有安排，您歇着就好。");
    return done == total ? QStringLiteral("今天的事都做完了，真不错。")
                         : QStringLiteral("今天没有要做的事了。");
}

bool AssistantVM::handleDone(const LocalIntent::Result &said, const QString &question)
{
    AppCore *core = AppCore::instance();
    const bool bare = said.topic.isEmpty() && said.hourFrom == 0 && said.hourTo == 24;
    QVariantList ready;
    QVariantMap done, future, blocked;
    for (const QVariant &entry : core->occurrencesToday()) {
        const QVariantMap occ = entry.toMap();
        // 只说"吃过了"：只认正在提醒的那条，否则多半说的是吃饭。
        const bool hit = bare
            ? occ.value(QStringLiteral("occurrenceId")).toLongLong() == core->activeOccurrenceId()
            : LocalIntent::matches(said, occ);
        if (!hit)
            continue;
        if (isConfirmed(occ))
            done = occ;
        else if (!occ.value(QStringLiteral("canConfirm")).toBool())
            blocked = occ;
        else if (occ.value(QStringLiteral("dueTs")).toLongLong() > core->nowMs() + kEarlyDoneMs)
            future = future.isEmpty() ? occ : future;
        else
            ready.append(occ);
    }

    if (ready.size() == 1) {
        proposeDone(ready.first().toMap());
    } else if (ready.size() > 1) {
        askWhichDone(ready);
    } else if (!blocked.isEmpty()) {
        emit replyReady(question, blocked.value(QStringLiteral("paused")).toBool()
            ? QStringLiteral("提醒现在暂停着，这条先不记。")
            : QStringLiteral("%1已经过了时间，不能再补记。").arg(occurrenceText(blocked)));
    } else if (!done.isEmpty()) {
        emit replyReady(question, QStringLiteral("%1已经记过了，不用再记。").arg(occurrenceText(done)));
    } else if (!future.isEmpty()) {
        emit replyReady(question, QStringLiteral("%1还没到时间，我先不记，到点提醒您。")
                                      .arg(occurrenceText(future)));
    } else if (said.topic.endsWith(QStringLiteral("药"))) {
        emit replyReady(question, QStringLiteral("今天的提醒里没有这个药，我先不记。"));
    } else {
        return false; // "我吃过苹果了"是闲聊
    }
    return true;
}

bool AssistantVM::answerDoneChoice(const QString &answer)
{
    // 始终按刚才读出的顺序解释序号。手机、板子或同步处理过的项不能挤掉原来的位置。
    const QVariantList choices = m_doneChoices;
    m_doneChoices.clear();
    static const QRegularExpression ordinal(QStringLiteral(
        "^(?:是|就)?第([0-9]{1,3}|[一二两三四五六七八九]?十[一二三四五六七八九]?|[一二两三四五六七八九])[个条]?$"));
    const auto nth = ordinal.match(cleanVerdict(answer));
    if (nth.hasMatch()) {
        const int number = PlanIntent::numberValue(nth.captured(1));
        if (number > 0 && number <= choices.size())
            proposeDone(choices.at(number - 1).toMap());
        else
            emit planCancelled(QStringLiteral("刚才没有这一条，请重新说一下。"));
        return true;
    }

    const LocalIntent::Result said = LocalIntent::parseTopic(answer);
    QVariantList hits;
    for (const QVariant &occ : std::as_const(choices)) {
        if (LocalIntent::matches(said, occ.toMap()))
            hits.append(occ);
    }
    if (hits.size() == 1) {
        proposeDone(hits.first().toMap());
        return true;
    }
    // 还是分不清（"都吃了"也算）：再问一遍，一次只记一条。
    if (hits.size() > 1 || (said.kind == LocalIntent::Kind::MarkDone && said.topic.isEmpty()
                            && !choices.isEmpty())) {
        askWhichDone(hits.isEmpty() ? choices : hits);
        return true;
    }
    return false;
}

void AssistantVM::askWhichDone(const QVariantList &choices)
{
    const auto current = confirmableTargets();
    QStringList names;
    m_doneChoices.clear();
    for (const QVariant &entry : choices) {
        const QVariantMap occ = entry.toMap();
        const auto target = doneTarget(occ);
        if (current.value(target.value("occurrenceId").toLongLong()) != target)
            continue;
        m_doneChoices.append(target);
        names << occurrenceText(occ);
    }
    if (names.size() < 2) {
        m_doneChoices.clear();
        emit planCancelled(changedReminder);
        return;
    }
    emit planClarify(QStringLiteral("您说的是哪一条？") + names.join(QStringLiteral("，还是")) + QStringLiteral("？"));
}

void AssistantVM::proposeDone(const QVariantMap &occurrence)
{
    const auto target = doneTarget(occurrence);
    if (confirmableTargets().value(target.value("occurrenceId").toLongLong()) != target) {
        emit planCancelled(changedReminder);
        return;
    }
    proposeAction({ { QStringLiteral("action"), QStringLiteral("done") },
                    { QStringLiteral("occurrenceId"), target.value("occurrenceId") },
                    { QStringLiteral("target"), target } },
                  QStringLiteral("%1，给您记成做完了，对吗？").arg(occurrenceText(occurrence)));
}

void AssistantVM::proposeAction(QVariantMap action, const QString &confirmText)
{
    action[QStringLiteral("confirmText")] = confirmText;
    m_pendingPlan = action;
    setConfirmPending(true);
    m_confirmTimer->start();
    emit planProposed(confirmText);
}

void AssistantVM::runAction(const QVariantMap &action)
{
    AppCore *core = AppCore::instance();
    const QString kind = action.value(QStringLiteral("action")).toString();
    const int amount = action.value(QStringLiteral("amount")).toInt();

    if (kind == QStringLiteral("done")) {
        const auto id = action.value("occurrenceId").toLongLong();
        if (id <= 0 || confirmableTargets().value(id) != action.value("target").toMap()) {
            emit planCancelled(changedReminder);
            return;
        }
        QString error;
        if (core->confirm(id, &error))
            emit planConfirmed(QStringLiteral("好的，记下了"));
        else // 确认前在首页点掉了、过了零点等：如实说没记
            emit planCancelled(QStringLiteral("没有再记：%1").arg(facadeErrorText(error)));
    } else if (kind == QStringLiteral("water")) {
        // 一杯一条，和记录页的"喝了一杯"相同，修正和少记一杯才对得上。
        for (int i = 0; i < amount; ++i)
            core->addRecord(QStringLiteral("water"), 1, QStringLiteral("杯"));
        emit planConfirmed(QStringLiteral("记下了，今天喝了%1杯水").arg(core->waterCups()));
    } else if (kind == QStringLiteral("sleep_start")) {
        core->addRecord(kind, 0, QString());
        emit planConfirmed(QStringLiteral("记下了，您好好睡"));
    } else if (kind == QStringLiteral("sleep_end")) {
        core->addRecord(kind, 0, QString());
        emit planConfirmed(QStringLiteral("记下了，您起床了"));
    } else if (kind == QStringLiteral("activity")) {
        core->addRecord(kind, amount, QStringLiteral("分钟"));
        emit planConfirmed(QStringLiteral("记下了，%1%2分钟")
                               .arg(action.value(QStringLiteral("activity")).toString()).arg(amount));
    }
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
            QStringLiteral("呼救"), QStringLiteral("老人确认呼救，") + crisisNextStep());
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

// 呼救优先。停掉旧确认和草稿计时器，不用 planCancelled 播报打断倒计时。
void AssistantVM::interruptLocalDialog()
{
    m_confirmTimer->stop();
    m_doneChoices.clear();
    m_pendingPlan.clear();
    setConfirmPending(false);
    setDraft({});
    emit dialogInterrupted();
}

void AssistantVM::endCrisisForSos()
{
    interruptLocalDialog();
    if (!m_crisisPending)
        return;
    setCrisisPending(false); // 同时停掉重问/自动呼救的计时
    AppCore::instance()->logOperation(
        QStringLiteral("呼救"), QStringLiteral("等待回答时已进入呼救，") + crisisNextStep());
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
        QStringLiteral("呼救"), QStringLiteral("两次询问无人回答，") + crisisNextStep());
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
