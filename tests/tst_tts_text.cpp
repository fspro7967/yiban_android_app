#include <QtTest>
#include <QFile>
#include <QHash>

#include "tts_text.h"

// 自带声音的文字处理。模型先按词、再逐字查 lexicon.txt，这里锁两件事：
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
    row("量血压。八点一刻", "凉血压。八点仪刻。");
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
    row("维生素B2片。1片", "维生素必2片。仪片。");
    row("维生素B1片。2片", "维生素必1片。两片。");
    row("第2次", "第2次。");
    row("第 1 次", "第1 次。");
    row("21片", "21片。");
    // 不
    row("不要空腹，不用着急", "醭要空腹，醭用着急。");
    row("不吃辣", "不吃辣。");
    // 词典里有的词不动
    row("睡觉", "睡觉。");
    row("听音乐", "听音乐。");
    // 区间：横线、波浪线模型不念，"1-2片"会听成"一二片"
    row("一次1-2片", "仪次1到两片。");
    row("每天2~3次", "每天2到3次。");
    row("8点-9点", "8点到9点。");
    row("每次100-200mg", "每次100到200毫克。");
    row("每次5mg-10mg", "每次5毫克到10毫克。");
    row("1片-2片", "仪片到两片。");
    row("0.5-1片", "0.5到仪片。");
    row("体温36.5℃-37.2℃", "体温36.5度到37.2度。");
    row("血压120-140", "血压120到140。");
    row("3-5天", "3到5天。");
    // 不是区间：横线只是停顿
    row("早上8点 - 1片", "早上8点，仪片。");
    row("早上8点——2片", "早上8点，两片。");
    row("维生素B12 - 1片", "维生素必12，仪片。");
    row("阿司匹林100 - 1片", "阿司匹林100，仪片。");
    row("12-26上午复查", "12月26日上午复查。");
    row("12-26 8点", "12月26日 8点。");
    row("2026-12-26", "2026-12-26。");
    row("020-8711", "020-8711。");
    // 单位、字母：不换的话会被直接跳过
    row("100mg", "100毫克。");
    row("0.5 g", "0.5克。");
    row("喝200ML水", "喝200毫升水。");
    row("血糖6.1mmol/L", "血糖6.1毫摩尔每升。");
    row("38点5℃", "38点5度。");
    row("血氧95%", "血氧百分之95。");
    row("做CT", "做西替。");
    // 得、地、量
    row("您睡得好吗？", "您睡的好吗？");
    row("我记得", "我记得。");
    row("慢慢地走", "慢慢的走。");
    row("院长一点来查房", "院长亿点来查房。");
    row("老太太长胖了", "老太太长胖了。");
    row("请教您一件事", "请教您仪件事。");
    row("我教您", "我交您。");
    row("时间太长了", "时间太常了。");
    row("要多长时间？", "要多常时间？");
    row("天天地铁", "天天地铁。");
    row("量体温", "凉体温。");
    row("剂量一下子加大", "剂量仪下子加大。");
    // 标点
    row("一片 · 饭后", "仪片，饭后。");
    row("吃药了吗？", "吃药了吗？");
    row("钙片（饭后）、水；衣服", "钙片，饭后、水，衣服。");
    row("吃药（饭后）。", "吃药，饭后。");
    // 时刻和急救电话
    row("2点30分量血压", "两点30分凉血压。");
    row("下午2点", "下午两点。");
    row("12点", "12点。");
    row("2点5片", "2点5片。");
    row("2点5分钟", "2点5分钟。");
    row("第2点，少吃盐", "第2点，少吃盐。");
    row("拨打 120", "拨打幺二零。");
    row("血压120", "血压120。");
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
    row("一片", "yi2 pian4");
    row("一颗", "yi4 ke1");
    row("一个", "yi2 ge4");
    row("不用", "bu2 yong4");
    row("不能", "bu4 neng2");
    row("睡觉", "shui4 jiao4");
    row("午觉", "wu3 jiao4");
    row("音乐", "yin1 yue4");
    row("银行", "yin2 hang2");
    row("重新", "chong2 xin1");
    row("便宜", "pian2 yi");
    row("觉得", "jue2 de");
    row("记得", "ji4 de");
    row("大夫", "dai4 fu1");
    row("长时间", "chang2 shi2 jian1");
    row("睡得好", "shui4 de hao3");
    row("慢慢地", "man4 man4 de");
    row("量体温", "liang2 ti3 wen1");
    row("教您", "jiao1 nin2");
    // 字母名
    row("A", "ei2");
    row("B", "bi4");
    row("CT", "xi1 ti4");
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
            lexicon.insert(word, parts.join(u' '));
        }
    }

    QFETCH(QString, text);
    QFETCH(QString, expected);
    QStringList actual;
    QString spoken = TtsText::forOfflineVoice(text);
    spoken.chop(1);   // 补上的句号
    // 和引擎一样取最长的词，没有词条就逐字
    for (qsizetype i = 0; i < spoken.size();) {
        qsizetype len = qMin<qsizetype>(10, spoken.size() - i);
        while (len > 1 && !lexicon.contains(spoken.mid(i, len)))
            --len;
        actual << lexicon.value(spoken.mid(i, len), QStringLiteral("?"));
        i += len;
    }
    QCOMPARE(actual.join(u' '), expected);
}

QTEST_GUILESS_MAIN(TestTtsText)
#include "tst_tts_text.moc"
