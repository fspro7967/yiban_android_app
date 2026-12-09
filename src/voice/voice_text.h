#pragma once

#include <QString>
#include <QStringList>

// AG2（第二阶段 S5 播报风格）：把任意模型回复 / 关怀话术清成"能念给老人听"的一句话。
//
// 验收口径（第二阶段计划与分工 §7）：随机抽 20 条回复，100% 满足
//   ≤2 句、≤40 字、无符号、数字口语化。
// 这里是纯逻辑，不依赖 Qt Quick / Android / 麦克风，单测可直接跑。
namespace VoiceText {

// 去首尾空白、去掉所有标点与符号，只留汉字/字母/数字/空格。
QString normalize(const QString &text);

// 按中文句末标点切句（。！？!?；;\n），空句丢弃。
QStringList splitSentences(const QString &text);

// 阿拉伯数字转口语中文：整数（0–9999）与年份（4 位）按中文读法，
// "8:00" -> "八点"，"8 点" -> "八点"。超出范围的数字原样保留（避免读错）。
QString digitsToChinese(const QString &text);

// 统一播报清洗：切句 → 归一化 → 数字口语化 → 取前 maxSentences 句 →
// 截断到 maxChars 字（优先在句边界截，不追加省略号这类符号）。
QString clean(const QString &text, int maxSentences = 2, int maxChars = 40);

// 合规检查：clean() 的输出必须满足上述四条。
bool compliant(const QString &text, int maxSentences = 2, int maxChars = 40);

// 句数（给 UI 显示"太长已截断"用）。
int sentenceCount(const QString &text);

} // namespace VoiceText
