#pragma once

#include <QString>
#include <QStringList>

// 唤醒词/呼救词的纯逻辑（AG2 · S4）。
//
// 不依赖 sherpa、不依赖 Android：桌面单测和 VoiceVM 都能直接用，
// 这样"哪句话该进 SOS"只有一份实现，不会 KWS 一套、VoiceVM 又一套。
namespace KwsLogic {

// 呼救词（与唤醒词分开）。宁可少不可误——误触发会真的打电话给家人。
QStringList sosWords();

// KWS 命中的是 keywords.txt 里 @ 后面的显示词（精确匹配，不用 contains：
// "救命啊" 不是我们的呼救词，"救命" 才是）。
bool isSosKeyword(const QString &word);

// 一句识别出来的文本里有没有呼救词（提醒页语音确认、VoiceVM 用）。
bool containsSosWord(const QString &text);

// 解析 keywords.txt 内容，返回每行的显示词（@ 后面的部分）。
// 行格式：<拼音音素> [:boost] [#threshold] @<显示词>
QStringList displayWordsFromKeywords(const QString &content);

} // namespace KwsLogic
