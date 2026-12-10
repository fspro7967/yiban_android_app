#include "voice_config.h"

#include "keyword_spotter.h"

#include <QCoreApplication>
#include <QSettings>

namespace {

QString groupKey(const QString &key)
{
    return QStringLiteral("voice/") + key;
}

} // namespace

VoiceConfig *VoiceConfig::instance()
{
    static VoiceConfig *config = new VoiceConfig();
    return config;
}

QStringList VoiceConfig::wakeWordCandidates()
{
    return VoiceKeyword::Spotter::defaultWakeWords();
}

QStringList VoiceConfig::voiceCandidates()
{
    // 4 个候选：2 男 2 女（S5 "发音人 2 男 2 女可选"）。
    // 这里存的是角色名，平台层把它映射到设备上实际装了的中文 Voice。
    return { QStringLiteral("温和女声"), QStringLiteral("沉稳男声"),
             QStringLiteral("明亮女声"), QStringLiteral("亲切男声") };
}

double VoiceConfig::validateRate(double rate)
{
    // 角色卡要求默认 0.85（原来三档默认 0.9 与角色卡不符）。
    if (rate <= 0.8)
        return 0.75;
    if (rate >= 1.0)
        return 1.1;
    if (rate <= 0.875)
        return 0.85;
    return 0.85;
}

// 4 个角色名 → sherpa 发音人编号（sid）。真实 sid 取决于随模型附带的
// tokens.txt/speaker 列表；这里先用 0–3 的顺序映射，拿到模型后只改这一处。
int VoiceConfig::voiceSid(int id)
{
    if (id < 0 || id >= voiceCandidates().size())
        return 0;
    return id;
}

// 真人样音路径（W6 录制后直接放进 assets/voice/samples/ 即可试听）。
QString VoiceConfig::samplePath(int id)
{
    if (id < 0 || id >= voiceCandidates().size())
        return QString();
    return QStringLiteral("assets/voice/samples/voice_%1.wav").arg(id);
}

QString VoiceConfig::readString(const QString &key, const QString &fallback) const
{
    QSettings settings(QStringLiteral("Yiban"), QStringLiteral("Elder"));
    return settings.value(groupKey(key), fallback).toString();
}

int VoiceConfig::readInt(const QString &key, int fallback) const
{
    QSettings settings(QStringLiteral("Yiban"), QStringLiteral("Elder"));
    return settings.value(groupKey(key), fallback).toInt();
}

double VoiceConfig::readDouble(const QString &key, double fallback) const
{
    QSettings settings(QStringLiteral("Yiban"), QStringLiteral("Elder"));
    return settings.value(groupKey(key), fallback).toDouble();
}

bool VoiceConfig::readBool(const QString &key, bool fallback) const
{
    QSettings settings(QStringLiteral("Yiban"), QStringLiteral("Elder"));
    return settings.value(groupKey(key), fallback).toBool();
}

void VoiceConfig::write(const QString &key, const QVariant &value) const
{
    QSettings settings(QStringLiteral("Yiban"), QStringLiteral("Elder"));
    settings.setValue(groupKey(key), value);
    settings.sync();
}

QString VoiceConfig::wakeWord() const
{
    return readString(QStringLiteral("wakeWord"), wakeWordCandidates().first());
}

void VoiceConfig::setWakeWord(const QString &word)
{
    const QString chosen = word.trimmed().isEmpty() ? wakeWordCandidates().first() : word.trimmed();
    write(QStringLiteral("wakeWord"), chosen);
}

int VoiceConfig::voiceId() const
{
    const int id = readInt(QStringLiteral("voiceId"), 0);
    return (id >= 0 && id < voiceCandidates().size()) ? id : 0;
}

void VoiceConfig::setVoiceId(int id)
{
    write(QStringLiteral("voiceId"),
          (id >= 0 && id < voiceCandidates().size()) ? id : 0);
}

double VoiceConfig::speechRate() const
{
    return validateRate(readDouble(QStringLiteral("speechRate"), 0.85));
}

void VoiceConfig::setSpeechRate(double rate)
{
    write(QStringLiteral("speechRate"), validateRate(rate));
}

bool VoiceConfig::alwaysListening() const
{
    return readBool(QStringLiteral("alwaysListening"), true);
}

void VoiceConfig::setAlwaysListening(bool on)
{
    write(QStringLiteral("alwaysListening"), on);
}

void VoiceConfig::reset()
{
    QSettings settings(QStringLiteral("Yiban"), QStringLiteral("Elder"));
    const QStringList keys = settings.allKeys();
    for (const QString &key : keys) {
        if (key.startsWith(QStringLiteral("voice/")))
            settings.remove(key);
    }
    settings.sync();
}
