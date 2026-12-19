#include "plan_intent.h"

#include <algorithm>

#include <QDate>
#include <QRegularExpression>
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

// 把全角数字 / 全角句号 / 中文句号归一成半角，再做字符过滤。
// review 点名："1。5片"（全角句号）曾被吃掉小数点存成 15 片。
QChar foldChar(QChar ch)
{
    const ushort u = ch.unicode();
    if (u >= 0xFF10 && u <= 0xFF19)               // ０-９
        return QChar(ushort(u - 0xFF10 + QLatin1Char('0').unicode()));
    if (u == 0xFF1A || u == 0xFF1F)               // ：／？
        return QChar(ushort(u == 0xFF1A ? ':' : '?'));
    if (u == 0x3002 || u == 0xFF0E)               // 。／．
        return QLatin1Char('.');
    return ch;
}

QString normalize(const QString &text)
{
    QString out;
    for (QChar ch : text) {
        ch = foldChar(ch);
        // 小数点必须保留：否则 "1.5 片" 会拼成 "15 片"（review 点名）。
        // 冒号给 8:30 用；问号给反问句用。
        if (ch.isLetter() || ch.isDigit() || ch == QLatin1Char(':')
                || ch == QLatin1Char('.') || ch == QLatin1Char('?'))
            out.append(ch);
    }
    return out;
}

// 从原句里精确删除的一段：[start, start+length)。
// 关键：删字一律按位置、从后往前删，绝不用 QString::remove(字串)——
// 后者会把句子里所有相同的字都删掉（review P0-5："每周一……吃一片药"剂量丢了、
// "每周二……吃二甲双胍"变成"吃甲双胍"）。
struct Span {
    qsizetype start = -1;
    qsizetype length = 0;
    bool valid() const { return start >= 0 && length > 0; }
};

struct TimeHit {
    bool found = false;
    int hour = -1;
    int minute = 0;
    int offsetDays = 0;       // once 相对今天：今天 0 / 明天 1 / 后天 2 / 大后天 3
    QList<int> weekdays;      // weekly：可多天；空表示没写星期几
    int monthDay = 0;         // monthly：1..31；0 表示没写几号
    QString ruleKind = QStringLiteral("daily");
    QString whenText;
    QList<Span> removeSpans;  // 时间/周期/星期/号数片段，按位置从 title 剔除
    bool needsClarify = false; // 每周/每月但没说清哪天
};

// 把一组 span 从字符串里按位置删掉（从后往前，位置不会错位）。
QString removeSpans(QString text, QList<Span> spans)
{
    std::sort(spans.begin(), spans.end(), [](const Span &a, const Span &b) {
        return a.start > b.start;
    });
    for (const Span &sp : spans) {
        if (sp.valid() && sp.start >= 0 && sp.start + sp.length <= text.size())
            text.remove(sp.start, sp.length);
    }
    return text;
}

// 星期字 → 1..7（与 QDate::dayOfWeek 一致）。支持中文与阿拉伯数字。
int weekdayOfToken(const QString &token)
{
    if (token == QStringLiteral("天") || token == QStringLiteral("日") || token == QStringLiteral("7"))
        return 7;
    const int n = numberValue(token);
    return n >= 1 && n <= 7 ? n : 0;
}

static const QStringList &weekNames()
{
    static const QStringList names { QString(), QStringLiteral("一"), QStringLiteral("二"),
        QStringLiteral("三"), QStringLiteral("四"), QStringLiteral("五"), QStringLiteral("六"),
        QStringLiteral("日") };
    return names;
}

// 找句子里所有"每周X / 每星期X / 每礼拜X / 周X / 星期X / 礼拜X"，
// 返回星期列表并登记要删掉的整段（含前缀）。支持"每周一三五"多天。
QList<int> collectWeekdays(const QString &s, QList<Span> &spans)
{
    QList<int> days;
    static const QRegularExpression re(
        QStringLiteral("(?:每星期|每礼拜|每周|星期|礼拜|周)([一二三四五六日天1-7]{1,7})"));
    QRegularExpressionMatchIterator it = re.globalMatch(s);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QString token = m.captured(1);
        // 逐字解析："一三五" → 1,3,5；"15" 这种按整体当一个数不常见，按单字处理即可。
        bool allParsed = true;
        for (const QChar &ch : token) {
            const int d = weekdayOfToken(QString(ch));
            if (d <= 0) { allParsed = false; break; }
            if (!days.contains(d)) days.append(d);
        }
        if (allParsed)
            spans.append({ m.capturedStart(0), m.capturedLength(0) });
    }
    std::sort(days.begin(), days.end());
    return days;
}

// "每月15号 / 十五号 / 每月1日" → 登记号数与其整段位置。
int collectMonthDay(const QString &s, QList<Span> &spans)
{
    int prefixPos = s.indexOf(QStringLiteral("每月"));
    if (prefixPos < 0)
        return 0;
    spans.append({ prefixPos, QStringLiteral("每月").size() });
    static const QRegularExpression re(QStringLiteral("([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})[号日]"));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch())
        return 0;
    const int n = numberValue(m.captured(1));
    if (n < 1 || n > 31)
        return 0;
    spans.append({ m.capturedStart(0), m.capturedLength(0) });
    return n;
}

TimeHit parseTime(const QString &s)
{
    TimeHit out;
    QList<Span> &spans = out.removeSpans;

    // ---- 天 / 周期 ----
    // 顺序很重要："大后天"要先于"后天"，"明晚/今晚"要先于"明天/今天"。
    auto addWordSpan = [&](const QString &word) {
        const int pos = s.indexOf(word);
        if (pos >= 0) spans.append({ pos, word.size() });
    };
    if (s.contains(QStringLiteral("大后天"))) {
        out.offsetDays = 3; out.ruleKind = QStringLiteral("once"); addWordSpan(QStringLiteral("大后天"));
    } else if (s.contains(QStringLiteral("后天"))) {
        out.offsetDays = 2; out.ruleKind = QStringLiteral("once"); addWordSpan(QStringLiteral("后天"));
    } else if (s.contains(QStringLiteral("明晚"))) {
        out.offsetDays = 1; out.ruleKind = QStringLiteral("once"); addWordSpan(QStringLiteral("明晚"));
    } else if (s.contains(QStringLiteral("明天"))) {
        out.offsetDays = 1; out.ruleKind = QStringLiteral("once"); addWordSpan(QStringLiteral("明天"));
    } else if (s.contains(QStringLiteral("今晚"))) {
        out.offsetDays = 0; out.ruleKind = QStringLiteral("once"); addWordSpan(QStringLiteral("今晚"));
    } else if (s.contains(QStringLiteral("今天"))) {
        out.offsetDays = 0; out.ruleKind = QStringLiteral("once"); addWordSpan(QStringLiteral("今天"));
    } else if (s.contains(QStringLiteral("每天"))) {
        out.ruleKind = QStringLiteral("daily"); addWordSpan(QStringLiteral("每天"));
    } else {
        out.ruleKind = QStringLiteral("daily");
    }

    // "每星期三 / 每礼拜五 / 星期天 / 周五" 一律当 weekly（不只认"每周"，评审 P0-3）。
    bool hasWeeklyMarker = s.contains(QStringLiteral("每周")) || s.contains(QStringLiteral("每星期"))
        || s.contains(QStringLiteral("每礼拜"));
    out.weekdays = collectWeekdays(s, spans);
    if (!out.weekdays.isEmpty()) {
        out.ruleKind = QStringLiteral("weekly");
        hasWeeklyMarker = true;
    }
    if (hasWeeklyMarker && out.ruleKind != QStringLiteral("weekly")) {
        out.ruleKind = QStringLiteral("weekly");
        // 前缀也要删掉（collectWeekdays 只在有星期字时登记整段）。
        for (const QString &prefix : { QStringLiteral("每星期"), QStringLiteral("每礼拜"), QStringLiteral("每周") }) {
            const int pos = s.indexOf(prefix);
            if (pos >= 0) { spans.append({ pos, prefix.size() }); break; }
        }
    }
    const bool hasMonthlyMarker = s.contains(QStringLiteral("每月"));
    out.monthDay = collectMonthDay(s, spans);
    // 只要出现"每月"就是 monthly，即使没写几号（那种情况 needsClarify 反问）。
    if (hasMonthlyMarker)
        out.ruleKind = QStringLiteral("monthly");

    // "每周/每月" 但没说清哪天/几号 → 需要反问，不拿今天顶替。
    if (out.ruleKind == QStringLiteral("weekly") && out.weekdays.isEmpty())
        out.needsClarify = true;
    if (out.ruleKind == QStringLiteral("monthly") && out.monthDay == 0)
        out.needsClarify = true;

    // ---- 早中下晚 ----
    // "今晚/明晚"已被上面登记为 once，这里单独把它们当晚上（差 12 小时的问题）。
    int period = -1; // 0 早 1 中 2 下 3 晚
    int periodPos = -1;
    const QStringList morning { QStringLiteral("早上"), QStringLiteral("早晨"), QStringLiteral("上午"), QStringLiteral("清晨") };
    const QStringList noon { QStringLiteral("中午"), QStringLiteral("午饭"), QStringLiteral("午间") };
    const QStringList afternoon { QStringLiteral("下午"), QStringLiteral("午后") };
    const QStringList evening { QStringLiteral("晚上"), QStringLiteral("傍晚"), QStringLiteral("夜里"),
                                QStringLiteral("晚点"), QStringLiteral("今晚"), QStringLiteral("明晚") };
    for (const QString &word : morning) if (s.contains(word)) { period = 0; periodPos = s.indexOf(word); break; }
    if (period < 0) for (const QString &word : noon) if (s.contains(word)) { period = 1; periodPos = s.indexOf(word); break; }
    if (period < 0) for (const QString &word : afternoon) if (s.contains(word)) { period = 2; periodPos = s.indexOf(word); break; }
    if (period < 0) for (const QString &word : evening) if (s.contains(word)) { period = 3; periodPos = s.indexOf(word); break; }
    // 时段词的删除位置（"今晚/明晚"已在天那里登记，避免重复删）。
    if (periodPos >= 0) {
        const QString periodWord = s.mid(periodPos, period == 0 ? 2 : 2);
        bool already = false;
        for (const Span &sp : spans)
            if (sp.start == periodPos) already = true;
        if (!already) spans.append({ periodPos, periodWord.size() });
    }

    // ---- 钟点 ----
    // "8.30"、"8:30" 都当 8 点 30 分；"八点两片"里"两"是剂量不是分钟，
    // 所以分钟必须是紧跟"点/时"的数字，且"两片/两粒"不能被当成 2 分。
    static const QRegularExpression colonRe(QStringLiteral("([0-9]{1,2})[:.]([0-9]{2})(?!片|粒|颗|毫升|ml)"));
    static const QRegularExpression hourRe(
        QStringLiteral("([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})(?:点|时)(半|([0-9]{1,2}|[零一二三四五六七八九十]{1,3})分?)?"));
    QRegularExpressionMatch match = colonRe.match(s);
    if (match.hasMatch()) {
        out.hour = match.captured(1).toInt();
        out.minute = match.captured(2).toInt();
        spans.append({ match.capturedStart(0), match.capturedLength(0) });
    } else {
        match = hourRe.match(s);
        if (match.hasMatch()) {
            out.hour = numberValue(match.captured(1));
            const QString tail = match.captured(2);
            if (tail == QStringLiteral("半")) out.minute = 30;
            else if (!match.captured(3).isEmpty()) out.minute = numberValue(match.captured(3));
            spans.append({ match.capturedStart(0), match.capturedLength(0) });
        } else if (periodPos >= 0) {
            // "早上八" 这类不带"点"的简写。
            static const QRegularExpression bareRe(QStringLiteral("^([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})"));
            const QRegularExpressionMatch bare = bareRe.match(s.mid(periodPos + 2));
            if (bare.hasMatch()) {
                out.hour = numberValue(bare.captured(1));
                spans.append({ periodPos + 2, bare.capturedLength(0) });
            }
        }
    }
    if (out.hour < 0 || out.hour > 23 || out.minute < 0 || out.minute > 59)
        return out;
    if (period == 1 && out.hour < 11) out.hour += 12;
    if ((period == 2 || period == 3) && out.hour < 12) out.hour += 12;
    if (period == 0 && out.hour == 12) out.hour = 0;

    out.found = true;
    // ---- 文案：由最终规则生成，星期/号数都写进去 ----
    QString dayText;
    if (out.ruleKind == QStringLiteral("daily")) {
        dayText = QStringLiteral("每天");
    } else if (out.ruleKind == QStringLiteral("weekly")) {
        if (out.weekdays.isEmpty()) {
            dayText = QStringLiteral("每周");
        } else {
            QStringList names;
            for (int d : out.weekdays) names << weekNames().value(d);
            dayText = QStringLiteral("每周") + names.join(QStringLiteral("、"));
        }
    } else if (out.ruleKind == QStringLiteral("monthly")) {
        dayText = out.monthDay > 0 ? QStringLiteral("每月%1号").arg(out.monthDay)
                                   : QStringLiteral("每月");
    } else { // once
        dayText = out.offsetDays == 0 ? QStringLiteral("今天")
                : out.offsetDays == 1 ? QStringLiteral("明天")
                : out.offsetDays == 2 ? QStringLiteral("后天") : QStringLiteral("大后天");
    }
    const QString periodText = period == 0 ? QStringLiteral("早上")
                             : period == 1 ? QStringLiteral("中午")
                             : period == 2 ? QStringLiteral("下午")
                             : period == 3 ? QStringLiteral("晚上") : QString();
    out.whenText = dayText + periodText
        + QStringLiteral("%1点").arg(out.hour)
        + (out.minute ? QStringLiteral("%1分").arg(out.minute) : QString());
    return out;
}

QString hhmm(int hour, int minute)
{
    return QStringLiteral("%1:%2").arg(hour, 2, 10, QLatin1Char('0'))
                                  .arg(minute, 2, 10, QLatin1Char('0'));
}

} // namespace

bool looksLikeCreate(const QString &text)
{
    const QString s = normalize(text);
    static const QStringList triggers {
        QStringLiteral("提醒我"), QStringLiteral("提醒"), QStringLiteral("叫我"),
        QStringLiteral("帮我设"), QStringLiteral("设个提醒"), QStringLiteral("定个闹钟"),
        QStringLiteral("别忘了"), QStringLiteral("记得")
    };
    for (const QString &word : triggers) {
        if (s.contains(word))
            return true;
    }
    return false;
}

Result parse(const QString &text, const QString &today)
{
    Result out;
    const QString s = normalize(text);
    if (!looksLikeCreate(s))
        return out;

    const TimeHit time = parseTime(s);
    if (!time.found)
        return out;

    // 去掉触发词与时间词，剩下的就是"吃降压药"这类动作 + 药名。
    // 关键（评审 P0-5）：所有删除都按位置登记成 span，从后往前删；
    // 绝不再用 body.remove(word)——它会把句里所有相同的字都删掉。
    QList<Span> spans = time.removeSpans;
    static const QStringList triggers {
        QStringLiteral("提醒我"), QStringLiteral("帮我设"), QStringLiteral("设个提醒"),
        QStringLiteral("定个闹钟"), QStringLiteral("提醒"), QStringLiteral("叫我"),
        QStringLiteral("别忘了"), QStringLiteral("记得")
    };
    // 触发词只删最长的一处（"提醒我"命中后不再重复删"提醒"）。
    for (const QString &word : triggers) {
        const int pos = s.indexOf(word);
        if (pos >= 0) { spans.append({ pos, word.size() }); break; }
    }
    // "的"只删紧跟时间/触发词后的一处，不动药名里的字。
    const int dePos = s.indexOf(QStringLiteral("的"));
    if (dePos >= 0) spans.append({ dePos, 1 });

    QString body = removeSpans(s, spans).trimmed();
    if (body.isEmpty() && !time.needsClarify)
        return out;

    // 剂量："1片 / 两粒 / 半杯 / 1.5片 / 250毫升 / 一片半 / .5片"。
    // 坑位：小数点要保留（1.5≠15）；位数不限（250≠50）；
    // "一片半"的"半"在单位后；".5片"等于 0.5 片；全角句号已在 normalize 归一。
    static const QRegularExpression doseRe(
        QStringLiteral("([0-9]+(?:\\.[0-9]+)?|\\.[0-9]+|[零一二两三四五六七八九十]{1,3})(片|粒|颗|杯|次|毫升|ml)(半)?"));
    QRegularExpressionMatch doseMatch = doseRe.match(body);
    if (doseMatch.hasMatch()) {
        QString num = doseMatch.captured(1);
        if (num.startsWith(QStringLiteral(".")))
            num.prepend(QLatin1Char('0')); // ".5" → "0.5"
        out.dose = num + doseMatch.captured(2) + doseMatch.captured(3); // "一片半"
        body.remove(doseMatch.capturedStart(0), doseMatch.capturedLength(0));
    }
    if (body.contains(QStringLiteral("饭后"))) {
        out.note = QStringLiteral("饭后服用");
        const int pos = body.indexOf(QStringLiteral("饭后"));
        body.remove(pos, 2);
    } else if (body.contains(QStringLiteral("饭前"))) {
        out.note = QStringLiteral("饭前服用");
        const int pos = body.indexOf(QStringLiteral("饭前"));
        body.remove(pos, 2);
    }
    body = body.trimmed();

    out.ok = true;
    out.title = body;
    out.time = hhmm(time.hour, time.minute);
    out.ruleKind = time.ruleKind;
    out.offsetDays = time.offsetDays;
    out.weekdays = time.weekdays;
    out.weekday = time.weekdays.isEmpty() ? 0 : time.weekdays.first();
    out.monthDay = time.monthDay;
    out.whenText = time.whenText;
    out.needsClarify = time.needsClarify;

    // "每周/每月"没说清哪天：反问，不拿今天顶替，也不假装建好了。
    if (out.needsClarify) {
        out.clarifyText = out.ruleKind == QStringLiteral("weekly")
            ? QStringLiteral("您想每周哪一天提醒？请告诉我星期几。")
            : QStringLiteral("您想每月几号提醒？请告诉我日期。");
        out.confirmText = out.clarifyText;
    } else {
        out.confirmText = QStringLiteral("你是说%1提醒你%2%3，对吗？")
                              .arg(out.whenText, out.title,
                                   out.dose.isEmpty() ? QString() : QStringLiteral("，%1").arg(out.dose));
    }
    Q_UNUSED(today)
    return out;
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
