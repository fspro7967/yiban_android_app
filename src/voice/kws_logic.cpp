#include "kws_logic.h"

#include <QRegularExpression>

#include <algorithm>

namespace KwsLogic {

QStringList sosWords()
{
    static const QStringList words = {
        QStringLiteral("救命"),
        QStringLiteral("救救我"),
        QStringLiteral("我不行了"),
        // KWS 的呼救词要求连喊两遍（见 docs/语音唤醒词_S4_设计.md），
        // 显示词是"救命救命"，这里要在表里，否则会被当成唤醒词。
        QStringLiteral("救命救命"),
    };
    return words;
}

bool isSosKeyword(const QString &word)
{
    return sosWords().contains(word.trimmed());
}

bool containsSosWord(const QString &text)
{
    // 唤醒后整句识别用（审计第三轮 M-3）：**看句首**，不要整句全等——
    //   * 允许前缀语气词「快 / 来人 / 来人啊 / 喂 / 哎 / 啊 / 呀」；
    //   * 呼救词在句首、后面接别的话也算（"救命，我摔倒了"），语气词随便跟；
    //   * 排除名词搭配（"救命药""救命恩人""救命稻草"）；
    //   * "我不行了" 后面没别的话（可带语气词），或接着又求救（"我不行了，救救我 / 快来人"）才算，
    //     排除"我不行了，先睡了"。
    static const QRegularExpression punct(
            QStringLiteral("[\\s，。！？、,.!?;；:：\"'‘’“”（）()]+"));
    QString s = text.trimmed();
    s.remove(punct);
    if (s.isEmpty())
        return false;

    static const QStringList prefixes = {
        QStringLiteral("快来人"), QStringLiteral("来人啊"), QStringLiteral("来人"),
        QStringLiteral("快"), QStringLiteral("喂"), QStringLiteral("哎"),
        QStringLiteral("啊"), QStringLiteral("呀"),
    };
    bool stripped = true;
    while (stripped) {
        stripped = false;
        for (const QString &p : prefixes) {
            if (s.startsWith(p)) {
                s.remove(0, p.size());
                stripped = true;
                break;
            }
        }
    }
    if (s.isEmpty())
        return false;

    QStringList words = sosWords();
    std::sort(words.begin(), words.end(),
              [](const QString &a, const QString &b) { return a.size() > b.size(); });

    for (const QString &w : words) {
        if (!s.startsWith(w))
            continue;
        const QString rest = s.mid(w.size());
        if (w == QStringLiteral("我不行了")) {
            static const QRegularExpression particles(QStringLiteral("^[啊呀吧了]+"));
            static const QRegularExpression callPeople(
                    QStringLiteral("^(?:快来人|快叫人|来人啊|来人$)"));
            QString after = rest;
            after.remove(particles);
            return after.isEmpty() || callPeople.match(after).hasMatch()
                    || containsSosWord(after);
        }
        if (w == QStringLiteral("救命") && !rest.isEmpty()
                && QStringLiteral("药恩稻").contains(rest.at(0)))
            return false;          // "救命药""救命恩人""救命稻草"：名词搭配，不算呼救
        return true;               // 呼救词在句首，后面接别的话也算
    }
    return false;
}

QStringList displayWordsFromKeywords(const QString &content)
{
    QStringList out;
    const QStringList lines = content.split(QLatin1Char('\n'));
    for (const QString &raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int at = line.lastIndexOf(QLatin1Char('@'));
        if (at < 0 || at + 1 >= line.size())
            continue;
        const QString word = line.mid(at + 1).trimmed();
        if (!word.isEmpty())
            out.append(word);
    }
    return out;
}

} // namespace KwsLogic
