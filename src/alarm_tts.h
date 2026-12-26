#ifndef ALARMTTS_H
#define ALARMTTS_H

#include <QHash>
#include <QObject>
#include <QString>
#include <QList>

class SpeechSynthesizer;

// App 自带的声音（sherpa-onnx + matcha-icefall-zh-baker，见 third_party/ 与
// android/assets/models/）。不靠系统 TTS：不少国产 ROM 没有中文引擎，有的也难听。
// 两种用法共用一个模型，声音一致，内存也只占一份：
//
//   到点提醒：排程时（应用活着）把文案**预渲染成 WAV**，到点时（Qt 进程多半
//             已死）AlarmService 直接 MediaPlayer 放这个文件；
//   现场说话：speak() 边合成边发 speechPcm，由调用方送去播放。
//
// 为什么到点时不现场跑模型：闹钟广播拉起的是冷进程，等约 130 MB 的 ONNX 加载完
// 要好几秒。预渲染把所有开销挪到排程那一刻，到点只剩"读文件、出声"，
// 跟系统铃声一样可靠。
//
// 线程模型：模型提取 + 加载在 QtConcurrent 后台线程（SpeechSynthesizer::init
// 的硬要求）；任务在本对象所在线程逐个进行，同一时刻只有一个合成在跑。
// 现场说话优先：正在预渲染的那条先放回队首，说完再接着做。
class AlarmTtsRenderer : public QObject
{
    Q_OBJECT
public:
    explicit AlarmTtsRenderer(QObject *parent = nullptr);

    // 提取 APK 内模型资产并加载（幂等；内部自己放后台线程，重复调用无害）。
    // 就绪后发出 readyChanged(true)。
    void start();

    bool isReady() const;

    // 渲染一条播报音频。完成（或失败）后发 rendered(id, path)；
    // path 为空串表示没能渲染（模型未就绪/合成失败），调用方到点时走系统 TTS 兜底。
    // 未就绪时任务会排队，就绪后按序补渲染；队列上限见 kMaxQueue。
    void render(qint64 alarmId, const QString &announcement);

    // 现场说一句，顶掉正在说的那句。返回 false 表示没有开始（模型没就绪、没有内容），
    // 调用方改用系统 TTS。开始之后一定会发一次 speechDone，除非被打断。
    bool speak(const QString &text);
    // 打断现场说话，不影响预渲染；不发 speechDone。
    void stopSpeaking();

    // 某条提醒的播报 WAV 路径（无论是否已渲染）。文件名带文案和音色的指纹：
    // 改了剂量还没来得及重新合成时，新路径上没有文件，到点退回系统 TTS，
    // 不会拿旧剂量的录音来念。文件写完才改成正式名字，存在就是完整的。
    static QString wavPath(qint64 alarmId, const QString &announcement);

signals:
    void readyChanged(bool ready);
    void rendered(qint64 alarmId, const QString &path);
    // 现场说话的声音：int16 单声道，按顺序一段段来
    void speechPcm(const QByteArray &pcm, int sampleRate);
    // 这句合成完了（不是放完了）。ok 为 false 表示中途失败。
    void speechDone(bool ok);

private:
    enum class Job { Idle, Render, Speak };

    struct Item {
        qint64 id = 0;
        QString spoken;   // 处理过变调和多音字的文字
        QString path;
    };

    void pumpNext();
    void finishSpeaking(bool ok);
    void removeOutdated(qint64 alarmId) const;
    void finishCurrent(const QString &path);
    bool writeWav(const QString &path, const QByteArray &pcm, int sampleRate) const;

    SpeechSynthesizer *m_tts = nullptr;
    bool m_started = false;
    bool m_ready = false;
    Job m_job = Job::Idle;
    Item m_current;
    QList<Item> m_queue;                     // 待渲染
    QHash<qint64, QString> m_wanted;         // 每条提醒现在该用的文件，别的都是过期的
    QByteArray m_pcm;                        // 当前这一条的合成结果（int16 单声道）
};

#endif // ALARMTTS_H
