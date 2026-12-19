#include "care_phrase_pack.h"

#include <QDateTime>

namespace CarePhrase {
namespace {

QString normalize(const QString &text)
{
    QString out;
    for (const QChar &ch : text) {
        if (ch.isLetter() || ch.isDigit())
            out.append(ch);
    }
    return out;
}

} // namespace

// B-10 危机词表（2026-12-19 三轮复核 R-5 重做）。
//
// 命中后只是"先问一句要不要叫家人"（不是自动拨号），明显不是呼救的句子
// 连问都不该问。分强/弱信号 + 组合词 + 局部排除：
//   - 强信号：明确的呼救/濒危语义，命中即危机。
//   - 组合词：用"摔/跌/滑/晕/昏 + 倒/了/在"这样的组合，避免整词漏报
//     （"我摔了""滑倒了""我摔倒在厕所了"都要认）。
//   - 弱信号："不舒服/难受/疼"只在描述身体不适时算，且排除词只在紧挨
//     这些词时生效——旧版"坐着/被子"出现在整句任何位置就把整句判成没事，
//     漏掉了"我不舒服，坐着也不行""我胸口不舒服，坐着喘"。
//
// 先摘掉惯用语/物品词再判断（否则误报）：
//   "救命稻草""带来人参""止疼药""头疼粉""心疼孙子""我心疼孩子"。

// 判断前先从句子里摘掉的"非危机"短语（惯用语 + 药品名 + 亲属心疼）。
// 摘掉后再查危机词，避免"止疼药""头疼粉"里的"疼"、"带来人参"里的"来人"误报。
static QString stripFalseFriends(const QString &s)
{
    QString out = s;
    static const QStringList droppable {
        QStringLiteral("救命稻草"), QStringLiteral("带来人参"),
        QStringLiteral("止疼药"), QStringLiteral("止痛药"), QStringLiteral("头疼粉"),
        QStringLiteral("心疼孙子"), QStringLiteral("心疼孩子"),
        QStringLiteral("心疼闺女"), QStringLiteral("心疼儿子"),
        QStringLiteral("我心疼"), QStringLiteral("扶着"), QStringLiteral("被子")
    };
    for (const QString &word : droppable)
        out.remove(word);
    return out;
}

// 强信号：明确的呼救 / 濒危语义，命中即危机（含 R-5 补的漏报）。
static const QStringList &strongCrisisWords()
{
    static const QStringList words {
        QStringLiteral("救命"), QStringLiteral("帮帮我"), QStringLiteral("来人啊"),
        QStringLiteral("快来人"), QStringLiteral("快叫人"), QStringLiteral("救人"),
        QStringLiteral("叫救护车"), QStringLiteral("打120"), QStringLiteral("打一二零"),
        // 摔倒（组合词：这些整词覆盖常见说法）
        QStringLiteral("摔倒"), QStringLiteral("摔了"), QStringLiteral("摔在"),
        QStringLiteral("跌倒"), QStringLiteral("跌了"), QStringLiteral("滑倒"),
        QStringLiteral("滑了"), QStringLiteral("起不来"), QStringLiteral("站不起来"),
        QStringLiteral("动不了"), QStringLiteral("动不了了"),
        QStringLiteral("晕倒"), QStringLiteral("昏倒"), QStringLiteral("昏迷"),
        // 胸口 / 呼吸
        QStringLiteral("胸痛"), QStringLiteral("胸口疼"), QStringLiteral("胸口痛"),
        QStringLiteral("胸口闷"), QStringLiteral("胸闷"), QStringLiteral("心口疼"),
        QStringLiteral("心口痛"), QStringLiteral("心梗"), QStringLiteral("中风"),
        QStringLiteral("喘不过气"), QStringLiteral("喘不上气"), QStringLiteral("喘不上来"),
        QStringLiteral("透不过气"), QStringLiteral("呼吸困难"), QStringLiteral("憋不过气"),
        // 出血 / 其他危象
        QStringLiteral("出血"), QStringLiteral("流血不止"), QStringLiteral("吐血"),
        QStringLiteral("着火"), QStringLiteral("煤气漏"), QStringLiteral("煤气泄"),
        QStringLiteral("疼得厉害"), QStringLiteral("疼死"), QStringLiteral("疼死了"),
        // 误服 / 轻生
        QStringLiteral("吃错药"), QStringLiteral("安眠药全吃"), QStringLiteral("吃多了药"),
        QStringLiteral("不想活"), QStringLiteral("不想活了"), QStringLiteral("活不下去"),
        QStringLiteral("想死"), QStringLiteral("自杀"), QStringLiteral("寻死")
    };
    return words;
}

// 弱信号："不舒服 / 难受 / 疼" 只在描述身体不适时才算危机。
// R-5：排除词只在紧挨"不舒服/难受/疼"时生效；句中有胸口/喘/摔等强身体词时
// 不做排除。这样"我不舒服，坐着也不行""我胸口不舒服，坐着喘"能命中，
// 而"这鞋穿着不舒服""我没有不舒服""我心疼孙子"仍不命中。
static bool isWeakCrisis(const QString &s)
{
    // 强身体词出现时，直接放行后面的弱信号判断（不排除）。
    static const QStringList strongBody {
        QStringLiteral("胸口"), QStringLiteral("心口"), QStringLiteral("喘"),
        QStringLiteral("摔"), QStringLiteral("跌"), QStringLiteral("晕"),
        QStringLiteral("昏"), QStringLiteral("胸闷")
    };
    bool hasStrongBody = false;
    for (const QString &word : strongBody) {
        if (s.contains(word)) {
            hasStrongBody = true;
            break;
        }
    }

    const bool hasBodyWord = s.contains(QStringLiteral("不舒服"))
        || s.contains(QStringLiteral("难受"))
        || s.contains(QStringLiteral("疼"));
    if (!hasBodyWord)
        return false;

    // 否定 + 物品主语，只在紧挨"不舒服/难受/疼"时生效。
    // 找身体词的位置，检查其前后 3 个字内有没有排除词。
    static const QStringList localExcludes {
        QStringLiteral("没有不舒服"), QStringLiteral("没不舒服"),
        QStringLiteral("没有难受"), QStringLiteral("不疼"), QStringLiteral("不难受"),
        QStringLiteral("不怎么舒服"), QStringLiteral("不痛苦"),
        QStringLiteral("鞋"), QStringLiteral("衣服"), QStringLiteral("椅子"),
        QStringLiteral("被子"), QStringLiteral("枕头"), QStringLiteral("这双"),
        QStringLiteral("人参"), QStringLiteral("稻草")
    };
    for (const QString &body : { QStringLiteral("不舒服"), QStringLiteral("难受"), QStringLiteral("疼") }) {
        int pos = 0;
        while ((pos = s.indexOf(body, pos)) != -1) {
            if (!hasStrongBody) {
                const int from = qMax(0, pos - 4);
                const int to = qMin(s.size(), pos + body.size() + 3);
                const QString window = s.mid(from, to - from);
                for (const QString &ex : localExcludes) {
                    if (window.contains(ex))
                        return false;
                }
            }
            pos += body.size();
        }
    }
    return true;
}

bool isCrisis(const QString &text)
{
    const QString s = stripFalseFriends(normalize(text));
    for (const QString &word : strongCrisisWords()) {
        if (s.contains(word))
            return true;
    }
    return isWeakCrisis(s);
}

Phrase forInput(const QString &text, const QString &elderName, bool hasCaregiver)
{
    const QString who = elderName.isEmpty() ? QStringLiteral("您") : elderName;
    Phrase out;
    if (isCrisis(text)) {
        out.crisis = true;
        out.escalation = 3;
        out.boardFace = QStringLiteral("sos");
        // B-10：命中后只是"先问一句"，不能承诺"这就通知家人"——
        // 是否真拨号由老人回答决定（说"要"才进 startSos），误报最多多问一句。
        // R-4：没有紧急联系人时如实改问"要不要打 120"，不能答应了叫家人却没人管。
        out.text = hasCaregiver
            ? QStringLiteral("%1先别动，要不要我帮您叫家人？").arg(who)
            : QStringLiteral("%1先别动，您没有紧急联系人，要不要我帮您打 120？").arg(who);
        return out;
    }

    // 情绪 / 陪伴类：只陪伴，不动作（R6-6 对话与执行分层）。
    const QString s = normalize(text);
    static const QStringList lowMood {
        QStringLiteral("难过"), QStringLiteral("孤单"), QStringLiteral("闷"),
        QStringLiteral("不开心"), QStringLiteral("想孩子"), QStringLiteral("想女儿"),
        QStringLiteral("想儿子"), QStringLiteral("没人陪")
    };
    for (const QString &word : lowMood) {
        if (s.contains(word)) {
            out.escalation = 2;
            out.boardFace = QStringLiteral("care");
            out.text = QStringLiteral("我在这儿陪%1说话，要不要给家里人打个电话？").arg(who);
            return out;
        }
    }
    static const QStringList uneasy {
        QStringLiteral("头晕"), QStringLiteral("没劲"), QStringLiteral("睡不着"),
        QStringLiteral("忘了吃药"), QStringLiteral("血糖高"), QStringLiteral("血压高")
    };
    for (const QString &word : uneasy) {
        if (s.contains(word)) {
            out.escalation = 1;
            out.boardFace = QStringLiteral("alert");
            out.text = QStringLiteral("我记下了，%1要多留意身体，需要的话我叫家里人。").arg(who);
            return out;
        }
    }

    out.boardFace = QStringLiteral("care");
    out.text = dailyPhrase(QDateTime::currentDateTime().time().hour());
    return out;
}

QStringList dailyPhrases()
{
    return {
        QStringLiteral("今天想聊聊什么？我在呢。"),
        QStringLiteral("先喝口水吧，别急着站起来。"),
        QStringLiteral("天气变化，记得添件衣服。"),
        QStringLiteral("坐累了就起来走两步，活动活动。"),
        QStringLiteral("要不要我给您读一段今天的提醒？"),
        QStringLiteral("家里人惦记您，有空可以打个电话。"),
    };
}

QString dailyPhrase(int index)
{
    const QStringList list = dailyPhrases();
    if (list.isEmpty())
        return QString();
    const int hour = qBound(0, index, 23);
    // 早上 / 饭后 / 睡前各给一句贴合的话，其余按小时散列取。
    if (hour >= 6 && hour < 9)
        return list.at(0);
    if (hour >= 11 && hour < 14)
        return list.at(1);
    if (hour >= 19 && hour < 23)
        return list.at(5);
    return list.at(hour % list.size());
}

QString faceForBoard(const QString &state)
{
    if (state == QStringLiteral("sos"))
        return QStringLiteral("sos");
    if (state == QStringLiteral("care") || state == QStringLiteral("alert"))
        return state;
    if (state == QStringLiteral("listening") || state == QStringLiteral("thinking")
            || state == QStringLiteral("speaking") || state == QStringLiteral("off"))
        return state;
    return QStringLiteral("idle");
}

int raiseSAfterAlert(const QString &text, int currentLevel)
{
    const Phrase phrase = forInput(text);
    return qMax(currentLevel, phrase.escalation);
}

} // namespace CarePhrase
