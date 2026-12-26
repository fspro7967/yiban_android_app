#pragma once

#include <QString>

// 离线播报（到点提醒的 WAV）合成前的文字处理。纯逻辑，桌面可单测。
//
// 引擎对这个模型是逐字查 lexicon.txt 的，多字词条不生效，所以没有变调，
// 多音字也只有一个读音："一片"念 yī piàn、"睡觉"念 shuì jué。
// 这里把会念错的字换成读音正确的同音字。结果只给模型念，不要显示出来，
// 也不要给系统 TTS（它自己会变调）。
namespace TtsText {

QString forOfflineVoice(const QString &text);

} // namespace TtsText
