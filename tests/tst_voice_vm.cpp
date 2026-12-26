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

    void listenUtterance(int noSpeech) override
    {
        ++utterances;
        stopListening();       // 听一句前先把唤醒词采集让出来
        inUtterance = true;
        noSpeechMs = noSpeech;
    }

    void stopUtterance() override { inUtterance = false; }
    bool canRecognize() const override { return true; }

    void hear(const QString &text)
    {
        inUtterance = false;   // 和 KwsEngine 一样：先放开麦克风再报结果
        emit utteranceDetected(text);
    }

    bool micOk = true;
    bool listening = false;
    bool inUtterance = false;
    int attempts = 0;
    int starts = 0;
    int stops = 0;
    int utterances = 0;
    int noSpeechMs = 0;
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
    void askListensWithoutWakeWord();
    void askRespectsSwitchAndPause();
    void chatContinuesUntilSilence();
    void chatStopsAtMaxTurns();
    void chatOnlyAfterWake();
    void chatEnds_data();
    void chatEnds();
    void chatReplySurvivesWakeTimer();
    void syncKeepsUtterance();
    void utteranceReleasesMic();
    void confirmListens_data();
    void confirmListens();
    void confirmYieldsToSosAndSpeech();
    void confirmCancelledSilently();
    void cleanForSpeech_data();
    void cleanForSpeech();
    void reminderKeepsDose();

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

// J-1：问"对吗？"后直接听回答，不用再喊一次唤醒词；普通播报不会开麦
void TestVoiceVM::askListensWithoutWakeWord()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy listening(vm.data(), &VoiceVM::utteranceListening);
    QSignalSpy recognized(vm.data(), &VoiceVM::utteranceRecognized);
    vm->setEnabled(true);

    vm->say(QStringLiteral("您是说明天早上八点吃药，对吗？"), QStringLiteral("manual-ask"));
    QCOMPARE(engine->utterances, 0);             // 还在念，不能开麦
    QVERIFY(!engine->listening);
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);
    QCOMPARE(listening.count(), 1);
    vm->handleUtterance(QStringLiteral("对"));
    QCOMPARE(recognized.count(), 1);

    // 问句再长也念完：截掉了"改到几点，对吗"，老人答应的就是没听到的事
    QSignalSpy spoken(vm.data(), &VoiceVM::speechRequested);
    vm->say(QStringLiteral("每周一到周五早上7点30分的吃阿司匹林肠溶片和降压药，改到早上8点30分，对吗？"), QStringLiteral("manual-ask"));
    QVERIFY(spoken.last().first().toString().endsWith(QStringLiteral("改到早上8点30分，对吗？")));

    vm->say(QStringLiteral("已设好"), QStringLiteral("manual"));
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);             // 不是问句，回到听唤醒词
    QCOMPARE(vm->state(), QStringLiteral("listening"));

    // 问句被别的播报打断（到点提醒）：不再听回答
    vm->say(QStringLiteral("对吗？"), QStringLiteral("manual-ask"));
    vm->say(QStringLiteral("该吃药了"), QStringLiteral("reminder"));
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);
}

void TestVoiceVM::askRespectsSwitchAndPause()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));

    vm->say(QStringLiteral("对吗？"), QStringLiteral("manual-ask"));
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 0);             // 没打开"叫一声就应"，绝不开麦

    vm->setEnabled(true);
    vm->say(QStringLiteral("对吗？"), QStringLiteral("sos-ask"));
    vm->pauseListening();                        // 念问句时进了呼救页
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 0);
}

namespace {
const QString kChat = QStringLiteral("assistant-chat");

// 喊醒并念完"我在"，正在听第一句
void wake(VoiceVM *vm)
{
    vm->setEnabled(true);
    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    vm->handleSpeechFinished();
}
} // namespace

// 连续对话：答完接着听，不用每句都喊；没人说话就回去听唤醒词
void TestVoiceVM::chatContinuesUntilSilence()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy recognized(vm.data(), &VoiceVM::utteranceRecognized);
    wake(vm.data());
    engine->hear(QStringLiteral("给我讲个笑话"));
    QVERIFY(engine->listening);                  // 等大模型时能听到呼救词

    vm->say(QStringLiteral("从前有座山"), kChat);
    QCOMPARE(engine->utterances, 1);             // 还在念，不能开麦
    QVERIFY(!engine->listening);
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 2);
    QVERIFY(engine->inUtterance);
    engine->hear(QStringLiteral("再讲一个"));
    QCOMPARE(recognized.count(), 2);

    // 中间夹一次确认问句，确认完还在聊
    vm->say(QStringLiteral("给您记上1杯水，对吗？"), QStringLiteral("manual-ask"));
    vm->handleSpeechFinished();
    engine->hear(QStringLiteral("对"));
    vm->say(QStringLiteral("记下了"), QStringLiteral("manual-chat"));
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 4);

    engine->hear(QString());                     // 没人说话
    QCOMPARE(vm->state(), QStringLiteral("listening"));
    QVERIFY(engine->listening);
    vm->say(QStringLiteral("迟到的回答"), kChat);
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 4);             // 已经不聊了，不再开麦
}

// 电视一直响也不能没完没了地听；到头了要说一声，重新喊醒又能接着聊
void TestVoiceVM::chatStopsAtMaxTurns()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy spoken(vm.data(), &VoiceVM::speechRequested);
    const QString hint = QStringLiteral("再喊我一声");
    for (int round = 0; round < 2; ++round) {
        engine->utterances = 0;
        wake(vm.data());
        for (int turn = 1; turn <= VoiceVM::kMaxChatTurns; ++turn) {
            QCOMPARE(engine->utterances, turn);
            engine->hear(QStringLiteral("电视里的话"));
            vm->say(QStringLiteral("回答"), kChat);
            QCOMPARE(spoken.last().at(0).toString().contains(hint), turn == VoiceVM::kMaxChatTurns);
            vm->handleSpeechFinished();
        }
        QCOMPARE(engine->utterances, VoiceVM::kMaxChatTurns);
        QCOMPARE(vm->state(), QStringLiteral("listening"));
    }
    QCOMPARE(spoken.last().at(0).toString(), QStringLiteral("回答。想接着聊，再喊我一声。"));
}

// 没喊醒过（管理页打字问的）：念回答，但绝不开麦
void TestVoiceVM::chatOnlyAfterWake()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    vm->setEnabled(true);
    vm->say(QStringLiteral("回答"), kChat);
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 0);
    QCOMPARE(vm->state(), QStringLiteral("listening"));
}

void TestVoiceVM::chatEnds_data()
{
    QTest::addColumn<QString>("how");
    for (const char *how : { "goodbye", "reminder", "failed", "sos", "pause", "disable",
                             "cancelSpeech", "idleTimeout", "interrupt" })
        QTest::newRow(how) << QString::fromLatin1(how);
}

// 这些情况之后，迟到的回答念完都不能再开麦
void TestVoiceVM::chatEnds()
{
    QFETCH(QString, how);
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    wake(vm.data());
    if (how == QLatin1String("sos")) {
        engine->hear(QStringLiteral("救命救命"));
    } else if (how == QLatin1String("idleTimeout")) {
        QVERIFY(QMetaObject::invokeMethod(vm.data(), "onIdleTimeout"));
    } else if (how == QLatin1String("interrupt")) {
        vm->interruptChat();                     // 要响铃了：开着的麦克风也要当场放开
        QVERIFY(!engine->inUtterance);
        QCOMPARE(vm->state(), QStringLiteral("listening"));
    } else {
        engine->hear(QStringLiteral("今天天气怎么样"));
        if (how == QLatin1String("goodbye")) {
            vm->endChat();
        } else if (how == QLatin1String("reminder") || how == QLatin1String("failed")) {
            vm->say(QStringLiteral("该吃药了"), how == QLatin1String("failed")
                        ? QStringLiteral("assistant") : QStringLiteral("reminder"));
            vm->handleSpeechFinished();
        } else if (how == QLatin1String("pause")) {
            vm->pauseListening();
            vm->resumeListening();
        } else if (how == QLatin1String("disable")) {
            vm->setEnabled(false);
            vm->setEnabled(true);
        } else {
            // DeviceVM 收到 speechCancelled 会停播报，并立刻回调 handleSpeechFinished
            connect(vm.data(), &VoiceVM::speechCancelled, vm.data(), &VoiceVM::handleSpeechFinished);
            vm->say(QStringLiteral("很长的回答"), kChat);
            vm->cancelSpeech();
        }
    }
    QCOMPARE(engine->utterances, 1);
    QVERIFY(!engine->inUtterance);
    vm->say(QStringLiteral("迟到的回答"), kChat);
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);
    QCOMPARE(vm->state(), QStringLiteral("listening"));
}

// 喊醒时起的计时不能在念回答的中途到点，把对话掐断
void TestVoiceVM::chatReplySurvivesWakeTimer()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    vm->setIdleTimeoutSec(2);
    vm->setEnabled(true);
    vm->handleWakeWord(QStringLiteral("小伴小伴"));
    vm->say(QStringLiteral("上一句的回答刚好到了"), kChat);   // 顶掉"我在"
    QTest::qWait(2300);
    vm->handleSpeechFinished();
    QCOMPARE(engine->utterances, 1);
}

// "听一句"时权限刷新等会来同步状态：不能重开唤醒词，把麦克风抢走
void TestVoiceVM::syncKeepsUtterance()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    wake(vm.data());
    vm->retryListening();
    vm->handleSpeechFinished();
    QVERIFY(engine->inUtterance);
    QVERIFY(!engine->listening);
    QCOMPARE(vm->state(), QStringLiteral("thinking"));

    // 回答没能出声（没有播报引擎）：DeviceVM 会在 say() 里就回调播完
    connect(vm.data(), &VoiceVM::utteranceRecognized, vm.data(), [&vm] {
        vm->say(QStringLiteral("回答"), kChat);
        vm->handleSpeechFinished();
    });
    engine->hear(QStringLiteral("今天天气怎么样"));
    QCOMPARE(engine->utterances, 2);
    QVERIFY(engine->inUtterance);
    QVERIFY(!engine->listening);
}

// 关开关、进呼救页、要出声时，"听一句"必须真的放开麦克风
void TestVoiceVM::utteranceReleasesMic()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy listening(vm.data(), &VoiceVM::utteranceListening);
    const auto wake = [&] {
        vm->handleWakeWord(QStringLiteral("小伴小伴"));
        vm->handleSpeechFinished();
        QVERIFY(engine->inUtterance);
    };
    vm->setEnabled(true);

    wake();
    emit engine->utteranceStarted();             // 开口晚：回答的时限重新算
    QCOMPARE(listening.count(), 2);
    vm->pauseListening();
    QVERIFY(!engine->inUtterance);
    emit engine->utteranceStarted();             // 迟到的不算
    QCOMPARE(listening.count(), 2);
    vm->resumeListening();

    wake();
    vm->say(QStringLiteral("该吃药了"), QStringLiteral("reminder"));
    QVERIFY(!engine->inUtterance);
    vm->handleSpeechFinished();

    wake();
    vm->setEnabled(false);
    QVERIFY(!engine->inUtterance);
}

void TestVoiceVM::confirmListens_data()
{
    QTest::addColumn<bool>("enabled");
    QTest::newRow("开着唤醒词") << true;
    QTest::newRow("没开唤醒词") << false;
}

// 提醒页"说话确认"：开没开"叫一声就应"都能用，听完恢复原样，也不会当成跟助手说的话
void TestVoiceVM::confirmListens()
{
    QFETCH(bool, enabled);
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy heard(vm.data(), &VoiceVM::confirmHeard);
    QSignalSpy recognized(vm.data(), &VoiceVM::utteranceRecognized);
    QSignalSpy failed(vm.data(), &VoiceVM::failed);
    vm->setEnabled(enabled);
    const QString before = vm->state();

    QVERIFY(vm->startConfirmListening());
    QVERIFY(engine->inUtterance);
    QVERIFY(!engine->listening);
    QCOMPARE(engine->noSpeechMs, 3000);
    engine->hear(QStringLiteral("吃了"));
    QCOMPARE(heard.count(), 1);
    QCOMPARE(heard.at(0).at(0).toString(), QStringLiteral("吃了"));
    QCOMPARE(recognized.count(), 0);
    QCOMPARE(vm->state(), before);
    QCOMPARE(engine->listening, enabled);

    QVERIFY(vm->startConfirmListening());        // 识别起不来：说明原因，按钮照常可点
    emit engine->utteranceUnavailable(QStringLiteral("麦克风打不开"));
    QCOMPARE(heard.count(), 2);
    QVERIFY(heard.at(1).at(0).toString().isEmpty());
    QCOMPARE(failed.count(), 1);
    QCOMPARE(engine->listening, enabled);
}

void TestVoiceVM::confirmYieldsToSosAndSpeech()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy heard(vm.data(), &VoiceVM::confirmHeard);
    vm->setEnabled(true);

    vm->startConfirmListening();
    vm->pauseListening();                        // 呼救页打开
    QCOMPARE(heard.count(), 1);
    QVERIFY(!engine->inUtterance);
    QCOMPARE(vm->state(), QStringLiteral("paused"));
    QVERIFY(!engine->listening);                 // 呼救页的暂停不能被它解掉
    vm->resumeListening();
    QVERIFY(engine->listening);

    vm->startConfirmListening();
    vm->say(QStringLiteral("该吃药了"), QStringLiteral("reminder"));
    QCOMPARE(heard.count(), 2);
    QVERIFY(!engine->inUtterance);
    QVERIFY(!engine->listening);                 // 在播报，还不能开麦
}

void TestVoiceVM::confirmCancelledSilently()
{
    FakeEngine *engine = new FakeEngine;
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(engine));
    QSignalSpy heard(vm.data(), &VoiceVM::confirmHeard);
    vm->setEnabled(true);
    vm->startConfirmListening();
    vm->stopConfirmListening();
    vm->stopConfirmListening();                  // 重复取消不能多恢复一次
    QCOMPARE(heard.count(), 0);
    QVERIFY(!engine->inUtterance);
    QCOMPARE(vm->state(), QStringLiteral("listening"));
}

void TestVoiceVM::cleanForSpeech_data()
{
    QTest::addColumn<QString>("in");
    QTest::addColumn<QString>("out");
    const auto row = [](const char *name, const char *in, const char *out) {
        QTest::newRow(name) << QString::fromUtf8(in) << QString::fromUtf8(out);
    };
    // 句号要留着，系统 TTS 靠它收尾
    row("keepsStops", "提醒您：吃降压药。一次一片。", "提醒您，吃降压药。一次一片。");
    row("semicolon", "先量血压；再吃药", "先量血压。再吃药");
    row("newline", "该吃药了\n一次一片", "该吃药了。一次一片");
    row("mixedRun", "好的 。， 我记下了", "好的。我记下了");
    row("question", "您是说八点吃药，对吗？ 。", "您是说八点吃药，对吗？");
    row("onlyPunct", "。，. ", "");
    // 数字里的点和冒号（O-5）
    row("decimal", "吃1.5片药，对吗？", "吃1点5片药，对吗？");
    row("decimalUnit", "0.25毫克.", "0点25毫克。");
    row("clock", "8:30吃药", "8点30分吃药");
    row("oclock", "20：00睡觉", "20点睡觉");
    row("numberGap", "早上 1 片，晚上半片", "早上1片，晚上半片");
    row("date", "2026.12.22去复诊", "2026年12月22日去复诊");
    row("half", "吃1/2片", "吃半片");
    row("fraction", "吃 3 / 4 片", "吃4分之3片");
    row("bloodPressure", "血压130/80", "血压130，80");
    row("list", "1. 吃降压药\n2. 量血压", "1，吃降压药。2，量血压");
    row("rangeTilde", "一次1~2片", "一次1到2片");
    row("rangeDash", "每天 2-3 次", "每天2到3次");
    row("rangeClock", "8:00-9:30量血压", "8点到9点30分量血压");
    row("rangeHundreds", "喝水100~200毫升", "喝水100到200毫升");
    row("rangeHundreds2", "每次50～100毫升", "每次50到100毫升");
    row("rangePressure", "血压120~140", "血压120到140");
    row("rangeUnits", "每次5mg-10mg", "每次5mg到10mg");
    row("rangeWeekday", "周一~周五", "周一到周五");
    row("rangeOvernight", "22:00~6:00安静", "22点到6点安静");
    row("tildeNotRange", "比分200~100", "比分200，100");
    row("notRange", "2026-12-26，电话020-8711", "2026-12-26，电话020-8711");
    row("clockThenDose", "早上8:00 - 1片", "早上8点，1片");
    row("nameThenDose", "维生素B12 - 1片", "维生素B12，1片");
    row("monthDay", "12-26上午复查", "12-26上午复查");
    row("bullets", "早上 8:00\n- 12:00\n- 18:00", "早上8点。12点。18点");
    row("notClock", "比例1:2", "比例1，2");
    // 超过 40 字：退到整句；第一句太短时退到逗号，别只剩一声"好的"
    row("cutAtSentence",
        "今天您已经按时吃了早上的降压药，血压记录也正常。晚上八点还有一次钙片，记得饭后半小时用温水送服，别空腹吃。",
        "今天您已经按时吃了早上的降压药，血压记录也正常。");
    row("exactly40",
        "早上8点30分吃苯磺酸氨氯地平片和阿司匹林肠溶片还没到时间，我先不记，到点提醒您。",
        "早上8点30分吃苯磺酸氨氯地平片和阿司匹林肠溶片还没到时间，我先不记，到点提醒您。");
    row("cutAtComma",
        "好的。晚上八点还有一次钙片，记得饭后半小时用温水送服，千万别空腹吃药片，吃完再坐一会儿慢慢起身",
        "好的。晚上八点还有一次钙片，记得饭后半小时用温水送服，千万别空腹吃药片");
}

void TestVoiceVM::cleanForSpeech()
{
    QFETCH(QString, in);
    QFETCH(QString, out);
    QCOMPARE(VoiceVM::cleanForSpeech(in), out);
}

// 提醒的格式是"药名。剂量"，剂量再长也要念完
void TestVoiceVM::reminderKeepsDose()
{
    QScopedPointer<VoiceVM> vm(VoiceVM::createForTest(new FakeEngine));
    QSignalSpy spoken(vm.data(), &VoiceVM::speechRequested);
    const QString text = QStringLiteral(
        "再次提醒您：打门冬胰岛素注射液。早饭前8单位，午饭前6单位，晚饭前8单位，打完就吃饭");
    for (const char *tag : {"reminder", "reminder-escalate", "manual-reminder"}) {
        vm->say(text, QString::fromLatin1(tag));
        QVERIFY(spoken.last().at(0).toString().endsWith(QStringLiteral("晚饭前8单位，打完就吃饭")));
    }
}

QTEST_GUILESS_MAIN(TestVoiceVM)
#include "tst_voice_vm.moc"
