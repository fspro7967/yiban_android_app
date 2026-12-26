#include "local_intent.h"

#include "plan_intent.h"

#include <QDateTime>
#include <QRegularExpression>

namespace LocalIntent {
namespace {

#define NUM_ "(?:[0-9]{1,3}|[一二两三四五六七八九十]{1,3})"
#define SELF_ "(?:我|咱们?)?"
#define PAST_ "(?:刚才|刚刚|刚|已经|今天|都|又)*"
// 时长：捕获 1=分钟，2=半小时，3=几小时，4=几小时"半"
#define DURATION_ "(?:(" NUM_ ")分钟?|(半)个?(?:小时|钟头)|(" NUM_ ")个?(?:小时|钟头)(半)?)"
#define RE_(pattern) \
    ([]() -> const QRegularExpression & { \
        static const QRegularExpression re(QStringLiteral(pattern)); \
        return re; \
    }())

// 去标点空白、句首招呼和句末语气词。"吗""没"要留着：那是问句，不能当成说完了。
QString clean(const QString &text)
{
    QString s;
    for (const QChar ch : text) {
        if (ch.isLetterOrNumber())
            s.append(ch);
    }
    s.remove(RE_("^(?:嗯|呃|额|那个|颐伴|小伴|你好)+"));
    s.remove(RE_("[啊呀呢吧嘛哦噢呗]+$"));
    s.replace(RE_("啦$"), QStringLiteral("了")); // "吃过啦"
    return s;
}

int minutesOf(const QRegularExpressionMatch &m)
{
    if (!m.captured(1).isEmpty())
        return PlanIntent::numberValue(m.captured(1));
    if (!m.captured(2).isEmpty())
        return 30;
    const int hours = PlanIntent::numberValue(m.captured(3));
    return hours <= 0 ? -1 : hours * 60 + (m.captured(4).isEmpty() ? 0 : 30);
}

bool isTodayQuery(const QString &s)
{
    // 我今天还要干啥 / 今天还有什么事 / 接下来要做什么 / 我还有啥没做
    static const QRegularExpression ask(QStringLiteral(
        "^" SELF_ "(?:(?:今天|今儿个?|今日|待会儿?|等会儿?|接下来)" SELF_ "(?:还|都)?|还)"
        "(?:(?:要|得|该|需要)(?:干|做|办|忙|吃)|(?:有|剩下?)(?:要做|要干|没做|没干)?的?|干|做)"
        "(?:点|些)?(?:什么|啥|哪些|几件)"
        "(?:事情?|事儿|活儿?|安排|提醒|药|要做的?|要干的?|没做的?|没干的?|没完成的?|要吃的?|没吃的?)*吗?$"));
    // 今天的安排 / 说说今天有哪些提醒 / 看看今天的安排是什么
    static const QRegularExpression list(QStringLiteral(
        "^" SELF_ "(?:想)?(?:看看|看一下|说说|说一下|念念|念一下|讲讲|告诉我|查查|查一下)?"
        "今天的?(?:有(?:什么|啥|哪些))?(?:安排|提醒|任务)(?:是什么|是啥|有哪些|有什么|有啥)?吗?$"));
    // 今天的药吃完了吗 / 今天还有药没吃吗 / 事都做完了吗
    static const QRegularExpression check(QStringLiteral(
        "^" SELF_ "今天" SELF_ "的?(?:药|事情?|事儿)" SELF_ "(?:是不是)?都?(?:吃|做|办)(?:完|过)?(?:了吗|了没有?|没有?)$"
        "|^" SELF_ "今天" SELF_ "还有(?:什么|啥)?(?:药|事情?|事儿)?没(?:吃|做|完成|干)的?(?:吗|没有?)?$"));
    return s.contains(ask) || s.contains(list) || s.contains(check);
}

bool parseWater(const QString &s, Result &out)
{
    if (s.contains(RE_("^水" SELF_ PAST_ "喝(?:过|完|好)?了$"))) {
        out.kind = Kind::Water;
        return true;
    }
    static const QRegularExpression re(QStringLiteral(
        "^" SELF_ "(" PAST_ ")喝(?:过|完|好)?了?(?:(" NUM_ ")[杯碗]|[杯碗]|一?[瓶口]|一?点儿?)?"
        "[温热凉白开]*水了?$"));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch() || !s.contains(RE_("[了过完刚]"))) // "我喝水"还没喝
        return false;
    if (!m.captured(2).isEmpty())
        out.amount = PlanIntent::numberValue(m.captured(2));
    // "今天喝了三杯水"说的多半是总数，再加三杯就记多了。
    if (out.amount < 1 || out.amount > 5
            || (out.amount > 1 && m.captured(1).contains(RE_("今天|已经|都"))))
        return false;
    out.kind = Kind::Water;
    return true;
}

bool parseSleep(const QString &s, Result &out)
{
    if (s.contains(RE_("^" SELF_ "(?:现在|这就|先|该|要|去|准备|打算|想)*(?:睡觉|睡)去?了$")))
        out.kind = Kind::SleepStart;
    else if (s.contains(RE_("^" SELF_ "(?:刚才|刚刚|刚|已经|现在)*(?:睡醒|睡好|起床|醒来?)了$")))
        out.kind = Kind::SleepEnd;
    return out.kind != Kind::None;
}

bool parseActivity(const QString &s, Result &out)
{
    static const QRegularExpression walk(QStringLiteral(
        "^" SELF_ PAST_ "(?:出去|下楼|去公园|去楼下|去)?"
        "(?:[散遛](?:了|完)?(?:一?会儿?|一?圈|个|" DURATION_ "的?)?(?:步|弯儿?)|溜达)"
        "(?:完|过)?了?(?:一?会儿?|一?圈|(?<tail>" NUM_ "分钟?|半个?(?:小时|钟头)|" NUM_ "个?(?:小时|钟头)半?))?"
        "(?:回来)?了?$"));
    static const QRegularExpression chore(QStringLiteral(
        "^" SELF_ PAST_ "(?:做|干|弄|收拾|扫|拖|洗|擦|晾|整理|叠)(?:了|完了?|好了?)(?:点儿?|一?会儿?)?"
        "(?:家务活?|地|碗|衣服|屋子|房间|桌子|被子|床)了?$"
        "|^" SELF_ PAST_ "把?(?:家务活?|地|碗|衣服|屋子|房间|桌子|被子|床)" SELF_ PAST_
        "(?:做|干|弄|收拾|扫|拖|洗|擦|晾|整理|叠)(?:完|好)?了$"));

    if (s.contains(chore)) {
        out.kind = Kind::Activity;
        out.activity = QStringLiteral("家务");
        out.amount = 10; // 与记录页按钮的默认值一致
        return true;
    }
    if (!walk.match(s).hasMatch() || !s.contains(RE_("[了完过刚]|回来")))
        return false;
    const QRegularExpressionMatch duration = RE_(DURATION_).match(s);
    // "我去散步了"是正要出门，不是走完了。
    if (s.contains(QChar(u'去')) && !duration.hasMatch()
            && !s.contains(RE_("刚|完|过|回来|[散遛]了")))
        return false;
    out.amount = duration.hasMatch() ? minutesOf(duration) : 15;
    if (out.amount < 1 || out.amount > 300)
        return false;
    out.kind = Kind::Activity;
    out.activity = QStringLiteral("散步");
    return true;
}

// "早上的降压药" → 钟点范围 + "降压药"；"两片降压药" → "降压药"。
void setTopic(QString topic, Result &out)
{
    const QRegularExpressionMatch period =
        RE_("^(?:今天)?(早上|早晨|上午|早|中午|午|下午|傍晚|晚上|晚)(?:的|那[顿次])?").match(topic);
    if (period.hasMatch()) {
        const QChar p = period.captured(1).at(0);
        if (p == QChar(u'早') || p == QChar(u'上')) {
            out.hourFrom = 4;
            out.hourTo = 12;
        } else if (p == QChar(u'中') || p == QChar(u'午')) {
            out.hourFrom = 11;
            out.hourTo = 15;
        } else if (p == QChar(u'下')) {
            out.hourFrom = 12;
            out.hourTo = 19;
        } else {
            out.hourFrom = 17;
        }
        topic.remove(0, period.capturedLength());
    }
    topic.remove(RE_("^(?:的|那个|这个)+"));
    topic.remove(RE_("^(?:" NUM_ "|半)(?:片|粒|颗|丸|袋|包|支|勺|次|遍)"));
    out.topic = topic;
}

bool parseDone(const QString &s, Result &out)
{
    static const QRegularExpression re(QStringLiteral(
        "^" SELF_ PAST_ "把?(.{1,12}?)??" SELF_ PAST_
        "(?:完成|吃|喝|服用?|量|测|做|打|抹|贴|滴)(?:过|完|好)?了?(.{1,10}?)?了?$"));
    const QRegularExpressionMatch m = re.match(s);
    if (!m.hasMatch() || !s.contains(RE_("[了过完]")))
        return false;
    const QString before = m.captured(1), after = m.captured(2);
    // 前后都有内容："女儿吃过药了"说的是别人，"药吃了一半"没吃完。
    if (!before.isEmpty() && !after.isEmpty()
            && !RE_("^(?:今天)?(?:早上|早晨|上午|中午|下午|傍晚|晚上)的?$").match(before).hasMatch())
        return false;
    // "老伴把药吃了"也是别人；"喝了三杯茶"不是在说提醒。
    if ((before + after).contains(RE_("[不没别未吗谁他她它想要把杯碗瓶]")))
        return false;
    setTopic(before + after, out);
    out.kind = Kind::MarkDone;
    return true;
}

// 道别整句的样子：前面可以有"好了""算了""我累了"，后面可以带"谢谢你""我去睡了"，可以重复说。
bool matchesGoodbye(QString s, const QString &core)
{
    s.replace(QStringLiteral("啦"), QStringLiteral("了")); // "不聊啦拜拜"
    const QString lead = QStringLiteral(
        "(?:好[的了]?|行了?|那|嗯|哎呀?|唉|算了|谢谢[你您]?|" SELF_ "(?:有点儿?)?[累困]了)*");
    const QString tail = QStringLiteral(
        "(?:谢谢[你您]?|颐伴|小伴|[你您]?(?:歇着|休息)|[你您]|我?[先去要]*(?:睡觉?|休息|忙)去?了)*");
    const QRegularExpression re(QStringLiteral("^(?:%1(?:%2))+%3$").arg(lead, core, tail));
    return s.contains(re);
}

// 不管刚才在问什么，说了这些就是不想聊了。
const QString kFarewell = QStringLiteral(
    "(?:今天|咱们?|[我你您])*先?[不别][想要再]*(?:[跟和][你您])?[聊说]天?了"
    "|(?:今天)?[就先]*聊?到这[里儿]?了?"
    "|(?:咱们?)?(?:下次|下回|改天|回头|明天|有空|以后|晚点|[待等一]会儿?)再?聊"
    "|(?:明天|回头|改天|下次|晚点)见|再见了?|拜拜了?|晚安");

// 问句后面说这些是在回答，不在等回答时才算道别。
// "今天没什么事了""我就这样"多半是在回话，不算；单说"没事""没有了""谢谢"也不算。
const QString kNothingElse = QStringLiteral(
    "没(?:别的|什么|啥)?事儿?了|不用了|(?:今天)?[就先]+这样了?");

} // namespace

Result parse(const QString &text)
{
    const QString s = clean(text);
    Result out;
    if (isTodayQuery(s)) {
        out.kind = Kind::TodayQuery;
        return out;
    }
    if (matchesGoodbye(s, kFarewell + QLatin1Char('|') + kNothingElse)) {
        out.kind = Kind::Goodbye;
        return out;
    }
    if (parseWater(s, out) || parseSleep(s, out) || parseActivity(s, out) || parseDone(s, out))
        return out;
    return {};
}

bool saysFarewell(const QString &text)
{
    return matchesGoodbye(clean(text), kFarewell);
}

Result parseTopic(const QString &text)
{
    const Result full = parse(text); // "降压药吃过了"也算回答
    if (full.kind == Kind::MarkDone)
        return full;
    QString s = clean(text);
    s.remove(RE_("^(?:是|我说的是|我吃的是|就是)"));
    Result out;
    setTopic(s, out);
    return out;
}

bool matches(const Result &said, const QVariantMap &occurrence)
{
    const int hour = QDateTime::fromMSecsSinceEpoch(
                         occurrence.value(QStringLiteral("dueTs")).toLongLong()).time().hour();
    if (hour < said.hourFrom || hour >= said.hourTo)
        return false;
    const QString title = occurrence.value(QStringLiteral("title")).toString();
    const QString dose = occurrence.value(QStringLiteral("dose")).toString();
    if (said.topic == QStringLiteral("药")) {
        return title.contains(RE_("药|片|胶囊|丸|冲剂|口服液|胰岛素"))
            || dose.contains(RE_("[片粒颗丸袋]|毫克|[mM][gG]"));
    }
    // 只说了"早上的"：钟点对上就算。
    if (said.topic.isEmpty())
        return said.hourFrom > 0 || said.hourTo < 24;
    return said.topic.size() >= 2 && (title.contains(said.topic) || dose.contains(said.topic));
}

} // namespace LocalIntent
