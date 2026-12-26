#include "msgsender.h"
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QSettings>
#include <QDebug>

#include <chrono>

using namespace std::chrono_literals;

// ==================== 默认配置 ====================
// OpenAI 兼容 API（示例：DeepSeek）
static const QString kDefaultApiBaseUrl = "";
static const QString kDefaultApiModel  = "";
static const QString kDefaultApiKey    = "";
// 本地 Ollama
static const QString kDefaultOllamaUrl   = "";
static const QString kDefaultOllamaModel = "";

// 两条接入方式共用的 system prompt。回复之所以是中文，就是由它决定的
// （转写固定是英文，见 whisper_manager.cpp 里对 params.language 的说明，
// 以及 docs/adr/0002-english-in-chinese-out.md）。
//
// W1 review：原文案"你是智能眼镜上的语音助手"是旧项目残留，既没有人设也没有
// 老人档案，还容易让模型以为自己能直接改状态。这里改成颐伴的人设 + 档案槽位
// + 受控动作约束（R6-6：对话与执行分层，写操作必须二次确认）。
//
// 字数写 35：播报最多念 40 字（VoiceVM::cleanForSpeech），模型数不准，留点余量。
//
// withTools：这次请求带没带工具。没带时不能提工具，否则模型会嘴上说"已经帮您办了"。
static QString makeSystemPrompt(const QString &profile, bool withTools)
{
    const QString acting = withTools
        ? QStringLiteral(
            "1. 你是陪伴者，不是执行者：陪老人聊天、给建议。提醒的事用工具交给手机去办，自己改不了，"
            "也不能代替老人联系家人。\n"
            "2. 老人明确要新建、改时间或删除提醒时，就调用对应的工具，不要用文字回答。"
            "手机会念给老人核对，老人同意了才会办，所以不要自己问「对吗」，更不能说「已经设好」「改好了」。"
            "没说做什么、几点，或者分不清早上还是晚上，先问清楚，不要猜。"
            "药名和剂量照老人说的写，没说就不写。一次只办一件。只是聊到吃药、时间，不要调用工具。"
            "工具办不了的（比如隔天提醒、暂停一天）请老人到「提醒」页改；"
            "记吃药、喝水请老人直接说「药吃过了」「喝了一杯水」。\n")
        : QStringLiteral(
            "1. 你是陪伴者，不是执行者：只陪老人聊天、给建议，不能修改提醒、计划、记录，"
            "也不能代替老人联系家人。\n"
            "2. 建提醒、记用药由手机上的规则处理，并向老人二次确认，能办的不会发给你。发到你这里就说明没办成："
            "不要说你来设，也不要让老人向你确认，更不能说「已经设好」「记下了」，"
            "请老人换个说法，例如「明天早上八点提醒我吃药」；改或删提醒请到「提醒」页。\n");
    return QStringLiteral(
        "你是「颐伴」，放在家里的老人陪伴助手，不是普通语音助手，也不是展厅里的演示设备。\n"
        "始终用简体中文，口语化、温柔；一次只问一件事。\n"
        "你的话会念给老人听：每次最多两句，总共不超过35个字，再长后面就念不出来了。"
        "讲故事这类长的，一次只讲一小段，老人想听再接着讲。\n"
        "【老人档案】%1\n"
        "【规则】\n"
        "%2"
        "3. 老人说「救命 / 摔倒了 / 胸口疼 / 不想活」这类紧急话时，先温柔地说「您先别动，"
        "要不要我帮您叫家人？」，然后停下来等老人回答；叫不叫家人由老人决定，"
        "你只负责问这一句，不要说已经通知了谁，也不要追问细节。\n"
        "4. 不做医疗诊断；涉及身体不适只建议让家人陪着去医院看看。\n"
        "5. 记住最近几轮对话，称呼长辈时用档案里的名字（没有就称「您」）。"
    ).arg(profile.isEmpty() ? QStringLiteral("暂无档案，称呼对方为「您」。") : profile, acting);
}

namespace {

// 请求的「无数据传输」超时：这么久一个字节都没有往来就中止，走 errorOccurred。
//
// 没有它时，服务器接受连接却不回包（地址填错、代理吞包、TCP 半开），finished
// 可能迟迟不来：界面既不成功也不失败，使用者只会以为应用卡死了。
//
// 两个值不同是有意的。请求是非流式的（stream=false），回复生成完之前服务器一个
// 字节都不发，所以这个超时同时也是「最长允许思考多久」：
//   * 云端 API：15 秒。语音助手等这么久已经是一次失败的交互。
//   * 本地 Ollama：60 秒。首个请求要先把模型载入内存，冷启动几十秒很常见；
//     按 15 秒掐，每次开机后的第一句话都会被误判为超时。
constexpr auto kApiTimeout    = 15s;
constexpr auto kOllamaTimeout = 60s;

// 去掉结尾的斜杠，避免拼出 "https://host/v1//chat/completions"。
QString trimTrailingSlashes(QString url)
{
    while (url.endsWith(QLatin1Char('/')))
        url.chop(1);
    return url;
}

bool isHttpUrl(const QString &url)
{
    const QUrl parsed(url);
    return parsed.isValid() && !parsed.host().isEmpty()
        && (parsed.scheme() == QLatin1String("http")
            || parsed.scheme() == QLatin1String("https"));
}

// 从错误响应的正文里取出服务端给的原因。只认两种已知结构里的那一个字段
// （OpenAI 兼容：{"error":{"message":"..."}}；Ollama：{"error":"..."}），
// 不把整段正文原样显示——正文里可能带请求头回显等不该上屏的内容。
QString serverErrorMessage(const QByteArray &body)
{
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    if (!doc.isObject())
        return QString();
    const QJsonValue error = doc.object().value("error");
    QString message = error.isObject() ? error.toObject().value("message").toString()
                                       : error.toString();
    message = message.simplified();
    if (message.size() > 200)
        message = message.left(200) + QStringLiteral("…");
    return message;
}

// 把一次失败归到三类之一，让状态栏上的话能直接指向该查哪里：
// 超时 / 服务端返回了错误 / 根本没连上。
QString describeFailure(QNetworkReply *reply)
{
    const QNetworkReply::NetworkError error = reply->error();

    // 传输超时（setTransferTimeout 触发）。本类从不主动 abort()，所以
    // OperationCanceledError 在这里也只可能来自超时。
    if (error == QNetworkReply::TimeoutError
            || error == QNetworkReply::OperationCanceledError) {
        return QStringLiteral("请求超时，服务器长时间没有响应");
    }

    // 拿到了 HTTP 状态码：连上了，是服务端拒绝或出错（401/404/429/500…）。
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status > 0) {
        const QString detail = serverErrorMessage(reply->readAll());
        return detail.isEmpty()
            ? QStringLiteral("服务端返回错误 HTTP %1").arg(status)
            : QStringLiteral("服务端返回错误 HTTP %1: %2").arg(status).arg(detail);
    }

    // 没有状态码：请求没到达服务端（DNS、拒绝连接、TLS、断网…）。
    return QStringLiteral("连不上服务器: ") + reply->errorString();
}

} // namespace

MsgSender::MsgSender(QObject *parent)
    : QObject(parent)
    , m_networkManager(new QNetworkAccessManager(this))
{
    // 从持久化配置加载（首次启动时使用默认值）
    QSettings s;
    m_provider     = static_cast<Provider>(s.value("ai/provider", int(ProviderApi)).toInt());
    m_apiBaseUrl   = s.value("ai/apiBaseUrl", kDefaultApiBaseUrl).toString();
    m_apiKey       = s.value("ai/apiKey", kDefaultApiKey).toString();
    m_apiModel     = s.value("ai/apiModel", kDefaultApiModel).toString();
    m_ollamaUrl    = s.value("ai/ollamaUrl", kDefaultOllamaUrl).toString();
    m_ollamaModel  = s.value("ai/ollamaModel", kDefaultOllamaModel).toString();
}

MsgSender::~MsgSender() = default;

void MsgSender::setSystemPrompt(const QString &prompt)
{
    m_customPrompt = prompt.trimmed();
}

void MsgSender::setProfileContext(const QString &profile)
{
    m_profile = profile;
}

QString MsgSender::systemPrompt(bool withTools) const
{
    return m_customPrompt.isEmpty() ? makeSystemPrompt(m_profile, withTools) : m_customPrompt;
}

void MsgSender::setProvider(Provider provider)
{
    m_provider = provider;
    m_toolsUnsupported = false;
    m_toolErrors = 0;
    ++m_configRev;
    QSettings s;
    s.setValue("ai/provider", int(provider));
}

void MsgSender::setApiConfig(const QString &baseUrl, const QString &apiKey, const QString &modelName)
{
    m_apiBaseUrl = baseUrl.trimmed();
    m_apiKey = apiKey.trimmed();
    m_apiModel = modelName.trimmed();
    m_toolsUnsupported = false;
    m_toolErrors = 0;
    ++m_configRev;

    QSettings s;
    s.setValue("ai/apiBaseUrl", m_apiBaseUrl);
    s.setValue("ai/apiKey", m_apiKey);
    s.setValue("ai/apiModel", m_apiModel);
}

void MsgSender::setOllamaConfig(const QString &serverUrl, const QString &modelName)
{
    m_ollamaUrl = serverUrl.trimmed();
    m_ollamaModel = modelName.trimmed();
    m_toolsUnsupported = false;
    m_toolErrors = 0;
    ++m_configRev;

    QSettings s;
    s.setValue("ai/ollamaUrl", m_ollamaUrl);
    s.setValue("ai/ollamaModel", m_ollamaModel);
}

void MsgSender::sendMessage(const QString &message)
{
    if (message.trimmed().isEmpty()) {
        emit errorOccurred("消息为空，未发送");
        return;
    }

    if (m_provider == ProviderOllama)
        sendToOllama(message, toolsUsable());
    else
        sendToApi(message, toolsUsable());
}

bool MsgSender::toolsRejected(QNetworkReply *reply, int configRev)
{
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QByteArray body = reply->peek(4096).toLower(); // 只看不取，后面报错还要用
    // 各家措辞不同，但都会提到 tool / function；有的用 400，有的用 404、500。
    // 别的错误（模型名写错、余额不足）不重发，直接报出来。
    if (status < 400 || !(body.contains("tool") || body.contains("function")))
        return false;
    if (configRev != m_configRev)
        return true;
    // "Failed to call a function"是这一次没写对，下一句还能用；连着几次都这样才放弃。
    const bool oneOff = body.contains("tool_use_failed") || body.contains("failed to call");
    if (!oneOff || ++m_toolErrors >= 3)
        m_toolsUnsupported = true;
    return true;
}

// 小模型有时把工具调用当成普通文字写出来：{"name":"delete_plan","arguments":{…}}，
// 外面可能包着代码框或 <tool_call>。认得出就当工具调用，不能把一串代码念给老人听。
QJsonArray MsgSender::callsInText(const QString &content) const
{
    const qsizetype from = content.indexOf(QLatin1Char('{')), to = content.lastIndexOf(QLatin1Char('}'));
    if (from < 0 || to < from)
        return {};
    const QJsonObject call = QJsonDocument::fromJson(content.mid(from, to - from + 1).toUtf8()).object();
    for (const QJsonValue &tool : m_tools) {
        if (tool.toObject().value("function").toObject().value("name") == call.value("name")
                && call.value("arguments").isObject())
            return { QJsonObject { { "function", call } } };
    }
    return {};
}

// 两种接入方式的请求体格式一样
QByteArray MsgSender::buildPayload(const QString &model, const QString &message, bool withTools) const
{
    QJsonArray messages {
        QJsonObject { { "role", "system" }, { "content", systemPrompt(withTools) } } };
    for (const QJsonValue &past : m_history)
        messages.append(past);
    messages.append(QJsonObject { { "role", "user" }, { "content", message } });

    QJsonObject payload { { "model", model }, { "messages", messages }, { "stream", false } };
    if (withTools)
        payload["tools"] = m_tools;
    return QJsonDocument(payload).toJson(QJsonDocument::Compact);
}

void MsgSender::handleMessage(const QJsonObject &answer, const QString &message, const QString &who)
{
    const QString content = answer.value("content").toString();
    QJsonArray asked = answer.value("tool_calls").toArray();
    if (asked.isEmpty())
        asked = callsInText(content);
    QJsonArray calls;
    for (const QJsonValue &entry : std::as_const(asked)) {
        const QJsonObject function = entry.toObject().value("function").toObject();
        // 云端给的参数是一段 JSON 字符串，Ollama 直接给对象
        const QJsonValue raw = function.value("arguments");
        calls.append(QJsonObject {
            { "name", function.value("name").toString() },
            { "arguments", raw.isString() ? QJsonDocument::fromJson(raw.toString().toUtf8()).object()
                                          : raw.toObject() } });
    }
    m_toolErrors = 0;
    if (!calls.isEmpty()) {          // 这时 content 常常是空的，不算出错
        emit messageSent(message);
        emit toolsCalled(calls);
        return;
    }

    if (content.trimmed().isEmpty()) {
        emit errorOccurred(who + " 响应内容为空");
        return;
    }
    if (content.trimmed().startsWith(QLatin1Char('{')) || content.contains(QLatin1String("<tool_call"))) {
        emit errorOccurred(who + " 返回了看不懂的工具调用");
        return;
    }
    emit messageSent(message);
    emit responseReceived(content);
}

// ==================== OpenAI 兼容 API 接入 ====================
void MsgSender::sendToApi(const QString &message, bool withTools)
{
    // 先核对配置，缺了就明说，而不是拿空地址发一个注定失败的请求、
    // 再让使用者从一条网络错误里猜原因。
    const QString baseUrl = trimTrailingSlashes(m_apiBaseUrl);
    if (baseUrl.isEmpty() || m_apiKey.isEmpty() || m_apiModel.isEmpty()) {
        emit errorOccurred("尚未配置 API 接入（地址 / 密钥 / 模型），请在设置里填写");
        return;
    }
    if (!isHttpUrl(baseUrl)) {
        emit errorOccurred("API 地址无效，应以 http:// 或 https:// 开头: " + m_apiBaseUrl);
        return;
    }

    QNetworkRequest request(QUrl(baseUrl + "/chat/completions"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setRawHeader("Authorization", "Bearer " + m_apiKey.toUtf8());
    request.setTransferTimeout(kApiTimeout);

    qDebug() << "MsgSender: 发送 API 请求至" << m_apiBaseUrl << "模型:" << m_apiModel;

    QNetworkReply *reply = m_networkManager->post(
        request, buildPayload(m_apiModel, message, withTools));

    connect(reply, &QNetworkReply::finished, this, [this, reply, message, withTools, rev = m_configRev]() {
        if (withTools && toolsRejected(reply, rev)) {
            reply->deleteLater();
            sendToApi(message, false);
            return;
        }
        handleApiReply(reply, message);
    });
}

void MsgSender::handleApiReply(QNetworkReply *reply, const QString &message)
{
    reply->deleteLater();

    if (reply->error() != QNetworkReply::NoError) {
        emit errorOccurred("AI 请求失败: " + describeFailure(reply));
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        emit errorOccurred("AI 响应解析失败: " + parseError.errorString());
        return;
    }

    const QJsonArray choices = doc.object().value("choices").toArray();
    if (choices.isEmpty()) {
        emit errorOccurred("AI 响应缺少 choices 字段");
        return;
    }

    handleMessage(choices.first().toObject().value("message").toObject(), message, "AI");
}

// ==================== 本地 Ollama 接入 ====================
void MsgSender::sendToOllama(const QString &message, bool withTools)
{
    const QString serverUrl = trimTrailingSlashes(m_ollamaUrl);
    if (serverUrl.isEmpty() || m_ollamaModel.isEmpty()) {
        emit errorOccurred("尚未配置 Ollama 接入（服务器地址 / 模型），请在设置里填写");
        return;
    }
    if (!isHttpUrl(serverUrl)) {
        emit errorOccurred("Ollama 地址无效，应以 http:// 或 https:// 开头: " + m_ollamaUrl);
        return;
    }

    QNetworkRequest request(QUrl(serverUrl + "/api/chat"));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    request.setTransferTimeout(kOllamaTimeout);

    qDebug() << "MsgSender: 发送 Ollama 请求至" << m_ollamaUrl << "模型:" << m_ollamaModel;

    QNetworkReply *reply = m_networkManager->post(
        request, buildPayload(m_ollamaModel, message, withTools));

    connect(reply, &QNetworkReply::finished, this, [this, reply, message, withTools, rev = m_configRev]() {
        if (withTools && toolsRejected(reply, rev)) {
            reply->deleteLater();
            sendToOllama(message, false);
            return;
        }
        handleOllamaReply(reply, message);
    });
}

void MsgSender::handleOllamaReply(QNetworkReply *reply, const QString &message)
{
    reply->deleteLater();

    if (reply->error() != QNetworkReply::NoError) {
        emit errorOccurred("Ollama 请求失败: " + describeFailure(reply));
        return;
    }

    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(reply->readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject()) {
        emit errorOccurred("Ollama 响应解析失败: " + parseError.errorString());
        return;
    }

    handleMessage(doc.object().value("message").toObject(), message, "Ollama");
}
