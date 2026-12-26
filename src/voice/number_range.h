#pragma once

#include <QRegularExpression>
#include <QString>

// 把"1-2片""100~200毫升""8点-9点"的横线、波浪线念成"到"。
// VoiceVM::cleanForSpeech 和 TtsText 共用：语音引擎不念这些符号，删掉又会把两个数连成一个
// （"100~200毫升"成了"100200毫升"）。
//
// 只在看得出是区间时才改：两边都是时刻，或者右边带量词且左小右大，或者前面是血压、体温这类指标。
// "维生素B12 - 1片""早上8点 - 1片""12-26上午复查"、电话、完整日期都不是区间。
namespace NumberRange {

inline double value(QString number)
{
    number.replace(u'点', u'.').replace(u'．', u'.');
    return number.toDouble();
}

inline QString toWords(const QString &text)
{
    static const QString num = QStringLiteral("\\d+(?:[.．点]\\d+)?");
    static const QString unit = QStringLiteral(
        "(?:mmol/?L|mmHg|mcg|ug|μg|mg|ml|kg|cm|km|iu|g|l|℃|°C|[%％]"
        "|[次片粒颗个杯包支瓶勺碗滴盒丸袋块条份毫微克升公斤两天月年岁步米厘遍口倍度]"
        "|下(?!午)|周(?![一二三四五六日末])|小时|分钟|秒|单位)");
    static const QString gap = QStringLiteral("[ \\t]*");   // 不含换行：下一行开头的"- "是列表

    QString out = text;

    static const QString clock = QStringLiteral("\\d{1,2}(?:[:：]\\d{2}|点(?:\\d{1,2}分|半)?)");
    static const QRegularExpression clocks(
        QStringLiteral("(?<![\\d.．点:：])(%1)%2[-~～—–]+%2(?=\\d{1,2}(?:[:：]\\d{2}|点(?!\\d)|点\\d{1,2}分))")
            .arg(clock, gap));
    out.replace(clocks, QStringLiteral("\\1到"));
    static const QRegularExpression weekdays(
        QStringLiteral("((?:周|星期|礼拜)[一二三四五六日天])%1[-~～—–]+%1(?=周|星期|礼拜)").arg(gap));
    out.replace(weekdays, QStringLiteral("\\1到"));

    static const QRegularExpression amounts(
        QStringLiteral("(?<![\\d.．点:：\\-A-Za-z第])(?<left>%1)(?<leftUnit>%3%2)?%3(?<mark>[-–]|[~～]+)%3"
                       "(?=(?<right>%1)(?![\\d\\-])(?<rightUnit>%3%2)?)")
            .arg(num, unit, gap),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression indicator(
        QStringLiteral("(?:血压|高压|低压|心率|脉搏|血糖|体温|血氧)\\p{Han}{0,4}%1$").arg(gap));
    QString result;
    qsizetype last = 0;
    for (auto it = amounts.globalMatch(out); it.hasNext();) {
        const QRegularExpressionMatch m = it.next();
        const bool tilde = QStringLiteral("~～").contains(m.capturedView(u"mark").front());
        const bool leftUnit = !m.capturedView(u"leftUnit").isEmpty();
        const bool rightUnit = !m.capturedView(u"rightUnit").isEmpty();
        const bool measured = rightUnit
            || (!leftUnit && (tilde || out.left(m.capturedStart()).contains(indicator)));
        if (!measured || value(m.captured(u"left")) >= value(m.captured(u"right")))
            continue;
        result += out.mid(last, m.capturedStart(u"mark") - last);
        while (result.endsWith(u' ') || result.endsWith(u'\t'))
            result.chop(1);
        result += QStringLiteral("到");
        last = m.capturedEnd();
    }
    return result + out.mid(last);
}

} // namespace NumberRange
