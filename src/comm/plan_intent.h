#pragma once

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
    int offsetDays = 0;  // once 相对今天：今天 0 / 明天 1 / 后天 2
    int weekday = 0;     // weekly：1=周一 … 7=周日；0 表示句子没写，由调用方兜底
    int monthDay = 0;    // monthly：1..31；0 表示句子没写，由调用方兜底
    QString whenText;    // 明天早上八点（给人看的）
    QString confirmText; // 你是说……对吗？
};

// today: yyyy-MM-dd；传空串则用 QDate::currentDate()。
// once 计划的 at 字段 = today + "T" + time + ":00"（调用方按此组装 rule）。
Result parse(const QString &text, const QString &today = QString());

// QML 侧入口：{ ok, title, dose, note, time, ruleKind, whenText, confirmText, rule }
QVariantMap toMap(const Result &result, const QString &today = QString());

// 只判断是否像创建计划，不解析槽位（给路由用）。
bool looksLikeCreate(const QString &text);

} // namespace PlanIntent
