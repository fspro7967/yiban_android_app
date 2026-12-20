#include <QtTest>
#include <QScopedPointer>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "voice_vm.h"
#include "voice/voice_engine.h"

// AG2 · B-11：VoiceVM 的状态机单测。用一个假引擎，不依赖 sherpa / 安卓 / 麦克风。
// 锁的是"什么时候该听、什么时候该停、什么样的话算呼救"：
//   * 唤醒后要等应答播完才切"听一句"；
//   * 关开关 / 暂停期间不能偷偷再起识别；
//   * 暂停是按来源计数的，两个来源互不解除；
//   * 整句里只要含"救命"不算呼救（审计第二轮 P1-5）；
//   * 麦克风打不开要进 no_mic，不能假装在听。
class FakeEngine : public VoiceEngine
{
public:
    explicit FakeEngine(bool micOk = true)
        : VoiceEngine(nullptr), micOk(micOk) {}

    bool available() const override { return true; }

    bool startListening() override
    {
        ++attempts;
        if (!micOk) {
            // 和 KwsEngine 一样：开麦失败同步报 mic_unavailable
            emit errorOccurred(QStringLiteral("mic_unavailable"), QStringLiteral("麦克风打不开"));
            return false;
        }
        ++starts;
        listening = true;
        return true;
    }

    void stopListening() override
    {
        if (!listening)
            return;
        ++stops;
        listening = false;
    }

    void listenUtterance() override
    {
        ++utterances;
        stopListening();       // 听一句前先把唤醒词采集让出来
        inUtterance = true;
    }

    bool micOk = true;
    bool listening = false;
    bool inUtterance = false;
    int attempts = 0;
    int starts = 0;
    int stops = 0;
    int utterances = 0;
};

class TestVoiceVM : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void init();
    void wakeThenUtterance();
    void noUtteranceWhenDisabled();
    void noUtteranceWhenPaused();
    void pauseIsCounted();
    void sosOnlyWholePhrase();
    void noMicState();
    void noMicRetriesUntilOk();
    void micLostRetries();
    void micRetryStopsWhenDisabled();
    void utteranceUnavailableIsSpoken();
    void lateUnavailableIgnored();

private:
    QTemporaryDir m_dir;
};

void TestVoiceVM::initTestCase()
{
    QVERIFY(m_dir.isValid());
    // 把 QSettings 指到临时目录，别碰开发机/CI 上的真实配置
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, m_dir.path());
    QCoreApplication::setOrganizationName(QStringLiteral("YibanTest"));
    QCoreApplication::setApplicationName(QStringLiteral("VoiceVMTest"));
}

void TestVoiceVM::init()
{
    QSettings().remove(QStringLiteral("voice/listenEnabled"));
}

void TestVoiceVM::wakeThenUtterance()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy spoken(vm.data(), &VoiceVM::speechRequested);
    QSignalSpy recognized(vm.data(), &VoiceVM::utteranceRecognized);

    vm->setEnabled(true);
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);

    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    QCOMPARE(vm->state(), QStringLiteral("speaking"));   // 触发 say("我在")：状态已经是播报
    QCOMPARE(spoken.count(), 1);
    QCOMPARE(spoken.at(0).at(0).toString(), QStringLiteral("我在"));
    QCOMPARE(engine->utterances, 0);           // 应答还没播完，不能起听一句
    QVERIFY(!engine->listening);

    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);           // 应答播完才切听一句

    vm->handleUtterance(QStringLiteral("今天天气怎么样"));
    QCOMPARE(recognized.count(), 1);
    QCOMPARE(recognized.at(0).at(0).toString(), QStringLiteral("今天天气怎么样"));
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
}

void TestVoiceVM::noUtteranceWhenDisabled()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));

    vm->setEnabled(true);
    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    vm->setEnabled(false);
    vm->handleSpeechFinished();                // 播报在关开关之后才结束
    QCOMPARE(engine->utterances, 0);
    QCOMPARE(vm->state(), QStringLiteral("off"));
}

void TestVoiceVM::noUtteranceWhenPaused()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));

    vm->setEnabled(true);
    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    vm->pauseListening();                      // 应答期间进了呼救页/提醒确认
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 0);
    QCOMPARE(vm->state(), QStringLiteral("paused"));
    vm->resumeListening();
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QCOMPARE(engine->utterances, 0);           // 恢复后只是继续听唤醒词，不补一句
}

void TestVoiceVM::pauseIsCounted()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));

    vm->setEnabled(true);
    vm->pauseListening();
    vm->pauseListening();                      // 呼救页 + 提醒确认同时暂停
    QCOMPARE(vm->state(), QStringLiteral("paused"));
    vm->resumeListening();
    QCOMPARE(vm->state(), QStringLiteral("paused"));   // 还有一方没恢复
    vm->resumeListening();
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
}

void TestVoiceVM::sosOnlyWholePhrase()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy sos(vm.data(), &VoiceVM::sosWordHeard);
    QSignalSpy recognized(vm.data(), &VoiceVM::utteranceRecognized);

    vm->setEnabled(true);
    vm->handleUtterance(QStringLiteral("我的救命药放哪了"));
    QCOMPARE(sos.count(), 0);
    QCOMPARE(recognized.count(), 1);

    vm->handleUtterance(QStringLiteral("救命救命"));
    QCOMPARE(sos.count(), 1);
    QCOMPARE(sos.at(0).at(0).toString(), QStringLiteral("救命救命"));
    QCOMPARE(recognized.count(), 1);
}

void TestVoiceVM::noMicState()
{
    FakeEngine *engine = new FakeEngine(/*micOk=*/false);
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));

    vm->setEnabled(true);
    QCOMPARE(vm->state(), QStringLiteral("no_mic"));
    QVERIFY(!engine->listening);

    // 麦克风恢复后 retry 能回到 listening
    engine->micOk = true;
    vm->retryListening();
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
}

// 停在前台、没有任何用户操作，麦克风恢复后也要自己听回来
void TestVoiceVM::noMicRetriesUntilOk()
{
    FakeEngine *engine = new FakeEngine(/*micOk=*/false);
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    vm->setMicRetryIntervalForTest(20);
    QSignalSpy failed(vm.data(), &VoiceVM::failed);

    vm->setEnabled(true);
    QCOMPARE(vm->state(), QStringLiteral("no_mic"));
    QTRY_VERIFY(engine->attempts >= 4);          // 失败一次不够，要一直重试
    QCOMPARE(vm->state(), QStringLiteral("no_mic"));
    QCOMPARE(failed.count(), 1);                 // 重试失败不反复提示

    engine->micOk = true;
    QTRY_COMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
    const int attempts = engine->attempts;
    QTest::qWait(100);
    QCOMPARE(engine->attempts, attempts);        // 成功后不再重试
}

void TestVoiceVM::micLostRetries()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    vm->setMicRetryIntervalForTest(20);
    vm->setEnabled(true);

    engine->listening = false;
    emit engine->errorOccurred(QStringLiteral("mic_lost"), QStringLiteral("采集中断"));
    QCOMPARE(vm->state(), QStringLiteral("no_mic"));
    QTRY_COMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
}

void TestVoiceVM::micRetryStopsWhenDisabled()
{
    FakeEngine *engine = new FakeEngine(/*micOk=*/false);
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    vm->setMicRetryIntervalForTest(20);

    vm->setEnabled(true);
    vm->pauseListening();                        // 呼救页 / 提醒确认占着麦克风
    engine->micOk = true;
    QTest::qWait(100);
    QVERIFY(!engine->listening);
    vm->resumeListening();
    QVERIFY(engine->listening);

    engine->micOk = false;
    emit engine->errorOccurred(QStringLiteral("mic_lost"), QStringLiteral("采集中断"));
    vm->setEnabled(false);
    engine->micOk = true;
    QTest::qWait(100);
    QVERIFY(!engine->listening);                 // 关掉开关后绝不能自己开麦
    QCOMPARE(vm->state(), QStringLiteral("off"));
}

void TestVoiceVM::utteranceUnavailableIsSpoken()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy spoken(vm.data(), &VoiceVM::speechRequested);
    QSignalSpy failed(vm.data(), &VoiceVM::failed);

    vm->setEnabled(true);
    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);

    emit engine->utteranceUnavailable(QStringLiteral("错误码 9"));
    QCOMPARE(spoken.count(), 2);                 // 「我在」+ 听不了的说明
    QVERIFY(spoken.at(1).at(0).toString().contains(QStringLiteral("听不了后面的话")));
    QVERIFY(spoken.at(1).at(1).toString().startsWith(QStringLiteral("manual")));
    QCOMPARE(failed.count(), 1);
    QVERIFY(!engine->listening);                 // 播报时不开麦

    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);             // 不能又去听一句，循环报错
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
}

void TestVoiceVM::lateUnavailableIgnored()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy spoken(vm.data(), &VoiceVM::speechRequested);

    vm->setEnabled(true);
    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    vm->handleSpeechFinished();
    vm->pauseListening();                        // 听一句时进了呼救页
    emit engine->utteranceUnavailable(QStringLiteral("识别服务没有响应"));
    QCOMPARE(spoken.count(), 1);
}

QTEST_GUILESS_MAIN(TestVoiceVM)
#include "tst_voice_vm.moc"
