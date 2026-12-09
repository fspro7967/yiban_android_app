#include "keyword_spotter.h"

#include "voice_text.h"

namespace VoiceKeyword {

Spotter::Spotter()
    : m_wakeWord(defaultWakeWords().first())
    , m_sosWords(defaultSosWords())
{
}

void Spotter::setWakeWord(const QString &wakeWord)
{
    const QString normalized = VoiceText::normalize(wakeWord);
    m_wakeWord = normalized.isEmpty() ? defaultWakeWords().first() : normalized;
}

void Spotter::setSosWords(const QStringList &words)
{
    QStringList normalized;
    for (const QString &word : words) {
        const QString one = VoiceText::normalize(word);
        if (!one.isEmpty() && !normalized.contains(one))
            normalized += one;
    }
    m_sosWords = normalized.isEmpty() ? defaultSosWords() : normalized;
}

Result Spotter::match(const QString &recognizedText) const
{
    Result result;
    const QString text = VoiceText::normalize(recognizedText);
    if (text.isEmpty())
        return result;

    // 呼救词优先：一句话里同时出现唤醒词和"救命"时，先救命。
    for (const QString &word : m_sosWords) {
        if (text == word) {
            return { Kind::Sos, word, 1.0 };
        }
    }
    for (const QString &word : m_sosWords) {
        if (text.contains(word)) {
            return { Kind::Sos, word, 0.8 };
        }
    }

    if (!m_wakeWord.isEmpty()) {
        if (text == m_wakeWord)
            return { Kind::Wake, m_wakeWord, 1.0 };
        // "颐伴同学明天八点提醒我吃药" 这类带指令的长句：只认唤醒词开头，
        // 且唤醒词后面必须还有内容，避免"电视里提到颐伴"就被唤醒。
        if (text.startsWith(m_wakeWord) && text.size() > m_wakeWord.size())
            return { Kind::Wake, m_wakeWord, 0.7 };
    }
    return result;
}

Result Spotter::feed(const QString &recognizedText, qint64 nowMs)
{
    const Result result = match(recognizedText);
    if (!result.valid())
        return result;
    if (result.kind == Kind::Sos)
        return result;
    if (m_lastWakeMs >= 0 && nowMs - m_lastWakeMs < m_debounceMs)
        return {};
    m_lastWakeMs = nowMs;
    return result;
}

QStringList Spotter::defaultWakeWords()
{
    // §11 待定项 3：默认唤醒词让用户在管理后台指定；这里给 4 个候选，
    // 第一个作为出厂默认，AG2 W1 交给组长挑。
    return { QStringLiteral("颐伴同学"), QStringLiteral("小颐同学"),
             QStringLiteral("你好颐伴"), QStringLiteral("小伴") };
}

QStringList Spotter::defaultSosWords()
{
    // 呼救词是安全项：包含匹配，宁可误报进 SOS 确认，也不漏报。
    return { QStringLiteral("救命"), QStringLiteral("帮帮我"), QStringLiteral("来人啊"),
             QStringLiteral("摔倒了"), QStringLiteral("我不舒服"), QStringLiteral("快叫人") };
}

QString name(Kind kind)
{
    switch (kind) {
    case Kind::Wake: return QStringLiteral("wake");
    case Kind::Sos:  return QStringLiteral("sos");
    case Kind::None: break;
    }
    return QStringLiteral("none");
}

} // namespace VoiceKeyword
