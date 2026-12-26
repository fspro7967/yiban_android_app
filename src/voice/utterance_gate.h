#pragma once

// "听一句"什么时候算听完：没人说话、说完停顿了、说太久了，三种都要收尾。
// 纯逻辑，不依赖 sherpa / Android，桌面可单测；有没有人声由外面的 VAD 判断。
class UtteranceGate
{
public:
    enum class Event {
        None,
        Started,   // 刚开始说话（一次"听一句"只发一次）
        Done,      // 说完了，或到了最长时长
        NoSpeech,  // 一直没人说话
    };

    // 说完停顿这么久算结束。老人说话慢，太短会把一句切成两半。
    static constexpr int kTrailingSilenceMs = 900;
    // 最长一句。电视一直响时靠它收尾；要短于 AssistantVM 等回答的 10 秒。
    static constexpr int kMaxSpeechMs = 9000;

    void begin(int noSpeechMs);
    // 喂一块音频的判断结果，chunkMs 是这块的时长。收尾后再喂都返回 None。
    Event feed(bool speech, int chunkMs);

private:
    int m_noSpeechMs = 0;
    int m_waitedMs = 0;
    int m_speechMs = 0;
    int m_silenceMs = 0;
    bool m_started = false;
    bool m_over = true;
};
