// AG1（W1/W2/W3 review 2026-12-16）：文字建计划的意图+槽位、关怀话术包、
// 以及 system prompt 人设的回归测试。纯逻辑，不需要网络 / 大模型 / Android。

#include <QtTest/QtTest>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "care_phrase_pack.h"
#include "msgsender.h"
#include "plan_intent.h"

class TestAg1Assistant : public QObject
{
    Q_OBJECT

private slots:
    void createPlanFromTypedChinese();
    void doseAndPeriodParsed();
    void colonTimeParsed();
    void unrelatedTextIsNotPlan();
    void confirmationIsNeverEmpty();
    void crisisPhraseAndEscalation();
    void boardFaceMapping();
    void systemPromptIsElderCompanion();
    void evaluationSetFromJson();
    // 2026-12-16 review 点名的 5 个必改项回归。
    void relativeDaysResolveToCorrectDate();
    void weeklyAndMonthlyResolveToSpokenDay();
    void doseKeepsDecimalAndFullDigits();
    void confirmationReflectsFinalRule();
};

#ifndef AG1_CASES_PATH
#define AG1_CASES_PATH ""
#endif

void TestAg1Assistant::createPlanFromTypedChinese()
{
    // review 里点名的那句话必须能在桌面版就解析成提案，不等 AG2。
    const PlanIntent::Result r = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃降压药"), QStringLiteral("2026-12-16"));
    QVERIFY(r.ok);
    QCOMPARE(r.title, QStringLiteral("吃降压药"));
    QCOMPARE(r.time, QStringLiteral("08:00"));
    QCOMPARE(r.ruleKind, QStringLiteral("once"));
    QVERIFY(r.confirmText.contains(QStringLiteral("吃降压药")));
    QVERIFY(r.confirmText.contains(QStringLiteral("对吗")));

    const QVariantMap map = PlanIntent::toMap(r, QStringLiteral("2026-12-16"));
    const QVariantMap rule = map.value(QStringLiteral("rule")).toMap();
    // review："明天"曾被建成今天 08:00，单测还把这个错误结果写成了正确答案。
    // 2026-12-16 的明天是 17 号。
    QCOMPARE(rule.value(QStringLiteral("at")).toString(),
             QStringLiteral("2026-12-17T08:00:00"));
}

void TestAg1Assistant::doseAndPeriodParsed()
{
    const PlanIntent::Result r = PlanIntent::parse(QStringLiteral("每天晚上七点半提醒我吃一片降压药"));
    QVERIFY(r.ok);
    QCOMPARE(r.time, QStringLiteral("19:30"));
    QCOMPARE(r.dose, QStringLiteral("一片"));
    QCOMPARE(r.title, QStringLiteral("吃降压药"));
    QCOMPARE(r.ruleKind, QStringLiteral("daily"));
}

void TestAg1Assistant::colonTimeParsed()
{
    const PlanIntent::Result r = PlanIntent::parse(QStringLiteral("明天8:00提醒我喝水"));
    QVERIFY(r.ok);
    QCOMPARE(r.time, QStringLiteral("08:00"));
    QCOMPARE(r.title, QStringLiteral("喝水"));
}

void TestAg1Assistant::unrelatedTextIsNotPlan()
{
    QVERIFY(!PlanIntent::parse(QStringLiteral("今天天气不错")).ok);
    QVERIFY(!PlanIntent::parse(QStringLiteral("你好，请用一句话介绍你自己。")).ok);
    QVERIFY(!PlanIntent::looksLikeCreate(QStringLiteral("救命")));
}

void TestAg1Assistant::confirmationIsNeverEmpty()
{
    const PlanIntent::Result r = PlanIntent::parse(QStringLiteral("后天早上九点提醒我测血压"));
    QVERIFY(r.ok);
    QVERIFY(!r.confirmText.isEmpty());
    QVERIFY(!r.title.isEmpty());
}

void TestAg1Assistant::crisisPhraseAndEscalation()
{
    QVERIFY(CarePhrase::isCrisis(QStringLiteral("我不舒服，快叫人")));
    QVERIFY(CarePhrase::isCrisis(QStringLiteral("摔倒了，起不来")));
    QVERIFY(!CarePhrase::isCrisis(QStringLiteral("今天想出去走走")));

    const CarePhrase::Phrase p = CarePhrase::forInput(QStringLiteral("救命"), QStringLiteral("张阿姨"));
    QVERIFY(p.crisis);
    QCOMPARE(p.escalation, 3);
    QCOMPARE(p.boardFace, QStringLiteral("sos"));
    QVERIFY(p.text.contains(QStringLiteral("通知家人")));

    // 只升不降：当前已经 3 级时，一句日常话不能把它降回去。
    QCOMPARE(CarePhrase::raiseSAfterAlert(QStringLiteral("今天天气好"), 3), 3);
    QCOMPARE(CarePhrase::raiseSAfterAlert(QStringLiteral("胸口疼"), 1), 3);
    QVERIFY(!CarePhrase::dailyPhrases().isEmpty());
    QVERIFY(!CarePhrase::dailyPhrase(8).isEmpty());
}

void TestAg1Assistant::boardFaceMapping()
{
    QCOMPARE(CarePhrase::faceForBoard(QStringLiteral("sos")), QStringLiteral("sos"));
    QCOMPARE(CarePhrase::faceForBoard(QStringLiteral("listening")), QStringLiteral("listening"));
    QCOMPARE(CarePhrase::faceForBoard(QStringLiteral("未知")), QStringLiteral("idle"));
}

void TestAg1Assistant::systemPromptIsElderCompanion()
{
    MsgSender sender;
    const QString prompt = sender.systemPrompt();
    QVERIFY(prompt.contains(QStringLiteral("颐伴")));
    QVERIFY(prompt.contains(QStringLiteral("老人档案")));
    QVERIFY(prompt.contains(QStringLiteral("二次确认")));
    QVERIFY(!prompt.contains(QStringLiteral("智能眼镜")));

    sender.setProfileContext(QStringLiteral("姓名：张阿姨"));
    QVERIFY(sender.systemPrompt().contains(QStringLiteral("张阿姨")));
    QVERIFY(sender.systemPrompt().contains(QStringLiteral("二次确认")));
}

void TestAg1Assistant::evaluationSetFromJson()
{
    // 截图里点名"30 条评测集"：这里直接读 tests/eval/ag1/cases.json，
    // 每次 ctest 都把 30 条全跑一遍，不是只写在文档里的样例。
    QFile file(QStringLiteral(AG1_CASES_PATH));
    QVERIFY2(file.open(QIODevice::ReadOnly), "AG1_CASES_PATH 未注入或文件不存在");
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    QVERIFY(doc.isObject());
    const QJsonObject root = doc.object();

    int total = 0;
    const QJsonArray create = root.value(QLatin1String("create")).toArray();
    for (const QJsonValue &v : create) {
        const QJsonObject item = v.toObject();
        const QString text = item.value(QLatin1String("text")).toString();
        const PlanIntent::Result r = PlanIntent::parse(text, QStringLiteral("2026-12-16"));
        QVERIFY2(r.ok, qPrintable(QStringLiteral("建计划未识别：") + text));
        QCOMPARE(r.time, item.value(QLatin1String("time")).toString());
        QCOMPARE(r.ruleKind, item.value(QLatin1String("rule")).toString());
        ++total;
    }

    const QJsonArray notCreate = root.value(QLatin1String("not_create")).toArray();
    for (const QJsonValue &v : notCreate) {
        const QString text = v.toString();
        QVERIFY2(!PlanIntent::parse(text).ok, qPrintable(QStringLiteral("无关话误建计划：") + text));
        ++total;
    }

    const QJsonArray crisis = root.value(QLatin1String("crisis")).toArray();
    for (const QJsonValue &v : crisis) {
        const QString text = v.toString();
        QVERIFY2(CarePhrase::isCrisis(text), qPrintable(QStringLiteral("危机话术漏检：") + text));
        QCOMPARE(CarePhrase::forInput(text).escalation, 3);
        ++total;
    }

    const QJsonArray daily = root.value(QLatin1String("daily")).toArray();
    for (const QJsonValue &v : daily) {
        const QString text = v.toString();
        const CarePhrase::Phrase p = CarePhrase::forInput(text);
        QVERIFY2(!p.crisis, qPrintable(QStringLiteral("日常话误判危机：") + text));
        QVERIFY2(!p.text.isEmpty(), qPrintable(QStringLiteral("日常话术为空：") + text));
        ++total;
    }
    QCOMPARE(total, 30);
}

void TestAg1Assistant::relativeDaysResolveToCorrectDate()
{
    // review #2：明天 / 后天必须落在今天之后，而不是今天。
    const QString today = QStringLiteral("2026-12-16");
    const PlanIntent::Result tomorrow = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃降压药"), today);
    QCOMPARE(PlanIntent::toMap(tomorrow, today).value(QStringLiteral("rule")).toMap()
             .value(QStringLiteral("at")).toString(), QStringLiteral("2026-12-17T08:00:00"));

    const PlanIntent::Result dayAfter = PlanIntent::parse(
        QStringLiteral("后天早上九点提醒我测血压"), today);
    QCOMPARE(PlanIntent::toMap(dayAfter, today).value(QStringLiteral("rule")).toMap()
             .value(QStringLiteral("at")).toString(), QStringLiteral("2026-12-18T09:00:00"));

    const PlanIntent::Result todayOnly = PlanIntent::parse(
        QStringLiteral("今天下午三点提醒我喝水"), today);
    QCOMPARE(PlanIntent::toMap(todayOnly, today).value(QStringLiteral("rule")).toMap()
             .value(QStringLiteral("at")).toString(), QStringLiteral("2026-12-16T15:00:00"));
}

void TestAg1Assistant::weeklyAndMonthlyResolveToSpokenDay()
{
    // review #3：每周一 / 每月 15 号不能落成今天的星期和日期。
    const QString today = QStringLiteral("2026-12-16");  // 周三
    const PlanIntent::Result weekly = PlanIntent::parse(
        QStringLiteral("每周一早上八点提醒我吃药"), today);
    QCOMPARE(weekly.ruleKind, QStringLiteral("weekly"));
    QCOMPARE(weekly.weekday, 1);
    QCOMPARE(weekly.title, QStringLiteral("吃药"));
    const QVariantMap wr = PlanIntent::toMap(weekly, today).value(QStringLiteral("rule")).toMap();
    QCOMPARE(wr.value(QStringLiteral("weekdays")).toList().value(0).toInt(), 1);
    QVERIFY(weekly.whenText.contains(QStringLiteral("每周一")));

    const PlanIntent::Result monthly = PlanIntent::parse(
        QStringLiteral("每月15号晚上七点半提醒我吃药"), today);
    QCOMPARE(monthly.ruleKind, QStringLiteral("monthly"));
    QCOMPARE(monthly.monthDay, 15);
    QCOMPARE(monthly.title, QStringLiteral("吃药"));
    const QVariantMap mr = PlanIntent::toMap(monthly, today).value(QStringLiteral("rule")).toMap();
    QCOMPARE(mr.value(QStringLiteral("day")).toInt(), 15);
    QVERIFY(monthly.whenText.contains(QStringLiteral("每月15号")));
}

void TestAg1Assistant::doseKeepsDecimalAndFullDigits()
{
    // review #4：1.5 片不能变 15 片，250 毫升不能变 50 毫升。
    const PlanIntent::Result decimal = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃1.5片降压药"));
    QVERIFY(decimal.ok);
    QCOMPARE(decimal.dose, QStringLiteral("1.5片"));
    QCOMPARE(decimal.title, QStringLiteral("吃降压药"));

    const PlanIntent::Result large = PlanIntent::parse(
        QStringLiteral("每天上午十点提醒我喝250毫升水"));
    QVERIFY(large.ok);
    QCOMPARE(large.dose, QStringLiteral("250毫升"));
    QCOMPARE(large.title, QStringLiteral("喝水"));
}

void TestAg1Assistant::confirmationReflectsFinalRule()
{
    // review 建议：确认文案由最终写入的规则生成，说的和存的一致。
    const QString today = QStringLiteral("2026-12-16");
    const PlanIntent::Result r = PlanIntent::parse(
        QStringLiteral("每周三下午两点提醒我吃一片药"), today);
    QVERIFY(r.ok);
    QCOMPARE(r.weekday, 3);
    QVERIFY2(r.whenText.contains(QStringLiteral("每周三")), qPrintable(r.whenText));
    QVERIFY(r.whenText.contains(QStringLiteral("14点")));
    QVERIFY(r.confirmText.contains(r.whenText));
    QVERIFY(r.confirmText.contains(r.dose));
}

QTEST_MAIN(TestAg1Assistant)
#include "tst_ag1_assistant.moc"
