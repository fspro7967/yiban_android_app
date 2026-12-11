#include <QtTest>
#include <QSignalSpy>

#include "keyword_spotter.h"
#include "voice_config.h"
#include "voice_text.h"
#include "voice_vm.h"

using namespace VoiceKeyword;

// AG2 第二阶段：播报风格（S5）与本地唤醒/呼救词（S4）的纯逻辑单测。
// 这些用例锁的是 §7 的验收数字；真机指标（3 米识别率、误唤醒/小时）由
// tools/ag2_eval.py 配合真机回放另测。
class TestAg2Voice : public QObject
{
    Q_OBJECT

private slots:
    void announcementIsAtMostTwoSentences();
    void announcementIsAtMostFortyChars();
    void announcementHasNoSymbolsOrDigits();
    void numbersAreSpoken();
    void compliantCheck();
    void wakeWordNeedsFullMatch();
    void sosWordWins();
    void unrelatedSpeechDoesNotWake();
    void wakeDebounce();
    void configCandidates();

    // AG1×AG2 对话闭环的数据流两端（DeviceVM 里的 connect 只连这两处信号）：
    void replyFeedsCleanedSpeakText();
    void recognizedTextEmittedForAgent();
    void sosEmittedForBoard();

    // 陪伴记录上云的数据源（AG1 从 VoiceVM.dialogs 读 dialogs 字段）。
    void dialogsRecordElderAndAgent();
    void dialogsTrimToMostRecent();
    void dialogsClear();
};

void TestAg2Voice::announcementIsAtMostTwoSentences()
{
    const QString text = QStringLiteral("第一句说完。第二句说完。第三句不该念出来。第四句也不该。");
    const QString cleaned = VoiceText::clean(text);
    QCOMPARE(VoiceText::sentenceCount(text), 4);
    QVERIFY(!cleaned.contains(QStringLiteral("第三句")));
}

void TestAg2Voice::announcementIsAtMostFortyChars()
{
    const QString text = QStringLiteral("明天早上八点记得吃降压药，吃完再喝一杯温水，然后出去晒晒太阳。");
    const QString cleaned = VoiceText::clean(text);
    QVERIFY2(cleaned.size() <= 40, qPrintable(QStringLiteral("太长: ") + cleaned));
}

void TestAg2Voice::announcementHasNoSymbolsOrDigits()
{
    const QString text = QStringLiteral("您好！现在是 8:00，该吃 2 粒药了……（记得喝水）");
    const QString cleaned = VoiceText::clean(text);
    QCOMPARE(cleaned, VoiceText::normalize(cleaned));
    for (const QChar c : cleaned)
        QVERIFY2(!c.isDigit(), qPrintable(cleaned));
    QVERIFY(VoiceText::compliant(cleaned));
}

void TestAg2Voice::numbersAreSpoken()
{
    QCOMPARE(VoiceText::digitsToChinese(QStringLiteral("8:00")), QStringLiteral("八点"));
    QCOMPARE(VoiceText::digitsToChinese(QStringLiteral("8:30")), QStringLiteral("八点半"));
    QCOMPARE(VoiceText::digitsToChinese(QStringLiteral("123")), QStringLiteral("一百二十三"));
    QCOMPARE(VoiceText::digitsToChinese(QStringLiteral("2026年")), QStringLiteral("二零二六年"));
}

void TestAg2Voice::compliantCheck()
{
    QVERIFY(VoiceText::compliant(QStringLiteral("好的 我会按时提醒您")));
    QVERIFY(!VoiceText::compliant(QStringLiteral("好的！")));
    QVERIFY(!VoiceText::compliant(QStringLiteral("8点吃药")));
    QVERIFY(!VoiceText::compliant(QStringLiteral("第一句。第二句。第三句。")));
}

void TestAg2Voice::wakeWordNeedsFullMatch()
{
    Spotter spotter;
    spotter.setWakeWord(QStringLiteral("颐伴同学"));

    QCOMPARE(spotter.match(QStringLiteral("颐伴同学，明天八点提醒我吃药")).kind, Kind::Wake);
    QCOMPARE(spotter.match(QStringLiteral("颐伴同学")).kind, Kind::Wake);
    // 电视里只是提到名字，不算唤醒。
    QCOMPARE(spotter.match(QStringLiteral("电视剧里的颐伴同学真有意思")).kind, Kind::None);
}

void TestAg2Voice::sosWordWins()
{
    Spotter spotter;
    const Result r = spotter.match(QStringLiteral("颐伴同学救命啊"));
    QCOMPARE(r.kind, Kind::Sos);
    QCOMPARE(r.word, QStringLiteral("救命"));
}

void TestAg2Voice::unrelatedSpeechDoesNotWake()
{
    Spotter spotter;
    const QStringList noise {
        QStringLiteral("今天天气不错"), QStringLiteral("先看会儿电视"),
        QStringLiteral("水烧开了"),     QStringLiteral("这个药真苦"),
        QStringLiteral("谁来了"),       QStringLiteral("把窗关上"),
        QStringLiteral("我出去一下"),   QStringLiteral("稍等行程安排"),
        QStringLiteral("电视里在播广告"), QStringLiteral("楼下有人聊天"),
    };
    for (const QString &text : noise)
        QCOMPARE(spotter.match(text).kind, Kind::None);
}

void TestAg2Voice::wakeDebounce()
{
    Spotter spotter;
    QVERIFY(spotter.feed(QStringLiteral("颐伴同学"), 1000).valid());
    QVERIFY(!spotter.feed(QStringLiteral("颐伴同学"), 1500).valid());
    QVERIFY(spotter.feed(QStringLiteral("颐伴同学"), 2500).valid());
    // 呼救词不受 debounce 限制。
    QCOMPARE(spotter.feed(QStringLiteral("救命"), 2600).kind, Kind::Sos);
}

void TestAg2Voice::configCandidates()
{
    QCOMPARE(VoiceConfig::wakeWordCandidates().size(), 4);
    QCOMPARE(VoiceConfig::voiceCandidates().size(), 4);
    QCOMPARE(VoiceConfig::validateRate(0.5), 0.75);
    // W3：默认语速改为 0.85（原来 0.9 与角色卡不符）。
    QCOMPARE(VoiceConfig::validateRate(0.85), 0.85);
    QCOMPARE(VoiceConfig::validateRate(0.9), 0.85);
    QCOMPARE(VoiceConfig::validateRate(1.3), 1.1);
    // W3：发音人 sid 映射 + 样音路径（W6 录样音后直接可用）。
    QCOMPARE(VoiceConfig::voiceSid(0), 0);
    QCOMPARE(VoiceConfig::voiceSid(3), 3);
    QCOMPARE(VoiceConfig::voiceSid(99), 0); // 越界回默认
    QVERIFY(VoiceConfig::samplePath(0).endsWith(QStringLiteral("voice_0.wav")));
    QVERIFY(VoiceConfig::samplePath(-1).isEmpty());
    QCOMPARE(name(Kind::Sos), QStringLiteral("sos"));
}

void TestAg2Voice::replyFeedsCleanedSpeakText()
{
    // DeviceVM 里接的是 replyReady → VoiceVM.say(reply, "assistant")。
    // 这条用例锁"回复确实经清洗后才进播报"，且 tag 被保留为 assistant。
    VoiceVM *vm = VoiceVM::instance();
    QSignalSpy spy(vm, &VoiceVM::speakText);
    QVERIFY(spy.isValid());

    vm->say(QStringLiteral("您好！现在是 8:00，该吃 2 粒药了。第二句说完。第三句不该念出来。"),
            QStringLiteral("assistant"));

    QCOMPARE(spy.count(), 1);
    const QString spoken = spy.at(0).at(0).toString();
    QCOMPARE(spy.at(0).at(1).toString(), QStringLiteral("assistant"));
    QVERIFY(VoiceText::compliant(spoken));
    QVERIFY(!spoken.contains(QStringLiteral("第三句")));
    vm->cancelSpeech();
}

void TestAg2Voice::recognizedTextEmittedForAgent()
{
    // DeviceVM 里接的是 utteranceRecognized → AssistantVM.ask()。
    // 这条用例锁"唤醒词命中的整句话（含唤醒词）原样交给 agent"。
    VoiceVM *vm = VoiceVM::instance();
    vm->setWakeWord(QStringLiteral("颐伴同学"));
    QSignalSpy spy(vm, &VoiceVM::utteranceRecognized);
    QVERIFY(spy.isValid());

    const QString uttered = QStringLiteral("颐伴同学，今天下午三点提醒我喝水");
    QVERIFY(vm->onRecognized(uttered));
    QCOMPARE(spy.count(), 1);
    QCOMPARE(spy.at(0).at(0).toString(), uttered);
    QCOMPARE(vm->state(), QStringLiteral("thinking"));
    // W1：识别文字上屏属性同步写入。
    QCOMPARE(vm->lastRecognized(), uttered.trimmed());
    vm->cancelSpeech();
}

void TestAg2Voice::sosEmittedForBoard()
{
    // W3：呼救词必须直连 SOS（ADR-0001），且灯板状态信号随 state 发出。
    VoiceVM *vm = VoiceVM::instance();
    QSignalSpy sos(vm, &VoiceVM::sosWordHeard);
    QSignalSpy board(vm, &VoiceVM::voiceStateForBoard);
    QVERIFY(sos.isValid());
    QVERIFY(board.isValid());
    QVERIFY(vm->onRecognized(QStringLiteral("救命啊")));
    QCOMPARE(sos.count(), 1);
    QCOMPARE(sos.at(0).at(0).toString(), QStringLiteral("救命"));
    QVERIFY(board.count() >= 1); // 状态切到 idle 时发过灯板信号
}

void TestAg2Voice::dialogsRecordElderAndAgent()
{
    VoiceVM *vm = VoiceVM::instance();
    vm->clearDialogs();
    // 用例共享单例，前一个用例刚触发过唤醒；等 debounce（1200ms）过期。
    QTest::qWait(1300);
    vm->setWakeWord(QStringLiteral("颐伴同学"));

    // 唤醒词命中 → elder 留痕（onRecognized 内写）。
    QVERIFY(vm->onRecognized(QStringLiteral("颐伴同学，早上吃了半碗粥")));
    // 助手回复 → agent 留痕（DeviceVM 在 replyReady 处转进来）。
    vm->appendDialogAgent(QStringLiteral("药现在吃吧，吃完我记一下。"));

    const QVariantList ds = vm->dialogs();
    QCOMPARE(ds.size(), 2);
    const QVariantMap elder = ds.at(0).toMap();
    const QVariantMap agent = ds.at(1).toMap();
    QCOMPARE(elder.value(QStringLiteral("role")).toString(), QStringLiteral("elder"));
    QCOMPARE(agent.value(QStringLiteral("role")).toString(), QStringLiteral("agent"));
    QVERIFY(elder.value(QStringLiteral("ts")).toLongLong() > 0);
    QVERIFY(agent.value(QStringLiteral("ts")).toLongLong() >= elder.value(QStringLiteral("ts")).toLongLong());
    QVERIFY(elder.value(QStringLiteral("text")).toString().contains(QStringLiteral("粥")));

    // 失败提示不作为对话留痕。
    QVERIFY(!ds.at(1).toMap().value(QStringLiteral("text")).toString().contains(QStringLiteral("未配置")));
    vm->cancelSpeech();
}

void TestAg2Voice::dialogsTrimToMostRecent()
{
    VoiceVM *vm = VoiceVM::instance();
    vm->clearDialogs();
    for (int i = 0; i < 205; ++i)
        vm->appendDialogAgent(QStringLiteral("第%1句").arg(i));

    const QVariantList ds = vm->dialogs();
    QCOMPARE(ds.size(), 200);
    // 保留最近的：最后一条是"第204句"，最老的第 0 句已被挤掉。
    QCOMPARE(ds.last().toMap().value(QStringLiteral("text")).toString(),
             QStringLiteral("第204句"));
    QVERIFY(!ds.first().toMap().value(QStringLiteral("text")).toString().contains(QStringLiteral("第0句")));
}

void TestAg2Voice::dialogsClear()
{
    VoiceVM *vm = VoiceVM::instance();
    vm->appendDialogAgent(QStringLiteral("随便一句"));
    QVERIFY(!vm->dialogs().isEmpty());
    vm->clearDialogs();
    QVERIFY(vm->dialogs().isEmpty());
}

QTEST_GUILESS_MAIN(TestAg2Voice)
#include "tst_ag2_voice.moc"
