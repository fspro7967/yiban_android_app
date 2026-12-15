#pragma once

#include <QObject>
#include <QString>

// 语音后端接口（AG2）：只负责"把声音变成结果"，不判业务。
//
// 落地顺序：
//   1. 现在：NullEngine —— available() 返回 false，VoiceVM 的状态是 unavailable，
//      界面照常能画，只是按钮点了没反应（F1 可以先用假数据接界面）；
//   2. 之后：SherpaEngine —— 接 sherpa-onnx 的 KWS + 流式 ASR。引擎只需要在合适的
//      时机发下面这几个信号，VoiceVM 不用改。
//
// 为什么单独抽一层：KWS/ASR 要跑在安卓上、要处理麦克风权限和前台服务，而 VoiceVM
// 要的是"唤醒词出来了吗""这句话是什么"。把两者隔开，桌面构建和单测都不需要模型。
class VoiceEngine : public QObject
{
    Q_OBJECT

public:
    explicit VoiceEngine(QObject *parent = nullptr);
    ~VoiceEngine() override;

    // 这台设备能不能真的听（有麦克风、有模型、有权限）
    virtual bool available() const;
    virtual QString wakeWord() const;

    // 开始/停止待机监听（只听唤醒词和呼救词，不做整句识别）
    virtual void startListening();
    virtual void stopListening();

signals:
    // 后端就绪状态变了（模型在后台加载完 / 加载失败）。VoiceVM 收到后刷新 state。
    void readyChanged();
    // 听到唤醒词
    void wakeWordDetected(const QString &word);
    // 唤醒后识别出的一整句话
    void utteranceDetected(const QString &text);
    // 听到呼救词（救命 / 救救我）
    void sosWordDetected(const QString &word);
    // 引擎自身出错（麦克风被占用、模型加载失败……）
    void errorOccurred(const QString &code, const QString &message);
};

// 工厂：桌面返回 NullEngine，Android 返回 KwsEngine（后台加载模型）。VoiceVM 不用动。
VoiceEngine *createVoiceEngine(QObject *parent = nullptr);
