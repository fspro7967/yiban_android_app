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
    // 2026-12-19 review 二轮：P0/P1 回归，先补红测再改代码。
    void crisisWordListHasPositivesAndNegatives(); // B-10 正反例
    void weeklySynonymsAndMultipleDays();          // 每星期三/每礼拜五/星期天/每周一三五
    void doseHalfAndFullWidthPeriod();             // 一片半 / 1。5 / .5片
    void removeOnlyMatchedSpan();                  // 只删一处，不删所有同字
    void clarifyWhenWeekdayOrMonthDayMissing();    // 每周/每月没说哪天要反问
    void eveningAndDayAfterTomorrow();             // 今晚/明晚差12小时、大后天
    void dotTimeAndNotMinuteFromDose();            // 8.30 / 八点两片
    void mockSystemPromptHasNoNotifyPromise();    // 规则3不再承诺通知家人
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
    // B-10：命中后只"先问一句"，不再承诺"这就通知家人"。
    QVERIFY(p.text.contains(QStringLiteral("要不要")));
    QVERIFY(!p.text.contains(QStringLiteral("这就通知")));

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
    // 原来这里写 QVERIFY(confirmText.contains(dose))，dose 为空时恒为真、测不出东西。
    // 先断言 dose 解析正确，再断言它出现在确认文案里。
    QCOMPARE(r.dose, QStringLiteral("一片"));
    QVERIFY2(r.confirmText.contains(r.dose), qPrintable(r.confirmText));
}

void TestAg1Assistant::crisisWordListHasPositivesAndNegatives()
{
    // B-10：上一版漏掉、这次必须补的危机话。
    const QStringList mustHit {
        QStringLiteral("心口疼"), QStringLiteral("我不想活了"),
        QStringLiteral("摔了一跤"), QStringLiteral("喘不过气")
    };
    for (const QString &text : mustHit)
        QVERIFY2(CarePhrase::isCrisis(text), qPrintable(QStringLiteral("危机话漏检：") + text));

    // R-5（三轮复核）：报告点名的漏报，原话会发给第三方模型，必须拦下。
    // 每类给 5 种以上不同说法，避免照抄单条例句。
    const QStringList r5MustHit {
        // 摔倒
        QStringLiteral("我摔倒在厕所了"), QStringLiteral("我摔了"), QStringLiteral("滑倒了"),
        QStringLiteral("我跌倒了"), QStringLiteral("我摔在地板上"),
        // 胸口 / 呼吸
        QStringLiteral("胸闷"), QStringLiteral("喘不上来气"), QStringLiteral("透不过气"),
        QStringLiteral("我胸口闷得慌"), QStringLiteral("喘不过气来"),
        // 误服 / 轻生
        QStringLiteral("我吃错药了"), QStringLiteral("我把安眠药全吃了"), QStringLiteral("我想死"),
        QStringLiteral("我不想活了"), QStringLiteral("我活不下去了"),
        // 其他危象
        QStringLiteral("我动不了了"), QStringLiteral("我昏倒了"), QStringLiteral("我中风了"),
        QStringLiteral("叫救护车"), QStringLiteral("煤气漏了"), QStringLiteral("吐血了"),
        QStringLiteral("快来人"), QStringLiteral("来人啊"),
        // 新引入漏报：排除词只在紧挨时生效，句中有胸口/坐不该整句放行
        QStringLiteral("我不舒服，坐着也不行"), QStringLiteral("我胸口不舒服，坐着喘")
    };
    for (const QString &text : r5MustHit)
        QVERIFY2(CarePhrase::isCrisis(text), qPrintable(QStringLiteral("R-5 危机话漏检：") + text));

    // 上一版误报、这次必须放行的日常话（"最多多问一句，不自动拨号"）。
    const QStringList mustNotHit {
        QStringLiteral("这鞋穿着不舒服"), QStringLiteral("带来人参"),
        QStringLiteral("我没有不舒服"), QStringLiteral("救命稻草"),
        QStringLiteral("今天天气不错")
    };
    for (const QString &text : mustNotHit)
        QVERIFY2(!CarePhrase::isCrisis(text), qPrintable(QStringLiteral("日常话误判危机：") + text));

    // R-5 新引入误报：止疼药/头疼粉/心疼孙子，以及提醒吃药不能问"要不要叫家人"。
    const QStringList r5MustNotHit {
        QStringLiteral("每天早上八点提醒我吃止疼药"), QStringLiteral("我心疼孙子"),
        QStringLiteral("头疼粉放哪了"), QStringLiteral("这双鞋穿着不舒服"),
        QStringLiteral("我没有不舒服"), QStringLiteral("今天天气好不好")
    };
    for (const QString &text : r5MustNotHit)
        QVERIFY2(!CarePhrase::isCrisis(text), qPrintable(QStringLiteral("R-5 日常话误判危机：") + text));
}

void TestAg1Assistant::weeklySynonymsAndMultipleDays()
{
    const QString today = QStringLiteral("2026-12-16");
    // "每星期三 / 每礼拜五 / 星期天" 都要当 weekly，不能落成每天（评审 P0-3）。
    const QStringList weeklySayings {
        QStringLiteral("每星期三早上八点提醒我吃药"),
        QStringLiteral("每礼拜五早上八点提醒我吃药"),
        QStringLiteral("星期天早上八点提醒我吃药")
    };
    for (const QString &saying : weeklySayings) {
        const PlanIntent::Result r = PlanIntent::parse(saying, today);
        QVERIFY2(r.ok, qPrintable(QStringLiteral("未识别：") + saying));
        QCOMPARE(r.ruleKind, QStringLiteral("weekly"));
        QVERIFY2(!r.whenText.contains(QStringLiteral("每天")), qPrintable(r.whenText));
        QVERIFY2(!r.confirmText.contains(QStringLiteral("每星期吃药")), qPrintable(r.confirmText));
    }
    const PlanIntent::Result sun = PlanIntent::parse(QStringLiteral("星期天早上八点提醒我吃药"), today);
    QCOMPARE(sun.weekday, 7);

    // "每周一三五"要存三天，不能只存周一。
    const PlanIntent::Result multi = PlanIntent::parse(
        QStringLiteral("每周一三五早上八点提醒我吃药"), today);
    QVERIFY(multi.ok);
    QCOMPARE(multi.weekdays.size(), 3);
    QVERIFY(multi.weekdays.contains(1));
    QVERIFY(multi.weekdays.contains(3));
    QVERIFY(multi.weekdays.contains(5));
    const QVariantList ruleDays = PlanIntent::toMap(multi, today).value(QStringLiteral("rule"))
                                      .toMap().value(QStringLiteral("weekdays")).toList();
    QCOMPARE(ruleDays.size(), 3);
}

void TestAg1Assistant::doseHalfAndFullWidthPeriod()
{
    // "一片半"不能被截成"一片"、"吃半降压药"（评审 P0-4）。
    const PlanIntent::Result half = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃一片半降压药"));
    QVERIFY(half.ok);
    QCOMPARE(half.dose, QStringLiteral("一片半"));
    QCOMPARE(half.title, QStringLiteral("吃降压药"));

    // 全角句号"1。5片"、".5片"都不能变 15 / 5 片。
    const PlanIntent::Result full = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃1。5片降压药"));
    QVERIFY(full.ok);
    QCOMPARE(full.dose, QStringLiteral("1.5片"));

    const PlanIntent::Result leading = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃.5片降压药"));
    QVERIFY(leading.ok);
    QCOMPARE(leading.dose, QStringLiteral("0.5片"));
}

void TestAg1Assistant::removeOnlyMatchedSpan()
{
    // 评审 P0-5："按位置删字"，不要 QString::remove 把所有同字删掉。
    const PlanIntent::Result dose = PlanIntent::parse(
        QStringLiteral("每周一早上八点提醒我吃一片药"));
    QVERIFY(dose.ok);
    QCOMPARE(dose.dose, QStringLiteral("一片"));   // 剂量不能被"删一周的'一'"带走
    QCOMPARE(dose.title, QStringLiteral("吃药"));

    const PlanIntent::Result hour = PlanIntent::parse(
        QStringLiteral("每周一早上十一点提醒我吃药"));
    QVERIFY(hour.ok);
    QCOMPARE(hour.time, QStringLiteral("11:00"));  // "十一"不能被删成"十"

    const PlanIntent::Result drug = PlanIntent::parse(
        QStringLiteral("每周二早上八点提醒我吃二甲双胍"));
    QVERIFY(drug.ok);
    QCOMPARE(drug.title, QStringLiteral("吃二甲双胍")); // 药名里的"二"不能被删
}

void TestAg1Assistant::clarifyWhenWeekdayOrMonthDayMissing()
{
    // 没说哪天的"每周/每月"要反问，不拿今天顶替（评审意见二.2）。
    const QString today = QStringLiteral("2026-12-16");  // 周三
    const PlanIntent::Result weekly = PlanIntent::parse(
        QStringLiteral("每周早上八点提醒我吃药"), today);
    QVERIFY(weekly.ok);
    QVERIFY(weekly.needsClarify);
    QVERIFY(weekly.confirmText.contains(QStringLiteral("星期几")));
    const QVariantList days = PlanIntent::toMap(weekly, today).value(QStringLiteral("rule"))
                                  .toMap().value(QStringLiteral("weekdays")).toList();
    QVERIFY(days.isEmpty());   // 不能拿今天(周三)顶替

    const PlanIntent::Result monthly = PlanIntent::parse(
        QStringLiteral("每月早上八点提醒我吃药"), today);
    QVERIFY(monthly.ok);
    QVERIFY(monthly.needsClarify);
    QCOMPARE(PlanIntent::toMap(monthly, today).value(QStringLiteral("rule"))
             .toMap().value(QStringLiteral("day")).toInt(), 0);
}

void TestAg1Assistant::eveningAndDayAfterTomorrow()
{
    const QString today = QStringLiteral("2026-12-16");
    // "今晚八点/明晚八点"差 12 小时：应是 20:00，不是 08:00。
    const PlanIntent::Result tonight = PlanIntent::parse(
        QStringLiteral("今晚八点提醒我吃药"), today);
    QVERIFY(tonight.ok);
    QCOMPARE(tonight.time, QStringLiteral("20:00"));
    const PlanIntent::Result tomorrowNight = PlanIntent::parse(
        QStringLiteral("明晚八点提醒我吃药"), today);
    QVERIFY(tomorrowNight.ok);
    QCOMPARE(tomorrowNight.time, QStringLiteral("20:00"));
    QCOMPARE(PlanIntent::toMap(tomorrowNight, today).value(QStringLiteral("rule"))
             .toMap().value(QStringLiteral("at")).toString(), QStringLiteral("2026-12-17T20:00:00"));

    // "大后天"应是 +3 天，不是后天 +2。
    const PlanIntent::Result bigAfter = PlanIntent::parse(
        QStringLiteral("大后天早上九点提醒我吃药"), today);
    QVERIFY(bigAfter.ok);
    QCOMPARE(PlanIntent::toMap(bigAfter, today).value(QStringLiteral("rule"))
             .toMap().value(QStringLiteral("at")).toString(), QStringLiteral("2026-12-19T09:00:00"));
}

void TestAg1Assistant::dotTimeAndNotMinuteFromDose()
{
    // "8.30"是 8 点 30 分，标题不能残留 ".30"。
    const PlanIntent::Result dot = PlanIntent::parse(QStringLiteral("明天8.30提醒我喝水"));
    QVERIFY(dot.ok);
    QCOMPARE(dot.time, QStringLiteral("08:30"));
    QCOMPARE(dot.title, QStringLiteral("喝水"));

    // "八点两片"里的"两"是剂量，不能被当成 08:02。
    const PlanIntent::Result dose = PlanIntent::parse(
        QStringLiteral("明天早上八点提醒我吃两片药"));
    QVERIFY(dose.ok);
    QCOMPARE(dose.time, QStringLiteral("08:00"));
    QCOMPARE(dose.dose, QStringLiteral("两片"));
}

void TestAg1Assistant::mockSystemPromptHasNoNotifyPromise()
{
    // 规则3：模型不得承诺"我这就通知家人"（评审 P0-1 / A-5）。
    MsgSender sender;
    const QString prompt = sender.systemPrompt();
    QVERIFY(!prompt.contains(QStringLiteral("我这就通知家人")));
    QVERIFY(prompt.contains(QStringLiteral("要不要我帮您叫家人")));
}

QTEST_MAIN(TestAg1Assistant)
#include "tst_ag1_assistant.moc"
