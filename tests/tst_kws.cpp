#include <QtTest>

#include "kws_logic.h"
#include "utterance_gate.h"

#include <QFile>
#include <QSet>

// AG2 · S4：唤醒词/呼救词的纯逻辑（不依赖 sherpa / Android / 麦克风）。
// 锁的是"哪句话该进 SOS"这条安全边界：必须精确匹配，宁可不动作也不能误动作。
class TestKws : public QObject
{
    Q_OBJECT

private slots:
    void sosWordsHit();
    void sosWordIsExactNotPrefix();
    void containsSosWordInSentence();
    void parseKeywordsDisplayWords();
    void parseKeywordsIgnoresCommentsAndBlanks();
    void assetsKeywordsAndTokensConsistent();
    void gateEndsAfterPause();
    void gateNobodySpeaks();
    void gateCapsEndlessSpeech();
};

void TestKws::sosWordsHit()
{
    for (const QString &w : KwsLogic::sosWords())
        QVERIFY2(KwsLogic::isSosKeyword(w), qPrintable(w));
}

void TestKws::sosWordIsExactNotPrefix()
{
    // KWS 的命中词是 @ 后面的显示词，要精确匹配；"救命啊" 不是词表里的词。
    QVERIFY(!KwsLogic::isSosKeyword(QStringLiteral("救命啊")));
    QVERIFY(!KwsLogic::isSosKeyword(QStringLiteral("小伴小伴")));
    QVERIFY(!KwsLogic::isSosKeyword(QString()));
}

void TestKws::containsSosWordInSentence()
{
    // 审计第三轮 M-3：呼救词在句首、前后可带语气词，后面接话也算；
    // 只排除名词搭配（救命药/救命恩人）和明显无事的后半句（我不行了，先睡了）。
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命！")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命啊")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("快救命")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("快救命啊")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("来人啊救命")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命，我摔倒了")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命救命")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命救命救命")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救救我")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救救我吧")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("快救救我")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("我不行了")));
    // "我不行了"后面接着求救，也是呼救
    for (const QString &s : {QStringLiteral("我不行了，救救我"), QStringLiteral("我不行了救命"),
                             QStringLiteral("我不行了啊，快救救我"), QStringLiteral("我不行了我不行了"),
                             QStringLiteral("我不行了，快来人"), QStringLiteral("我不行了，来人"),
                             QStringLiteral("我不行了啊")})
        QVERIFY2(KwsLogic::containsSosWord(s), qPrintable(s));
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("我不行了，救命药在哪")));
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("我不行了，来人了我先挂了")));
    // 不是呼救：名词搭配 / 中间出现 / 后半句明显无事（审计 PR #18 第二轮 P1-5 + 第三轮 M-3）
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("我的救命药放哪了")));
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("他是我的救命恩人")));
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("我不行了，先睡了")));
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("我今天还要干啥")));
    QVERIFY(!KwsLogic::containsSosWord(QStringLiteral("")));
}

void TestKws::parseKeywordsDisplayWords()
{
    const QString content = QStringLiteral(
        "x iǎo b àn x iǎo b àn @小伴小伴\n"
        "j iù m ìng :2.0 #0.35 @救命\n"
        "j iù m ìng j iù m ìng :2.0 #0.35 @救命救命\n");
    const QStringList words = KwsLogic::displayWordsFromKeywords(content);
    QCOMPARE(words, QStringList({QStringLiteral("小伴小伴"),
                                 QStringLiteral("救命"),
                                 QStringLiteral("救命救命")}));
}

void TestKws::parseKeywordsIgnoresCommentsAndBlanks()
{
    const QString content = QStringLiteral(
        "# 注释行\n"
        "\n"
        "   \n"
        "x iǎo b àn @ 小伴小伴 \n"
        "没有 at 的一行\n");
    const QStringList words = KwsLogic::displayWordsFromKeywords(content);
    QCOMPARE(words, QStringList({QStringLiteral("小伴小伴")}));
}

// 真实的 assets 词表与 tokens 要对得上（审计 PR #18 B-11）：
// 词表是 text2token 生成的，token 拼错时 sherpa 不报错、只是永远不命中。
void TestKws::assetsKeywordsAndTokensConsistent()
{
    const QString kwPath = QFINDTESTDATA(
            "../android/assets/models/kws-zipformer-wenetspeech-3.3M/keywords.txt");
    const QString tokPath = QFINDTESTDATA(
            "../android/assets/models/kws-zipformer-wenetspeech-3.3M/tokens.txt");
    QVERIFY2(!kwPath.isEmpty(), "找不到 assets 里的 keywords.txt");
    QVERIFY2(!tokPath.isEmpty(), "找不到 assets 里的 tokens.txt");

    QFile fk(kwPath);
    QFile ft(tokPath);
    QVERIFY(fk.open(QIODevice::ReadOnly));
    QVERIFY(ft.open(QIODevice::ReadOnly));
    const QString kw = QString::fromUtf8(fk.readAll());
    const QString tokensText = QString::fromUtf8(ft.readAll());

    QSet<QString> tokens;
    for (const QString &line : tokensText.split(QLatin1Char('\n'))) {
        const QString first = line.split(QLatin1Char(' ')).value(0).trimmed();
        if (!first.isEmpty())
            tokens.insert(first);
    }

    const QStringList words = KwsLogic::displayWordsFromKeywords(kw);
    QVERIFY2(words.contains(QStringLiteral("小伴小伴")), "assets 的 keywords.txt 里没有唤醒词");
    // 呼救词只收连喊两遍的"救命救命"；单次"救命"不收——电视里喊一声不该拨号（审计 PR #18 A-1）
    QVERIFY2(words.contains(QStringLiteral("救命救命")),
             "assets 的 keywords.txt 里缺呼救词「救命救命」");
    QVERIFY2(!words.contains(QStringLiteral("救命")),
             "assets 的 keywords.txt 不该有单次「救命」");

    // 每行 @ 前面的拼音 token 都要在 tokens.txt 里
    for (const QString &raw : kw.split(QLatin1Char('\n'))) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int at = line.lastIndexOf(QLatin1Char('@'));
        QVERIFY2(at > 0, "keywords.txt 行缺少 @显示词");
        const QStringList parts = line.left(at).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QVERIFY2(!parts.isEmpty(), "keywords.txt 行缺少拼音 token");
        for (const QString &p : parts) {
            if (p.startsWith(QLatin1Char(':')) || p.startsWith(QLatin1Char('#')))
                continue;
            QVERIFY2(tokens.contains(p),
                     qPrintable(QStringLiteral("token 不在 tokens.txt: ") + p));
        }
    }
}

// 连续喂 ms 毫秒，返回第一个非 None 事件；fed 累计喂了多久
static UtteranceGate::Event feedFor(UtteranceGate &gate, bool speech, int ms, int *fed = nullptr)
{
    for (int t = 0; t < ms; t += 100) {
        const auto event = gate.feed(speech, 100);
        if (fed)
            *fed += 100;
        if (event != UtteranceGate::Event::None)
            return event;
    }
    return UtteranceGate::Event::None;
}

void TestKws::gateEndsAfterPause()
{
    using Event = UtteranceGate::Event;
    UtteranceGate gate;
    QCOMPARE(gate.feed(true, 100), Event::None);              // 没 begin 不工作
    gate.begin(8000);
    QCOMPARE(feedFor(gate, false, 7000), Event::None);        // 想了 7 秒才开口
    QCOMPARE(gate.feed(true, 100), Event::Started);
    QCOMPARE(feedFor(gate, true, 1000), Event::None);
    QCOMPARE(feedFor(gate, false, 700), Event::None);         // "明天早上……"中间停顿不算说完
    QCOMPARE(feedFor(gate, true, 1000), Event::None);
    int silence = 0;
    QCOMPARE(feedFor(gate, false, 5000, &silence), Event::Done);
    QCOMPARE(silence, UtteranceGate::kTrailingSilenceMs);
    QCOMPARE(feedFor(gate, true, 20000), Event::None);        // 收尾后只报一次
}

void TestKws::gateNobodySpeaks()
{
    UtteranceGate gate;
    gate.begin(3000);
    int waited = 0;
    QCOMPARE(feedFor(gate, false, 10000, &waited), UtteranceGate::Event::NoSpeech);
    QCOMPARE(waited, 3000);
}

void TestKws::gateCapsEndlessSpeech()
{
    // 电视一直响：必须收尾，而且要在 AssistantVM 等回答的 10 秒之前
    UtteranceGate gate;
    gate.begin(8000);
    QCOMPARE(gate.feed(true, 100), UtteranceGate::Event::Started);
    int spoke = 0;
    QCOMPARE(feedFor(gate, true, 60000, &spoke), UtteranceGate::Event::Done);
    QVERIFY(spoke < 10000);
}

QTEST_MAIN(TestKws)
#include "tst_kws.moc"
