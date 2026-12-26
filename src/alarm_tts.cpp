#include "alarm_tts.h"

#include "assetextractor.h"
#include "speechsynthesizer.h"
#include "voice/tts_text.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtConcurrent>

#include <algorithm>

namespace {

// 与 android/assets/models/ 下的目录同名：assets:/models/tts-... → 私有目录同名
constexpr char kAssetDirName[] = "tts-matcha-icefall-zh-baker";
// 旧版本解压在手机上的模型，新模型可用后删掉，省 32 MB
constexpr char kOldAssetDirName[] = "tts-vits-icefall-zh-aishell3";

// SpeechSynthesizer::init 需要的文件（见其 kModelFileName/kVocoderFileName/
// kLexiconFileName/kTokensFileName/kRuleFstNames）。assets:/ 引擎不能列目录，清单必须显式给出。
const QStringList kModelFiles = {
    QStringLiteral("model-steps-3.onnx"),
    QStringLiteral("vocos-22khz-univ.onnx"),
    QStringLiteral("lexicon.txt"),
    QStringLiteral("tokens.txt"),
    QStringLiteral("phone.fst"),
    QStringLiteral("date.fst"),
    QStringLiteral("number.fst"),
};

// 渲染排队上限。今天最多十几条提醒，正常永远到不了；
// 兜底防止模型一直没就绪时队列无限吃内存。
constexpr int kMaxQueue = 32;

QString modelRootDir()
{
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/models");
}

QString renderDir()
{
    return modelRootDir() + QStringLiteral("/alarm_tts");
}

} // namespace

AlarmTtsRenderer::AlarmTtsRenderer(QObject *parent)
    : QObject(parent)
{
}

QString AlarmTtsRenderer::wavPath(qint64 alarmId, const QString &announcement)
{
    const QString key = TtsText::forOfflineVoice(announcement) + QLatin1Char('\n')
        + SpeechSynthesizer::voiceTag();
    const QByteArray hash =
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1).toHex().left(12);
    return renderDir() + QStringLiteral("/alarm_%1_%2.wav")
        .arg(QString::number(alarmId), QString::fromLatin1(hash));
}

// 删掉这条提醒的旧录音（文案或音色改过），只留现在该用的那个
void AlarmTtsRenderer::removeOutdated(qint64 alarmId) const
{
    const QString wanted = QFileInfo(m_wanted.value(alarmId)).fileName();
    QDir dir(renderDir());
    const QStringList files = dir.entryList(
        { QStringLiteral("alarm_%1.wav").arg(alarmId), QStringLiteral("alarm_%1_*.wav").arg(alarmId) },
        QDir::Files);
    for (const QString &file : files) {
        if (file != wanted)
            dir.remove(file);
    }
}

void AlarmTtsRenderer::start()
{
    if (m_started)
        return;
    m_started = true;

    m_tts = new SpeechSynthesizer(this);

    connect(m_tts, &SpeechSynthesizer::audioChunk, this,
            [this](const QByteArray &pcm, int sampleRate) {
                if (m_job == Job::Render)
                    m_pcm.append(pcm);   // 只收当前这一条；空闲时来的一律丢弃
                else if (m_job == Job::Speak)
                    emit speechPcm(pcm, sampleRate);
            });

    connect(m_tts, &SpeechSynthesizer::sentenceFinished, this, [this] {
        if (m_job == Job::Speak) {
            finishSpeaking(true);
            return;
        }
        if (m_job != Job::Render)
            return;
        const QString path = m_current.path;
        // 写盘失败也算"没渲染出来"：path 传空，到点走系统 TTS 兜底，不中断排程。
        finishCurrent(writeWav(path, m_pcm, m_tts->sampleRate()) ? path : QString());
    });

    connect(m_tts, &SpeechSynthesizer::failed, this, [this](const QString &reason) {
        qWarning() << "AlarmTts: 合成失败" << reason;
        if (m_job == Job::Speak) {
            finishSpeaking(false);
        } else if (m_job == Job::Render) {
            // 这一条没渲染出来，放行走兜底；队列里剩下的继续试
            finishCurrent(QString());
        } else if (!m_ready) {
            // init 失败（模型损坏/存储不足）：放掉全部排队任务，别让它们干等
            const auto pending = m_queue;
            m_queue.clear();
            for (const auto &item : pending)
                emit rendered(item.id, QString());
        }
    });

    // 模型提取 + ONNX 加载都放后台线程：
    // SpeechSynthesizer::init 的注释明确要求"同步阻塞，调用方必须放到后台线程执行"，
    // 主线程上解析约 130 MB 的 ONNX 会把界面卡住好几秒。
    // init 内部失败时发 failed()（跨线程 queued 回主线程），那边负责清队列。
    const QString assetDir = QStringLiteral("assets:/models/") + QLatin1String(kAssetDirName);
    const QString targetDir = modelRootDir() + QLatin1Char('/') + QLatin1String(kAssetDirName);

    auto *watcher = new QFutureWatcher<bool>(this);
    connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
        watcher->deleteLater();
        if (watcher->result()) {
            m_ready = true;
            emit readyChanged(true);
            qDebug() << "AlarmTts: 离线播报就绪";
            pumpNext();
        }
    });
    watcher->setFuture(QtConcurrent::run([this, assetDir, targetDir]() -> bool {
        QString err;
        if (!AssetExtractor::ensureExtracted(assetDir, targetDir, kModelFiles, &err)) {
            qWarning() << "AlarmTts: 模型资产提取失败:" << err;
            return false;
        }
        if (!m_tts->init(targetDir))
            return false;
        QDir(modelRootDir() + QLatin1Char('/') + QLatin1String(kOldAssetDirName)).removeRecursively();
        return true;
    }));
}

bool AlarmTtsRenderer::isReady() const
{
    return m_ready && m_tts && m_tts->isReady();
}

void AlarmTtsRenderer::render(qint64 alarmId, const QString &announcement)
{
    if (announcement.trimmed().isEmpty()) {
        emit rendered(alarmId, QString());
        return;
    }
    // 模型逐字念，变调和多音字要先换成同音字
    const Item item{ alarmId, TtsText::forOfflineVoice(announcement),
                     wavPath(alarmId, announcement) };
    m_wanted.insert(alarmId, item.path);

    // 同一条重排过的先摘掉，以最新文案为准
    m_queue.removeIf([alarmId](const Item &queued) { return queued.id == alarmId; });

    // 每次状态变化都会重排全部提醒，已经合成好的不用再来一遍
    if (QFileInfo::exists(item.path)) {
        removeOutdated(alarmId);
        emit rendered(alarmId, item.path);
        return;
    }
    if (m_job == Job::Render && m_current.path == item.path)
        return; // 正在合成的就是它

    if (m_queue.size() >= kMaxQueue)
        emit rendered(m_queue.takeFirst().id, QString());
    m_queue.append(item);
    pumpNext();
}

bool AlarmTtsRenderer::speak(const QString &text)
{
    if (!isReady())
        return false;
    const QString spoken = TtsText::forOfflineVoice(text);
    if (spoken.isEmpty())
        return false;

    if (m_job == Job::Render) {
        // 有人在等着听，预渲染让一让。排队里已经有这条的新文案就不放回了
        const bool replaced = std::any_of(m_queue.cbegin(), m_queue.cend(),
                                          [this](const Item &i) { return i.id == m_current.id; });
        if (!replaced)
            m_queue.prepend(m_current);
        m_pcm.clear();
    }
    if (m_job != Job::Idle)
        m_tts->stop();
    m_job = Job::Speak;
    if (!m_tts->synthesizeSentence(spoken)) {
        m_job = Job::Idle;
        pumpNext();
        return false;
    }
    return true;
}

void AlarmTtsRenderer::stopSpeaking()
{
    if (m_job != Job::Speak)
        return;
    m_tts->stop();
    m_job = Job::Idle;
    pumpNext();
}

void AlarmTtsRenderer::finishSpeaking(bool ok)
{
    m_job = Job::Idle;
    emit speechDone(ok);
    pumpNext();      // 槽里又说了一句的话，这里什么都不做
}

void AlarmTtsRenderer::pumpNext()
{
    if (m_job != Job::Idle || !isReady() || m_queue.isEmpty())
        return;
    m_current = m_queue.takeFirst();
    m_job = Job::Render;
    m_pcm.clear();
    if (!m_tts->synthesizeSentence(m_current.spoken))
        finishCurrent(QString());
}

void AlarmTtsRenderer::finishCurrent(const QString &path)
{
    m_job = Job::Idle;
    m_pcm.clear();
    if (!path.isEmpty())
        removeOutdated(m_current.id);
    emit rendered(m_current.id, path);
    pumpNext();
}

bool AlarmTtsRenderer::writeWav(const QString &path, const QByteArray &pcm,
                                int sampleRate) const
{
    if (pcm.isEmpty() || sampleRate <= 0)
        return false;

    QDir().mkpath(renderDir());
    QSaveFile file(path);   // 先写临时文件，提交时才改名：到点不会放到写了一半的录音
    if (!file.open(QIODevice::WriteOnly))
        return false;

    // 标准 44 字节 RIFF/WAVE 头：单声道、16-bit PCM。
    // 采样率以模型实际输出为准（matcha-icefall-zh-baker = 22050 Hz）。
    // 字段一律小端，WAV 规范如此，手写字节比 QDataStream 直白。
    const quint32 dataLen = static_cast<quint32>(pcm.size());
    const quint16 channels = 1;
    const quint16 bitsPerSample = 16;
    const quint32 sampleRateU = static_cast<quint32>(sampleRate);
    const quint16 blockAlign = channels * bitsPerSample / 8;               // = 2
    const quint32 byteRate = sampleRateU * blockAlign;
    const quint32 riffSize = 36 + dataLen;

    auto put16 = [&file](quint16 v) -> bool {
        unsigned char b[2] = { quint8(v & 0xFF), quint8(v >> 8) };
        return file.write(reinterpret_cast<const char *>(b), 2) == 2;
    };
    auto put32 = [&file](quint32 v) -> bool {
        unsigned char b[4] = { quint8(v & 0xFF), quint8((v >> 8) & 0xFF),
                               quint8((v >> 16) & 0xFF), quint8((v >> 24) & 0xFF) };
        return file.write(reinterpret_cast<const char *>(b), 4) == 4;
    };

    bool ok = file.write("RIFF", 4) == 4
        && put32(riffSize)
        && file.write("WAVEfmt ", 8) == 8
        && put32(16)                    // fmt 块长度
        && put16(1)                     // PCM
        && put16(channels)
        && put32(sampleRateU)
        && put32(byteRate)
        && put16(blockAlign)
        && put16(bitsPerSample)
        && file.write("data", 4) == 4
        && put32(dataLen)
        && file.write(pcm.constData(), pcm.size()) == pcm.size();

    if (!ok) {
        file.cancelWriting();
        return false;
    }
    return file.commit();
}
