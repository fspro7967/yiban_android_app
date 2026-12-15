#include "kws_logic.h"

namespace KwsLogic {

QStringList sosWords()
{
    static const QStringList words = {
        QStringLiteral("救命"),
        QStringLiteral("救救我"),
        QStringLiteral("我不行了"),
    };
    return words;
}

bool isSosKeyword(const QString &word)
{
    return sosWords().contains(word.trimmed());
}

bool containsSosWord(const QString &text)
{
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QStringList words = sosWords();
    for (const QString &w : words) {
        if (trimmed.contains(w))
            return true;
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
