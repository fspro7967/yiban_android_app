#ifndef MSGSENDER_H
#define MSGSENDER_H

#include <QByteArray>
#include <QJsonArray>
#include <QObject>
#include <QString>

class QNetworkAccessManager;
class QNetworkReply;

// 消息发送器：支持两种 AI 大模型接入方式
//   1. ProviderApi   : OpenAI 兼容的 Chat Completions 接口（需 API_BASE_URL / API_KEY / MODEL_NAME）
//   2. ProviderOllama: 本地部署的 Ollama（/api/chat 接口，需服务器地址与模型名）
// 配置通过 QSettings 持久化，可跨重启保留。
class MsgSender : public QObject
{
    Q_OBJECT
public:
    // AI 大模型接入方式
    enum Provider {
        ProviderApi = 0,    // OpenAI 兼容 API
        ProviderOllama = 1  // 本地 Ollama
    };
    Q_ENUM(Provider)

    explicit MsgSender(QObject *parent = nullptr);
    ~MsgSender() override;

    Provider provider() const { return m_provider; }

    // 切换接入方式并持久化
    void setProvider(Provider provider);
    // 配置 OpenAI 兼容 API（baseUrl 形如 https://api.deepseek.com/v1，不含 /chat/completions）
    void setApiConfig(const QString &baseUrl, const QString &apiKey, const QString &modelName);
    // 配置本地 Ollama（serverUrl 形如 http://192.168.1.100:11434）
    void setOllamaConfig(const QString &serverUrl, const QString &modelName);

    // 人设 prompt：默认"颐伴"老人陪伴助手；AssistantVM 会把老人档案拼进来。
    // 只影响发给模型的 system 消息，不动网络协议。
    // 传空串恢复默认人设。
    void setSystemPrompt(const QString &prompt);
    // 只替换人设里的【老人档案】槽位，保留规则正文。
    void setProfileContext(const QString &profile);
    QString systemPrompt() const { return systemPrompt(toolsUsable()); }
    // 之前聊过的话，从旧到新，每条 {role: "user"|"assistant", content}。
    // 发送时按原样排在 system 和这一句之间。
    void setHistory(const QJsonArray &history) { m_history = history; }
    // 模型可以提出的动作（OpenAI 的 tools 格式，Ollama 相同）。它只能提，办不办由 App 决定。
    // 服务端因为工具报错时去掉它重发一次；明说不支持的，之后就只聊天，直到换了接入设置。
    void setTools(const QJsonArray &tools) { m_tools = tools; }
    bool toolsUsable() const { return !m_tools.isEmpty() && !m_toolsUnsupported; }

    // 当前配置取值（供 UI 回显）
    QString apiBaseUrl() const { return m_apiBaseUrl; }
    QString apiKey() const { return m_apiKey; }
    QString apiModelName() const { return m_apiModel; }
    QString ollamaUrl() const { return m_ollamaUrl; }
    QString ollamaModelName() const { return m_ollamaModel; }

    // 异步发送。每次恰好给一个结果：responseReceived / toolsCalled / errorOccurred
    void sendMessage(const QString &message);

signals:
    void messageSent(const QString &message);
    void responseReceived(const QString &response);
    // 模型没有回话，而是要办事。每项 {name, arguments: 对象}；参数读不懂时 arguments 是空对象。
    // 内容完全不可信，用之前必须逐项检查。
    void toolsCalled(const QJsonArray &calls);
    void errorOccurred(const QString &error);

private:
    // 是工具引起的错误就返回 true（调用方去掉工具重发），并记下这个模型还能不能用工具。
    bool toolsRejected(QNetworkReply *reply, int configRev);
    QJsonArray callsInText(const QString &content) const;
    QString systemPrompt(bool withTools) const;
    QByteArray buildPayload(const QString &model, const QString &message, bool withTools) const;
    void sendToApi(const QString &message, bool withTools);
    void sendToOllama(const QString &message, bool withTools);
    void handleApiReply(QNetworkReply *reply, const QString &message);
    void handleOllamaReply(QNetworkReply *reply, const QString &message);
    // 两种接入方式的 message 结构一样：要么有 tool_calls，要么有 content。
    void handleMessage(const QJsonObject &answer, const QString &message, const QString &who);

    QNetworkAccessManager *m_networkManager;

    // 当前接入方式
    Provider m_provider = ProviderApi;

    QString m_customPrompt;   // 空 = 用默认人设
    QString m_profile;
    QJsonArray m_history;
    QJsonArray m_tools;
    bool m_toolsUnsupported = false; // 当前这个模型不认 tools
    int m_toolErrors = 0;            // 连续几次因为工具出错
    int m_configRev = 0;             // 换一次接入设置加一：旧模型迟到的报错不算到新模型头上

    // OpenAI 兼容 API 配置
    QString m_apiBaseUrl;
    QString m_apiKey;
    QString m_apiModel;

    // 本地 Ollama 配置
    QString m_ollamaUrl;
    QString m_ollamaModel;
};

#endif // MSGSENDER_H
