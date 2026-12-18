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
    // 整句识别用**整句匹配**，不能 contains：
    //   "我的救命药放哪了" / "他是我的救命恩人" 都会因为含"救命"被误判成呼救（审计 PR #18 P1-5）。
    // 规则：去掉标点和空白后，整句只由呼救词组成（可以连喊多遍）才算。
    //   "救命" / "救命！" / "救命救命" / "救命救命救命" → 呼救；
    //   "救命，我摔倒了" / "我不行了，先睡了" → 不算（说话不是在喊救）。
    static const QRegularExpression punct(
            QStringLiteral("[\\s，。！？、,.!?;；:：\"'‘’“”（）()]+"));
    QString s = text;
    s.remove(punct);
    if (s.isEmpty())
        return false;

    QStringList words = sosWords();
    std::sort(words.begin(), words.end(),
              [](const QString &a, const QString &b) { return a.size() > b.size(); });

    QString rest = s;
    bool any = false;
    while (!rest.isEmpty()) {
        bool cut = false;
        for (const QString &w : words) {
            if (rest.startsWith(w)) {
                rest.remove(0, w.size());
                any = true;
                cut = true;
                break;
            }
        }
        if (!cut)
            return false;       // 剩下的不是呼救词 → 整句不算
    }
    return any;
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
