#include "voice_text.h"

#include <QChar>
#include <QRegularExpression>
#include <QRegularExpressionMatchIterator>

#include <functional>

namespace VoiceText {
namespace {

const char *const kDigits[] = {
    "零", "一", "二", "三", "四", "五", "六", "七", "八", "九"
};

// 0–9999 的中文读法。不处理万以上，超出范围原样保留，避免读出错得离谱的数字。
QString intToChinese(int n)
{
    if (n <= 0)
        return QStringLiteral("零");
    if (n >= 10000)
        return QString();

    QString out;
    if (n >= 1000) {
        out += QString::fromUtf8(kDigits[n / 1000]) + QStringLiteral("千");
        n %= 1000;
        if (n > 0 && n < 100)
            out += QStringLiteral("零");
    }
    if (n >= 100) {
        out += QString::fromUtf8(kDigits[n / 100]) + QStringLiteral("百");
        n %= 100;
        if (n > 0 && n < 10)
            out += QStringLiteral("零");
    }
    if (n >= 10) {
        const int tens = n / 10;
        if (tens > 1)
            out += QString::fromUtf8(kDigits[tens]);
        out += QStringLiteral("十");
        n %= 10;
    }
    if (n > 0)
        out += QString::fromUtf8(kDigits[n]);
    return out;
}

QString yearToChinese(const QString &digits)
{
    QString out;
    for (const QChar c : digits) {
        const int d = c.digitValue();
        if (d >= 0 && d <= 9)
            out += QString::fromUtf8(kDigits[d]);
    }
    return out;
}

bool isSentenceEnd(QChar c)
{
    return c == QLatin1Char('.') || c == QLatin1Char('!') || c == QLatin1Char('?')
        || c == QChar(0xFF01) || c == QChar(0xFF1F) || c == QChar(0x3002)
        || c == QChar(0xFF1B) || c == QLatin1Char(';') || c == QLatin1Char('\n');
}

// Qt 6.11 的 QString::replace(QRegularExpression, ...) 不接受回调，自己扫一遍。
QString replaceMatches(const QString &text, const QRegularExpression &re,
                       const std::function<QString(const QRegularExpressionMatch &)> &replacement)
{
    QString out;
    out.reserve(text.size());
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        out += text.mid(last, m.capturedStart() - last);
        out += replacement(m);
        last = m.capturedEnd();
    }
    out += text.mid(last);
    return out;
}

} // namespace

QString normalize(const QString &text)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c.isLetterOrNumber() || c.isSpace())
            out += c;
    }
    return out.simplified();
}

QStringList splitSentences(const QString &text)
{
    QStringList out;
    QString current;
    for (const QChar c : text) {
        current += c;
        if (isSentenceEnd(c)) {
            const QString trimmed = current.trimmed();
            if (!trimmed.isEmpty())
                out += trimmed;
            current.clear();
        }
    }
    const QString tail = current.trimmed();
    if (!tail.isEmpty())
        out += tail;
    return out;
}

QString digitsToChinese(const QString &text)
{
    // 时间：8:00 -> 八点；8:30 -> 八点半；其它分钟 -> 八点十五分。
    static const QRegularExpression timeRe(QStringLiteral("(\\d{1,2}):(\\d{2})"));
    QString work = replaceMatches(text, timeRe, [](const QRegularExpressionMatch &m) {
        const int hour = m.captured(1).toInt();
        const int minute = m.captured(2).toInt();
        if (hour < 0 || hour > 23 || minute < 0 || minute > 59)
            return m.captured(0);
        const QString h = intToChinese(hour);
        if (minute == 0)
            return h + QStringLiteral("点");
        if (minute == 30)
            return h + QStringLiteral("点半");
        return h + QStringLiteral("点") + intToChinese(minute) + QStringLiteral("分");
    });

    // 年份逐字读：2026年 -> 二零二六年。
    static const QRegularExpression yearRe(QStringLiteral("(\\d{4})(?=年)"));
    work = replaceMatches(work, yearRe, [](const QRegularExpressionMatch &m) {
        return yearToChinese(m.captured(1));
    });

    QString out;
    out.reserve(work.size() * 2);
    QString run;
    auto flush = [&out, &run]() {
        if (run.isEmpty())
            return;
        if (run.size() == 4 && !out.endsWith(QStringLiteral("年"))) {
            // 四位非年份（如编号）逐字读，按 1102 -> 一一零二 的口径。
            out += yearToChinese(run);
        } else {
            const int value = run.toInt();
            const QString spoken = intToChinese(value);
            out += spoken.isEmpty() ? run : spoken;
        }
        run.clear();
    };

    for (const QChar c : work) {
        if (c.isDigit())
            run += c;
        else {
            flush();
            out += c;
        }
    }
    flush();
    return out;
}

QString clean(const QString &text, int maxSentences, int maxChars)
{
    if (maxSentences < 1 || maxChars < 1)
        return QString();

    QStringList cleaned;
    const QStringList sentences = splitSentences(text);
    for (const QString &sentence : sentences) {
        QString one = digitsToChinese(normalize(sentence));
        one = normalize(one);
        if (one.isEmpty())
            continue;
        cleaned += one;
        if (cleaned.size() >= maxSentences)
            break;
    }
    if (cleaned.isEmpty())
        return QString();

    // 优先在整句边界收住，不硬切出一个半句；实在太长才按字数截断。
    for (int n = cleaned.size(); n >= 1; --n) {
        QString candidate;
        for (int i = 0; i < n; ++i) {
            if (!candidate.isEmpty())
                candidate += QLatin1Char(' ');
            candidate += cleaned.at(i);
        }
        candidate = candidate.trimmed();
        if (candidate.size() <= maxChars)
            return candidate;
    }
    return cleaned.first().left(maxChars);
}

bool compliant(const QString &text, int maxSentences, int maxChars)
{
    if (text.isEmpty() || text.size() > maxChars)
        return false;
    if (sentenceCount(text) > maxSentences)
        return false;
    if (text != normalize(text))
        return false;
    for (const QChar c : text) {
        if (c.isDigit())
            return false;
    }
    return text == clean(text, maxSentences, maxChars);
}

int sentenceCount(const QString &text)
{
    return splitSentences(text).size();
}

} // namespace VoiceText
