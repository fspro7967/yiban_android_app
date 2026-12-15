#include <QtTest>

#include "kws_logic.h"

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
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("快救命啊")));
    QVERIFY(KwsLogic::containsSosWord(QStringLiteral("救命，我摔倒了")));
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

QTEST_MAIN(TestKws)
#include "tst_kws.moc"
