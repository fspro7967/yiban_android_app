#pragma once

#include <QObject>
#include <QString>

// 语音后端接口（AG2）：只负责"把声音变成结果"，不判业务。
//
// 落地状态：
//   * Android：KwsEngine（sherpa-onnx KeywordSpotter，只在用户打开开关时后台加载）；
//   * 桌面 / 没有语音后端：NullEngine —— available() 一直 false，VoiceVM 的状态是
//     unavailable，界面照常能画；
//   * 唤醒后"听一句"走 `listenUtterance()`（KwsEngine 里切到 LocalAsr，同样在本机识别）。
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

    // 按需加载（审计 PR #18 B-2）：默认关闭时不要白加载模型；打开开关时再调。
    // 加载完成（或失败）后发 readyChanged。桌面 NullEngine 是空操作。
    virtual void prepare();
    // 是否正在后台加载模型（VoiceVM 据此显示"准备中"）
    virtual bool preparing() const;

    // 开始/停止待机监听（只听唤醒词和呼救词，不做整句识别）。
    // startListening 返回是否真的开起来了：没有麦克风权限 / 被占用 / 未就绪都是 false，
    // 调用方据此进入"no_mic"状态而不是假装在听（审计 PR #18 A-2）。
    virtual bool startListening();
    virtual void stopListening();

    // "听一句"：停下唤醒词监听，切到整句识别。noSpeechMs 内没人开口就算没听到。
    // 恰好回一次 utteranceDetected（没听清是空串）或 utteranceUnavailable，除非中途 stopUtterance。
    // 不要求 available()：没开唤醒词时，提醒页的"说话确认"也能用。桌面 NullEngine 是空操作。
    virtual void listenUtterance(int noSpeechMs);
    virtual void stopUtterance();
    // 这个平台有没有整句识别（不查权限）；提前加载模型，免得第一次开口要等。
    virtual bool canRecognize() const;
    virtual void prepareRecognizer();

signals:
    // 后端就绪状态变了（模型在后台加载完 / 加载失败）。VoiceVM 收到后刷新 state。
    void readyChanged();
    // 听到唤醒词
    void wakeWordDetected(const QString &word);
    // "听一句"时开始说话了
    void utteranceStarted();
    // 唤醒后识别出的一整句话
    void utteranceDetected(const QString &text);
    // "听一句"起不来（模型加载失败、麦克风打不开……）。"没听清"不算，仍走 utteranceDetected("")
    void utteranceUnavailable(const QString &reason);
    // 听到呼救词（救命 / 救救我）
    void sosWordDetected(const QString &word);
    // 引擎自身出错（麦克风被占用、模型加载失败……）
    void errorOccurred(const QString &code, const QString &message);
};

// 工厂：桌面返回 NullEngine，Android 返回 KwsEngine（后台加载模型）。VoiceVM 不用动。
VoiceEngine *createVoiceEngine(QObject *parent = nullptr);
