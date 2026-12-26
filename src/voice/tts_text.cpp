#include "tts_text.h"

#include "number_range.h"

#include <QList>
#include <QPair>
#include <QRegularExpression>

#include <utility>

namespace {

// 替换字在 lexicon.txt 里的读音：仪 yi2、亿 yi4、醭 bu2。
// 词典里"一片"写死成 yi1，"一次""一颗"没有词条，都要靠换字才变调。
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

// 提醒里常见、逐字念会错的词，左边是正则。以后听到新的念错，往这里加；
// 要留意它会不会也出现在别的词里："院长一点来""老太太长胖了"的"长"念 zhǎng。
const Homophone kHomophones[] = {
    { QStringLiteral("(?<![院校队家市部会处局科班士])长(?=时间|一点)"), QStringLiteral("常") },
    { QStringLiteral("(?<=多)长(?=时间|了|啊|呢|的|[，。？！?!,]|$)"), QStringLiteral("常") },
    { QStringLiteral("(?<!太)太长(?![胖大高肉得])"), QStringLiteral("太常") },
    { QStringLiteral("很长(?![胖大高肉得])"), QStringLiteral("很常") },
    { QStringLiteral("口干"), QStringLiteral("口甘") },
    { QStringLiteral("(?<![请管])教(?=[您你])|教(?=我)"), QStringLiteral("交") },
};

// 数字后面的单位。模型不认识字母和符号，会直接跳过："100mg"只念"一百"。
// 长的写在前面，免得"mg"先被"g"换掉一半。
const Homophone kUnits[] = {
    { QStringLiteral("mmol/?L"), QStringLiteral("毫摩尔每升") },
    { QStringLiteral("mmHg"), QStringLiteral("毫米汞柱") },
    { QStringLiteral("(?:mcg|ug|μg|µg)"), QStringLiteral("微克") },
    { QStringLiteral("mg"), QStringLiteral("毫克") },
    { QStringLiteral("ml"), QStringLiteral("毫升") },
    { QStringLiteral("kg"), QStringLiteral("公斤") },
    { QStringLiteral("cm"), QStringLiteral("厘米") },
    { QStringLiteral("km"), QStringLiteral("公里") },
    { QStringLiteral("(?:iu|u)"), QStringLiteral("单位") },
    { QStringLiteral("(?-i:g)"), QStringLiteral("克") },
    { QStringLiteral("l"), QStringLiteral("升") },
};

// 其余字母按字母名念："维生素B2""做CT"。下标是 字母 - 'A'。
const char *const kLetters[] = {
    "诶", "必", "西", "弟", "亿", "艾福", "记", "艾尺", "艾", "杰", "开", "艾路", "艾母",
    "恩", "欧", "屁", "球", "阿尔", "艾斯", "替", "优", "威", "达不溜", "艾克斯", "外", "贼",
};

// 单位、百分号、字母换成汉字
void spellSymbols(QString &out)
{
    static const QRegularExpression percent(QStringLiteral("(\\d+(?:[.点]\\d+)?)\\s*[%％]"));
    out.replace(percent, QStringLiteral("百分之\\1"));
    static const QRegularExpression degree(QStringLiteral("(?<=\\d)\\s*(?:℃|°\\s*C|°)"));
    out.replace(degree, QStringLiteral("度"));
    static const QList<QPair<QRegularExpression, QString>> units = [] {
        QList<QPair<QRegularExpression, QString>> list;
        for (const Homophone &u : kUnits) {
            list.append({ QRegularExpression(QStringLiteral("(?<=\\d)\\s*%1(?![A-Za-z])").arg(u.from),
                                             QRegularExpression::CaseInsensitiveOption),
                          u.to });
        }
        return list;
    }();
    for (const auto &unit : units)
        out.replace(unit.first, unit.second);

    QString spelled;
    spelled.reserve(out.size());
    for (const QChar c : std::as_const(out)) {
        const char16_t upper = c.toUpper().unicode();
        if (upper >= u'A' && upper <= u'Z')
            spelled += QString::fromUtf8(kLetters[upper - u'A']);
        else
            spelled += c;
    }
    out = spelled;
}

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

    // "1-2片""1~2次"：模型不念横线，会听成"一二片"
    out = NumberRange::toWords(out);
    // "12-26上午复查"是日期
    static const QRegularExpression monthDay(QStringLiteral(
        "(?<![\\d.\\-A-Za-z])(1[0-2]|0?[1-9])-(3[01]|[12]\\d|0?[1-9])"
        "(?=\\s*(?:[上下中]午|早上|晚上|去|复查|复诊|体检|周[一二三四五六日]|\\d{1,2}[:：点]))"));
    out.replace(monthDay, QStringLiteral("\\1月\\2日"));
    // 其余当停顿用的横线："维生素B12 - 1片""早上8点——2片"。电话、完整日期里的不动
    static const QRegularExpression dash(QStringLiteral(
        "[ \\t]+[-–][ \\t]*|[ \\t]*[-–][ \\t]+|\\s*—+\\s*|\\s*[~～]+\\s*(?=\\d)|(?<=\\p{Han})[-–](?=\\d)"));
    out.replace(dash, QStringLiteral("，"));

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

    // "2点30分"是两点；"2点5片"是小数，不动
    static const QRegularExpression twoClock(QStringLiteral(
        "(?<![\\d.点第])2(?=点(?:\\d{1,2}分(?!钟)|\\D|$))"));
    out.replace(twoClock, QStringLiteral("两"));
    // 急救电话逐位念，"血压120"还是一百二十
    static const QRegularExpression hotline(QStringLiteral("(?<=[打拨叫])\\s*1([12])0(?![\\d下分个])"));
    out.replace(hotline, QStringLiteral("幺\\1零"));
    out.replace(QStringLiteral("幺1零"), QStringLiteral("幺幺零"));
    out.replace(QStringLiteral("幺2零"), QStringLiteral("幺二零"));

    // 剂量和备注之间的" · "、括号、分号模型不认识，会连着念过去
    static const QRegularExpression dot(QStringLiteral("\\s*[·（）()；;]+\\s*"));
    out.replace(dot, QStringLiteral("，"));
    static const QRegularExpression commas(QStringLiteral("，+(?=[，。！？、])|(?<=[，。！？、])，+|^，+"));
    out.remove(commas);

    static const QList<QPair<QRegularExpression, QString>> homophones = [] {
        QList<QPair<QRegularExpression, QString>> list;
        for (const Homophone &h : kHomophones)
            list.append({ QRegularExpression(h.from), h.to });
        return list;
    }();
    for (const auto &h : homophones)
        out.replace(h.first, h.second);

    // "睡得好""慢慢地"的"得、地"词典里念 dé、dì
    static const QRegularExpression adverb(QStringLiteral("([慢好轻静悄渐细早高稳乖紧深])\\1地"));
    out.replace(adverb, QStringLiteral("\\1\\1的"));
    static const QRegularExpression complement(QStringLiteral("(?<=[吃喝睡走过说做听穿坐站跑写忙累])得"));
    out.replace(complement, QStringLiteral("的"));
    // "量血压"的"量"念二声；"剂量、用量、尿量"不动
    static const QRegularExpression measure(QStringLiteral("(?<![剂用药尿数质重力酒饭食流热音容少大过限定])量(?=血|体温|一下|一量)"));
    out.replace(measure, QStringLiteral("凉"));

    spellSymbols(out);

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
