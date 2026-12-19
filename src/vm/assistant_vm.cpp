#include "assistant_vm.h"

#include "app_core.h"
#include "facade_errors.h"
#include "msgsender.h"
#include "plan_intent.h"
#include "care_phrase_pack.h"

#include <QCoreApplication>
#include <QQmlEngine>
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
{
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
