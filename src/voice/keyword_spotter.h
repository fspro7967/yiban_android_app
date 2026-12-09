#pragma once

#include <QString>
#include <QStringList>

#include <cstdint>

// AG2（第二阶段 S4）：本地唤醒词 / 呼救词检测。
//
// 两层实现：
//   1. 文本层（本文件，纯逻辑）：对 sherpa-onnx KWS / 系统 ASR 给出的一句话做
//      精确匹配 + 前缀匹配；呼救词按"宁可误报、不可漏报"放宽到包含匹配。
//   2. 声学层：Android 上由 sherpa-onnx KeywordSpotter 提供（可选模型），
//      未配置模型时降级为"按住说话 / 前台服务 + 文本匹配"，不阻塞其它人。
//
// 误唤醒指标（§7）：电视背景音下 ≤1 次/小时。文本层用 debounce + 必须命中
// 完整唤醒词来压误报；声学层阈值由模型的 keywords_threshold 控制。
namespace VoiceKeyword {

enum class Kind {
    None,
    Wake,   // 唤醒词：交给 AG1 的对话闭环
    Sos,    // 呼救词：直接进 SOS（ADR-0001，不经 agent）
};

struct Result {
    Kind kind = Kind::None;
    QString word;   // 命中的词
    double score = 0.0;
    bool valid() const { return kind != Kind::None; }
};

class Spotter
{
public:
    Spotter();

    void setWakeWord(const QString &wakeWord);
    QString wakeWord() const { return m_wakeWord; }
    void setSosWords(const QStringList &words);
    QStringList sosWords() const { return m_sosWords; }

    // 两次唤醒之间的最小间隔（毫秒），压掉连续误触发；默认 1200ms。
    void setDebounceMs(qint64 ms) { m_debounceMs = ms; }
    qint64 debounceMs() const { return m_debounceMs; }

    // 只判断一句话，不更新 debounce 状态（单测/回放用）。
    Result match(const QString &recognizedText) const;

    // 实时入口：更新 debounce 状态。SOS 不受 debounce 限制。
    Result feed(const QString &recognizedText, qint64 nowMs);

    static QStringList defaultWakeWords();
    static QStringList defaultSosWords();

private:
    QString m_wakeWord;
    QStringList m_sosWords;
    qint64 m_debounceMs = 1200;
    qint64 m_lastWakeMs = -1;
};

// 给日志 / 测试用的名字。
QString name(Kind kind);

} // namespace VoiceKeyword
