#include "wifi_link.h"
#include "wifi_pair.h"
#include <QJsonDocument>
#include <QUuid>

namespace {
using Response = QHttpServerResponse;
using Status = Response::StatusCode;
using Method = QHttpServerRequest::Method;
QString revision() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
}

bool WifiLink::authorized(const QHttpServerRequest &req) const
{
    return listener.isListening() && req.value("X-Board-Key") == BOARD_PAIR_KEY;
}

void WifiLink::resetDisplay()
{
    expiry.stop();
    display = {{"revision", revision()}, {"mode","off"}, {"color","off"},
               {"prio",2}, {"occurrence_id",0}, {"ttl_s",0}};
}

void WifiLink::disconnectBoard()
{
    timeout.stop();
    radarTimeout.stop();
    online = false;
    resetDisplay();
    emit stateChanged();
}

WifiLink::WifiLink(QObject *parent) : DeviceLink(parent)
{
    resetDisplay();
    for (auto *timer : {&timeout, &expiry, &radarTimeout}) timer->setSingleShot(true);
    connect(&timeout, &QTimer::timeout, this, &WifiLink::disconnectBoard);
    connect(&expiry, &QTimer::timeout, this, &WifiLink::resetDisplay);
    connect(&radarTimeout, &QTimer::timeout, this, [this] {
        emit received("home/sensor/presence", {});
    });
    server.route("/home/display", Method::Get, [this](const QHttpServerRequest &req) -> Response {
        if (!authorized(req)) return Status::Forbidden;
        timeout.start(15000);
        if (!online) {
            online = true;
            emit stateChanged(); // BoardVM supplies the current reminder synchronously
        }
        ++sent;
        emit countersChanged();
        return display;
    });
    server.route("/home/presence", Method::Post, [this](const QHttpServerRequest &req) -> Response {
        if (!authorized(req)) return Status::Forbidden;
        if (!online) return Status::Conflict;
        auto p = QJsonDocument::fromJson(req.body()).object();
        int present = p.value("presence").toInt(-1), moving = p.value("moving").toInt(-1);
        if ((present != 0 && present != 1) || (moving != 0 && moving != 1)
            || !p.value("dist_cm").isDouble() || p.value("still_s").toInt(-1) < 0)
            return Status::BadRequest;
        p.remove("presence");
        p["present"] = bool(present);
        p["moving"] = bool(moving);
        radarTimeout.start(5000);
        ++receivedCountValue;
        emit received("home/sensor/presence", p);
        emit countersChanged();
        return Status::Ok;
    });
    server.route("/home/ack", Method::Post, [this](const QHttpServerRequest &req) -> Response {
        if (!authorized(req)) return Status::Forbidden;
        auto p = QJsonDocument::fromJson(req.body()).object();
        auto id = p.value("occurrence_id").toInteger();
        auto action = p.value("action").toString();
        if (!online || id <= 0 || display.value("occurrence_id").toInteger() != id
            || display.value("revision") != p.value("revision")) return Status::Conflict;
        if (action != "confirm" && action != "snooze") return Status::BadRequest;
        display["revision"] = revision(); // consume this press before calling AppCore
        ++receivedCountValue;
        emit received("home/ack/S3", p);
        emit countersChanged();
        return Status::Ok;
    });
}

void WifiLink::resume()
{
    if (bound()) return;
    if (listener.listen(QHostAddress::AnyIPv4, 8080)) {
        if (!attached) attached = server.bind(&listener);
        if (!attached) listener.close();
    }
    info = bound() ? QStringLiteral("HTTP 8080 · 等待或接收热点内的 S3 请求")
                   : QStringLiteral("无法监听 8080，请检查端口占用后重试");
    emit detailChanged();
    emit stateChanged();
}

void WifiLink::forget()
{
    listener.close();
    info.clear();
    disconnectBoard();
    emit detailChanged();
}

bool WifiLink::send(const QString &topic, const QJsonObject &p)
{
    if (!online || topic != "home/reminder/S3") return false;
    const auto state = p.value("state").toString();
    const auto id = p.value("occurrence_id").toInteger();
    if (id <= 0) return false;
    if (state == "cleared") { resetDisplay(); return true; }
    const bool terminal = state == "confirmed" || state == "missed";
    if (!terminal && state != "notified" && state != "escalated" && state != "snoozed")
        return false;
    const auto color = p.value("light_color").toString();
    QJsonObject next{{"mode",state == "snoozed" ? "breath" : "solid"},
                     {"color",state == "snoozed" ? QStringLiteral("yellow") : color},
                     {"occurrence_id",terminal ? 0 : id}, {"ttl_s",terminal ? 3 : 0}, {"prio",2}};
    auto current = display;
    current.remove("revision");
    if (current == next) return true;
    display = next;
    display["revision"] = revision();
    expiry.stop();
    if (terminal) expiry.start(3000);
    return true;
}
