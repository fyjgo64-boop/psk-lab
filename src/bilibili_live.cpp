#include "bilibili_live.hpp"

#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QTimer>
#include <QUrlQuery>

#include <limits>

namespace {

constexpr auto requestTimeoutMs = 8000;
constexpr qsizetype responseLimit = 1024 * 1024;
const QString shortHost = QStringLiteral("b23.tv");
const QString roomHost = QStringLiteral("live.bilibili.com");

bool httpAddress(const QUrl& url)
{
    const bool https = url.scheme() == QStringLiteral("https");
    return url.isValid() && (https || url.scheme() == QStringLiteral("http"))
        && url.userInfo().isEmpty() && url.port(https ? 443 : 80) == (https ? 443 : 80);
}

QUrl roomAddress(const QString& input)
{
    auto text = input.trimmed();
    if (text.startsWith(shortHost + u'/', Qt::CaseInsensitive) || text.startsWith(roomHost + u'/', Qt::CaseInsensitive))
        text.prepend(QStringLiteral("https://"));
    auto url = QUrl(text, QUrl::StrictMode);
    if (!httpAddress(url) || (url.host() != shortHost && url.host() != roomHost)) return {};
    url.setScheme(QStringLiteral("https"));
    url.setPort(-1);
    url.setFragment({});
    return url;
}

QString roomNumber(const QUrl& url)
{
    if (url.host() != roomHost) return {};
    static const QRegularExpression path(QStringLiteral("^/(?:(?:blanc|h5)/)?([1-9][0-9]{0,18})/?$"));
    const auto digits = path.match(url.path()).captured(1);
    return digits.toLongLong() > 0 ? digits : QString{};
}

struct Response {
    QByteArray body;
    QUrl redirect;
    int status = 0;
    QString error;
};

Response request(QNetworkAccessManager& network, const QUrl& url, bool headersOnly, const TransferCancelled& cancelled)
{
    const auto stopped = [] { return QStringLiteral("已停止解析 B 站直播间。"); };
    if (cancelled && cancelled()) return {{}, {}, 0, stopped()};
    QNetworkRequest query(url);
    query.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    if (!headersOnly) query.setRawHeader("Accept", "application/json");
    auto* reply = headersOnly ? network.head(query) : network.get(query);
    reply->setReadBufferSize(64 * 1024);
    Response response;
    bool large = false;
    bool timedOut = false;
    QEventLoop loop;
    const auto read = [&] {
        if (large) return;
        response.body += reply->read(responseLimit - response.body.size() + 1);
        if (response.body.size() > responseLimit) {
            large = true;
            reply->abort();
        }
    };
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, read);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QTimer deadline;
    deadline.setSingleShot(true);
    QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
        timedOut = true;
        reply->abort();
    });
    deadline.start(requestTimeoutMs);
    QTimer stopTimer;
    if (cancelled) {
        QObject::connect(&stopTimer, &QTimer::timeout, &loop, [&] { if (cancelled()) reply->abort(); });
        stopTimer.start(50);
    }
    if (!reply->isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
    if (!large && reply->bytesAvailable()) read();
    response.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    response.redirect = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
    if (cancelled && cancelled()) response.error = stopped();
    else if (large) response.error = QStringLiteral("B 站接口返回的数据超过大小限制。");
    else if (timedOut) response.error = QStringLiteral("连接 B 站直播服务超时。");
    else if (reply->error() != QNetworkReply::NoError) {
        response.error = response.status > 0
            ? QStringLiteral("B 站直播服务返回 HTTP %1。").arg(response.status)
            : QStringLiteral("连接 B 站直播服务失败。");
    }
    reply->deleteLater();
    return response;
}

QJsonObject api(QNetworkAccessManager& network, const QString& path, const QUrlQuery& parameters,
                const TransferCancelled& cancelled, QString& error)
{
    QUrl url(QStringLiteral("https://api.live.bilibili.com"));
    url.setPath(path);
    url.setQuery(parameters);
    const auto response = request(network, url, false, cancelled);
    if (!response.error.isEmpty()) {
        error = response.error;
        return {};
    }
    const auto body = QJsonDocument::fromJson(response.body).object();
    if (!body.value("code").isDouble() || response.status != 200) {
        error = QStringLiteral("B 站直播接口返回无法识别的数据。");
        return {};
    }
    const int code = body.value("code").toInt();
    if (code != 0) {
        error = QStringLiteral("B 站直播接口拒绝请求（%1）。").arg(code);
        return {};
    }
    const auto data = body.value("data").toObject();
    if (data.isEmpty()) error = QStringLiteral("B 站直播接口没有返回房间数据。");
    return data;
}

bool cdnAddress(const QUrl& url)
{
    if (!httpAddress(url) || url.scheme() != QStringLiteral("https")) return false;
    const auto host = url.host();
    return host.endsWith(QStringLiteral(".bilivideo.com")) || host.endsWith(QStringLiteral(".bilivideo.cn"));
}

void selectStream(const QJsonArray& streams, BilibiliLiveSource& result)
{
    int best = std::numeric_limits<int>::max();
    for (const auto& protocolEntry : streams) {
        const auto protocol = protocolEntry.toObject();
        const auto protocolName = protocol.value("protocol_name").toString();
        for (const auto& formatEntry : protocol.value("format").toArray()) {
            const auto format = formatEntry.toObject();
            const auto name = format.value("format_name").toString();
            int preference;
            if (protocolName == QStringLiteral("http_stream") && name == QStringLiteral("flv")) preference = 0;
            else if (protocolName == QStringLiteral("http_hls") && name == QStringLiteral("ts")) preference = 2;
            else if (protocolName == QStringLiteral("http_hls") && name == QStringLiteral("fmp4")) preference = 4;
            else continue;

            for (const auto& codecEntry : format.value("codec").toArray()) {
                const auto codec = codecEntry.toObject();
                const auto encoding = codec.value("codec_name").toString();
                const auto drm = codec.value("drm");
                if ((encoding != QStringLiteral("avc") && encoding != QStringLiteral("hevc"))
                    || drm.toBool() || drm.toInt() != 0) continue;
                const int rank = preference + (encoding == QStringLiteral("hevc"));
                if (rank >= best) continue;

                const auto path = codec.value("base_url").toString();
                if (!path.startsWith(u'/') || path.startsWith(QStringLiteral("//"))) continue;
                for (const auto& cdnEntry : codec.value("url_info").toArray()) {
                    const auto cdn = cdnEntry.toObject();
                    const QUrl origin(cdn.value("host").toString(), QUrl::StrictMode);
                    if (!cdnAddress(origin) || origin.hasQuery() || origin.hasFragment()
                        || (!origin.path().isEmpty() && origin.path() != QStringLiteral("/"))) continue;
                    // Bilibili splits the signed request between base_url and extra. Keep the original bytes.
                    const auto signedPath = path + cdn.value("extra").toString();
                    const auto url = QUrl::fromEncoded(origin.toEncoded(QUrl::RemovePath) + signedPath.toUtf8(), QUrl::StrictMode);
                    if (!cdnAddress(url) || url.host() != origin.host() || url.hasFragment()) continue;
                    result.stream = url;
                    result.format = preference == 0 ? QStringLiteral("HTTP-FLV") : QStringLiteral("HLS");
                    best = rank;
                    break;
                }
            }
        }
    }
}

} // namespace

bool isBilibiliLiveLink(const QString& text)
{
    return !roomAddress(text).isEmpty();
}

BilibiliLiveSource resolveBilibiliLive(const QString& text, const TransferCancelled& cancelled)
{
    BilibiliLiveSource result;
    auto url = roomAddress(text);
    QNetworkAccessManager network;
    for (int hop = 0; url.host() == shortHost && hop < 4; ++hop) {
        const auto response = request(network, url, true, cancelled);
        if (!response.error.isEmpty()) {
            result.error = response.error;
            return result;
        }
        if (response.redirect.isEmpty()) break;
        url = roomAddress(url.resolved(response.redirect).toString(QUrl::FullyEncoded));
    }
    auto id = roomNumber(url);
    if (id.isEmpty()) {
        result.error = QStringLiteral("链接没有指向有效的 B 站直播间。");
        return result;
    }

    const auto room = api(network, QStringLiteral("/room/v1/Room/room_init"),
                          {{QStringLiteral("id"), id}}, cancelled, result.error);
    if (!result.error.isEmpty()) return result;
    const auto canonicalId = room.value("room_id").toInteger();
    if (canonicalId <= 0) {
        result.error = QStringLiteral("B 站没有返回有效的直播间编号。");
        return result;
    }
    result.roomId = QString::number(canonicalId);
    if (room.value("is_hidden").toBool() || room.value("is_locked").toBool() || room.value("encrypted").toBool()) {
        result.error = QStringLiteral("该 B 站直播间需要访问权限。");
        return result;
    }
    const auto status = room.value("live_status").toInt();
    if (status != 1 && status != 2) {
        result.error = QStringLiteral("该 B 站直播间当前未开播。");
        return result;
    }

    const auto playback = api(network, QStringLiteral("/xlive/web-room/v2/index/getRoomPlayInfo"),
        {{QStringLiteral("room_id"), result.roomId}, {QStringLiteral("protocol"), QStringLiteral("0,1")},
         {QStringLiteral("format"), QStringLiteral("0,1,2")}, {QStringLiteral("codec"), QStringLiteral("0,1")},
         {QStringLiteral("qn"), QStringLiteral("150")}, {QStringLiteral("platform"), QStringLiteral("web")},
         {QStringLiteral("ptype"), QStringLiteral("8")}}, cancelled, result.error);
    if (!result.error.isEmpty()) return result;
    selectStream(playback.value("playurl_info").toObject().value("playurl").toObject().value("stream").toArray(), result);
    if (result.stream.isEmpty()) result.error = QStringLiteral("B 站没有返回可播放的公开直播流。");
    return result;
}

int checkBilibiliLiveResolver()
{
    if (!isBilibiliLiveLink(QStringLiteral(" b23.tv/Example "))
        || roomNumber(roomAddress(QStringLiteral("https://live.bilibili.com/h5/35?from=share"))) != QStringLiteral("35")
        || isBilibiliLiveLink(QStringLiteral("https://live.bilibili.com.example.org/35"))
        || isBilibiliLiveLink(QStringLiteral("https://name@b23.tv/Example"))
        || !roomNumber(roomAddress(QStringLiteral("https://live.bilibili.com/xyz"))).isEmpty()) return 1;

    const auto hls = QJsonDocument::fromJson(R"json([
        {"protocol_name":"http_hls","format":[{"format_name":"ts","codec":[
            {"codec_name":"avc","base_url":"/protected.m3u8","drm":true,"url_info":[{"host":"https://edge.bilivideo.com"}]},
            {"codec_name":"avc","base_url":"/live.m3u8?","url_info":[{"host":"https://foreign.example.com"},{"host":"https://edge.bilivideo.cn","extra":"sign=a%2Bb"}]}
        ]}]}
    ])json").array();
    BilibiliLiveSource source;
    selectStream(hls, source);
    if (source.format != QStringLiteral("HLS")
        || source.stream.toEncoded() != "https://edge.bilivideo.cn/live.m3u8?sign=a%2Bb") return 2;
    const auto flv = QJsonDocument::fromJson(R"json([
        {"protocol_name":"http_stream","format":[{"format_name":"flv","codec":[
            {"codec_name":"avc","base_url":"/live.flv?","url_info":[{"host":"https://edge.bilivideo.com","extra":"signed=1&expires=2"}]}
        ]}]}
    ])json").array();
    auto all = hls;
    all.append(flv.first());
    source = {};
    selectStream(all, source);
    return source.format == QStringLiteral("HTTP-FLV")
        && source.stream.toEncoded() == "https://edge.bilivideo.com/live.flv?signed=1&expires=2" ? 0 : 3;
}
