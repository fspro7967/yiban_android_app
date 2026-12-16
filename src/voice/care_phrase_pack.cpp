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

bool isCrisis(const QString &text)
{
    const QString s = normalize(text);
    static const QStringList crisisWords {
        QStringLiteral("救命"), QStringLiteral("帮帮我"), QStringLiteral("来人"),
        QStringLiteral("摔倒了"), QStringLiteral("起不来"), QStringLiteral("晕倒"),
        QStringLiteral("胸痛"), QStringLiteral("胸口疼"), QStringLiteral("胸口痛"),
        QStringLiteral("喘不上气"), QStringLiteral("呼吸困难"),
        QStringLiteral("不舒服"), QStringLiteral("出血"), QStringLiteral("着火"),
        QStringLiteral("快叫人"), QStringLiteral("疼得厉害"), QStringLiteral("站不起来")
    };
    for (const QString &word : crisisWords) {
        if (s.contains(word))
            return true;
    }
    return false;
}

Phrase forInput(const QString &text, const QString &elderName)
{
    const QString who = elderName.isEmpty() ? QStringLiteral("您") : elderName;
    Phrase out;
    if (isCrisis(text)) {
        out.crisis = true;
        out.escalation = 3;
        out.boardFace = QStringLiteral("sos");
        out.text = QStringLiteral("%1先别动，我这就通知家人来帮您。").arg(who);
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
