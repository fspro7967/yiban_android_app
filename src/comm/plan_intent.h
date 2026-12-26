#pragma once

#include <QList>
#include <QString>
#include <QVariantMap>

// R6-6 的文字入口：把一句中文（打字或语音转写）解析成「意图 + 槽位」。
//
// 这里只做本地规则解析，不调用大模型、不碰状态：
//   * 只有明确命中"提醒我/帮我设"这类创建词才返回 ok；
//   * 大模型只出提案，真正写库必须经二次确认（见 AssistantCard.qml）。
// 纯逻辑，桌面 / Android / 单测都能用。
namespace PlanIntent {

struct Result {
    bool ok = false;
    QString title;       // 吃降压药
    QString dose;        // 1 片（可空）
    QString note;        // 饭后温水送服（可空）
    QString time;        // 08:00
    QString ruleKind;    // daily / once / weekly / monthly
    int offsetDays = 0;  // once 相对今天：今天 0 / 明天 1 / 后天 2 / 大后天 3
    int weekday = 0;     // 兼容单值：weekdays 的第一个；1=周一 … 7=周日
    QList<int> weekdays; // weekly：支持"每周一三五"多天
    int monthDay = 0;    // monthly：1..31；0 表示句子没写
    QString whenText;    // 明天早上八点（给人看的）
    QString confirmText; // 你是说……对吗？
    // 有一处没听准（没说哪天、两个时间、没用上的数字、没说什么事、要取消修改……）：
    // ok 仍为 true（留在本地，不发大模型），但只反问 clarifyText，不进确认、不写库。
    bool needsClarify = false;
    QString clarifyText;

    // 想取消或修改已有的提醒：本地办不了，联网时交给大模型听懂（PlanTools）。
    bool manage = false;

    // 只差一项时可以只补这一项，其余保留：
    //   period 早晚 / weekday 星期几 / monthday 几号 / title 什么事 / dose 剂量。
    // 空 = 要整句重说（两个时间、不支持的日期、取消修改等）。
    QString missing;
    QString draftText;      // 归一后的原句
    qsizetype slotStart = 0; // 要替换的那一段在 draftText 里的位置（title 不用）
    qsizetype slotLength = 0;
};

// today: yyyy-MM-dd；传空串则用 QDate::currentDate()。
// once 计划的 at 字段 = today + "T" + time + ":00"（调用方按此组装 rule）。
Result parse(const QString &text, const QString &today = QString());

// 反问之后，用 answer 补上 draft.missing 那一项，拼回原句重新解析，规则和直接说完整句一样。
// 答非所问返回 ok=false；返回 needsClarify=true 表示这一项补上了，但还差别的。
Result fillDraft(const Result &draft, const QString &answer, const QString &today = QString());

// QML 侧入口：{ ok, title, dose, note, time, ruleKind, whenText, confirmText, rule }
QVariantMap toMap(const Result &result, const QString &today = QString());

// "十五""两""30" → 数；认不出返回 -1。
int numberValue(const QString &token);

// "早上8点""晚上20点30分"：和确认语同一种说法（24 小时制，带时段）。
QString clockText(int hour, int minute);

// 只判断是否像创建计划，不解析槽位（给路由用）。
bool looksLikeCreate(const QString &text);

} // namespace PlanIntent
