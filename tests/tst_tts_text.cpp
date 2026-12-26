#include <QtTest>
#include <QFile>
#include <QHash>

#include "tts_text.h"

// 离线播报的文字处理。模型逐字查 lexicon.txt，这里锁两件事：
//   * 哪些字该换、哪些不该换（"一片"变调，"星期一""第一次"不变）；
//   * 换上去的字在仓库这份词典里真的是想要的读音。
class TestTtsText : public QObject
{
    Q_OBJECT
private slots:
    void rewrites_data();
    void rewrites();
    void readings_data();
    void readings();
};

void TestTtsText::rewrites_data()
{
    QTest::addColumn<QString>("in");
    QTest::addColumn<QString>("out");
    const auto row = [](const char *in, const char *out) {
        QTest::newRow(in) << QString::fromUtf8(in) << QString::fromUtf8(out);
    };
    row("吃降压药。一次一片", "吃降压药。仪次仪片。");
    row("一天一次，一次一颗", "亿天仪次，仪次亿颗。");
    row("每周一次", "每周仪次。");
    row("量血压。八点一刻", "量血压。八点仪刻。");
    // 不变调
    row("星期一", "星期一。");
    row("周一下午复查", "周一下午复查。");
    row("礼拜一起床抽血", "礼拜一起床抽血。");
    row("初一下午", "初一下午。");
    row("每礼拜一次", "每礼拜仪次。");
    row("统一定在上午", "统一定在上午。");
    row("第一次", "第一次。");
    row("十一片", "十一片。");
    row("二十一天", "二十一天。");
    row("一月一日", "一月一日。");
    // 小数里的"一"念本音，时刻里的变调
    row("一点五片", "一点五片。");
    row("零点一片", "零点一片。");
    row("一点吃药", "亿点吃药。");
    row("一点五十吃药", "亿点五十吃药。");
    // 量词前的数字
    row("1片", "仪片。");
    row("每次2粒", "每次两粒。");
    row("2 片", "两片。");
    row("12片", "12片。");
    row("1.5片", "1.5片。");
    row("0.1片", "0.1片。");
    row("1/2片", "半片。");
    row("1 / 2 片", "半 片。");
    row("3/4片", "4分之3片。");
    row("三分之一片", "三分之一片。");
    // 药名和序数里的数字不是剂量
    row("维生素B2片。1片", "维生素B2片。仪片。");
    row("维生素B1片。2片", "维生素B1片。两片。");
    row("第2次", "第2次。");
    row("第 1 次", "第1 次。");
    row("21片", "21片。");
    // 不
    row("不要空腹，不用着急", "醭要空腹，醭用着急。");
    row("不吃辣", "不吃辣。");
    // 多音字
    row("睡觉", "睡叫。");
    row("听音乐", "听音月。");
    // 标点
    row("一片 · 饭后", "仪片，饭后。");
    row("吃药了吗？", "吃药了吗？");
    row("  ", "");
}

void TestTtsText::rewrites()
{
    QFETCH(QString, in);
    QFETCH(QString, out);
    QCOMPARE(TtsText::forOfflineVoice(in), out);
}

void TestTtsText::readings_data()
{
    QTest::addColumn<QString>("text");
    QTest::addColumn<QString>("expected");
    const auto row = [](const char *text, const char *expected) {
        QTest::newRow(text) << QString::fromUtf8(text) << QString::fromLatin1(expected);
    };
    // 声母 ^ 是模型的零声母
    row("一片", "^i2 pian4");
    row("一颗", "^i4 ke1");
    row("不用", "bu2 ^iong4");
    row("睡觉", "shuei4 jiao4");
    row("午觉", "^u3 jiao4");
    row("音乐", "^in1 ^ve4");
    row("银行", "^in2 hang2");
    row("重新", "chong2 xin1");
    row("便宜", "pian2 ^i2");
    row("觉得", "jve2 de5");
    row("记得", "ji4 de5");
    row("大夫", "dai4 fu1");
    row("长时间", "chang2 shiii2 jian1");
}

void TestTtsText::readings()
{
    static QHash<QString, QString> lexicon;
    if (lexicon.isEmpty()) {
        QFile file(QStringLiteral(TTS_LEXICON_PATH));
        QVERIFY2(file.open(QIODevice::ReadOnly), TTS_LEXICON_PATH);
        while (!file.atEnd()) {
            QStringList parts = QString::fromUtf8(file.readLine()).simplified().split(u' ');
            const QString word = parts.takeFirst();
            parts.removeAll(QStringLiteral("#0"));
            if (word.size() == 1)
                lexicon.insert(word, parts.join(QString()));
        }
    }

    QFETCH(QString, text);
    QFETCH(QString, expected);
    QStringList actual;
    QString spoken = TtsText::forOfflineVoice(text);
    spoken.chop(1);   // 补上的句号
    for (const QChar c : spoken)
        actual << lexicon.value(c, QStringLiteral("?"));
    QCOMPARE(actual.join(u' '), expected);
}

QTEST_GUILESS_MAIN(TestTtsText)
#include "tst_tts_text.moc"
