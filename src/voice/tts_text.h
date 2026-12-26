#pragma once

#include <QString>

// 自带声音（Matcha）合成前的文字处理。纯逻辑，桌面可单测。
//
// 引擎先按词查 lexicon.txt，没有词条的逐字查：不会变调，多音字只有一个读音，
// 字母和符号直接跳过。"一片"会念 yī piàn，"100mg"只念"一百"。
// 这里把会念错的换成读音正确的字。结果只给自带声音念，不要显示出来，
// 也不要给系统 TTS（它自己会处理）。
namespace TtsText {

QString forOfflineVoice(const QString &text);

} // namespace TtsText
