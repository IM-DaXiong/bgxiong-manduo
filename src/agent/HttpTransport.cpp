#include "agent/HttpTransport.h"

#ifdef MANDUO_CAPTIONS
#include <QCoreApplication>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUuid>
#include <QByteArray>
#include <QHash>
#include <iostream>

namespace manduo::agent {
namespace {

struct HttpReq {
    std::string method;
    std::string path;
    QHash<QByteArray, QByteArray> headers;
    QByteArray body;
    bool complete{false};
};

bool tryParseHttp(const QByteArray& buf, HttpReq& out) {
    const int hdrEnd = buf.indexOf("\r\n\r\n");
    if (hdrEnd < 0) return false;
    const QByteArray head = buf.left(hdrEnd);
    const QList<QByteArray> lines = head.split('\n');
    if (lines.isEmpty()) return false;
    const QList<QByteArray> reqLine = lines[0].trimmed().split(' ');
    if (reqLine.size() < 2) return false;
    out.method = reqLine[0].toStdString();
    out.path = reqLine[1].toStdString();
    const auto qpos = out.path.find('?');
    if (qpos != std::string::npos) out.path.resize(qpos);
    int contentLen = 0;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray l = lines[i].trimmed();
        const int col = l.indexOf(':');
        if (col <= 0) continue;
        const QByteArray k = l.left(col).trimmed().toLower();
        const QByteArray v = l.mid(col + 1).trimmed();
        out.headers[k] = v;
        if (k == "content-length") contentLen = v.toInt();
    }
    const int totalNeed = hdrEnd + 4 + std::max(0, contentLen);
    if (buf.size() < totalNeed) return false;
    out.body = buf.mid(hdrEnd + 4, std::max(0, contentLen));
    out.complete = true;
    return true;
}

void writeHttpResponse(QTcpSocket* sock, int code, const char* reason,
                       const QByteArray& body, const char* contentType = "application/json") {
    QByteArray resp;
    resp.append("HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n");
    resp.append("Content-Type: ");
    resp.append(contentType);
    resp.append("\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n");
    resp.append("Connection: close\r\n");
    resp.append("Cache-Control: no-store\r\n\r\n");
    resp.append(body);
    sock->write(resp);
    sock->flush();
    sock->disconnectFromHost();
}

}  // namespace

int runHttpServer(application::ToolCatalog& catalog, const HttpServerOptions& opts) {
    int argc = 1;
    char arg0[] = "manduo-mcp";
    char* argv[] = { arg0, nullptr };
    QCoreApplication app(argc, argv);

    std::string token = opts.token;
    if (token.empty()) {
        token = QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-').toStdString();
    }
    catalog.setProfile(opts.profile);
    if (!opts.allowedDirs.empty()) catalog.setAllowedDirectories(opts.allowedDirs);

    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, static_cast<quint16>(std::max(0, opts.port)))) {
        const nlohmann::json err = {{"ok", false}, {"code", "http_bind_failed"},
                                    {"message", server.errorString().toStdString()}};
        std::cout << err.dump() << std::endl;
        return 2;
    }

    const int actualPort = server.serverPort();
    const nlohmann::json banner = {
        {"ok", true},
        {"serverId", "bgxiong-manduo"},
        {"transport", "streamable-http-loopback"},
        {"endpoint", "http://127.0.0.1:" + std::to_string(actualPort) + "/mcp"},
        {"health", "http://127.0.0.1:" + std::to_string(actualPort) + "/health"},
        {"port", actualPort},
        {"profile", application::toolProfileName(opts.profile)},
        {"bearerToken", token},
        {"allowedDirs", opts.allowedDirs},
    };
    std::cout << banner.dump() << std::endl;

    const QByteArray expectedAuth = QByteArray("Bearer ") + QByteArray::fromStdString(token);

    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (QTcpSocket* sock = server.nextPendingConnection()) {
            auto buf = std::make_shared<QByteArray>();
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, buf, expectedAuth, &catalog, &opts]() {
                buf->append(sock->readAll());
                if (buf->size() > 8 * 1024 * 1024) {
                    writeHttpResponse(sock, 413, "Payload Too Large", R"({"ok":false,"code":"payload_too_large"})");
                    return;
                }
                HttpReq req;
                if (!tryParseHttp(*buf, req)) return;

                if (req.method == "GET" && req.path == "/health") {
                    const nlohmann::json h = {
                        {"ok", true},
                        {"serverId", "bgxiong-manduo"},
                        {"profile", application::toolProfileName(opts.profile)},
                    };
                    writeHttpResponse(sock, 200, "OK", QByteArray::fromStdString(h.dump()));
                    return;
                }
                if (req.path != "/mcp") {
                    writeHttpResponse(sock, 404, "Not Found", R"({"ok":false,"code":"not_found"})");
                    return;
                }
                if (req.headers.value("authorization") != expectedAuth) {
                    writeHttpResponse(sock, 401, "Unauthorized",
                                      R"({"ok":false,"code":"unauthorized","message":"Valid Authorization: Bearer token required"})");
                    return;
                }
                if (req.method != "POST") {
                    writeHttpResponse(sock, 405, "Method Not Allowed", R"({"ok":false,"code":"method_not_allowed"})");
                    return;
                }
                auto parsed = nlohmann::json::parse(req.body.constData(), req.body.constData() + req.body.size(), nullptr, false);
                if (parsed.is_discarded()) {
                    writeHttpResponse(sock, 400, "Bad Request",
                                      R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})");
                    return;
                }
                auto resp = catalog.rpc(parsed);
                if (resp.is_null()) {
                    writeHttpResponse(sock, 202, "Accepted", "");
                    return;
                }
                writeHttpResponse(sock, 200, "OK", QByteArray::fromStdString(resp.dump()));
            });
        }
    });

    return app.exec();
}

}  // namespace manduo::agent
#else
namespace manduo::agent {
int runHttpServer(application::ToolCatalog&, const HttpServerOptions&) { return 2; }
}
#endif
