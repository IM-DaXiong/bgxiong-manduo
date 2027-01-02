#include "agent/HttpTransport.h"
#include "application/ProgramExpr.h"

#ifdef MANDUO_CAPTIONS
#include "agent/OffscreenGuiApp.h"
#include <QByteArray>
#include <QCoreApplication>
#include <QHash>
#include <QHostAddress>
#include <QMetaObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QUuid>
#include <atomic>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <iostream>
#include <mutex>
#include <limits>
#include <thread>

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
                       const QByteArray& body,
                       const char* contentType = "application/json",
                       const QByteArray& extraHeaders = {}) {
    if (!sock || sock->state() != QAbstractSocket::ConnectedState) return;
    QByteArray resp;
    resp.append("HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\n");
    if (code != 204) {
        resp.append("Content-Type: ");
        resp.append(contentType);
        resp.append("\r\n");
    }
    resp.append("Content-Length: " + QByteArray::number(body.size()) + "\r\n");
    if (!extraHeaders.isEmpty()) resp.append(extraHeaders);
    resp.append("Connection: close\r\n");
    resp.append("Cache-Control: no-store\r\n\r\n");
    if (!body.isEmpty()) resp.append(body);
    sock->write(resp);
    sock->flush();
    sock->disconnectFromHost();
}

std::string newSessionId() {
    return QUuid::createUuid().toString(QUuid::WithoutBraces).remove('-').toStdString();
}

struct RpcWorkItem {
    QPointer<QTcpSocket> sock;
    std::string sessionId;
    nlohmann::json payload;
    std::shared_ptr<std::atomic_bool> disconnected;
};

}  // namespace

int runHttpServer(application::ToolCatalog& catalog, const HttpServerOptions& opts) {
    QCoreApplication* app = QCoreApplication::instance();
    if (!app || !OffscreenGuiAppGuard::hasGuiApplication()) {
        const nlohmann::json err = {
            {"ok", false},
            {"code", "gui_app_missing"},
            {"message", "Offscreen QGuiApplication must be initialized before runHttpServer"},
        };
        std::cout << err.dump() << std::endl;
        return 2;
    }

    std::string token = opts.token;
    if (token.empty()) token = newSessionId();
    catalog.setProfile(opts.profile);
    catalog.setTransport("http");
    catalog.setPrincipal(token);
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

    // Single-writer background worker thread: keeps ToolCatalog/Session mutations serialized
    // while GET /health and OPTIONS /mcp remain responsive on the Qt event loop thread.
    std::mutex queueMutex;
    std::condition_variable queueCv;
    std::deque<RpcWorkItem> queue;
    bool stopping = false;
    std::atomic_bool busy{false};
    std::atomic<size_t> queuedCount{0};

    auto dispatch = [&](RpcWorkItem item) {
        nlohmann::json resp;
        std::string errorMsg;
        auto previous=catalog.exchangeDisconnect([closed=item.disconnected] {return closed->load();});
        try {
            resp = catalog.rpc(item.payload,item.sessionId);
        } catch (const std::exception& ex) {
            errorMsg = ex.what();
        } catch (...) {
            errorMsg = "internal_error";
        }


        catalog.exchangeDisconnect(std::move(previous));
        const QByteArray sessionHeader = item.sessionId.empty()
            ? QByteArray()
            : QByteArray("Mcp-Session-Id: ") + QByteArray::fromStdString(item.sessionId) + "\r\n";

        QMetaObject::invokeMethod(app, [sock = item.sock, resp = std::move(resp), errorMsg = std::move(errorMsg), sessionHeader]() {
            if (!sock || sock->state() != QAbstractSocket::ConnectedState) return;
            if (!errorMsg.empty()) {
                const nlohmann::json err = {
                    {"jsonrpc", "2.0"},
                    {"id", nullptr},
                    {"error", {{"code", -32603}, {"message", errorMsg}}},
                };
                writeHttpResponse(sock, 500, "Internal Server Error",
                                  QByteArray::fromStdString(err.dump()), "application/json", sessionHeader);
                return;
            }
            if (resp.is_null()) {
                writeHttpResponse(sock, 202, "Accepted", "", "application/json", sessionHeader);
                return;
            }
            writeHttpResponse(sock, 200, "OK",
                              QByteArray::fromStdString(resp.dump()), "application/json", sessionHeader);
        }, Qt::QueuedConnection);
    };
    catalog.setExportStatusPump([&] {
        RpcWorkItem status;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            auto it=std::find_if(queue.begin(),queue.end(),[&catalog](const RpcWorkItem& work) {
                return catalog.isExportStatusRead(work.payload);
            });
            if (it==queue.end()) return;
            status=std::move(*it);
            queue.erase(it);
            queuedCount.store(queue.size());
        }
        dispatch(std::move(status));
    });
    std::thread worker([&]() {
        while (true) {
            RpcWorkItem item;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                queueCv.wait(lock, [&]() { return stopping || !queue.empty(); });
                if (stopping && queue.empty()) return;
                item = std::move(queue.front());
                queue.pop_front();
                queuedCount.store(queue.size());
                busy.store(true);
            }
            dispatch(std::move(item));
            busy.store(false);
        }
    });

    const QByteArray corsHeaders =
        "Allow: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
        "Access-Control-Allow-Headers: Authorization, Content-Type, Mcp-Session-Id\r\n";

    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (QTcpSocket* sock = server.nextPendingConnection()) {
            auto buf = std::make_shared<QByteArray>();
            auto dispatched = std::make_shared<bool>(false);
            auto closed=std::make_shared<std::atomic_bool>(false);
            QObject::connect(sock, &QTcpSocket::disconnected, sock, [closed]{closed->store(true);});
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            QObject::connect(sock, &QTcpSocket::readyRead, sock,
                             [sock, buf, dispatched, closed, expectedAuth, &opts, &busy, &queuedCount,
                              &queueMutex, &queueCv, &queue, corsHeaders]() {
                if (*dispatched) return;
                buf->append(sock->readAll());
                if (buf->size() > 8 * 1024 * 1024) {
                    *dispatched = true;
                    writeHttpResponse(sock, 413, "Payload Too Large", R"({"ok":false,"code":"payload_too_large"})");
                    return;
                }
                HttpReq req;
                if (!tryParseHttp(*buf, req)) return;
                *dispatched = true;

                if (req.method == "OPTIONS" && (req.path == "/mcp" || req.path == "/health")) {
                    writeHttpResponse(sock, 204, "No Content", "", "text/plain", corsHeaders);
                    return;
                }
                if (req.method == "GET" && req.path == "/health") {
                    const nlohmann::json h = {
                        {"ok", true},
                        {"serverId", "bgxiong-manduo"},
                        {"profile", application::toolProfileName(opts.profile)},
                        {"busy", busy.load()},
                        {"queued", queuedCount.load()},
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
                    writeHttpResponse(sock, 405, "Method Not Allowed", R"({"ok":false,"code":"method_not_allowed"})",
                                      "application/json", "Allow: POST, OPTIONS\r\n");
                    return;
                }
                auto parsed = manduo::program::decode(std::string_view(req.body.constData(),req.body.size()));
                if (parsed.is_discarded()) {
                    writeHttpResponse(sock, 400, "Bad Request",
                                      R"({"jsonrpc":"2.0","id":null,"error":{"code":-32700,"message":"Parse error"}})");
                    return;
                }

                std::string sessionId = req.headers.value("mcp-session-id").trimmed().toStdString();
                if (parsed.is_object() && parsed.value("method", "") == "initialize") {
                    sessionId = newSessionId();
                }

                {
                    std::lock_guard<std::mutex> lock(queueMutex);
                    queue.push_back(RpcWorkItem{QPointer<QTcpSocket>(sock), std::move(sessionId), std::move(parsed), closed});
                    queuedCount.store(queue.size());
                }
                queueCv.notify_one();
            });
        }
    });

    // Only the desktop-owned server inherits a dedicated stdin pipe. Closing it
    // also covers parent exit. Standalone HTTP keeps its normal independent lifetime.
    std::thread parent;
    if (opts.stopOnStdinClose) {
        parent = std::thread([app] {
            std::cin.ignore(std::numeric_limits<std::streamsize>::max());
            QMetaObject::invokeMethod(app, &QCoreApplication::quit, Qt::QueuedConnection);
        });
    }
    const int rc = app->exec();
    server.close();
    if (parent.joinable()) parent.join();
    {
        std::lock_guard<std::mutex> lock(queueMutex);
        stopping = true;
    }
    queueCv.notify_all();
    if (worker.joinable()) worker.join();
    catalog.setExportStatusPump({});
    return rc;
}

}  // namespace manduo::agent
#else
namespace manduo::agent {
int runHttpServer(application::ToolCatalog&, const HttpServerOptions&) { return 2; }
}
#endif
