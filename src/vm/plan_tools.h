#pragma once

#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QVariantList>
#include <QVariantMap>

// 大模型可以提出的动作：新建提醒、改时间、删除（W1-4 / W2-2 ⑤）。
//
// 模型只负责听懂老人的话，把意思变成"动作名 + 参数"。它给的东西一概不信：
// 这里逐项检查，在本机找出是哪一条提醒，再按真正要存的数据生成确认语。
// 办不办由 AssistantVM 问过老人才决定。纯函数，不碰状态，不联网。
namespace PlanTools {

// 随请求发给模型的动作清单（OpenAI tools 格式）。
// 不带老人现有的提醒：模型只说名字，是哪一条在本机找。
QJsonArray definitions();

struct Outcome {
    // 查清楚、可以拿去问老人的提案。1 个直接确认；多个要先问是哪一条。
    // 每个都带 action：create_plan / update_plan / delete_plan，和 confirmText、doneText。
    // asksDelete：问的是"要删掉……对吗"，这时回答"删了"算同意。
    QList<QVariantMap> proposals;
    // proposals 为空时念给老人听。
    QString message;
    bool ask = false;    // message 是问句：念完接着听
};

// plans：AppCore::plans()。question：老人刚说的这句，用来认"晚上的那次"。
// said：老人这几句的原话，用来核对剂量不是模型编的。
Outcome check(const QJsonArray &calls, const QVariantList &plans, const QString &question,
              const QString &said, const QDateTime &now);

// "您说的是哪一条？"
QString whichOne(const QList<QVariantMap> &proposals);

// 用老人的回答（"早上那个""八点的""降压药"）筛选。没提供线索或对不上返回空。
QList<QVariantMap> narrow(const QList<QVariantMap> &proposals, const QString &answer);

// "九点""早上九点"说的是不是 minutes 这个钟点；还带着别的内容就不算。
bool sameClock(const QString &spoken, int minutes);

// 问和答之间，这条提醒有没有被改过（手机上点了、家人在云端改了）。
bool stillCurrent(const QVariantMap &proposal, const QVariantList &plans);

} // namespace PlanTools
