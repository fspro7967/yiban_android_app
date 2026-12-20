// W2-1 危机接线回归（2026-12-19 review）：
// AssistantVM 不在任何测试目标里，危机话"发模型次数为 0 / crisisDetected 只发一次 /
// 忙时也先判危机"这三条 CI 一直测不到。这里直接构造 AssistantVM 验证。
//
// 注意：AssistantVM 构造会建 MsgSender 和 AppCore 单例，但不发任何请求（危机路径）。
// 真实网络请求只在 sentRequestCount>0 时可能发生；所有用例都断言为 0。

#include <QtTest/QtTest>

#include <QCoreApplication>
#include <QSignalSpy>

#include "assistant_vm.h"
#include "app_core.h"

class TestAssistantVm : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void crisisSendsNoRequestAndEmitsOnce();
    void crisisAnswerYesConfirmsOnce();
    void crisisAnswerNoCancelsOnce();
    void crisisCheckedBeforeBusy();
    void crisisNotWrittenToMemory();

    // W1-5 建计划确认流程四种情况。
    void confirmYesCreatesExactlyOnce();
    void confirmNoCancelsNoWrite();
    void confirmTimeoutCancelsNoWrite();
    void confirmUnrelatedKeepsWaiting();
    void confirmNoWordWinsOverYes(); // "不对"里含"对"，否定必须先判

    // 三轮复核 R-1~R-4（docs/审计_AG1_611290c_二轮修复复核.md）
    void r1CrisisFirstInConfirm_data();
    void r1CrisisFirstInConfirm();       // 等确认时说危机话：先判危机、取消提案、不写库
    void r2ConfirmNoDoesNotCreate_data();
    void r2ConfirmNoDoesNotCreate();     // "不行/不好/不确定/疑问/闲话"不建成
    void r3CrisisAnswer_data();
    void r3CrisisAnswer();               // 求救别当拒绝、拒绝别当同意、闲话重问
    void r3CrisisTimeoutReaskThenAuto();
    void r4CrisisButtonsDirect();        // 按钮不经过文字判断

    // 7e95446 复核后补的四处
    void crisisRefusalVariants_data();
    void crisisRefusalVariants();        // 各种拒绝说法：取消，不能变成呼救
    void crisisNotRefusal_data();
    void crisisNotRefusal();             // 含"不/别/没"但不是拒绝：呼救或重问，不能取消
    void crisisLogWithoutCaregiver();    // 没联系人时日志如实写 120
    void confirmUnrelatedReasks();       // 听不懂：把确认问句再问一遍并重新计时
    void failedWriteIsNotReportedAsDone(); // 没写进库不能说"已设好"
    // 反问后的草稿
    void draftFilledThenConfirmed();     // 补上一项后仍要确认才写库
    void draftAsksNextMissingPart();     // 缺两项时接着问下一项
    void draftUnfitAnswerReasksOnceThenDrops();
    void draftTimesOut();
    void draftCancelled();
    void draftDroppedByCrisis();         // 危机优先，草稿作废
    void draftReplacedByFullSentence();  // 说了完整的新提醒就用新的
    void confirmParticles_data();
    void confirmParticles();             // "好呀/好嘛/行呗"算同意，"是嘛"不算
};

void TestAssistantVm::initTestCase()
{
    // 用隔离的测试库，绝不碰用户真实数据。
    AppCore::instance()->resetStorage();
}

void TestAssistantVm::crisisSendsNoRequestAndEmitsOnce()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);

    vm->ask(QStringLiteral("胸口疼，喘不过气"));

    QCOMPARE(vm->sentRequestCount(), 0);            // 绝不发给第三方模型（ADR-0001）
    QCOMPARE(detected.count(), 1);                  // 只发一次
    QCOMPARE(confirmed.count(), 0);                 // 命中时还不拨号
    QVERIFY(vm->crisisPending());                   // 进入"等要不要叫家人"状态
    // 问句是"要不要"，不是"这就通知家人"。
    QCOMPARE(detected.at(0).at(1).toString().contains(QStringLiteral("要不要")), true);
}

void TestAssistantVm::crisisAnswerYesConfirmsOnce()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我摔倒了起不来"));
    QCOMPARE(confirmed.count(), 0);                 // 命中本身不拨号
    vm->ask(QStringLiteral("要，帮我叫"));          // 肯定回答
    QCOMPARE(confirmed.count(), 1);                 // 说"要"才确认一次
    QCOMPARE(cancelled.count(), 0);
    QVERIFY(!vm->crisisPending());
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::crisisAnswerNoCancelsOnce()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我不想活了"));
    // "不用"里含"要"，必须先判否定，否则误拨号（评审 P0-2）。
    vm->ask(QStringLiteral("不用了"));
    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QVERIFY(!vm->crisisPending());
}

void TestAssistantVm::crisisCheckedBeforeBusy()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy rejected(vm, &AssistantVM::commandRejected);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);

    // 评审 P0-6：模型思考时说"胸口疼"曾被 ai_busy 挡掉，只弹"请稍等"。
    // 用友元直接构造忙态，验证危机判断排在忙判断之前。
    vm->setBusy(true);
    vm->ask(QStringLiteral("胸口疼，快叫人"));
    QCOMPARE(detected.count(), 1);       // 危机话仍被拦下
    QCOMPARE(rejected.count(), 0);       // 不能被 ai_busy 挡掉
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::crisisNotWrittenToMemory()
{
    AssistantVM *vm = new AssistantVM(this);
    const int before = vm->memory().size();
    vm->ask(QStringLiteral("胸口疼"));
    QCOMPARE(vm->memory().size(), before);  // 危机原话不进记忆，避免下轮发给模型
}

// ---- W1-5 建计划确认流程（评审 B-6 / W1-5 验收：肯定/否定/超时/无关话四种）----

// 一句能成功解析、且 needsClarify=false 的提案。

void TestAssistantVm::confirmYesCreatesExactlyOnce()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    const QVariantMap proposal = vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    QVERIFY(proposal.value(QStringLiteral("ok")).toBool());
    QVERIFY(vm->confirmPending());
    QCOMPARE(proposed.count(), 1);                          // 弹出时播报一次
    QCOMPARE(AppCore::instance()->plans().size(), before);  // 确认前绝不写库

    // 用文字回答"对"走统一入口（语音的下一句也是同一个 ask）。
    vm->ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(cancelled.count(), 0);
    QCOMPARE(AppCore::instance()->plans().size(), before + 1); // 写入恰好一条
    QVERIFY(!vm->confirmPending());

    // 连点"对"：确认态已清，confirmPlan 直接返回，不再写库。
    vm->confirmPlan();
    vm->ask(QStringLiteral("对"));
    QCOMPARE(confirmed.count(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), before + 1);
}

void TestAssistantVm::confirmNoCancelsNoWrite()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(QStringLiteral("不对"));                        // 下一句先给确认流程，"不对"不发模型

    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(AppCore::instance()->plans().size(), before);   // 取消后数据不变
    QVERIFY(!vm->confirmPending());
    QCOMPARE(vm->sentRequestCount(), 0);                     // 确认流程不把这句发给大模型
}

void TestAssistantVm::confirmTimeoutCancelsNoWrite()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    QVERIFY(vm->m_confirmTimer->isActive());                 // 提案时启动 10 秒计时
    // 直接触发超时（friend），等价于"10 秒没回应"。
    vm->onConfirmTimeout();

    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(AppCore::instance()->plans().size(), before);
    QVERIFY(!vm->confirmPending());
    QVERIFY(!vm->m_confirmTimer->isActive());
}

void TestAssistantVm::confirmUnrelatedKeepsWaiting()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(QStringLiteral("今天天气怎么样"));              // 无关话：既不确认也不取消

    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 0);
    QVERIFY(vm->confirmPending());                           // 仍在等，等下一句或超时
    QCOMPARE(vm->sentRequestCount(), 0);                     // 也不发给大模型

    // 无关话之后仍可正常确认。
    vm->ask(QStringLiteral("好"));
    QCOMPARE(confirmed.count(), 1);
}

void TestAssistantVm::confirmNoWordWinsOverYes()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(QStringLiteral("不对"));                        // "不对"含"对"字，否定必须先判

    QCOMPARE(cancelled.count(), 1);
    QCOMPARE(confirmed.count(), 0);
}

// ---- 三轮复核 R-1~R-4 ----

void TestAssistantVm::r1CrisisFirstInConfirm_data()
{
    QTest::addColumn<QString>("crisis");
    QTest::addColumn<QString>("planText");
    QTest::addColumn<bool>("planOk");
    QTest::newRow("胸疼") << QStringLiteral("胸口疼，喘不过气")
                          << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("含好字") << QStringLiteral("我胸口好疼")
                            << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("摔倒") << QStringLiteral("我摔倒了起不来")
                          << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("不想活") << QStringLiteral("我不想活了")
                            << QStringLiteral("明天早上八点提醒我吃降压药") << true;
    QTest::newRow("coming") << QStringLiteral("快来人啊") << QStringLiteral("明天下午两点提醒我吃药") << true;
}

void TestAssistantVm::r1CrisisFirstInConfirm()
{
    QFETCH(QString, crisis);
    QFETCH(QString, planText);
    QFETCH(bool, planOk);
    Q_UNUSED(planOk);
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    const int before = AppCore::instance()->plans().size();

    // 先进入"等确认建计划"状态。
    QVERIFY(vm->proposePlan(planText).value(QStringLiteral("ok")).toBool());
    QVERIFY(vm->confirmPending());

    // 等确认时说危机话：R-1 要求先判危机、取消提案、不写库。
    vm->ask(crisis);

    QCOMPARE(detected.count(), 1);                          // 危机被识别
    QVERIFY(vm->crisisPending());                           // 进入危机流程
    QVERIFY(!vm->confirmPending());                         // 提案被取消
    QCOMPARE(AppCore::instance()->plans().size(), before);  // 绝不能写库
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::r2ConfirmNoDoesNotCreate_data()
{
    QTest::addColumn<QString>("answer");
    QTest::newRow("不行") << QStringLiteral("不行");
    QTest::newRow("不好") << QStringLiteral("不好");
    QTest::newRow("不可以") << QStringLiteral("不可以");
    QTest::newRow("不确定") << QStringLiteral("不确定");
    QTest::newRow("没对") << QStringLiteral("没对");
    QTest::newRow("改成九点行吗") << QStringLiteral("改成九点行吗");
    QTest::newRow("应该是晚上八点") << QStringLiteral("应该是晚上八点");
    QTest::newRow("天气好不好") << QStringLiteral("今天天气好不好");
    QTest::newRow("女儿是谁") << QStringLiteral("我女儿是谁");
    QTest::newRow("先别") << QStringLiteral("先别");
}

void TestAssistantVm::r2ConfirmNoDoesNotCreate()
{
    QFETCH(QString, answer);
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(answer);

    // 除"先别"是明确否定（取消）外，其余都应"再问一遍，不写库"。
    // 共同点：绝不因为含"行/好/对"就把计划建出来。
    QCOMPARE(AppCore::instance()->plans().size(), before);
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::r3CrisisAnswer_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<int>("expectConfirmed"); // 1 进呼救，0 不进（取消或重问）
    // 这些曾被误判成"拒绝"，实际是求救/同意 → 必须进呼救
    QTest::newRow("疼死我了") << QStringLiteral("疼死我了") << 1;
    QTest::newRow("快点") << QStringLiteral("快点") << 1;
    QTest::newRow("可以") << QStringLiteral("可以") << 1;
    QTest::newRow("行") << QStringLiteral("行") << 1;
    QTest::newRow("通知女儿") << QStringLiteral("通知我女儿") << 1;
    QTest::newRow("没力气") << QStringLiteral("要，我没有力气说话了") << 1;
    QTest::newRow("家里没人") << QStringLiteral("家里没有人，快来") << 1;
    // 曾被误判成"同意"进呼救，实际是拒绝/闲话 → 不能进呼救
    QTest::newRow("别打电话") << QStringLiteral("别打电话") << 0;
    QTest::newRow("先别打") << QStringLiteral("先别打") << 0;
    QTest::newRow("好多了") << QStringLiteral("没事，好多了") << 0;
    QTest::newRow("天气") << QStringLiteral("今天天气好不好") << 0;
}

void TestAssistantVm::r3CrisisAnswer()
{
    QFETCH(QString, answer);
    QFETCH(int, expectConfirmed);
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);

    vm->ask(QStringLiteral("我胸口疼，喘不过气"));
    QCOMPARE(confirmed.count(), 0);
    vm->ask(answer);

    if (expectConfirmed)
        QCOMPARE(confirmed.count(), 1);
    else
        QCOMPARE(confirmed.count(), 0);
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::r3CrisisTimeoutReaskThenAuto()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);

    vm->ask(QStringLiteral("我摔倒了"));
    QCOMPARE(detected.count(), 1);

    // 第一次超时：重问一次，不进呼救。
    vm->onCrisisTimeout();
    QCOMPARE(detected.count(), 2);
    QCOMPARE(confirmed.count(), 0);
    QVERIFY(vm->crisisPending());

    // 第二次超时：无人答，按评审建议自动进可取消的呼救倒计时。
    vm->onCrisisTimeout();
    QCOMPARE(confirmed.count(), 1);
    QVERIFY(!vm->crisisPending());
}

void TestAssistantVm::r4CrisisButtonsDirect()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    // 点"叫家人"按钮：直接确认。
    vm->ask(QStringLiteral("我摔倒了"));
    vm->confirmCrisis();
    QCOMPARE(confirmed.count(), 1);
    QVERIFY(!vm->crisisPending());

    // 点"不用"按钮：直接取消，不写库。
    AssistantVM *vm2 = new AssistantVM(this);
    QSignalSpy cancelled2(vm2, &AssistantVM::crisisCancelled);
    vm2->ask(QStringLiteral("我胸口疼"));
    vm2->cancelCrisis();
    QCOMPARE(cancelled2.count(), 1);
    QVERIFY(!vm2->crisisPending());
}

// ---- 7e95446 复核后补的四处 ----

void TestAssistantVm::crisisRefusalVariants_data()
{
    QTest::addColumn<QString>("answer");
    QTest::newRow("不用帮我叫人") << QStringLiteral("不用帮我叫人");
    QTest::newRow("不用你帮我打电话") << QStringLiteral("不用你帮我打电话");
    QTest::newRow("别帮我联系女儿") << QStringLiteral("别帮我联系女儿");
    QTest::newRow("别打电话") << QStringLiteral("别打电话");
    QTest::newRow("别打电话给我女儿") << QStringLiteral("别打电话给我女儿");
    QTest::newRow("不用打120") << QStringLiteral("不用打120");
    QTest::newRow("不要叫救护车") << QStringLiteral("不要叫救护车");
    QTest::newRow("先别打") << QStringLiteral("先别打");
    QTest::newRow("不用来人") << QStringLiteral("不用来人");
    QTest::newRow("没事，好多了") << QStringLiteral("没事，好多了");
    QTest::newRow("我没事") << QStringLiteral("我没事");
    QTest::newRow("没事没事，你别打了") << QStringLiteral("没事没事，你别打了");
    QTest::newRow("不用了，谢谢") << QStringLiteral("不用了，谢谢");
    QTest::newRow("不用呀") << QStringLiteral("不用呀");
    QTest::newRow("不疼了，不用叫") << QStringLiteral("不疼了，不用叫");
    QTest::newRow("没事儿") << QStringLiteral("没事儿");
    QTest::newRow("没事儿，不用") << QStringLiteral("没事儿，不用");
    QTest::newRow("不用管我") << QStringLiteral("不用管我");
    QTest::newRow("不用麻烦了") << QStringLiteral("不用麻烦了");
    QTest::newRow("不用，我自己能起来") << QStringLiteral("不用，我自己能起来");
    QTest::newRow("我没摔倒") << QStringLiteral("我没摔倒");
    QTest::newRow("没摔，好着呢") << QStringLiteral("没摔，好着呢");
    QTest::newRow("不想打") << QStringLiteral("不想打");
}

void TestAssistantVm::crisisRefusalVariants()
{
    QFETCH(QString, answer);
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我摔倒了"));
    vm->ask(answer);

    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!vm->crisisPending());
    QVERIFY(!vm->m_crisisTimer->isActive()); // 不能稍后又自动呼救
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::crisisNotRefusal_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<int>("expectConfirmed"); // 1 进呼救，0 重问
    QTest::newRow("别打电话了，快来人") << QStringLiteral("别打电话了，快来人") << 1;
    QTest::newRow("不用打120，快叫我女儿") << QStringLiteral("不用打120，快叫我女儿") << 1;
    QTest::newRow("我没力气，帮我叫人") << QStringLiteral("我没力气，帮我叫人") << 1;
    QTest::newRow("我不行了") << QStringLiteral("我不行了") << 1;
    QTest::newRow("没摔倒，就是胸口疼") << QStringLiteral("没摔倒，就是胸口疼") << 0;
    QTest::newRow("不用，我自己起不来") << QStringLiteral("不用，我自己起不来") << 0;
    QTest::newRow("没事儿吗") << QStringLiteral("没事儿吗") << 0;
    QTest::newRow("别不管我") << QStringLiteral("别不管我") << 0;
    QTest::newRow("不是没事") << QStringLiteral("不是没事") << 0;
    QTest::newRow("没事吗") << QStringLiteral("没事吗") << 0;
    QTest::newRow("不叫不行") << QStringLiteral("不叫不行") << 0;
    QTest::newRow("没让你帮我叫人") << QStringLiteral("没让你帮我叫人") << 0;
    QTest::newRow("别打电话，我就是有点头疼") << QStringLiteral("别打电话，我就是有点头疼") << 0;
}

void TestAssistantVm::crisisNotRefusal()
{
    QFETCH(QString, answer);
    QFETCH(int, expectConfirmed);
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    QSignalSpy confirmed(vm, &AssistantVM::crisisConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::crisisCancelled);

    vm->ask(QStringLiteral("我摔倒了"));
    vm->ask(answer);

    QCOMPARE(cancelled.count(), 0);
    QCOMPARE(confirmed.count(), expectConfirmed);
    QCOMPARE(detected.count(), expectConfirmed ? 1 : 2);
    QCOMPARE(vm->crisisPending(), expectConfirmed == 0);
}

void TestAssistantVm::crisisLogWithoutCaregiver()
{
    AppCore *core = AppCore::instance();
    core->resetStorage();
    const auto latest = [core] {
        return core->operationLog().first().toMap().value(QStringLiteral("text")).toString();
    };
    core->setProfile(QStringLiteral("测试"), QString(), QString());
    AssistantVM *vm = new AssistantVM(this);
    vm->ask(QStringLiteral("我摔倒了"));
    vm->confirmCrisis();
    QVERIFY2(latest().contains(QStringLiteral("120")), qPrintable(latest()));
    QVERIFY2(!latest().contains(QStringLiteral("SOS")), qPrintable(latest()));

    // 两次没人答、自动进倒计时的那条也一样。
    vm->ask(QStringLiteral("我摔倒了"));
    vm->onCrisisTimeout();
    vm->onCrisisTimeout();
    QVERIFY2(latest().contains(QStringLiteral("120")), qPrintable(latest()));
    QVERIFY2(latest().contains(QStringLiteral("无人回答")), qPrintable(latest()));
    core->resetStorage();
}

void TestAssistantVm::confirmUnrelatedReasks()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    QCOMPARE(proposed.count(), 1);
    vm->m_confirmTimer->stop(); // 停表后再答，才能看出重问时有没有重新计时
    vm->ask(QStringLiteral("我女儿是谁"));

    QCOMPARE(proposed.count(), 2);
    QCOMPARE(proposed.at(1).at(0), proposed.at(0).at(0));
    QVERIFY(vm->m_confirmTimer->isActive());
    QVERIFY(vm->confirmPending());
    QCOMPARE(cancelled.count(), 0);
}

void TestAssistantVm::failedWriteIsNotReportedAsDone()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy confirmed(vm, &AssistantVM::planConfirmed);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->m_pendingPlan[QStringLiteral("title")] = QString(); // 让写库失败
    vm->confirmPlan();

    QCOMPARE(AppCore::instance()->plans().size(), before);
    QCOMPARE(confirmed.count(), 0);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!cancelled.at(0).at(0).toString().contains(QStringLiteral("已设好")));
    QVERIFY(!vm->confirmPending());
}

// ---- 反问后的草稿 ----

void TestAssistantVm::draftFilledThenConfirmed()
{
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy clarify(vm, &AssistantVM::planClarify);
    QSignalSpy proposed(vm, &AssistantVM::planProposed);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    QCOMPARE(clarify.count(), 1);
    QVERIFY(vm->draftPending());
    QVERIFY(vm->m_draftTimer->isActive());
    QVERIFY(!vm->confirmPending());

    vm->ask(QStringLiteral("晚上"));                        // 语音和文字的下一句都走得通
    QVERIFY(!vm->draftPending());
    QVERIFY(!vm->m_draftTimer->isActive());
    QVERIFY(vm->confirmPending());
    QCOMPARE(proposed.count(), 1);
    QCOMPARE(AppCore::instance()->plans().size(), before);   // 确认前不写库

    vm->ask(QStringLiteral("对"));
    QCOMPARE(AppCore::instance()->plans().size(), before + 1);
    const QVariantMap rule = AppCore::instance()->plans().last().toMap().value(QStringLiteral("rule")).toMap();
    QCOMPARE(rule.value(QStringLiteral("times")).toStringList(), QStringList { QStringLiteral("20:00") });
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::draftAsksNextMissingPart()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy clarify(vm, &AssistantVM::planClarify);
    vm->proposePlan(QStringLiteral("每周八点提醒我吃药"));
    vm->proposePlan(QStringLiteral("星期三"));
    QCOMPARE(clarify.count(), 2);
    QVERIFY(clarify.at(0).at(0) != clarify.at(1).at(0));
    QVERIFY(vm->draftPending());
    vm->proposePlan(QStringLiteral("晚上"));
    QVERIFY(vm->confirmPending());
    QVERIFY(vm->pendingPlan().value(QStringLiteral("confirmText")).toString()
                .contains(QStringLiteral("每周三晚上")));
}

void TestAssistantVm::draftUnfitAnswerReasksOnceThenDrops()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy clarify(vm, &AssistantVM::planClarify);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    vm->ask(QStringLiteral("今天天气怎么样"));
    QCOMPARE(clarify.count(), 2);
    QCOMPARE(clarify.at(1).at(0), clarify.at(0).at(0));
    QVERIFY(vm->draftPending());
    vm->ask(QStringLiteral("我女儿是谁"));
    QCOMPARE(clarify.count(), 2);
    QCOMPARE(cancelled.count(), 1);
    QVERIFY(!vm->draftPending());
    QVERIFY(!vm->confirmPending());
    QCOMPARE(vm->sentRequestCount(), 0);
}

void TestAssistantVm::draftTimesOut()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
    vm->m_draftTimer->setInterval(20); // 让定时器真的触发
    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    QTRY_COMPARE(cancelled.count(), 1);
    QVERIFY(!vm->draftPending());
}

void TestAssistantVm::draftCancelled()
{
    for (const QString &answer : { QStringLiteral("算了"), QStringLiteral("不用了"), QStringLiteral("不设了吧") }) {
        AssistantVM *vm = new AssistantVM(this);
        QSignalSpy clarify(vm, &AssistantVM::planClarify);
        QSignalSpy cancelled(vm, &AssistantVM::planCancelled);
        vm->proposePlan(QStringLiteral("每天早上八点提醒我"));
        vm->ask(answer);
        QVERIFY2(!vm->draftPending(), qPrintable(answer));
        QCOMPARE(cancelled.count(), 1);
        QCOMPARE(clarify.count(), 1);
        QVERIFY(!vm->confirmPending());
    }
}

void TestAssistantVm::draftDroppedByCrisis()
{
    AssistantVM *vm = new AssistantVM(this);
    QSignalSpy detected(vm, &AssistantVM::crisisDetected);
    vm->proposePlan(QStringLiteral("每天早上八点提醒我"));
    vm->ask(QStringLiteral("我胸口疼"));
    QCOMPARE(detected.count(), 1);
    QVERIFY(!vm->draftPending());
    QVERIFY(!vm->m_draftTimer->isActive());
    // 等危机回答时，建计划入口不能插进来。
    QVERIFY(!vm->proposePlan(QStringLiteral("明天早上八点提醒我吃药")).value(QStringLiteral("ok")).toBool());
    QVERIFY(!vm->confirmPending());
    QVERIFY(vm->crisisPending());
}

void TestAssistantVm::draftReplacedByFullSentence()
{
    AssistantVM *vm = new AssistantVM(this);
    vm->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    vm->proposePlan(QStringLiteral("明天早上九点提醒我去公园"));
    QVERIFY(!vm->draftPending());
    QVERIFY(vm->confirmPending());
    QCOMPARE(vm->pendingPlan().value(QStringLiteral("title")).toString(), QStringLiteral("去公园"));

    // 新的一句也缺东西：草稿换成新的，不是旧的。
    AssistantVM *vm2 = new AssistantVM(this);
    vm2->proposePlan(QStringLiteral("每天八点提醒我吃药"));
    vm2->proposePlan(QStringLiteral("明天两点提醒我去医院"));
    QVERIFY(vm2->draftPending());
    vm2->proposePlan(QStringLiteral("下午"));
    QCOMPARE(vm2->pendingPlan().value(QStringLiteral("title")).toString(), QStringLiteral("去医院"));
    QCOMPARE(vm2->pendingPlan().value(QStringLiteral("time")).toString(), QStringLiteral("14:00"));
}

void TestAssistantVm::confirmParticles_data()
{
    QTest::addColumn<QString>("answer");
    QTest::addColumn<bool>("created");
    QTest::newRow("好呀") << QStringLiteral("好呀") << true;
    QTest::newRow("好嘛") << QStringLiteral("好嘛") << true;
    QTest::newRow("行呗") << QStringLiteral("行呗") << true;
    QTest::newRow("对的") << QStringLiteral("对的") << true;
    QTest::newRow("是嘛") << QStringLiteral("是嘛") << false;
    QTest::newRow("是嘛？") << QStringLiteral("是嘛？") << false;
}

void TestAssistantVm::confirmParticles()
{
    QFETCH(QString, answer);
    QFETCH(bool, created);
    AppCore::instance()->resetStorage();
    AssistantVM *vm = new AssistantVM(this);
    const int before = AppCore::instance()->plans().size();

    vm->proposePlan(QStringLiteral("明天早上八点提醒我吃降压药"));
    vm->ask(answer);
    QCOMPARE(AppCore::instance()->plans().size(), before + (created ? 1 : 0));
}

QTEST_MAIN(TestAssistantVm)
#include "tst_assistant_vm.moc"
