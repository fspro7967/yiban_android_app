#pragma once

#include <QString>
#include <QVariantMap>

// W2-2 / W2-3：不联网也能办的几句话——查今天安排、说已经做完、记喝水 / 睡觉 / 活动、道别。
//
// 只做本地规则，纯函数，不碰状态。写操作由 AssistantVM 先确认再执行。
// 规则一律匹配整句：拿不准就返回 None 交给闲聊，宁可漏记，不可误记
// （"我想喝水""我女儿吃过药了""水喝了吗"都不能记）。
namespace LocalIntent {

enum class Kind { None, TodayQuery, MarkDone, Water, SleepStart, SleepEnd, Activity, Goodbye };

struct Result {
    Kind kind = Kind::None;
    QString topic;       // MarkDone：老人说的是哪件事（"降压药"），空 = 只说了"吃过了"
    int hourFrom = 0;    // MarkDone："早上的药"只找这个钟点范围 [hourFrom, hourTo)
    int hourTo = 24;
    int amount = 1;      // Water：几杯；Activity：几分钟
    QString activity;    // Activity：散步 / 家务
};

Result parse(const QString &text);

// 正在等回答时用：明说不聊了（"不聊了""再见"）。"不用了""没事了"这时是回答，不算。
bool saysFarewell(const QString &text);

// 反问"是哪一条"之后的回答："早上的降压药""降压药"。只填 topic 和钟点范围。
Result parseTopic(const QString &text);

// 这条提醒（title / dose / dueTs）是不是老人说的那件事。topic 为空时不匹配。
bool matches(const Result &said, const QVariantMap &occurrence);

} // namespace LocalIntent
