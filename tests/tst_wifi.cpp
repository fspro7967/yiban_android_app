#include "wifi_link.h"
#include "wifi_pair.h"
#include <QtTest>
#include <QNetworkAccessManager>
#include <QNetworkReply>

class TestWifi : public QObject {
    Q_OBJECT
private slots:
    void hotspot() {
        WifiLink link;
        link.resume();
        QVERIFY(link.bound());
        QNetworkAccessManager net;
        net.setProxy(QNetworkProxy::NoProxy);
        QJsonObject result;
        auto call = [&](QString path, QJsonObject body = {}, bool key = true) {
            QNetworkRequest req(QUrl("http://127.0.0.1:8080/home/" + path));
            req.setTransferTimeout(2000);
            if (key) req.setRawHeader("X-Board-Key", BOARD_PAIR_KEY);
            req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            auto *r = body.isEmpty() ? net.get(req) :
                net.post(req,QJsonDocument(body).toJson(QJsonDocument::Compact));
            QEventLoop wait;
            connect(r,&QNetworkReply::finished,&wait,&QEventLoop::quit);
            wait.exec();
            result = QJsonDocument::fromJson(r->readAll()).object();
            r->deleteLater();
            return r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        };
        QCOMPARE(call("display", {}, false),403);
        QVERIFY(!link.isUp());
        QCOMPARE(call("display"),200);
        QVERIFY(link.isUp());
        QCOMPARE(result.value("mode").toString(),"off");
        QSignalSpy rx(&link,&DeviceLink::received);
        QCOMPARE(call("presence",{{"presence",1},{"moving",0},{"dist_cm",42},{"still_s",73}}),200);
        QCOMPARE(rx.size(),1);
        auto p = rx.first().last().toJsonObject();
        QVERIFY(p.value("present").toBool() && p.value("moving").isBool());
        QCOMPARE(p.value("dist_cm").toInt(),42);
        QCOMPARE(call("presence",{{"presence",2}}),400);
        qint64 id = 12000000881LL;
        auto show = [&](QString state, QString color) {
            return link.send("home/reminder/S3",{{"occurrence_id",id},{"state",state},{"light_color",color}});
        };
        QVERIFY(show("notified","yellow"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("occurrence_id").toInteger(),id);
        QCOMPARE(result.value("color").toString(),"yellow");
        QJsonObject ack{{"revision",result.value("revision")},{"occurrence_id",id},{"action","snooze"}};
        QCOMPARE(call("ack",ack,false),403);
        QCOMPARE(call("ack",ack),200);
        QCOMPARE(call("ack",ack),409);
        QCOMPARE(rx.size(),2);
        QCOMPARE(rx.last().first().toString(),"home/ack/S3");
        QVERIFY(show("snoozed","breath"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("mode").toString(),"breath");
        QVERIFY(show("escalated","red"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("color").toString(),"red");
        ack["revision"]=result.value("revision");
        ack["action"]="confirm";
        QCOMPARE(call("ack",ack),200);
        QVERIFY(show("confirmed","green"));
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("color").toString(),"green");
        QCOMPARE(result.value("occurrence_id").toInteger(),0);
        QTest::qWait(3300);
        QCOMPARE(call("display"),200);
        QCOMPARE(result.value("mode").toString(),"off");
        link.forget();
        QVERIFY(!link.bound() && !link.isUp());
        link.resume();
        QCOMPARE(call("display"),200);
        QTRY_VERIFY_WITH_TIMEOUT(!link.isUp(),17000);
        QCOMPARE(call("display"),200);
        QVERIFY(link.isUp());
    }
};
QTEST_GUILESS_MAIN(TestWifi)
#include "tst_wifi.moc"
