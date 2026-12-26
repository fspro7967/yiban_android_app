#include "plan_intent.h"

#include <algorithm>

#include <QDate>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>

namespace PlanIntent {
namespace {

// 中文数字只覆盖钟点 / 分钟 / 剂量会用到的范围。
int cnDigit(const QChar &ch)
{
    if (ch == QChar(QStringLiteral("两").at(0)))   // "两点""两片"口语里等于二
        return 2;
    const QString digits = QStringLiteral("零一二三四五六七八九");
    const int i = digits.indexOf(ch);
    return i < 0 ? -1 : i;
}

} // namespace

int numberValue(const QString &token)
{
    if (token.isEmpty())
        return -1;
    bool ok = false;
    const int arabic = token.toInt(&ok);
    if (ok)
        return arabic;
    if (token.size() == 1) {
        if (token == QStringLiteral("十"))
            return 10;
        return cnDigit(token.at(0));
    }
    if (token.size() == 2 && token.at(0) == QChar(u'零')) // "零五分"
        return cnDigit(token.at(1));
    // 十 / 十一 / 二十 / 二十一
    const int shi = token.indexOf(QStringLiteral("十"));
    if (shi == 0) {
        const int units = shi + 1 < token.size() ? cnDigit(token.at(shi + 1)) : 0;
        return units < 0 ? -1 : 10 + units;
    }
    if (shi > 0) {
        const int tens = cnDigit(token.at(shi - 1));
        const int units = shi + 1 < token.size() ? cnDigit(token.at(shi + 1)) : 0;
        if (tens < 0 || units < 0)
            return -1;
        return tens * 10 + units;
    }
    return -1;
}

namespace {

// 全角 → 半角。"1。5片"的全角句号曾被吃掉，存成 15 片（review 点名）。
QChar foldChar(QChar ch)
{
    const ushort u = ch.unicode();
    if (u >= 0xFF10 && u <= 0xFF19)               // ０-９
        return QChar(ushort(u - 0xFF10 + QLatin1Char('0').unicode()));
    switch (u) {
    case 0xFF1A: return QLatin1Char(':');         // ：
    case 0x3002: case 0xFF0E: return QLatin1Char('.'); // 。．
    case 0xFF0F: return QLatin1Char('/');         // ／
    case 0xFF5E: case '~': case 0x2013: case 0x2014: case 0xFF0D:
        return QLatin1Char('-');                  // ～ ~ – — －
    default: return ch;
    }
}

bool isNumeral(QChar ch)
{
    return ch.isDigit() || QStringLiteral("零一二两三四五六七八九十百").contains(ch);
}

// 去掉标点空白。两个数字之间的标点不能直接删：
//   "1.5片""8:30""1/2片""1-2片" 的符号有含义，原样保留；
//   "8:00 1片""周一、三" 换成一个空格，免得前后拼成新的数。
QString normalize(const QString &text)
{
    QString out;
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = foldChar(text.at(i));
        if (ch.isLetter() || ch.isDigit()) {
            out.append(ch);
            continue;
        }
        const bool before = i > 0 && isNumeral(foldChar(text.at(i - 1)));
        const bool after = i + 1 < text.size() && isNumeral(foldChar(text.at(i + 1)));
        if (before && after)
            out.append(QStringLiteral(":./-").contains(ch) ? ch : QLatin1Char(' '));
        else if (after && text.at(i) == QLatin1Char('.')) // ".5片"；句号"。"不算小数点
            out.append(ch);
    }
    return out;
}

// ---------------------------------------------------------------- 认词
//
// 规则只有一条：句子里的数字、日期词、时段词必须全部解释清楚，
// 有一个没用上就反问，不猜（四轮 R-6～R-9）。
// 做法：在 work 上把认出来的片段就地盖住，最后扫一遍还剩什么。
//   kUsed：已经用掉，不进标题；kKept：是名字的一部分（"二甲双胍"），留在标题里。
// 位置始终和原句一一对应，所以不会误删别处相同的字（评审 P0-5）。
constexpr char16_t kUsed = 0x0001;
constexpr char16_t kKept = 0x0002;

#define N_ "[零一二两三四五六七八九十]"
#define NUM_ "(?:[0-9]{1,2}|" N_ "{1,3})"
#define UNIT_ "(?:毫升|毫克|微克|单位|片|粒|颗|丸|杯|袋|包|勺|滴|支|瓶|碗|口|喷|贴|格|克|次" \
              "|[mM][lL]|[mM][gG]|[uUμ][gG]|[gG])"
#define RE_(pattern) \
    ([]() -> const QRegularExpression & { \
        static const QRegularExpression re(QStringLiteral(pattern)); \
        return re; \
    }())

struct Sentence {
    QString text; // 原句（归一后）
    QString work; // 盖住已认出片段后的句子，长度和 text 相同

    void cover(qsizetype start, qsizetype length, char16_t mark)
    {
        for (qsizetype i = start; i < start + length; ++i)
            work[i] = QChar(mark);
    }
    void use(const QRegularExpressionMatch &m) { cover(m.capturedStart(), m.capturedLength(), kUsed); }
    bool has(const QRegularExpression &re) const { return re.match(work).hasMatch(); }
    // 找到就用掉。
    QRegularExpressionMatch take(const QRegularExpression &re)
    {
        const QRegularExpressionMatch m = re.match(work);
        if (m.hasMatch())
            use(m);
        return m;
    }
    void keepAll(const QRegularExpression &re)
    {
        QRegularExpressionMatchIterator it = re.globalMatch(work);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            cover(m.capturedStart(), m.capturedLength(), kKept);
        }
    }
    QString rest() const
    {
        QString out;
        for (qsizetype i = 0; i < text.size(); ++i) {
            if (work.at(i) == QChar(kKept) || (work.at(i) != QChar(kUsed) && text.at(i).isLetterOrNumber()))
                out.append(text.at(i));
        }
        return out;
    }
};

// 含数字但不是数量的词：药名、称呼、"喝一点水"。没列到的会反问，不会建错。
void keepNames(Sentence &s)
{
    s.keepAll(RE_("二甲双胍|五味子|六味地黄|六神|八珍|九味|十全大补|四物|四君子|五苓|七厘|七叶"
                  "|三七|三九|三金|三黄|二陈|四神|三高|下午茶|万一|一点点"));
    s.keepAll(RE_("[老小][二三四五六七八九]"));
    s.keepAll(RE_("(?<![周期拜])[二三四五六七八九](?:姐|哥|叔|姨|舅|姑|弟|妹|婶|伯|爷|奶|嫂|楼|单元)"));
    s.keepAll(RE_("[吃喝走早晚多少快慢]一点(?!钟|整|半|刻|[0-9]|" N_ "|" UNIT_ ")"));
    s.keepAll(RE_("[Dd]3|[Bb]12|[A-Za-z]+[0-9]+(?![0-9.]|" UNIT_ ")"));
}

// ---------------------------------------------------------------- 日期

int weekdayOf(QChar ch)
{
    if (ch == QLatin1Char('7'))
        return 7;
    const int i = QStringLiteral("一二三四五六").indexOf(ch);
    if (i >= 0)
        return i + 1;
    return ch.isDigit() ? ch.digitValue() : 7; // 日 / 天
}

enum class Period { None, Dawn, Morning, Noon, Afternoon, Evening, Night };

struct PeriodHit {
    Period period;
    qsizetype start;
    qsizetype end;
    bool used; // 已经盖住（"今晚""晚饭后"）
};

struct DateHit {
    QString ruleKind = QStringLiteral("daily");
    int offsetDays = 0;
    QList<int> weekdays;
    int monthDay = 0;
    QString ask;     // 非空 = 需要反问
    QString missing; // weekday / monthday：只差这一项
    qsizetype start = 0, length = 0; // "每周""每月"的位置
};

#define D_ "[一二三四五六日天1-7](?!点|时|:|\\.|分|天|次|个|遍|回|顿|" UNIT_ ")"
#define WEEK_ "(?:周|星期|礼拜)"

DateHit takeDate(Sentence &s, const QDate &today, QList<PeriodHit> &periods)
{
    DateHit out;
    const QString unsupported = QStringLiteral(
        "这个日期我还不会设。请说\"今天、明天、后天\"，或者\"每天\"\"每周几\"\"每月几号\"。");

    bool daily = false, weekly = false, monthly = false, unknown = false;
    QSet<int> offsets;

    auto addPeriod = [&](Period p, const QRegularExpressionMatch &m) {
        periods.append({ p, m.capturedStart(), m.capturedEnd(), true });
    };

    QRegularExpressionMatch m;
    while ((m = s.take(RE_("每(晚|早)(?!餐|饭)"))).hasMatch()) {
        daily = true;
        // "每晚上八点"：后面的"上"一起用掉
        if (m.capturedEnd() < s.work.size() && s.work.at(m.capturedEnd()) == QChar(u'上'))
            s.cover(m.capturedEnd(), 1, kUsed);
        addPeriod(m.captured(1) == QStringLiteral("晚") ? Period::Evening : Period::Morning, m);
    }
    while (s.take(RE_("每一?天|每日|天天")).hasMatch())
        daily = true;

    while (s.take(RE_("(?:(?<![早晚])上|下下?|这|本)个?(?:" WEEK_ "|月)[一二三四五六日天1-7]?"
                      "|每隔?(?:[0-9]+|" N_ "+)(?:天|日|个?" WEEK_ "|个?月|个?小时|年)"
                      "|每?隔(?:一|1)?(?:天|日|个?" WEEK_ "|个?月|个?小时)"
                      "|每年|每个?小时|每?周末|工作日|农历|阴历|月底|月初|初(?:十|[一二三四五六七八九])"
                      "|大?前天|昨天|昨晚"
                      "|" NUM_ "月(?:" NUM_ "[号日]?)?"
                      "|[0-9]{1,2}[-/][0-9]{1,2}(?![0-9]|" UNIT_ ")")).hasMatch())
        unknown = true;

    // "从今天开始每天"就是每天；"从明天开始"还没有地方存起始日期，要问。
    while (s.take(RE_("从?今[天日](?:开始|起(?!床))")).hasMatch())
        daily = true;
    if (s.take(RE_("从?(?:大?后天|明[天日早晚])(?:开始|起(?!床))")).hasMatch()) {
        out.ask = QStringLiteral("我还不会设从哪天开始。请直接说\"每天早上八点\"这样的时间。");
        return out;
    }
    while ((m = s.take(RE_("(大后|后|明|今)([天日早晚]|儿个?)"))).hasMatch()) {
        const QString day = m.captured(1);
        offsets.insert(day == QStringLiteral("大后") ? 3 : day == QStringLiteral("后") ? 2
                       : day == QStringLiteral("明") ? 1 : 0);
        if (m.captured(2) == QStringLiteral("早"))
            addPeriod(Period::Morning, m);
        else if (m.captured(2) == QStringLiteral("晚"))
            addPeriod(Period::Evening, m);
    }

    bool plainWeekday = false; // 没带"每"的"周四"
    auto addDay = [&](int d) { if (!out.weekdays.contains(d)) out.weekdays.append(d); };
    while ((m = s.take(RE_("(每个?)?" WEEK_ "(" D_ ")(?:到|至|-)" WEEK_ "?(" D_ ")"))).hasMatch()) {
        weekly = true;
        const int to = weekdayOf(m.captured(3).at(0));
        for (int d = weekdayOf(m.captured(2).at(0)); ; d = d % 7 + 1) { // "周五到周一"要绕回来
            addDay(d);
            if (d == to)
                break;
        }
    }
    while ((m = s.take(RE_("(每个?)?" WEEK_ "((?:" D_ " ?)+)"))).hasMatch()) {
        weekly = true;
        plainWeekday = plainWeekday || m.captured(1).isEmpty();
        for (const QChar ch : m.captured(2)) {
            if (ch != QLatin1Char(' '))
                addDay(weekdayOf(ch));
        }
    }
    while ((m = s.take(RE_("每个?" WEEK_))).hasMatch()) {
        weekly = true;
        out.start = m.capturedStart();
        out.length = m.capturedLength();
    }
    std::sort(out.weekdays.begin(), out.weekdays.end());

    while ((m = s.take(RE_("每个?月"))).hasMatch()) {
        monthly = true;
        out.start = m.capturedStart();
        out.length = m.capturedLength();
    }
    const QRegularExpression &dayOfMonth = RE_("(" NUM_ ")[号日](?!楼|线|院|门|床|房|桌)");
    if (monthly) {
        m = s.take(dayOfMonth);
        const int n = m.hasMatch() ? numberValue(m.captured(1)) : 0;
        if (m.hasMatch() && (n < 1 || n > 31))
            unknown = true;
        else
            out.monthDay = n;
    }
    if (s.has(dayOfMonth))
        unknown = true;
    // "周一和周三"：连接两个日期的"和"一起用掉。
    while (s.take(RE_("(?<=\\x{1})(?:和|跟|及|还有)(?=\\x{1})")).hasMatch()) { }

    // "明天周四"说的是同一天，对得上就按一次性；对不上往下走会反问。
    if (offsets.size() == 1 && weekly && plainWeekday && out.weekdays.size() == 1
            && today.addDays(*offsets.cbegin()).dayOfWeek() == out.weekdays.first()) {
        weekly = false;
        out.weekdays.clear();
    }

    if (unknown) {
        out.ask = unsupported;
    } else if (offsets.size() + int(daily) + int(weekly) + int(monthly) > 1) {
        out.ask = QStringLiteral("您说了不止一个日期，我没听准。请只说一个，比如\"明天\"或者\"每周一\"。");
    } else if (weekly) {
        out.ruleKind = QStringLiteral("weekly");
        if (out.weekdays.isEmpty()) {
            out.ask = QStringLiteral("您想每周哪一天提醒？请告诉我星期几。");
            out.missing = QStringLiteral("weekday");
        }
    } else if (monthly) {
        out.ruleKind = QStringLiteral("monthly");
        if (out.monthDay == 0) {
            out.ask = QStringLiteral("您想每月几号提醒？请告诉我日期。");
            out.missing = QStringLiteral("monthday");
        }
    } else if (!offsets.isEmpty()) {
        out.ruleKind = QStringLiteral("once");
        out.offsetDays = *offsets.cbegin();
    }
    return out;
}

// ---------------------------------------------------------------- 钟点

// 分钟不带"分"时只认"八点十五""八点零五""8点30"；
// "八点三片"的"三"、"八点二十毫升"的"二十"是剂量，不是分钟。
#define CLOCK_ "(" NUM_ ")(?:点钟|点|时(?!候|间))" \
    "(?:(半)(?!" UNIT_ ")|([一三])刻|(" NUM_ ")分" \
    "|(零[一二三四五六七八九]|[二三四五]?十[一二三四五六七八九]?|[0-5][0-9])" \
    "(?![0-9]|" N_ "|年|月|号|" UNIT_ "))?(?:整|左右)?"
#define COLON_ "(?<![0-9.])([0-9]{1,2})[:.]([0-9]{2})(?![0-9]|" UNIT_ ")"

struct TimeHit {
    bool found = false; // 句子里有没有说钟点
    int hour = -1;
    int minute = 0;
    QString ask;
    bool needPeriod = false; // 只差早晚
    qsizetype start = 0, length = 0; // 钟点的位置
};

void collectPeriods(Sentence &s, QList<PeriodHit> &periods)
{
    auto collect = [&](const QRegularExpression &re, Period p, bool use) {
        QRegularExpressionMatchIterator it = re.globalMatch(s.work);
        while (it.hasNext()) {
            const QRegularExpressionMatch m = it.next();
            periods.append({ p, m.capturedStart(), m.capturedEnd(), use });
            s.cover(m.capturedStart(), m.capturedLength(), use ? kUsed : kKept);
        }
    };
    // "早晚八点""早中晚"：一个词里有两个时段，登记两次，后面会反问。
    QRegularExpressionMatch m;
    while ((m = s.take(RE_("早中晚|早晚"))).hasMatch()) {
        periods.append({ Period::Morning, m.capturedStart(), m.capturedEnd(), true });
        periods.append({ Period::Evening, m.capturedStart(), m.capturedEnd(), true });
    }
    collect(RE_("大清早|一大早|大早上|一早|清早|早上|早晨|上午|清晨"), Period::Morning, false);
    collect(RE_("凌晨"), Period::Dawn, false);
    collect(RE_("中午|午间"), Period::Noon, false);
    collect(RE_("下午|午后|傍晚(?=[一二两三四五1-5]点)"), Period::Afternoon, false);
    collect(RE_("晚上|傍晚"), Period::Evening, false);
    collect(RE_("夜里|夜间|夜晚|半夜|深夜"), Period::Night, false);
    collect(RE_("早(?=" NUM_ "(?:点|时)|[0-9]{1,2}[:.][0-9]{2})"), Period::Morning, true);
    collect(RE_("晚(?=" NUM_ "(?:点|时)|[0-9]{1,2}[:.][0-9]{2})"), Period::Evening, true);
}

// 12 小时制 + 时段 → 24 小时。对不上（"早上二十点"）返回 false。
// 夜里 0～5 点、晚上十二点已经是第二天：每天重复没有歧义，指定某天时说不清是哪天，也返回 false。
bool resolveHour(Period p, bool daily, int &hour)
{
    switch (p) {
    case Period::None:
        return hour == 0 || hour >= 13;
    case Period::Dawn:
        if (hour == 12)
            hour = 0;
        return hour <= 6;
    case Period::Morning:
        return hour >= 4 && hour <= 11;
    case Period::Noon:
        if (hour >= 1 && hour <= 3)
            hour += 12;
        return hour >= 11 && hour <= 15;
    case Period::Afternoon:
        if (hour >= 1 && hour <= 8)
            hour += 12;
        return hour >= 12 && hour <= 20;
    case Period::Evening:
    case Period::Night:
        if (hour == 12)
            hour = 0;
        if (hour >= 6 && hour <= 11) {
            hour += 12;
        } else if (p == Period::Evening && hour == 5) {
            hour = 17;
        }
        if (hour >= 17)
            return true;
        return daily && (hour == 0 || (p == Period::Night && hour <= 5));
    }
    return false;
}

TimeHit takeTime(Sentence &s, QList<PeriodHit> &periods, bool daily)
{
    TimeHit out;
    collectPeriods(s, periods);

    const QString many = QStringLiteral("我一次只能设一个时间。请先说一个，比如\"早上八点\"，另一个再单独说一遍。");

    QList<QRegularExpressionMatch> clocks, colons;
    for (QRegularExpressionMatchIterator it = RE_(CLOCK_).globalMatch(s.work); it.hasNext(); )
        clocks.append(it.next());
    for (QRegularExpressionMatchIterator it = RE_(COLON_).globalMatch(s.work); it.hasNext(); )
        colons.append(it.next());

    qsizetype start = -1;
    bool colonForm = false;
    if (clocks.size() + colons.size() > 1) {
        out.found = true;
        out.ask = many;
        return out;
    }
    if (clocks.size() == 1) {
        const QRegularExpressionMatch m = clocks.first();
        out.hour = numberValue(m.captured(1));
        if (!m.captured(2).isEmpty())
            out.minute = 30;
        else if (!m.captured(3).isEmpty())
            out.minute = m.captured(3) == QStringLiteral("一") ? 15 : 45;
        else if (!m.captured(4).isEmpty())
            out.minute = numberValue(m.captured(4));
        else if (m.captured(5).startsWith(QStringLiteral("零")))
            out.minute = cnDigit(m.captured(5).at(1));
        else if (!m.captured(5).isEmpty())
            out.minute = numberValue(m.captured(5));
        start = m.capturedStart();
        out.length = m.capturedLength();
        s.use(m);
    } else if (colons.size() == 1) {
        const QRegularExpressionMatch m = colons.first();
        out.hour = m.captured(1).toInt();
        out.minute = m.captured(2).toInt();
        start = m.capturedStart();
        out.length = m.capturedLength();
        colonForm = true;
        s.use(m);
    } else {
        // "早上八提醒我"：时段后面直接跟数字。
        for (const PeriodHit &p : std::as_const(periods)) {
            const QRegularExpressionMatch m = RE_("^" NUM_ "(?![0-9:./-]|" N_ "|个|" UNIT_ ")")
                                                  .match(s.work.mid(p.end));
            if (m.hasMatch()) {
                out.hour = numberValue(m.captured(0));
                start = p.end;
                s.cover(start, m.capturedLength(), kUsed);
                break;
            }
        }
        if (start < 0)
            return out;
    }
    out.found = true;
    out.start = start;

    // 时段：紧挨钟点的那个用掉；别处的同类时段留在标题里，不同类就反问。
    Period period = Period::None;
    int bound = -1;
    for (int i = 0; i < periods.size(); ++i) {
        if (period != Period::None && periods.at(i).period != period) {
            out.ask = many;
            return out;
        }
        period = periods.at(i).period;
        const QString gap = s.work.mid(periods.at(i).end, qMax<qsizetype>(0, start - periods.at(i).end));
        if (periods.at(i).end <= start && RE_("^[ 的\\x{1}]*$").match(gap).hasMatch())
            bound = i;
    }
    if (!periods.isEmpty()) {
        const PeriodHit &p = periods.at(qMax(0, bound));
        if (!p.used)
            s.cover(p.start, p.end - p.start, kUsed);
    }

    const QString unclear = QStringLiteral("这个时间我没听准。请说清是早上、下午还是晚上几点，比如\"晚上八点\"。");
    if (out.hour < 0 || out.hour > 23 || out.minute < 0 || out.minute > 59) {
        out.ask = unclear;
        return out;
    }
    // "8:00"按钟表写法算早上，确认语里会说"早上8点"；"2:00"多半是下午，要问。
    if (colonForm && period == Period::None && out.hour >= 6 && out.hour <= 12)
        return out;
    if (!resolveHour(period, daily, out.hour)) {
        out.needPeriod = period == Period::None;
        out.ask = out.needPeriod ? QStringLiteral("您说的%1点，是早上、下午还是晚上？").arg(out.hour) : unclear;
    }
    return out;
}

// ---------------------------------------------------------------- 剂量

QString cnNumber(int n) // 1..99
{
    const QString digits = QStringLiteral("零一二三四五六七八九");
    if (n < 10)
        return digits.mid(n, 1);
    return (n >= 20 ? digits.mid(n / 10, 1) : QString()) + QStringLiteral("十")
        + (n % 10 ? digits.mid(n % 10, 1) : QString());
}

// 认不出或不止一个时返回 false（调用方反问）。没说剂量返回 true、dose 为空。
// vague：唯一的剂量说得含糊（"1-2片""两三片"），记下位置，可以只补这一项。
bool takeDose(Sentence &s, QString &dose, QRegularExpressionMatch &vague)
{
    QStringList found;
    // 范围不能替老人挑一个。
    vague = s.take(RE_("(?:[0-9.]+|" N_ "+)(?:-|到|至|或)(?:[0-9.]+|" N_ "+)" UNIT_));
    if (vague.hasMatch())
        found << vague.captured(0);
    if (!dose.isEmpty())
        found << dose;
    QRegularExpressionMatch m;
    while ((m = s.take(RE_("([0-9]{1,2})/([0-9]{1,2})(" UNIT_ ")"))).hasMatch()) {
        const int a = m.captured(1).toInt(), b = m.captured(2).toInt();
        if (a < 1 || b <= a)
            return false;
        // 存成汉字：播报清洗会删掉"/"，"1/2片"会念成"12片"。
        found << (a == 1 && b == 2 ? QStringLiteral("半")
                                   : cnNumber(b) + QStringLiteral("分之") + cnNumber(a)) + m.captured(3);
    }
    while ((m = s.take(RE_(N_ "+分之" N_ "+" UNIT_))).hasMatch())
        found << m.captured(0);
    while ((m = s.take(RE_("([0-9]+(?:\\.[0-9]+)?|\\.[0-9]+|[零一二两三四五六七八九十百]+)(" UNIT_ ")(半)?")))
               .hasMatch()) {
        QString num = m.captured(1);
        if (num.startsWith(QLatin1Char('.')))
            num.prepend(QLatin1Char('0'));
        // "两三片"不是一个数。
        static const QRegularExpression cnValid(QStringLiteral(
            "^(?:[一二两三四五六七八九]百(?:零[一二三四五六七八九]|[一二三四五六七八九]十?[一二三四五六七八九]?)?"
            "|[二三四五六七八九]?十[一二三四五六七八九]?|[一二两三四五六七八九])$"));
        if (!num.at(0).isDigit() && !cnValid.match(num).hasMatch())
            vague = m;
        found << num + m.captured(2) + m.captured(3);
    }
    while ((m = s.take(RE_("半" UNIT_))).hasMatch())
        found << m.captured(0);
    if (found.size() > 1) {
        vague = QRegularExpressionMatch(); // 不止一个，要整句重说
        return false;
    }
    if (vague.hasMatch())
        return false;
    dose = found.value(0);
    return true;
}

// "吃一点五片"的"一点五"是小数。必须在认钟点之前做。
// "八点三片降压药"是八点 + 三片，所以只有前面是"吃/喝"，或者句子里另有钟点时才算小数。
void takeSpokenDecimal(Sentence &s, QString &dose)
{
    const QRegularExpression &clock = RE_(NUM_ "(?:点|时(?!候|间))|[0-9]{1,2}:[0-9]{2}");
    int clocks = 0;
    for (QRegularExpressionMatchIterator it = clock.globalMatch(s.work); it.hasNext(); it.next())
        ++clocks;
    QRegularExpressionMatchIterator it =
        RE_("(" N_ "{1,2}点[零一二三四五六七八九]{1,2}" UNIT_ ")").globalMatch(s.work);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString before = s.text.left(m.capturedStart());
        const bool afterVerb = RE_("[吃服喝用打注抹]$").match(before).hasMatch();
        const bool afterPeriod = RE_("(?:[早晚]|[早晚上下]上|上午|下午|中午|凌晨|半夜|夜里|早晨|傍晚)$")
                                     .match(before).hasMatch();
        if (afterVerb || (clocks > 1 && !afterPeriod)) {
            dose = m.captured(1);
            s.use(m);
            return;
        }
    }
}

// ---------------------------------------------------------------- 不是新建

// 取消 / 修改已有提醒。"提醒我取消快递"不算：取消的是快递。
bool looksLikeManage(const QString &s)
{
    return s.contains(RE_("(?:取消|删掉|删除|删了|关掉|停掉|撤销|去掉|改成|改到|改为|换成|换到|推迟|提前到)"
                          ".*(?:提醒|闹钟|叫我)"))
        || s.contains(RE_("(?:提醒|闹钟)(?!我).*(?:取消|删|关掉|关了|停掉|停了|撤销|去掉|改|换成|换到|推迟|提前)"))
        || s.contains(RE_("(?:不用|不要|不必|不需要|别|甭|不)再?(?:提醒|叫我)"));
}

// 问有没有提醒、说已经吃过了：都不是新建。
bool looksLikeQuestionOrPast(const QString &s)
{
    return s.contains(RE_("(?:几点|什么时候|啥时候|哪天|有没有|是不是).*(?:提醒|叫我)"))
        || s.contains(RE_("(?:了吗|了没|了没有|过吗|过没|过没有)$"))
        || s.contains(RE_("提醒过|提醒了我"))
        || s.contains(RE_("已经(?:吃|喝|量|测|打)|(?:吃|喝|量|测|打)过了"));
}

const QRegularExpression &triggerRe()
{
    return RE_("(?:记得|别忘了)?(?:提醒我|提醒一下我?|叫我)(?:一下)?"
               "|帮我设(?:个|一个)?(?:提醒|闹钟)?|设个?提醒|[定设]个?闹钟|提醒|别忘了|记得");
}

QString hhmm(int hour, int minute)
{
    return QStringLiteral("%1:%2").arg(hour, 2, 10, QLatin1Char('0'))
                                  .arg(minute, 2, 10, QLatin1Char('0'));
}

// 文案由最终规则生成，说的 = 存的。时段按 24 小时算，所以一定听得出早晚。
QString whenTextOf(const DateHit &date, int hour, int minute)
{
    QString day = QStringLiteral("每天");
    if (date.ruleKind == QStringLiteral("weekly")) {
        QStringList names;
        for (int d : date.weekdays)
            names << QStringLiteral("一二三四五六日").mid(d - 1, 1);
        day = QStringLiteral("每周") + names.join(QStringLiteral("、"));
    } else if (date.ruleKind == QStringLiteral("monthly")) {
        day = date.monthDay > 0 ? QStringLiteral("每月%1号").arg(date.monthDay) : QStringLiteral("每月");
    } else if (date.ruleKind == QStringLiteral("once")) {
        day = QStringList { QStringLiteral("今天"), QStringLiteral("明天"), QStringLiteral("后天"),
                            QStringLiteral("大后天") }.value(date.offsetDays);
    }
    return day + clockText(hour, minute);
}

} // namespace

QString clockText(int hour, int minute)
{
    const QString period = hour < 5 ? QStringLiteral("凌晨") : hour < 12 ? QStringLiteral("早上")
                         : hour < 13 ? QStringLiteral("中午") : hour < 18 ? QStringLiteral("下午")
                         : QStringLiteral("晚上");
    return period + QStringLiteral("%1点").arg(hour)
        + (minute ? QStringLiteral("%1分").arg(minute) : QString());
}

bool looksLikeCreate(const QString &text)
{
    return normalize(text).contains(triggerRe());
}

Result parse(const QString &text, const QString &today)
{
    Result out;
    Sentence s;
    s.text = s.work = normalize(text);
    if (looksLikeQuestionOrPast(s.text))
        return out;

    // 反问：ok=true 留在本地，needsClarify=true 保证不进确认、不写库。
    // missing 为空 = 要整句重说；否则只补 [start, start+length) 这一段。
    out.draftText = s.text;
    auto ask = [&out](const QString &question, const QString &missing = QString(),
                      qsizetype start = 0, qsizetype length = 0) {
        out.missing = missing;
        out.slotStart = start;
        out.slotLength = length;
        out.ok = true;
        out.needsClarify = true;
        out.clarifyText = question;
        out.confirmText = question;
        return out;
    };
    out.manage = looksLikeManage(s.text);
    if (out.manage)
        return ask(QStringLiteral("我还不会取消或修改提醒，请到\"提醒\"页里改。"));
    if (!s.has(triggerRe()))
        return out;

    const QDate parsedToday = QDate::fromString(today, QStringLiteral("yyyy-MM-dd"));
    keepNames(s);
    s.take(triggerRe());
    s.take(RE_("^(?:请|麻烦)?(?:你|您)?(?:能不能|可不可以|可以)?(?:帮我)?"));
    s.take(RE_("(?:好吗|可以吗|行吗|好不好|行不行|吧|啊|哦|呀)$"));

    const bool frequency = s.has(RE_("(?:每个?|一)(?:天|日|周|星期|礼拜|月) ?" NUM_ "(?:次|遍|回|顿)|" NUM_ "[餐顿]"));
    takeSpokenDecimal(s, out.dose);

    QList<PeriodHit> periods;
    const DateHit date = takeDate(s, parsedToday.isValid() ? parsedToday : QDate::currentDate(), periods);

    // 饭前饭后：时段参与判断，"晚饭后八点"是晚上八点。
    const QRegularExpressionMatch meal = s.take(RE_("(早|中|午|晚)?[饭餐](?:以|之)?(后|前)"));
    if (meal.hasMatch()) {
        out.note = meal.captured(2) == QStringLiteral("后") ? QStringLiteral("饭后服用")
                                                            : QStringLiteral("饭前服用");
        const QString which = meal.captured(1);
        if (!which.isEmpty())
            periods.append({ which == QStringLiteral("早") ? Period::Morning
                             : which == QStringLiteral("晚") ? Period::Evening : Period::Noon,
                             meal.capturedStart(), meal.capturedEnd(), true });
    }

    const TimeHit time = takeTime(s, periods, date.ruleKind == QStringLiteral("daily"));
    if (!time.found && (periods.size() > 1 || s.has(RE_("早" NUM_ "晚" NUM_)))) // "早八晚八"
        return ask(QStringLiteral("我一次只能设一个时间。请说清几点，比如\"早上八点\"，另一个再单独说一遍。"));
    if (!time.found)
        return Result();  // 没说几点，和以前一样不当成建计划

    out.ruleKind = date.ruleKind;
    out.offsetDays = date.offsetDays;
    out.weekdays = date.weekdays;
    out.weekday = date.weekdays.isEmpty() ? 0 : date.weekdays.first();
    out.monthDay = date.monthDay;
    // 先问要整句重说的，再问只差一项的：免得补完一项才发现整句都不行。
    if (!date.ask.isEmpty() && date.missing.isEmpty())
        return ask(date.ask);
    if (frequency)
        return ask(QStringLiteral("我一次只能设一个时间。请先说一个，比如\"早上八点\"，其余的再单独说。"));
    if (!time.ask.isEmpty() && !time.needPeriod)
        return ask(time.ask);

    QRegularExpressionMatch vague;
    const bool doseOk = takeDose(s, out.dose, vague);
    if (!doseOk) {
        out.dose.clear();
        if (!vague.hasMatch())
            return ask(QStringLiteral("吃多少我没听准。请只说一种药和一个数，比如\"吃一片降压药\"。"));
    }

    // 还有没用上的数字：说明有一部分没听懂，反问。单个"一"（"一起""量一量"）不算。
    const QRegularExpressionMatch left =
        RE_("[0-9]+|[一二两三四五六七八九十]百|[零二两三四五六七八九十]+").match(s.work);
    if (left.hasMatch())
        return ask(QStringLiteral("\"%1\"这个数我没听明白是什么意思，请换个说法再说一遍。").arg(left.captured(0)));

    s.take(RE_("(?<=\\x{1})的"));  // "早上八点的降压药"
    QString title = s.rest();
    // "降压药的提醒调到晚上八点""把提醒我吃药的时间改到九点""提醒我吃药那条删掉"：
    // 剩下的名字以"改到""那条删掉"结尾，说的是改旧的。当成新建会多出一条，旧的还在响。
    if (title.contains(RE_("(?:改到|改成|改为|调到|调成|挪到|换到|换成|推迟到|提前到)$"
                           "|(?:那[条个次]|的)(?:删掉|删了|删除|取消|去掉|关掉)了?$"))) {
        out.manage = true;
        return ask(QStringLiteral("我还不会取消或修改提醒，请到\"提醒\"页里改。"));
    }
    // "降压药记得吃" → "吃降压药"
    static const QRegularExpression verbLast(QStringLiteral("^([^吃喝服]+)([吃喝])$"));
    title.replace(verbLast, QStringLiteral("\\2\\1"));
    out.title = title;

    if (!date.ask.isEmpty())
        return ask(date.ask, date.missing, date.start, date.length);
    if (time.needPeriod)
        return ask(time.ask, QStringLiteral("period"), time.start, time.length);
    out.time = hhmm(time.hour, time.minute);
    out.whenText = whenTextOf(date, time.hour, time.minute);
    if (!doseOk)
        return ask(QStringLiteral("\"%1\"到底是多少？请只说一个数。").arg(vague.captured(0)),
                   QStringLiteral("dose"), vague.capturedStart(), vague.capturedLength());
    if (title.isEmpty() || title.contains(RE_("^(?:吃|喝|服|服用|用|去|要)$")))
        return ask(title.contains(RE_("^[吃喝服用]")) ? QStringLiteral("您要吃的是什么？")
                                                      : QStringLiteral("您想让我提醒什么事？"),
                   QStringLiteral("title"));

    out.ok = true;
    out.confirmText = QStringLiteral("你是说%1提醒你%2%3，对吗？")
                          .arg(out.whenText, out.title,
                               out.dose.isEmpty() ? QString() : QStringLiteral("，%1").arg(out.dose));
    return out;
}

Result fillDraft(const Result &draft, const QString &answer, const QString &today)
{
    QString a = normalize(answer);
    a.remove(RE_("^(?:嗯|哦|那就|那|就|是)+"));
    a.remove(RE_("(?:吧|啊|呀|哦|呢|嘛|的)+$"));
    if (a.isEmpty())
        return Result();

    // 每种缺项只认自己那一类回答，认不出就是答非所问。
    QString piece;
    QRegularExpressionMatch m;
    if (draft.missing == QStringLiteral("period")) {
        m = RE_("^(早上|早晨|上午|清晨|凌晨|中午|下午|傍晚|晚上|夜里|半夜|深夜|早|晚)(?:" CLOCK_ "|" COLON_ ")?$").match(a);
        if (!m.hasMatch())
            return Result();
        QString word = m.captured(1);
        const QString clock = a.mid(word.size());
        if (word.size() == 1)
            word += QStringLiteral("上");
        piece = word + (clock.isEmpty() ? draft.draftText.mid(draft.slotStart, draft.slotLength) : clock);
    } else if (draft.missing == QStringLiteral("weekday")) {
        a.remove(RE_("^每个?"));
        if (a == QStringLiteral("天"))
            piece = QStringLiteral("每天");
        else if (a.contains(RE_("^(?:" D_ " ?)+$")))
            piece = QStringLiteral("每周") + a;
        else if (a.contains(RE_("^" WEEK_ "(?:" D_ " ?)+(?:(?:和|跟|及|到|至|-)?" WEEK_ "?(?:" D_ " ?)+)*$")))
            piece = QStringLiteral("每") + a;
    } else if (draft.missing == QStringLiteral("monthday")) {
        m = RE_("^(?:每个?月)?(" NUM_ ")[号日]?$").match(a);
        if (m.hasMatch())
            piece = QStringLiteral("每月%1号").arg(m.captured(1));
    } else if (draft.missing == QStringLiteral("dose")) {
        m = RE_("^[吃喝服用]?((?:半|[0-9]+(?:\\.[0-9]+)?|\\.[0-9]+|[0-9]+/[0-9]+|[零一二两三四五六七八九十百]+"
                "|" N_ "+分之" N_ "+|" N_ "+点" N_ "+))(" UNIT_ "半?)?$").match(a);
        if (m.hasMatch()) {
            const QString old = draft.draftText.mid(draft.slotStart, draft.slotLength);
            const QString unit = m.captured(2).isEmpty() ? RE_(UNIT_ "$").match(old).captured(0) : m.captured(2);
            piece = m.captured(1) + unit;
        }
    } else if (draft.missing == QStringLiteral("title")) {
        if (a.contains(RE_("^(?:不知道|不清楚|随便|好|对|行|没有|没什么|忘了)$|(?:吗|么|什么|谁|怎么样|意思)$")))
            return Result();
        a.remove(RE_("^(?:提醒我|叫我|让我)"));
        // 原句已经有"吃"，回答又说"吃降压药"，别变成"吃吃降压药"。
        if (!draft.title.isEmpty() && a.startsWith(draft.title))
            a.remove(0, draft.title.size());
        if (a.isEmpty())
            return Result();
    }

    QString text = draft.draftText;
    if (draft.missing == QStringLiteral("title"))
        text += QLatin1Char(' ') + a;
    else if (!piece.isEmpty())
        text.replace(draft.slotStart, draft.slotLength, piece);
    else
        return Result();

    const Result r = parse(text, today);
    // 原句里要整句重说的问题早已先问过，所以这时再出现，就是这个回答带来的。
    if (r.needsClarify && (r.missing.isEmpty() || r.missing == draft.missing))
        return Result();
    return r;
}

QVariantMap toMap(const Result &result, const QString &today)
{
    QVariantMap out {
        { QStringLiteral("ok"), result.ok },
        { QStringLiteral("title"), result.title },
        { QStringLiteral("dose"), result.dose },
        { QStringLiteral("note"), result.note },
        { QStringLiteral("time"), result.time },
        { QStringLiteral("ruleKind"), result.ruleKind },
        { QStringLiteral("whenText"), result.whenText },
        { QStringLiteral("confirmText"), result.confirmText },
        { QStringLiteral("needsClarify"), result.needsClarify },
        { QStringLiteral("clarifyText"), result.clarifyText },
        { QStringLiteral("missing"), result.missing },
    };

    // review 点名："明天早上八点"落成今天、"每周一"落成今天星期、"每月15号"落成今天日期。
    // 统一以传入的 today 为基准（测试可复现），并优先用句子里真正解析出的值。
    const QDate baseDate = today.isEmpty()
        ? QDate::currentDate()
        : QDate::fromString(today, QStringLiteral("yyyy-MM-dd"));
    const QDate effective = baseDate.isValid() ? baseDate : QDate::currentDate();

    QVariantMap rule;
    if (result.ruleKind == QStringLiteral("once")) {
        const QString date = effective.addDays(result.offsetDays)
                                 .toString(QStringLiteral("yyyy-MM-dd"));
        rule.insert(QStringLiteral("kind"), QStringLiteral("once"));
        rule.insert(QStringLiteral("at"), date + QStringLiteral("T") + result.time + QStringLiteral(":00"));
    } else if (result.ruleKind == QStringLiteral("weekly")) {
        rule.insert(QStringLiteral("kind"), QStringLiteral("weekly"));
        // 没说清星期几时不再拿今天顶替：留空列表 + needsClarify，让上层反问。
        QVariantList days;
        for (int d : result.weekdays)
            days.append(d);
        rule.insert(QStringLiteral("weekdays"), days);
        rule.insert(QStringLiteral("times"), QVariantList { result.time });
    } else if (result.ruleKind == QStringLiteral("monthly")) {
        rule.insert(QStringLiteral("kind"), QStringLiteral("monthly"));
        // 同理：没说几号时留 0，不再用今天的日期顶替。
        rule.insert(QStringLiteral("day"), result.monthDay);
        rule.insert(QStringLiteral("times"), QVariantList { result.time });
    } else {
        rule.insert(QStringLiteral("kind"), QStringLiteral("daily"));
        rule.insert(QStringLiteral("times"), QVariantList { result.time });
    }
    out.insert(QStringLiteral("rule"), rule);
    return out;
}

} // namespace PlanIntent
