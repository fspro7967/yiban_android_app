#pragma once

#include <QString>
#include <QStringList>

// 关怀话术包（W2/W3）：危机话术规则 + 两聊话术 + 灯板表情 + 告警后升级。
//
// 全本地、纯函数：话术不联网、不依赖大模型，断网也能用。
// 写操作仍然走受控动作 + 二次确认，这里只产出「说什么」和「灯板显示什么」。
namespace CarePhrase {

struct Phrase {
    bool crisis = false;
    QString text;        // 要念出来的话
    QString boardFace;   // idle / listening / thinking / speaking / sos / care / alert
    int escalation = 0;  // 0 不升级；1 提醒；2 关注；3 呼救
};

// 危机词：命中即最高优先级，不受 debounce 影响。
bool isCrisis(const QString &text);

// 根据一句话选话术。elderName 为空时用"您"。
// hasCaregiver=false（没有紧急联系人）时，危机问句改问"要不要打 120"，
// 不能答应了叫家人却没人管（评审 R-4）。默认 true 保持既有调用兼容。
Phrase forInput(const QString &text, const QString &elderName = QString(),
                bool hasCaregiver = true);

// 日常两聊话术（W2 要的"两聊话术"）：按时间/状态取，不重复同一句。
QStringList dailyPhrases();
QString dailyPhrase(int index);

// 灯板表情映射（HW2 拿到灯板状态字符串后直接查这个）。
QString faceForBoard(const QString &state);

// raiseSAfterAlert：告警后把关注等级抬到哪一级（0~3）。
// 只升级，不降级；呼救词直接 3。
int raiseSAfterAlert(const QString &text, int currentLevel = 0);

} // namespace CarePhrase
