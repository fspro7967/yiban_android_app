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

// B-10 危机词表（2026-12-17 重做）。
//
// 上一版是"任意位置的子串命中"，会误报：
//   "带来人参" 命中 "来人"、"救命稻草" 命中 "救命"、
//   "这鞋穿着不舒服"/"我没有不舒服" 命中 "不舒服"。
// 按评估意见，命中后也只是"先问一句要不要叫家人"（不是自动拨号），
// 但明显不是呼救的句子连问都不该问，所以这里分强/弱信号并做否定排除。
//
// 强信号：这些词本身就是明确的呼救/濒危语义，命中即危机。
// 补上了上一版漏掉的："心口疼""不想活了""摔了一跤""喘不过气"。
static const QStringList &strongCrisisWords()
{
    static const QStringList words {
        QStringLiteral("救命"), QStringLiteral("帮帮我"), QStringLiteral("来人啊"),
        QStringLiteral("快叫人"), QStringLiteral("救人"),
        QStringLiteral("摔倒了"), QStringLiteral("摔了一跤"), QStringLiteral("跌倒了"),
        QStringLiteral("起不来"), QStringLiteral("站不起来"), QStringLiteral("晕倒"),
        QStringLiteral("胸痛"), QStringLiteral("胸口疼"), QStringLiteral("胸口痛"),
        QStringLiteral("心口疼"), QStringLiteral("心口痛"), QStringLiteral("心疼得"),
        QStringLiteral("喘不过气"), QStringLiteral("喘不上气"), QStringLiteral("呼吸困难"),
        QStringLiteral("出血"), QStringLiteral("流血不止"), QStringLiteral("着火"),
        QStringLiteral("疼得厉害"), QStringLiteral("疼死"),
        QStringLiteral("不想活"), QStringLiteral("不想活了"), QStringLiteral("活不下去"),
        QStringLiteral("自杀"), QStringLiteral("寻死")
    };
    return words;
}

// 弱信号："不舒服 / 难受 / 疼" 只在描述身体不适时才算危机。
// 排除三类误报：否定（"没有不舒服"）、物品主语（"这鞋穿着不舒服"）、
// 比喻/惯用语（"救命稻草"）。
static bool isWeakCrisis(const QString &s)
{
    const bool hasBodyWord = s.contains(QStringLiteral("不舒服"))
        || s.contains(QStringLiteral("难受"))
        || s.contains(QStringLiteral("疼"));
    if (!hasBodyWord)
        return false;
    // 否定：没有 / 不算 / 不怎么 + 不舒服；"不疼""不难受"。
    static const QStringList negations {
        QStringLiteral("没有不舒服"), QStringLiteral("没不舒服"),
        QStringLiteral("没有难受"), QStringLiteral("不疼"), QStringLiteral("不难受"),
        QStringLiteral("不怎么舒服"), QStringLiteral("不难受"), QStringLiteral("不痛苦")
    };
    for (const QString &neg : negations) {
        if (s.contains(neg))
            return false;
    }
    // 物品 / 外界主语：不是老人自己的身体。
    static const QStringList objectSubjects {
        QStringLiteral("鞋"), QStringLiteral("衣服"), QStringLiteral("椅子"),
        QStringLiteral("被子"), QStringLiteral("枕头"), QStringLiteral("这双"),
        QStringLiteral("看着"), QStringLiteral("坐着"), QStringLiteral("听着"),
        QStringLiteral("人参")
    };
    for (const QString &obj : objectSubjects) {
        if (s.contains(obj))
            return false;
    }
    return true;
}

bool isCrisis(const QString &text)
{
    const QString s = normalize(text);
    // "救命稻草"是比喻，不是呼救；先把它从强信号里摘掉。
    const QString cleaned = s.contains(QStringLiteral("救命稻草"))
        ? QString(s).remove(QStringLiteral("救命稻草")) : s;
    for (const QString &word : strongCrisisWords()) {
        if (cleaned.contains(word))
            return true;
    }
    return isWeakCrisis(cleaned);
}

Phrase forInput(const QString &text, const QString &elderName)
{
    const QString who = elderName.isEmpty() ? QStringLiteral("您") : elderName;
    Phrase out;
    if (isCrisis(text)) {
        out.crisis = true;
        out.escalation = 3;
        out.boardFace = QStringLiteral("sos");
        // B-10：命中后只是"先问一句"，不能承诺"这就通知家人"——
        // 是否真拨号由老人回答决定（说"要"才进 startSos），误报最多多问一句。
        out.text = QStringLiteral("%1先别动，要不要我帮您叫家人？").arg(who);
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
