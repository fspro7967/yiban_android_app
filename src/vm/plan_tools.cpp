#include "plan_tools.h"

#include "local_intent.h"
#include "plan_intent.h"

#include <QHash>
#include <QRegularExpression>
#include <QStringList>

#include <algorithm>

namespace PlanTools {
namespace {

// 播报最多念 40 字，名字太长会把"对吗"截掉
constexpr int kMaxTitle = 15;
constexpr int kMaxDose = 8;

const QString kUnclear = QStringLiteral("我没听准，请把时间和事情一起再说一遍。");

QJsonObject text(const char *description)
{
    return { { "type", "string" }, { "description", QString::fromUtf8(description) } };
}

QJsonObject tool(const char *name, const char *description, const QJsonObject &properties,
                 const QJsonArray &required)
{
    return { { "type", "function" },
             { "function", QJsonObject {
                 { "name", name },
                 { "description", QString::fromUtf8(description) },
                 { "parameters", QJsonObject { { "type", "object" },
                                               { "properties", properties },
                                               { "required", required } } } } } };
}

// "9:05" → 545；不是钟点返回 -1
int minutesOf(const QString &time)
{
    static const QRegularExpression re(QStringLiteral("^([01]?\\d|2[0-3]):([0-5]\\d)(?::00)?$"));
    const QRegularExpressionMatch m = re.match(time.trimmed());
    return m.hasMatch() ? m.captured(1).toInt() * 60 + m.captured(2).toInt() : -1;
}

QString hhmm(int minutes)
{
    return QStringLiteral("%1:%2").arg(minutes / 60, 2, 10, QLatin1Char('0'))
                                  .arg(minutes % 60, 2, 10, QLatin1Char('0'));
}

QString clock(int minutes)
{
    return PlanIntent::clockText(minutes / 60, minutes % 60);
}

// 整数；模型有时会把数字写成字符串。不是整数返回 -1。
int integer(const QJsonValue &value)
{
    if (value.isString()) {
        bool ok = false;
        const int n = value.toString().trimmed().toInt(&ok);
        return ok ? n : -1;
    }
    const double d = value.toDouble(-1);
    return d >= 0 && d <= 1000 && d == int(d) ? int(d) : -1;
}

QString dayText(const QVariantMap &rule, const QDate &today)
{
    const QString kind = rule.value(QStringLiteral("kind")).toString();
    if (kind == QStringLiteral("once")) {
        const QDate day = QDateTime::fromString(rule.value(QStringLiteral("at")).toString(), Qt::ISODate).date();
        const qint64 offset = today.daysTo(day);
        return offset >= 0 && offset <= 3
            ? QStringList { QStringLiteral("今天"), QStringLiteral("明天"), QStringLiteral("后天"),
                            QStringLiteral("大后天") }.at(int(offset))
            : (day.year() == today.year() ? QString() : QStringLiteral("%1年").arg(day.year()))
                  + QStringLiteral("%1月%2号").arg(day.month()).arg(day.day());
    }
    if (kind == QStringLiteral("weekly")) {
        const QVariantList days = rule.value(QStringLiteral("weekdays")).toList();
        const auto name = [](const QVariant &day) {
            return QStringLiteral("一二三四五六日").mid(day.toInt() - 1, 1);
        };
        if (days.size() >= 3 && days.last().toInt() - days.first().toInt() == days.size() - 1)
            return QStringLiteral("每周%1到周%2").arg(name(days.first()), name(days.last()));
        QStringList names;
        for (const QVariant &day : days)
            names << name(day);
        return QStringLiteral("每周") + names.join(QStringLiteral("、"));
    }
    if (kind == QStringLiteral("monthly"))
        return QStringLiteral("每月%1号").arg(rule.value(QStringLiteral("day")).toInt());
    if (kind == QStringLiteral("interval"))
        return QStringLiteral("每%1天").arg(rule.value(QStringLiteral("n")).toInt());
    return QStringLiteral("每天");
}

// 这条规则今后几点响。饭前饭后、带偏移的，钟点要另算，这里不管（返回空）。
QList<int> timesOf(const QVariantMap &rule, const QDateTime &now)
{
    const QString kind = rule.value(QStringLiteral("kind")).toString();
    if (kind == QStringLiteral("once")) {
        const QDateTime at = QDateTime::fromString(rule.value(QStringLiteral("at")).toString(), Qt::ISODate);
        // 已经过去的一次性提醒不会再响，不算候选
        return at.isValid() && at > now ? QList<int> { at.time().hour() * 60 + at.time().minute() }
                                        : QList<int> {};
    }
    if (kind == QStringLiteral("meal_offset") || rule.value(QStringLiteral("offset_minutes")).toInt() != 0)
        return {};
    if (kind == QStringLiteral("course")) {
        const QDate start = QDate::fromString(rule.value(QStringLiteral("start")).toString(), Qt::ISODate);
        if (start.isValid() && start.daysTo(now.date()) >= rule.value(QStringLiteral("days")).toInt())
            return {};
    }
    QList<int> out;
    for (const QString &time : rule.value(QStringLiteral("times")).toStringList()) {
        const int minutes = minutesOf(time);
        if (minutes >= 0 && !out.contains(minutes))
            out.append(minutes);
    }
    std::sort(out.begin(), out.end());
    return out;
}

QVariantMap withTimes(QVariantMap rule, const QList<int> &minutes)
{
    if (rule.value(QStringLiteral("kind")).toString() == QStringLiteral("once")) {
        const QDateTime at = QDateTime::fromString(rule.value(QStringLiteral("at")).toString(), Qt::ISODate);
        rule[QStringLiteral("at")] = at.date().toString(Qt::ISODate) + QLatin1Char('T')
            + hhmm(minutes.first()) + QStringLiteral(":00");
        return rule;
    }
    QList<int> sorted = minutes;
    std::sort(sorted.begin(), sorted.end());
    QVariantList times;
    for (int m : std::as_const(sorted))
        times.append(hhmm(m));
    rule[QStringLiteral("times")] = times;
    return rule;
}

// 播报会去掉括号和里面的字，这里只去括号，免得老人听到的和存的不一样
QString spokenTitle(QString title)
{
    static const QRegularExpression brackets(QStringLiteral("[（）()【】\\[\\]]"));
    title = title.remove(brackets).simplified();
    return title.size() > kMaxTitle ? title.left(kMaxTitle - 1) + QStringLiteral("…") : title;
}

QString withoutMarks(QString text)
{
    static const QRegularExpression marks(QStringLiteral("[\\s\\p{P}]+"),
                                          QRegularExpression::UseUnicodePropertiesOption);
    return text.remove(marks);
}

const QRegularExpression &clockRe()
{
    static const QRegularExpression re(QStringLiteral(
        "([0-9]{1,2}|[一二两三四五六七八九十]{1,3})点钟?(?:(半)|([一三])刻"
        "|([0-9]{1,2}|[零一二三四五六七八九十]{1,3})分?)?"));
    return re;
}

// 说的钟点对不对得上 minutes。没说上午下午，"八点"早晚都算。
bool clockFits(const QRegularExpressionMatch &m, int minutes)
{
    const int hour = PlanIntent::numberValue(m.captured(1));
    const int minute = !m.captured(2).isEmpty() ? 30
        : !m.captured(3).isEmpty() ? (m.captured(3) == QStringLiteral("一") ? 15 : 45)
        : !m.captured(4).isEmpty() ? PlanIntent::numberValue(m.captured(4)) : -1;
    return (minutes / 60 == hour || (hour <= 12 && minutes / 60 == (hour + 12) % 24))
        && (minute < 0 || minutes % 60 == minute);
}

QString withClock(QString text) // 去标点之前先认出"7:00"
{
    static const QRegularExpression colon(QStringLiteral("([0-9]{1,2})[:：]([0-9]{2})"));
    return text.replace(colon, QStringLiteral("\\1点\\2分"));
}

struct Period { int from = 0, to = 24; bool given = false; };

// 一段话里只提到一个时段才算数："早晚都要吃"不知道是哪次。
Period periodIn(const QString &text)
{
    static const QRegularExpression re(QStringLiteral(
        "早上|早晨|清早|上午|中午|下午|傍晚|晚上|夜里|早(?=[那的饭])|晚(?=[那的饭])"));
    Period out;
    for (auto it = re.globalMatch(text); it.hasNext(); ) {
        QString word = it.next().captured();
        if (word == QStringLiteral("清早"))
            word = QStringLiteral("早上");
        else if (word == QStringLiteral("夜里"))
            word = QStringLiteral("晚上");
        const LocalIntent::Result said = LocalIntent::parseTopic(word); // 和"早上的药吃过了"同一套范围
        if (out.given && (out.from != said.hourFrom || out.to != said.hourTo))
            return {};
        out = { said.hourFrom, said.hourTo, true };
    }
    return out;
}

// 只留下说的是哪件事："早上吃的药"→"药"，"八点的闹钟"→空，"吃降压药的提醒"→"降压药"
QString core(const QString &text)
{
    static const QRegularExpression when(QStringLiteral(
        "每天|每日|天天|今天|明天|后天|每?(?:周|星期|礼拜)[一二三四五六日天]|每月|[0-9一二三四五六七八九十]+[号日]"
        "|早上|早晨|清早|上午|中午|下午|傍晚|晚上|夜里"));
    static const QRegularExpression tail(QStringLiteral(
        "(?:的|提醒|闹钟|时间|那?一?[条个次顿]|那[条个次顿]?|这[条个次顿]?)+$"));
    static const QRegularExpression head(QStringLiteral(
        "^(?:就|是|要|改|删|把|的|那一?[条个次顿]?|这一?[条个次顿]?|提醒我?|叫我)+"));
    static const QRegularExpression verb(QStringLiteral("^(?:吃|喝|服用?|量|测)的?(?=.{2})"));
    static const QRegularExpression medicine(QStringLiteral("^(?:吃|喝|服|服用|用)?的?药$"));
    QString s = withoutMarks(withClock(text));
    s.remove(clockRe());
    s.remove(when);
    s.remove(tail);
    s.remove(head);
    if (s.contains(medicine))
        return QStringLiteral("药");
    s.remove(verb);
    // 老人常说的"血压药"就是降压药，不是"量血压"
    static const QRegularExpression pressure(QStringLiteral("^(?:高|治)?血压的?药$"));
    static const QRegularExpression sugar(QStringLiteral("^(?:高|治)?血糖的?药$"));
    if (s.contains(pressure))
        return QStringLiteral("降压药");
    if (s.contains(sugar))
        return QStringLiteral("降糖药");
    return s;
}

bool matchesName(const QString &wanted, const QVariantMap &plan)
{
    const QString title = core(plan.value(QStringLiteral("title")).toString());
    LocalIntent::Result said;    // "药"能对上"降压药""阿司匹林两片"，和说"药吃过了"同一套规则
    said.topic = wanted;
    if (wanted == title || LocalIntent::matches(said, plan))
        return true;
    if (wanted.endsWith(QChar(u'药'))) {     // 说的是药，不能对上"量血压"这类不是药的
        said.topic = QStringLiteral("药");
        if (!LocalIntent::matches(said, plan))
            return false;
    }
    return title.size() >= 2 && wanted.contains(title);
}

// ---------------------------------------------------------------- 剂量

struct Dose { double amount; QString unit; };

double amountOf(const QString &number)
{
    bool ok = false;
    const double value = number.toDouble(&ok);
    if (ok)
        return value;
    const qsizetype bai = number.indexOf(QChar(u'百'));
    if (bai <= 0)
        return PlanIntent::numberValue(number);
    const QString rest = number.mid(bai + 1);    // 五百 / 二百五 / 一百二十 / 一百零五
    const int tail = rest.isEmpty() ? 0 : PlanIntent::numberValue(rest);
    return PlanIntent::numberValue(number.left(bai)) * 100 + (rest.size() == 1 && rest != QStringLiteral("十") ? tail * 10 : tail);
}

// 一句话里提到的剂量，换算成数："一片半""一点五片""1.5片"都是 1.5 片。
QList<Dose> dosesIn(const QString &text)
{
#define DOSE_UNIT_ "(毫升|毫克|微克|单位|片|粒|颗|丸|杯|袋|包|勺|滴|支|瓶|碗|口|喷|贴|格|克|ml|mg|ug|μg|g)"
#define DOSE_CN_ "[零一二两三四五六七八九十百]+"
    static const QRegularExpression re(QStringLiteral(
        "(?:(?<den>" DOSE_CN_ ")分之(?<num>" DOSE_CN_ ")|(?<a>[0-9]+)/(?<b>[0-9]+)"
        "|(?<!上)(?<!下)(?<!午)(?<!晚)(?<!早)(?<!晨)(?<!里)(?<![0-9十])(?<whole>[零一二两三123])点(?<frac>[0-9零一二三四五六七八九])"
        "|(?<half>半)|(?<n>[0-9]+(?:\\.[0-9]+)?|" DOSE_CN_ "))" DOSE_UNIT_ "(?<more>半)?"),
        QRegularExpression::CaseInsensitiveOption);
    static const QHash<QString, QString> same {
        { QStringLiteral("ml"), QStringLiteral("毫升") }, { QStringLiteral("mg"), QStringLiteral("毫克") },
        { QStringLiteral("ug"), QStringLiteral("微克") }, { QStringLiteral("μg"), QStringLiteral("微克") },
        { QStringLiteral("g"), QStringLiteral("克") }, { QStringLiteral("颗"), QStringLiteral("粒") },
    };
    QList<Dose> out;
    QString s = text;
    s.remove(QLatin1Char(' '));
    for (auto it = re.globalMatch(s); it.hasNext(); ) {
        const QRegularExpressionMatch m = it.next();
        double amount = 0.5;
        if (m.hasCaptured(u"den"))
            amount = amountOf(m.captured(u"num")) / qMax(1.0, amountOf(m.captured(u"den")));
        else if (m.hasCaptured(u"a"))
            amount = amountOf(m.captured(u"a")) / qMax(1.0, amountOf(m.captured(u"b")));
        else if (m.hasCaptured(u"whole"))
            amount = amountOf(m.captured(u"whole")) + amountOf(m.captured(u"frac")) / 10;
        else if (m.hasCaptured(u"n"))
            amount = amountOf(m.captured(u"n"));
        if (m.hasCaptured(u"more"))
            amount += 0.5;
        const QString unit = m.captured(m.lastCapturedIndex() - (m.hasCaptured(u"more") ? 1 : 0)).toLower();
        out.append({ amount, same.value(unit, unit) });
    }
    return out;
}

// text 里的每个剂量，老人都说过。
bool dosesSaid(const QString &text, const QString &said)
{
    static const QRegularExpression one(QStringLiteral("([吃喝服用])([片粒颗丸杯袋包勺支瓶碗])"));
    const QList<Dose> spoken = dosesIn(QString(said).replace(one, QStringLiteral("\\1一\\2"))); // "喝杯水"
    for (const Dose &dose : dosesIn(text)) {
        if (std::none_of(spoken.begin(), spoken.end(), [&](const Dose &d) {
                return d.unit == dose.unit && qAbs(d.amount - dose.amount) < 0.001; }))
            return false;
    }
    return true;
}

Outcome say(const QString &message, bool ask)
{
    Outcome out;
    out.message = message;
    out.ask = ask;
    return out;
}

Outcome create(const QJsonObject &args, const QString &said, const QDateTime &now)
{
    static const QRegularExpression inBrackets(QStringLiteral("[（(【\\[][^）)】\\]]*[）)】\\]]?"));
    // 播报不念括号里的字，所以也不存：听到的就是存的
    const QString title = args.value("title").toString().remove(inBrackets).simplified();
    const QString dose = args.value("dose").toString().simplified();
    const int minutes = minutesOf(args.value("time").toString());
    if (title.isEmpty() || minutes < 0)
        return say(kUnclear, true);
    if (title.size() > kMaxTitle)
        return say(QStringLiteral("这件事名字太长了，请说短一点，连时间再说一遍。"), true);
    // 剂量不能是模型自己加的：老人没说过这个数就不设
    if (dose.size() > kMaxDose || !dosesSaid(dose, said) || !dosesSaid(title, said)
            || (dosesIn(dose).isEmpty() && !said.contains(dose)))
        return say(QStringLiteral("吃多少我没听准，请连时间和药名一起再说一遍。"), true);

    QVariantMap rule;
    const QString repeat = args.value("repeat").toString();
    rule[QStringLiteral("kind")] = repeat;
    if (repeat == QStringLiteral("once")) {
        const QDate day = QDate::fromString(args.value("date").toString().trimmed(), Qt::ISODate);
        if (!day.isValid() || day > now.date().addYears(1))
            return say(kUnclear, true);
        if (QDateTime(day, QTime(minutes / 60, minutes % 60)) <= now)
            return say(QStringLiteral("这个时间已经过了，请连时间和事情一起再说一遍。"), true);
        rule[QStringLiteral("at")] = day.toString(Qt::ISODate) + QLatin1Char('T') + hhmm(minutes)
            + QStringLiteral(":00");
    } else if (repeat == QStringLiteral("weekly")) {
        QList<int> days;
        for (const QJsonValue &value : args.value("weekdays").toArray()) {
            const int day = integer(value);
            if (day < 1 || day > 7)
                return say(kUnclear, true);
            if (!days.contains(day))
                days.append(day);
        }
        if (days.isEmpty())
            return say(kUnclear, true);
        std::sort(days.begin(), days.end());
        QVariantList list;
        for (int day : std::as_const(days))
            list.append(day);
        rule[QStringLiteral("weekdays")] = list;
    } else if (repeat == QStringLiteral("monthly")) {
        const int day = integer(args.value("month_day"));
        if (day < 1 || day > 31)
            return say(kUnclear, true);
        rule[QStringLiteral("day")] = day;
    } else if (repeat != QStringLiteral("daily")) {
        return say(kUnclear, true);
    }
    if (repeat != QStringLiteral("once"))
        rule[QStringLiteral("times")] = QVariantList { hhmm(minutes) };

    const QString when = dayText(rule, now.date()) + clock(minutes);
    QVariantMap proposal {
        { QStringLiteral("action"), QStringLiteral("create_plan") },
        { QStringLiteral("title"), title },
        { QStringLiteral("dose"), dose },
        { QStringLiteral("rule"), rule },
        { QStringLiteral("whenText"), when },
        { QStringLiteral("confirmText"), QStringLiteral("%1提醒您%2%3，对吗？")
              .arg(when, title, dose.isEmpty() ? QString() : QStringLiteral("，") + dose) },
        { QStringLiteral("doneText"), QStringLiteral("已设好：%1%2").arg(when, title) },
    };
    Outcome out;
    out.proposals.append(proposal);
    return out;
}

Outcome change(bool remove, const QJsonObject &args, const QVariantList &plans, const QString &question,
               const QDateTime &now)
{
    const QString keyword = args.value("keyword").toString().simplified();
    const QString wanted = core(keyword);        // 空 = 没说名字，只说了"八点的闹钟"
    const int newTime = minutesOf(args.value("new_time").toString());
    const QString oldText = args.value(remove ? "time" : "old_time").toString().trimmed();
    int oldTime = minutesOf(oldText);
    if ((!remove && newTime < 0) || (!oldText.isEmpty() && oldTime < 0))
        return say(QStringLiteral("我没听准是哪条提醒，请说清名字和时间。"), true);

    // 只说了"晚上的"：模型没有钟点可填，自己从原话里认。改时间时，"改到"后面说的是新时间。
    static const QRegularExpression change(QStringLiteral("改|调|换|挪|推迟|提前"));
    Period period = periodIn(keyword);
    const QString about = remove ? question : question.left(qMax<qsizetype>(0, question.indexOf(change)));
    if (!period.given)
        period = periodIn(about);
    // "八点的降压药"：模型可能没单独填钟点。丢掉它的话，删一次会变成整条都删。
    QRegularExpressionMatch spoken;
    if (oldTime < 0) {
        spoken = clockRe().match(withClock(keyword));
        if (!spoken.hasMatch()) {
            auto it = clockRe().globalMatch(withClock(about));
            if (it.hasNext())
                spoken = it.next();
            if (it.hasNext())
                spoken = QRegularExpressionMatch();  // 说了两个钟点，不知道是哪个
        }
    }

    if (keyword.isEmpty() && oldTime < 0 && !period.given && !spoken.hasMatch())   // 什么都没说，不能随便挑一条
        return say(QStringLiteral("我没听准是哪条提醒，请说清名字和时间。"), true);

    QVariantList named;
    for (const QVariant &entry : plans) {
        if (wanted.isEmpty() || matchesName(wanted, entry.toMap()))
            named.append(entry);
    }
    if (oldTime >= 0) {
        // 老人说"八点的"没说早晚，模型猜成了早上：早上没有、晚上有，就是晚上那次
        const auto exists = [&](int at) {
            return std::any_of(named.begin(), named.end(), [&](const QVariant &entry) {
                return timesOf(entry.toMap().value(QStringLiteral("rule")).toMap(), now).contains(at); });
        };
        if (!exists(oldTime) && !period.given && oldTime < 12 * 60 && exists(oldTime + 12 * 60))
            oldTime += 12 * 60;
    }
    const bool chosen = oldTime >= 0 || period.given || spoken.hasMatch();   // 说了是哪一次
    const auto fits = [&](int at) {
        if (oldTime >= 0)
            return at == oldTime;
        return (!spoken.hasMatch() || clockFits(spoken, at))
            && (!period.given || (at / 60 >= period.from && at / 60 < period.to));
    };

    Outcome out;
    bool special = false, same = false, taken = false, past = false, midnight = false;
    for (const QVariant &entry : std::as_const(named)) {
        const QVariantMap plan = entry.toMap();
        const QVariantMap rule = plan.value(QStringLiteral("rule")).toMap();
        const QString title = plan.value(QStringLiteral("title")).toString().simplified();
        const QString shown = spokenTitle(title);
        const QString day = dayText(rule, now.date());
        const QList<int> times = timesOf(rule, now);
        const bool once = rule.value(QStringLiteral("kind")).toString() == QStringLiteral("once");
        if (times.isEmpty()) {
            special = special || !once;
            continue;
        }
        const QVariantMap base {
            { QStringLiteral("planId"), plan.value(QStringLiteral("planId")) },
            { QStringLiteral("title"), title },
            { QStringLiteral("dose"), plan.value(QStringLiteral("dose")) },
            { QStringLiteral("oldRule"), rule },
        };

        // 没说哪一次，或者一共就这一次，才是整条删掉
        const bool all = std::all_of(times.begin(), times.end(), fits);
        if (remove && (!chosen || (times.size() == 1 && all))) {
            QStringList clocks;
            for (int m : times)
                clocks << clock(m);
            QVariantMap proposal = base;
            proposal[QStringLiteral("action")] = QStringLiteral("delete_plan");
            proposal[QStringLiteral("asksDelete")] = true;
            proposal[QStringLiteral("minutes")] = times.first();
            proposal[QStringLiteral("label")] = day + clocks.join(QStringLiteral("和"));
            proposal[QStringLiteral("confirmText")] = QStringLiteral("要删掉%1%2的提醒，对吗？")
                .arg(day + clocks.join(QStringLiteral("和")), shown);
            proposal[QStringLiteral("doneText")] = QStringLiteral("删掉了，以后不提醒%1了").arg(shown);
            out.proposals.append(proposal);
            continue;
        }

        for (int old : times) {
            if (!fits(old))
                continue;
            QList<int> next = times;
            next.removeOne(old);
            QVariantMap proposal = base;
            proposal[QStringLiteral("action")] = QStringLiteral("update_plan");
            proposal[QStringLiteral("minutes")] = old;
            proposal[QStringLiteral("label")] = day + clock(old);
            if (remove) {        // 一天几次里只去掉这一次
                proposal[QStringLiteral("asksDelete")] = true;
                proposal[QStringLiteral("confirmText")] =
                    QStringLiteral("只删掉%1的%2，别的照旧，对吗？").arg(day + clock(old), shown);
                proposal[QStringLiteral("doneText")] =
                    QStringLiteral("删掉了，%1不提醒%2了").arg(clock(old), shown);
            } else {
                if (old == newTime) {
                    same = true;
                    continue;
                }
                if (next.contains(newTime)) {
                    taken = true;
                    continue;
                }
                next.append(newTime);
                if (once && newTime < 5 * 60 && old >= 5 * 60) {
                    midnight = true;     // "明晚十点改到十二点"：存哪天的零点说不清
                    continue;
                }
                if (once && QDateTime(QDateTime::fromString(rule.value(QStringLiteral("at")).toString(),
                                                            Qt::ISODate).date(),
                                      QTime(newTime / 60, newTime % 60)) <= now) {
                    past = true;
                    continue;
                }
                proposal[QStringLiteral("newMinutes")] = newTime;
                proposal[QStringLiteral("confirmText")] = QStringLiteral("%1的%2，改到%3，对吗？")
                    .arg(day + clock(old), shown, clock(newTime));
                proposal[QStringLiteral("doneText")] =
                    QStringLiteral("改好了：%1%2").arg(day + clock(newTime), shown);
            }
            proposal[QStringLiteral("rule")] = withTimes(rule, next);
            out.proposals.append(proposal);
        }
    }
    if (!out.proposals.isEmpty())
        return out;
    if (same)
        return say(QStringLiteral("本来就是%1，不用改。").arg(clock(newTime)), false);
    if (taken)
        return say(QStringLiteral("%1已经有一次了，没有改动。").arg(clock(newTime)), false);
    if (past)
        return say(QStringLiteral("这个时间已经过了，没有改动。"), false);
    if (midnight)
        return say(QStringLiteral("半夜的时间我怕弄错日子，请到提醒页里改。"), false);
    if (special)
        return say(QStringLiteral("这条提醒我改不了，请到提醒页里改。"), false);
    if (oldTime >= 0 && (wanted.isEmpty() || !named.isEmpty()))
        return say(QStringLiteral("没有%1的这条提醒，没有改动。").arg(clock(oldTime)), false);
    if (wanted.isEmpty() || (!named.isEmpty() && chosen))
        return say(QStringLiteral("我没找到您说的那条提醒，没有改动。"), false);
    return say(QStringLiteral("提醒里没找到%1，没有改动。").arg(wanted.left(kMaxTitle)), false);
}

} // namespace

QJsonArray definitions()
{
    const QJsonObject keyword = text("提醒的名字，照老人说的写，例如 降压药。只说了几点、没说名字就不填");
    return {
        tool("create_plan", "老人明确要求新建一条提醒，并且说了做什么和几点时使用。没说全就先问，不要猜。",
             { { "title", text("做什么，15 个字以内，例如 吃降压药") },
               { "dose", text("老人说的剂量，例如 一片。没说就不要填") },
               { "time", text("24 小时制 HH:MM，例如 08:00") },
               { "repeat", QJsonObject { { "type", "string" },
                                         { "enum", QJsonArray { "once", "daily", "weekly", "monthly" } },
                                         { "description", QStringLiteral("只提醒一次 / 每天 / 每周 / 每月") } } },
               { "date", text("repeat 是 once 时必填，YYYY-MM-DD，按【现在】推算") },
               { "weekdays", QJsonObject { { "type", "array" },
                                           { "items", QJsonObject { { "type", "integer" } } },
                                           { "description", QStringLiteral("repeat 是 weekly 时必填，1 是周一，7 是周日") } } },
               { "month_day", QJsonObject { { "type", "integer" },
                                            { "description", QStringLiteral("repeat 是 monthly 时必填，1 到 31") } } } },
             { "title", "time", "repeat" }),
        tool("update_plan_time", "老人要把已有的一条提醒改到别的钟点时使用。只能改几点，不能改日期和重复方式。",
             { { "keyword", keyword },
               { "new_time", text("改到几点，24 小时制 HH:MM") },
               { "old_time", text("老人说了原来是几点才填，24 小时制 HH:MM") } },
             { "new_time" }),
        tool("delete_plan", "老人明确说以后都不要某条提醒了时使用。只是今天不做、或者说已经做完了，都不要用。",
             { { "keyword", keyword },
               { "time", text("老人说了是几点那次才填，24 小时制 HH:MM") } },
             QJsonArray()),
    };
}

Outcome check(const QJsonArray &calls, const QVariantList &plans, const QString &question,
              const QString &said, const QDateTime &now)
{
    if (calls.size() > 1)
        return say(QStringLiteral("我一次只能办一件，请先说一件。"), true);
    const QJsonObject call = calls.first().toObject();
    const QString name = call.value("name").toString();
    const QJsonObject args = call.value("arguments").toObject();
    if (name == QStringLiteral("create_plan"))
        return create(args, said, now);
    if (name == QStringLiteral("update_plan_time"))
        return change(false, args, plans, question, now);
    if (name == QStringLiteral("delete_plan"))
        return change(true, args, plans, question, now);
    return say(QStringLiteral("这件事我还不会办，没有改动。"), false);
}

QString whichOne(const QList<QVariantMap> &proposals)
{
    if (proposals.size() > 3)
        return QStringLiteral("有%1条都像，请说清是几点的哪一条？").arg(proposals.size());
    const QString title = proposals.first().value(QStringLiteral("title")).toString();
    const bool sameTitle = std::all_of(proposals.begin(), proposals.end(), [&](const QVariantMap &p) {
        return p.value(QStringLiteral("title")).toString() == title;
    });
    QStringList names;
    for (const QVariantMap &p : proposals)
        names << p.value(QStringLiteral("label")).toString()
                     + (sameTitle ? QStringLiteral("的")
                                  : spokenTitle(p.value(QStringLiteral("title")).toString()));
    return QStringLiteral("您说的是%1？").arg(names.join(QStringLiteral("，还是")));
}

QList<QVariantMap> narrow(const QList<QVariantMap> &proposals, const QString &answer)
{
    // "我说的是早上的""第一个吧""早上那个不要了"：两头的话不影响是哪一条
    static const QRegularExpression tone(QStringLiteral("[啊呀呢吧嘛哦]+$"));
    static const QRegularExpression lead(QStringLiteral("^(?:嗯|哦|那|就|我?(?:说|要|指)的?是|是|把)+"));
    static const QRegularExpression trail(QStringLiteral("(?:删掉|删了|删除|去掉|不要了|改了?|[吃喝]的?)+$"));
    QString s = withoutMarks(withClock(answer));
    s.remove(tone);
    s.remove(lead);
    static const QRegularExpression ordinal(QStringLiteral("^第([一二两三1-3])[个条次]?$"));
    const QRegularExpressionMatch nth = ordinal.match(QString(s).remove(trail));
    if (nth.hasMatch()) {        // 按刚才念出来的顺序
        const int n = PlanIntent::numberValue(nth.captured(1));
        return n <= proposals.size() ? QList<QVariantMap> { proposals.at(n - 1) } : QList<QVariantMap> {};
    }
    static const QRegularExpression weekday(QStringLiteral("(?:周|星期|礼拜)([一二三四五六日天])"));
    const QRegularExpressionMatch at = clockRe().match(s);
    const QRegularExpressionMatch day = weekday.match(s);
    const Period period = periodIn(s);
    const QString topic = core(QString(s).remove(trail)).remove(trail); // "早上吃的那个""把早上的改了"
    if (!at.hasMatch() && !day.hasMatch() && !period.given && topic.isEmpty())
        return {};

    QList<QVariantMap> hits;
    for (const QVariantMap &p : proposals) {
        const int minutes = p.value(QStringLiteral("minutes")).toInt();
        if (at.hasMatch() && !clockFits(at, minutes))
            continue;
        if (period.given && (minutes / 60 < period.from || minutes / 60 >= period.to))
            continue;
        if (day.hasMatch()) {
            const int wanted = int(QStringLiteral("一二三四五六日").indexOf(day.captured(1))) + 1;
            const QVariantList days = p.value(QStringLiteral("oldRule")).toMap()
                                          .value(QStringLiteral("weekdays")).toList();
            if (std::none_of(days.begin(), days.end(), [&](const QVariant &d) {
                    return d.toInt() == (wanted > 0 ? wanted : 7); }))   // "周天"就是周日
                continue;
        }
        if (!topic.isEmpty() && !matchesName(topic, p))
            continue;
        hits.append(p);
    }
    return hits;
}

bool sameClock(const QString &spoken, int minutes)
{
    const QString s = withoutMarks(withClock(spoken));
    const QRegularExpressionMatch m = clockRe().match(s);
    const Period period = periodIn(s);
    return m.hasMatch() && clockFits(m, minutes)
        && (!m.captured(2).isEmpty() || !m.captured(3).isEmpty() || !m.captured(4).isEmpty() || minutes % 60 == 0)
        && (!period.given || (minutes / 60 >= period.from && minutes / 60 < period.to))
        && core(s).isEmpty();
}

bool stillCurrent(const QVariantMap &proposal, const QVariantList &plans)
{
    for (const QVariant &entry : plans) {
        const QVariantMap plan = entry.toMap();
        if (plan.value(QStringLiteral("planId")) == proposal.value(QStringLiteral("planId"))) {
            return plan.value(QStringLiteral("rule")).toMap() == proposal.value(QStringLiteral("oldRule")).toMap()
                && plan.value(QStringLiteral("title")).toString().simplified()
                       == proposal.value(QStringLiteral("title")).toString()
                && plan.value(QStringLiteral("dose")) == proposal.value(QStringLiteral("dose"));
        }
    }
    return false;
}

} // namespace PlanTools
