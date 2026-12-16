#include "plan_intent.h"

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

QString normalize(const QString &text)
{
    QString out;
    for (const QChar &ch : text) {
        // 小数点必须保留：否则 "1.5 片" 会被拼成 "15 片"（review 点名的剂量 bug）。
        if (ch.isLetter() || ch.isDigit() || ch == QLatin1Char(':') || ch == QLatin1Char('.'))
            out.append(ch);
    }
    return out;
}

struct TimeHit {
    bool found = false;
    int hour = -1;
    int minute = 0;
    int offsetDays = 0;  // once 相对今天：今天 0 / 明天 1 / 后天 2
    int weekday = 0;     // weekly：1=周一 … 7=周日；0 表示没写，交给调用方兜底
    int monthDay = 0;    // monthly：1..31；0 表示没写，交给调用方兜底
    QString ruleKind = QStringLiteral("daily");
    QString whenText;
    QString matchedText;     // 原句里的时间片段（如"八点"），便于从 title 中剔除
    QString matchedDayText;  // 原句里的星期/号数片段（如"三"/"15号"），同样要剔除
};

// "每周三 / 礼拜五 / 周天" → 1..7（与 QDate::dayOfWeek 一致）。
// 返回 0 表示没写星期几。
int weekdayFrom(const QString &s)
{
    static const QRegularExpression re(
        QStringLiteral("(?:每周|每星期|每礼拜|周|星期|礼拜)([一二三四五六日天1-7])"));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch())
        return 0;
    const QString token = m.captured(1);
    if (token == QStringLiteral("天") || token == QStringLiteral("日") || token == QStringLiteral("7"))
        return 7;
    const int n = numberValue(token);
    return n >= 1 && n <= 7 ? n : 0;
}

// "每月 15 号 / 十五号 / 每月 1 日" → 1..31。返回 0 表示没写。
int monthDayFrom(const QString &s)
{
    if (!s.contains(QStringLiteral("每月")))
        return 0;
    static const QRegularExpression re(QStringLiteral("([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})[号日]"));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch())
        return 0;
    const int n = numberValue(m.captured(1));
    return n >= 1 && n <= 31 ? n : 0;
}

TimeHit parseTime(const QString &s)
{
    TimeHit out;
    // 天：明天 / 后天 / 今天 / 每天 / 每周 / 每月
    if (s.contains(QStringLiteral("明天"))) { out.offsetDays = 1; out.ruleKind = QStringLiteral("once"); }
    else if (s.contains(QStringLiteral("后天"))) { out.offsetDays = 2; out.ruleKind = QStringLiteral("once"); }
    else if (s.contains(QStringLiteral("今天"))) { out.offsetDays = 0; out.ruleKind = QStringLiteral("once"); }
    else if (s.contains(QStringLiteral("每周"))) { out.ruleKind = QStringLiteral("weekly"); }
    else if (s.contains(QStringLiteral("每月"))) { out.ruleKind = QStringLiteral("monthly"); }
    else { out.ruleKind = QStringLiteral("daily"); }

    // review 点名：每周一 / 每月 15 号被当成"今天的星期和日期"。
    // 这里把句子里真正写的星期几 / 几号解析出来，没写的留 0 由 toMap 兜底。
    out.weekday = weekdayFrom(s);
    out.monthDay = monthDayFrom(s);
    // 记下句子里写星期/号数的那一小段，parse() 里直接从 title 剔除，不靠位置猜。
    if (out.weekday > 0) {
        static const QRegularExpression tokenRe(
            QStringLiteral("(?:每周|每星期|每礼拜|周|星期|礼拜)[一二三四五六日天1-7]"));
        const QRegularExpressionMatch m = tokenRe.match(s);
        if (m.hasMatch()) {
            QString token = m.captured(0);
            // "每周三" 里的前缀由 dayWords 处理了，这里只留星期字本身。
            static const QRegularExpression prefixRe(QStringLiteral("^(?:每周|每星期|每礼拜|周|星期|礼拜)"));
            token.remove(prefixRe);
            out.matchedDayText = token;
        }
    }
    if (out.monthDay > 0) {
        static const QRegularExpression tokenRe(
            QStringLiteral("(?:[0-9]{1,2}|[零一二两三四五六七八九十]{1,3})[号日]"));
        const QRegularExpressionMatch m = tokenRe.match(s);
        if (m.hasMatch())
            out.matchedDayText = m.captured(0);
    }

    // 早中下晚：没写就按钟点本身判断。
    int period = -1; // 0 早 1 中 2 下 3 晚
    int periodPos = -1;
    const QStringList morning { QStringLiteral("早上"), QStringLiteral("早晨"), QStringLiteral("上午"), QStringLiteral("清晨") };
    const QStringList noon { QStringLiteral("中午"), QStringLiteral("午饭"), QStringLiteral("午间") };
    const QStringList afternoon { QStringLiteral("下午"), QStringLiteral("午后") };
    const QStringList evening { QStringLiteral("晚上"), QStringLiteral("傍晚"), QStringLiteral("夜里"), QStringLiteral("晚点") };
    for (const QString &word : morning) if (s.contains(word)) { period = 0; periodPos = s.indexOf(word); break; }
    if (period < 0) for (const QString &word : noon) if (s.contains(word)) { period = 1; periodPos = s.indexOf(word); break; }
    if (period < 0) for (const QString &word : afternoon) if (s.contains(word)) { period = 2; periodPos = s.indexOf(word); break; }
    if (period < 0) for (const QString &word : evening) if (s.contains(word)) { period = 3; periodPos = s.indexOf(word); break; }

    static const QRegularExpression colonRe(QStringLiteral("([0-9]{1,2}):([0-9]{2})"));
    static const QRegularExpression hourRe(QStringLiteral("([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})(?:点|时)(半|([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})分?)?"));
    QRegularExpressionMatch match = colonRe.match(s);
    if (match.hasMatch()) {
        out.hour = match.captured(1).toInt();
        out.minute = match.captured(2).toInt();
        out.matchedText = match.captured(0);
    } else {
        match = hourRe.match(s);
        if (match.hasMatch()) {
            out.hour = numberValue(match.captured(1));
            const QString tail = match.captured(2);
            if (tail == QStringLiteral("半")) out.minute = 30;
            else if (!match.captured(3).isEmpty()) out.minute = numberValue(match.captured(3));
            out.matchedText = match.captured(0);
        } else if (periodPos >= 0) {
            // "早上八" 这类不带"点"的简写。
            static const QRegularExpression bareRe(QStringLiteral("^([0-9]{1,2}|[零一二两三四五六七八九十]{1,3})"));
            const QRegularExpressionMatch bare = bareRe.match(s.mid(periodPos + 2));
            if (bare.hasMatch()) {
                out.hour = numberValue(bare.captured(1));
                out.matchedText = bare.captured(0);
            }
        }
    }
    if (out.hour < 0 || out.hour > 23 || out.minute < 0 || out.minute > 59)
        return out;
    if (period == 1 && out.hour < 11) out.hour += 12;
    if ((period == 2 || period == 3) && out.hour < 12) out.hour += 12;
    if (period == 0 && out.hour == 12) out.hour = 0;

    out.found = true;
    const QStringList dayWords { QStringLiteral("每天"), QStringLiteral("明天"), QStringLiteral("后天"),
                                 QStringLiteral("今天"), QStringLiteral("每周"), QStringLiteral("每月") };
    QString dayText = out.ruleKind == QStringLiteral("daily") ? QStringLiteral("每天") : QString();
    for (const QString &word : dayWords) if (s.contains(word)) { dayText = word; break; }
    // 每周 / 每月要把具体星期几、几号写进文案，老人 confirmation 时才看得出差别。
    static const QStringList weekNames { QString(), QStringLiteral("一"), QStringLiteral("二"),
        QStringLiteral("三"), QStringLiteral("四"), QStringLiteral("五"), QStringLiteral("六"),
        QStringLiteral("日") };
    if (out.ruleKind == QStringLiteral("weekly") && out.weekday > 0)
        dayText = QStringLiteral("每周") + weekNames.at(out.weekday);
    if (out.ruleKind == QStringLiteral("monthly") && out.monthDay > 0)
        dayText = QStringLiteral("每月%1号").arg(out.monthDay);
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
    QString body = s;
    static const QStringList triggers {
        QStringLiteral("提醒我"), QStringLiteral("帮我设"), QStringLiteral("设个提醒"),
        QStringLiteral("定个闹钟"), QStringLiteral("提醒"), QStringLiteral("叫我"),
        QStringLiteral("别忘了"), QStringLiteral("记得")
    };
    for (const QString &word : triggers)
        body.remove(word);
    const QStringList dayWords { QStringLiteral("每天"), QStringLiteral("明天"), QStringLiteral("后天"),
                                 QStringLiteral("今天"), QStringLiteral("每周"), QStringLiteral("每月"),
                                 QStringLiteral("早上"), QStringLiteral("早晨"), QStringLiteral("上午"),
                                 QStringLiteral("清晨"), QStringLiteral("中午"), QStringLiteral("午饭"),
                                 QStringLiteral("午间"), QStringLiteral("下午"), QStringLiteral("午后"),
                                 QStringLiteral("晚上"), QStringLiteral("傍晚"),
                                 QStringLiteral("夜里"), QStringLiteral("晚点") };
    for (const QString &word : dayWords)
        body.remove(word);
    // "每周一" / "每月15号" 只去掉了"每周/每月"，剩下的"一""15号"会脏进 title。
    // 用 parseTime 记录的原始片段精确剔除。
    if (!time.matchedDayText.isEmpty())
        body.remove(time.matchedDayText);
    if (!time.matchedText.isEmpty())
        body.remove(time.matchedText);
    body.remove(QStringLiteral("的"));
    body = body.trimmed();
    if (body.isEmpty())
        return out;

    // 剂量："1片 / 两粒 / 半杯 / 1.5片 / 250毫升"；从 title 里摘出来。
    // review 点名两个坑：normalize 曾吃掉小数点 → "1.5" 变 "15"；
    // [0-9]{1,2} 只取两位 → "250毫升" 变 "50毫升"。这里同时支持小数和任意位数。
    static const QRegularExpression doseRe(QStringLiteral("([0-9]+(?:\\.[0-9]+)?|[零一二两三四五六七八九十]{1,3}半?)(片|粒|颗|杯|次|毫升|ml)"));
    QRegularExpressionMatch doseMatch = doseRe.match(body);
    if (doseMatch.hasMatch()) {
        out.dose = doseMatch.captured(1) + doseMatch.captured(2);
        body.remove(doseMatch.capturedStart(0), doseMatch.capturedLength(0));
    }
    if (body.contains(QStringLiteral("饭后"))) { out.note = QStringLiteral("饭后服用"); body.remove(QStringLiteral("饭后")); }
    else if (body.contains(QStringLiteral("饭前"))) { out.note = QStringLiteral("饭前服用"); body.remove(QStringLiteral("饭前")); }
    if (body.isEmpty())
        return out;

    out.ok = true;
    out.title = body;
    out.time = hhmm(time.hour, time.minute);
    out.ruleKind = time.ruleKind;
    out.offsetDays = time.offsetDays;
    out.weekday = time.weekday;
    out.monthDay = time.monthDay;
    // review 建议：确认文案由最终写入的规则生成，保证"说的"和"存的"一致。
    // whenText 现在带上了星期几 / 几号 / 相对天数，和 toMap 里的 rule 取自同一份解析结果。
    out.whenText = time.whenText;
    out.confirmText = QStringLiteral("你是说%1提醒你%2%3，对吗？")
                          .arg(out.whenText, out.title, out.dose.isEmpty() ? QString() : QStringLiteral("，%1").arg(out.dose));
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
        const int weekday = result.weekday > 0 ? result.weekday : effective.dayOfWeek();
        rule.insert(QStringLiteral("weekdays"), QVariantList { weekday });
        rule.insert(QStringLiteral("times"), QVariantList { result.time });
    } else if (result.ruleKind == QStringLiteral("monthly")) {
        rule.insert(QStringLiteral("kind"), QStringLiteral("monthly"));
        const int day = result.monthDay > 0 ? result.monthDay : effective.day();
        rule.insert(QStringLiteral("day"), day);
        rule.insert(QStringLiteral("times"), QVariantList { result.time });
    } else {
        rule.insert(QStringLiteral("kind"), QStringLiteral("daily"));
        rule.insert(QStringLiteral("times"), QVariantList { result.time });
    }
    out.insert(QStringLiteral("rule"), rule);
    return out;
}

} // namespace PlanIntent
