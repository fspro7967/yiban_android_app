#pragma once

#include <QVariant>
#include <QString>
#include <QStringList>

// AG2（第二阶段 S5 + §11 待定项 3）：语音设置持久化。
//
// 只放"听和念"相关的设置，不碰 AppSettings 里的业务/同步键，避免和 HW2
// 的连接前台服务改动抢同一个文件。存储走 QSettings，桌面单测也能跑。
class VoiceConfig
{
public:
    static VoiceConfig *instance();

    // 唤醒词：由看护人在语音设置卡里选/改；4 个预置候选见 wakeWordCandidates()。
    QString wakeWord() const;
    void setWakeWord(const QString &word);

    // 发音人：0–3 对应 voiceCandidates() 的 4 个候选。
    // voiceSid() 返回 sherpa 的 speaker id（角色卡要求的 sid 映射），
    // 0 = 默认发音人；平台层据此选系统 TTS 的中文 Voice。
    // 4 段真人样音需 W6 工位录制，放到 assets/voice/samples/ 后由 UI 试听，
    // 代码侧用 samplePath() 统一取路径，拿到文件即可用。
    int voiceId() const;
    void setVoiceId(int id);
    static int voiceSid(int id);
    static QString samplePath(int id);

    // 语速：0.75（滑）/ 0.85（默认）/ 1.1（快）三档，重启保留。
    double speechRate() const;
    void setSpeechRate(double rate);

    // 全天候监听总开关（灭屏后继续听）。默认开；老人/看护人可关。
    bool alwaysListening() const;
    void setAlwaysListening(bool on);

    static QStringList wakeWordCandidates();
    static QStringList voiceCandidates();
    static double validateRate(double rate);

    void reset();

private:
    VoiceConfig() = default;

    QString readString(const QString &key, const QString &fallback) const;
    int readInt(const QString &key, int fallback) const;
    double readDouble(const QString &key, double fallback) const;
    bool readBool(const QString &key, bool fallback) const;
    void write(const QString &key, const QVariant &value) const;
};
