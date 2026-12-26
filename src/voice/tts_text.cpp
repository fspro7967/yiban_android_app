#include "tts_text.h"

#include <QRegularExpression>

namespace {

// 替换字在 lexicon.txt 里的读音：仪 yi2、亿 yi4、醭 bu2。
constexpr QChar kYi2(u'仪');
constexpr QChar kYi4(u'亿');
constexpr QChar kBu2(u'醭');

// "一"只在这些字前面变调。用白名单，免得误伤"星期一""一月"这类本来就念 yī 的。
const QString kYiBefore4 = QStringLiteral("次片粒个块样下定半份袋罐剂会共切倍件趟遍段顿刻日");
const QString kYiBeforeOther = QStringLiteral("颗杯包支瓶勺碗滴天点起直些盒丸条壶只种口张把喷贴圈周年小根");
// "不"在四声字前念 bú。
const QString kBuBefore4 = QStringLiteral("要用是会对去到够再过在见痛适大看做错太信像必但动饿");

const QString kDigits = QStringLiteral("零〇一二两三四五六七八九");

struct Homophone {
    QString from;
    QString to;
};

// 提醒里常见、逐字念会错的词。以后听到新的念错，往这里加。
const Homophone kHomophones[] = {
    { QStringLiteral("睡觉"), QStringLiteral("睡叫") },
    { QStringLiteral("午觉"), QStringLiteral("午叫") },
    { QStringLiteral("音乐"), QStringLiteral("音月") },
    { QStringLiteral("银行"), QStringLiteral("银航") },
    { QStringLiteral("重新"), QStringLiteral("虫新") },
    { QStringLiteral("便宜"), QStringLiteral("骈移") },
    { QStringLiteral("觉得"), QStringLiteral("觉的") },
    { QStringLiteral("记得"), QStringLiteral("记的") },
    { QStringLiteral("大夫"), QStringLiteral("代夫") },
    { QStringLiteral("长时间"), QStringLiteral("常时间") },
};

// 这个位置的"一"该换成什么字；不变调就原样返回。
QChar toneOfYi(const QString &s, qsizetype i)
{
    const QChar yi = s.at(i);
    if (i + 1 >= s.size())
        return yi;
    const QChar next = s.at(i + 1);
    const QChar prev = i > 0 ? s.at(i - 1) : QChar();

    // 序数、多位数、分数里念 yī：第一次、二十一天、三分之一片；"统一、唯一、逐一"也是
    if (!prev.isNull()
            && (QStringLiteral("第十百千万之统唯逐").contains(prev) || kDigits.contains(prev))) {
        return yi;
    }
    // 零点一片
    if (prev == u'点' && i > 1 && QStringLiteral("零〇").contains(s.at(i - 2)))
        return yi;
    // 一点五片是小数，念 yī；"一点""一点十分""一点五十"是时刻，照常变调
    if (next == u'点' && i + 2 < s.size() && kDigits.contains(s.at(i + 2))
            && (i + 3 >= s.size() || s.at(i + 3) != u'十')) {
        return yi;
    }
    // 周一下午、礼拜一起床、初一下午；但"每周一次""每周一片"要变调
    if (!prev.isNull() && QStringLiteral("周期拜初").contains(prev) && !QStringLiteral("次片粒颗").contains(next))
        return yi;
    // 一月一日
    if (prev == u'月' && next == u'日')
        return yi;

    if (kYiBefore4.contains(next))
        return kYi2;
    if (kYiBeforeOther.contains(next))
        return kYi4;
    return yi;
}

} // namespace

QString TtsText::forOfflineVoice(const QString &text)
{
    QString out = text.trimmed();

    // 模型不认识斜杠，"1/2片"会念成"一二片"：先写成"半片""4分之3片"
    static const QRegularExpression half(QStringLiteral(
        "(?<![\\d.．/])1\\s*[/／]\\s*2(?=\\s*[片粒个颗杯包支瓶勺碗滴盒丸袋块条份])"));
    static const QRegularExpression fraction(QStringLiteral(
        "(?<![\\d.．/])(\\d)\\s*[/／]\\s*(\\d)(?=\\s*[片粒个颗杯包支瓶勺碗滴盒丸袋块条份])"));
    out.replace(half, QStringLiteral("半"));
    out.replace(fraction, QStringLiteral("\\2分之\\1"));
    static const QRegularExpression ordinal(QStringLiteral("第\\s+(?=[\\d一二])"));
    out.replace(ordinal, QStringLiteral("第"));

    // 单独的 1、2 加量词先写成汉字：引擎会把"2粒"念成"二粒"，
    // "1片"也要先变成"一片"才能变调。小数、多位数、"第2次"、"维生素B2片"不动。
    static const QRegularExpression one(QStringLiteral(
        "(?<![\\d.．/／:：第之A-Za-z])1(?=\\s*[次片粒个颗杯包支瓶勺碗滴天盒丸袋块条份])"));
    static const QRegularExpression two(QStringLiteral(
        "(?<![\\d.．/／:：第之A-Za-z])2(?=\\s*[次片粒个颗杯包支瓶勺碗滴天盒丸袋块条份])"));
    out.replace(one, QStringLiteral("一"));
    out.replace(two, QStringLiteral("两"));
    // 汉字之间的空格会挡住下面的判断，模型也不念它
    static const QRegularExpression gap(QStringLiteral("(?<=[一两])\\s+(?=\\p{Han})"));
    out.remove(gap);

    // 剂量和备注之间的" · "模型不认识，会连着念过去
    static const QRegularExpression dot(QStringLiteral("\\s*·\\s*"));
    out.replace(dot, QStringLiteral("，"));

    for (const Homophone &h : kHomophones)
        out.replace(h.from, h.to);

    // 按原文判断、写到副本里，前一个字的替换不影响后一个字的判断
    const QString src = out;
    for (qsizetype i = 0; i < src.size(); ++i) {
        if (src.at(i) == u'一')
            out[i] = toneOfYi(src, i);
        else if (src.at(i) == u'不' && i + 1 < src.size() && kBuBefore4.contains(src.at(i + 1)))
            out[i] = kBu2;
    }

    // 句尾没有标点时模型收不住，补一个句号
    if (!out.isEmpty() && !QStringLiteral("。！？!?.；;，,").contains(out.back()))
        out.append(u'。');
    return out;
}
