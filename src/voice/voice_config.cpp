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
    if (rate <= 0.8)
        return 0.75;
    if (rate >= 1.0)
        return 1.1;
    return 0.9;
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
    return validateRate(readDouble(QStringLiteral("speechRate"), 0.9));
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
