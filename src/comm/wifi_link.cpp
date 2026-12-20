#include "wifi_link.h"
#ifndef YIBAN_WIFI_TEST
#include "wifi_pair.h"
#endif
#include <QJsonDocument>
#include <QHttpServerConfiguration>
#include <QUuid>

namespace {
using Response = QHttpServerResponse;
using Status = Response::StatusCode;
using Method = QHttpServerRequest::Method;
QString revision() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
}

// Share a sliding one-second budget across routes, independent of phone clock edits.
bool WifiLink::allowRequest(const QHostAddress &source)
{
#ifdef YIBAN_WIFI_TEST
    const qint64 now = elapsedForTests ? elapsedForTests() : requestClock.elapsed();
#else
    const qint64 now = requestClock.elapsed();
#endif
    const qint64 cutoff = now - 1000;
    if (!recentRequests.contains(source)) {
        recentRequests.removeIf([cutoff](auto it) { return it.value().back() <= cutoff; });
        if (recentRequests.size() >= 256)
            return false;
    }
    auto &times = recentRequests[source];
    while (!times.isEmpty() && times.head() <= cutoff)
        times.dequeue();
    if (times.size() >= 20)
        return false;
    times.enqueue(now);
    return true;
}

bool WifiLink::authorized(const QHttpServerRequest &req) const
{
    const auto role = req.value("X-Board-Role");
    return listener.isListening() && BOARD_PAIR_KEY[0] != '\0'
        && req.value("X-Board-Key") == BOARD_PAIR_KEY
        && (role.isEmpty() || role == "sensor" || role == "panel");
}

void WifiLink::resetDisplay()
{
    expiry.stop();
    previewState("off");
    display = {{"revision", revision()}, {"mode","off"}, {"color","off"},
               {"prio",2}, {"occurrence_id",0}, {"ttl_s",0}};
}

void WifiLink::previewState(const QString &color)
{
    if (preview.value("color").toString() == color) return;
    blueTimeout.stop();
    preview = {{"revision",revision()}, {"mode",color=="red" ? "flash" : color=="off" ? "off" : "solid"},
               {"color",color}, {"prio",2}, {"occurrence_id",color=="red" ? -1 : 0}, {"ttl_s",0}};
    if (color == "blue") blueTimeout.start(1500);
}

void WifiLink::setDemo(bool enabled)
{
    demo = enabled && online && panelUp() && display.value("mode") == "off";
    previewState("off");
    emit stateChanged();
}

void WifiLink::disconnectBoard()
{
    timeout.stop();
    radarTimeout.stop();
    online = false;
    demo = false;
    resetDisplay();
    emit stateChanged();
}

WifiLink::WifiLink(QObject *parent) : DeviceLink(parent)
{
    QHttpServerConfiguration config;
    config.setMaximumBodySize(4096);
    requestClock.start();
    server.setConfiguration(config);
    server.setMissingHandler(this, [this](const QHttpServerRequest &req,
                                          QHttpServerResponder &responder) {
        responder.write(allowRequest(req.remoteAddress()) ? Status::NotFound
                                                         : Status::TooManyRequests);
    });
    resetDisplay();
    for (auto *timer : {&timeout, &expiry, &radarTimeout, &panelTimeout, &blueTimeout}) timer->setSingleShot(true);
    connect(&panelTimeout, &QTimer::timeout, this, [this] { setDemo(false); });
    connect(&blueTimeout, &QTimer::timeout, this, [this] { previewState("off"); demo = false; emit stateChanged(); });
    connect(&timeout, &QTimer::timeout, this, &WifiLink::disconnectBoard);
    connect(&expiry, &QTimer::timeout, this, &WifiLink::resetDisplay);
    connect(&radarTimeout, &QTimer::timeout, this, [this] {
        if (!blueTimeout.isActive()) previewState("off");
        emit radarExpired();
    });
    server.route("/home/display", Method::Get, [this](const QHttpServerRequest &req) -> Response {
        if (!allowRequest(req.remoteAddress())) return Status::TooManyRequests;
        if (!authorized(req)) return Status::Forbidden;
        if (req.value("X-Board-Role") == "panel") {
            bool first = !panelUp();
            panelTimeout.start(15000);
            if (first) emit stateChanged();
        } else {
            timeout.start(15000);
            if (!online) {
                online = true;
                emit stateChanged();
            }
        }
        ++sent;
        emit countersChanged();
        return demo && display.value("mode") == "off" ? preview : display;
    });
    server.route("/home/presence", Method::Post, [this](const QHttpServerRequest &req) -> Response {
        if (!allowRequest(req.remoteAddress())) return Status::TooManyRequests;
        if (!authorized(req)) return Status::Forbidden;
        if (!online || req.value("X-Board-Role") == "panel") return Status::Conflict;
        auto p = QJsonDocument::fromJson(req.body()).object();
        int present = p.value("presence").toInt(-1), moving = p.value("moving").toInt(-1);
        if ((present != 0 && present != 1) || (moving != 0 && moving != 1)
            || !p.value("dist_cm").isDouble() || p.value("still_s").toInt(-1) < 0)
            return Status::BadRequest;
        p.remove("presence");
        p["present"] = bool(present);
        p["moving"] = bool(moving);
        radarTimeout.start(5000);
        if (demo && display.value("mode") == "off" && !blueTimeout.isActive()) {
            if (!present) previewState("off");
            else if (preview.value("color") != "red")
                previewState(!moving && p.value("still_s").toInt() >= 15 ? "red" : "green");
        }
        ++receivedCountValue;
        emit received("home/sensor/presence", p);
        emit countersChanged();
        return Status::Ok;
    });
    server.route("/home/ack", Method::Post, [this](const QHttpServerRequest &req) -> Response {
        if (!allowRequest(req.remoteAddress())) return Status::TooManyRequests;
        if (!authorized(req)) return Status::Forbidden;
        auto p = QJsonDocument::fromJson(req.body()).object();
        auto id = p.value("occurrence_id").toInteger();
        auto action = p.value("action").toString();
        if (req.value("X-Board-Role") == "panel") return Status::Forbidden;
        if (id == -1 && online && demo && display.value("mode") == "off"
            && preview.value("color") == "red" && preview.value("revision") == p.value("revision")
            && action == "confirm") {
            previewState("blue");
            ++receivedCountValue;
            emit countersChanged();
            return Status::Ok;
        }
        if (!online || id <= 0 || display.value("occurrence_id").toInteger() != id
            || display.value("revision") != p.value("revision")) return Status::Conflict;
        if (action != "confirm" && action != "snooze") return Status::BadRequest;
        // AppCore 可能同步下发新的过渡帧，不能再覆盖它的版本号。
        const auto error = handleAck ? handleAck(p) : QStringLiteral("no_handler");
        if (!error.isEmpty()) {
            const auto code = error == "snooze_limit" ? Status::UnprocessableEntity : Status::Conflict;
            return Response(QJsonObject{{"error", error}}, code);
        }
        if (display.value("revision") == p.value("revision")) display["revision"] = revision();
        ++receivedCountValue;
        emit received("home/ack/S3", p);
        emit countersChanged();
        return Status::Ok;
    });
}

void WifiLink::resume()
{
    if (bound()) return;
#ifdef YIBAN_WIFI_TEST
    const bool started = listener.listen(QHostAddress::LocalHost, 0);
#else
    const bool started = listener.listen(QHostAddress::AnyIPv4, 8080);
#endif
    if (started) {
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
    panelTimeout.stop();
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
    if (state == "cleared") {
        if (display.value("mode") != "off") resetDisplay();
        return true;
    }
    if (id <= 0 && (state == "notified" || state == "escalated")) return false;
    const bool terminal = state == "confirmed" || state == "missed";
    if (!terminal && state != "notified" && state != "escalated" && state != "snoozed")
        return false;
    const auto color = p.value("light_color").toString();
    QJsonObject next{{"mode",state == "snoozed" ? "breath" : "solid"},
                     {"color",state == "snoozed" ? QStringLiteral("yellow") : color},
                     {"occurrence_id",terminal || state == "snoozed" ? 0 : id}, {"ttl_s",terminal ? 3 : 0}, {"prio",2}};
    auto current = display;
    current.remove("revision");
    if (current == next) return true;
    if (demo) setDemo(false);
    display = next;
    display["revision"] = revision();
    expiry.stop();
    if (terminal) expiry.start(3000);
    return true;
}
