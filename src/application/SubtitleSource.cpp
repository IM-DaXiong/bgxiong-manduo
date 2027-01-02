#include "SubtitleSource.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <sstream>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincred.h>
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "advapi32.lib")
#endif

namespace manduo::application {
namespace {

nlohmann::json fail(const char* code, const std::string& message, bool retryable = false, bool unknownOutcome = false) {
    return {{"ok", false}, {"code", code}, {"message", message}, {"retryable", retryable}, {"unknownOutcome", unknownOutcome}};
}

std::string envUtf8(const char* name) {
#ifdef _WIN32
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) {
        std::string out(buf);
        std::free(buf);
        return out;
    }
    return {};
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string{};
#endif
}

std::filesystem::path userConfigDir() {
#ifdef _WIN32
    const auto local = envUtf8("LOCALAPPDATA");
    if (!local.empty()) return pathFromUtf8(local) / "BGXiong" / "Manduo";
#endif
    return {};
}

bool allowedUrl(const std::string& raw, std::string& error) {
    if (raw.find('@') != std::string::npos) {
        error = "服务地址不能夹带凭据";
        return false;
    }
    const bool https = raw.rfind("https://", 0) == 0;
    const bool loopback = raw.rfind("http://127.0.0.1", 0) == 0 || raw.rfind("http://localhost", 0) == 0
        || raw.rfind("http://[::1]", 0) == 0;
    if (!https && !loopback) {
        error = "自配服务只允许 HTTPS 或本机回环 HTTP";
        return false;
    }
    return true;
}

nlohmann::json loadSources(std::string& error) {
    const auto path = subtitleSourcesPath();
    std::error_code ec;
    if (path.empty() || !std::filesystem::is_regular_file(path, ec)) {
        return {{"version", 1}, {"sources", nlohmann::json::array()}};
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        error = "无法读取自配字幕服务";
        return {};
    }
    auto doc = nlohmann::json::parse(in, nullptr, false);
    if (!doc.is_object() || doc.value("version", 0) != 1 || !doc["sources"].is_array()) {
        error = "自配字幕服务配置无效";
        return {};
    }
    return doc;
}

const nlohmann::json* findSource(const nlohmann::json& doc, const std::string& id) {
    for (const auto& row : doc["sources"]) {
        if (row.is_object() && row.value("id", "") == id) return &row;
    }
    return nullptr;
}

std::string sourceRevision(const nlohmann::json& source) {
    return project::sha256Bytes(source.dump()).substr(0, 16);
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string readCredential(const std::string& ref, std::string& error) {
    if (ref.empty()) return {};
    const auto target = utf8ToWide("BGXiong/Manduo/subtitle/" + ref);
    PCREDENTIALW cred = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &cred) || !cred) {
        error = "尚未录入该服务的凭据，请在本机凭据管理器中保存";
        return {};
    }
    std::string secret(reinterpret_cast<char*>(cred->CredentialBlob), cred->CredentialBlobSize);
    CredFree(cred);
    while (!secret.empty() && (secret.back() == '\0' || secret.back() == '\n' || secret.back() == '\r'))
        secret.pop_back();
    if (secret.empty()) error = "该服务凭据为空";
    return secret;
}

struct UrlParts {
    bool https{true};
    std::wstring host;
    INTERNET_PORT port{INTERNET_DEFAULT_HTTPS_PORT};
    std::wstring path;
};

bool parseUrl(const std::string& raw, UrlParts& out, std::string& error) {
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = static_cast<DWORD>(-1);
    parts.dwHostNameLength = static_cast<DWORD>(-1);
    parts.dwUrlPathLength = static_cast<DWORD>(-1);
    parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    auto wide = utf8ToWide(raw);
    if (!WinHttpCrackUrl(wide.c_str(), 0, 0, &parts)) {
        error = "服务地址无效";
        return false;
    }
    out.https = parts.nScheme == INTERNET_SCHEME_HTTPS;
    out.host.assign(parts.lpszHostName, parts.dwHostNameLength);
    out.port = parts.nPort;
    out.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) out.path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    if (!out.https) {
        const auto host = out.host;
        if (host != L"127.0.0.1" && host != L"localhost" && host != L"::1") {
            error = "自配服务只允许 HTTPS 或本机回环 HTTP";
            return false;
        }
    }
    return true;
}

struct HttpOutcome {
    bool ok{false};
    DWORD status{0};
    std::string body;
    std::string code;
    std::string error;
    bool retryable{false};
    bool unknownOutcome{false};
};

// Stream multipart/form-data file upload without loading the entire WAV into memory.
HttpOutcome winHttpPostMultipartFile(const UrlParts& url,
                                     const std::string& prefix,
                                     const std::filesystem::path& filePath,
                                     uint64_t fileSize,
                                     const std::string& suffix,
                                     const std::wstring& headers,
                                     const std::atomic_bool* cancel) {
    HttpOutcome out;
    const uint64_t total64 = static_cast<uint64_t>(prefix.size()) + fileSize + static_cast<uint64_t>(suffix.size());
    if (total64 > static_cast<uint64_t>(std::numeric_limits<DWORD>::max())) {
        out.code = "payload_too_large";
        out.error = "音频与请求体超过单次 HTTP 上传上限，请缩短选区或启用按停顿分窗";
        return out;
    }
    std::ifstream file(filePath, std::ios::binary);
    if (!file) {
        out.code = "audio_missing";
        out.error = "识别音频不存在";
        return out;
    }

    HINTERNET session = WinHttpOpen(L"ManduoSubtitle/2", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        out.code = "custom_http_failed";
        out.error = "无法初始化自配字幕连接";
        return out;
    }
    // Separate connect timeout (10s) from long processing receive timeout (7200s max budget).
    WinHttpSetTimeouts(session, 10000, 10000, 600000, 7200000);
    HINTERNET connect = WinHttpConnect(session, url.host.c_str(), url.port, 0);
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"POST", url.path.c_str(), nullptr,
                                                     WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                                     url.https ? WINHTTP_FLAG_SECURE : 0)
                                : nullptr;
    DWORD disable = WINHTTP_DISABLE_REDIRECTS;
    if (request) WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable));

    auto writeAll = [&](const char* data, size_t len) -> bool {
        size_t sent = 0;
        while (sent < len) {
            if (cancel && cancel->load()) {
                out.code = "cancelled";
                out.error = "已取消上传";
                return false;
            }
            const DWORD chunk = static_cast<DWORD>(std::min<size_t>(65536, len - sent));
            DWORD written = 0;
            if (!WinHttpWriteData(request, data + sent, chunk, &written) || written == 0) {
                out.code = "custom_upload_failed";
                out.error = "上传音频到自配服务失败";
                out.retryable = true;
                return false;
            }
            sent += written;
        }
        return true;
    };

    if (!request || !WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1),
                                        WINHTTP_NO_REQUEST_DATA, 0,
                                        static_cast<DWORD>(total64), 0)) {
        out.code = "custom_connect_failed";
        out.error = "自配字幕服务连接失败";
        out.retryable = true;
    } else {
        bool uploaded = writeAll(prefix.data(), prefix.size());
        std::vector<char> buf(65536);
        while (uploaded) {
            if (cancel && cancel->load()) {
                out.code = "cancelled";
                out.error = "已取消上传";
                uploaded = false;
                break;
            }
            file.read(buf.data(), static_cast<std::streamsize>(buf.size()));
            const auto got = file.gcount();
            if (got <= 0) break;
            uploaded = writeAll(buf.data(), static_cast<size_t>(got));
        }
        if (uploaded) uploaded = writeAll(suffix.data(), suffix.size());
        if (uploaded) {
            if (cancel && cancel->load()) {
                out.code = "cancelled";
                out.error = "已停止等待，服务端任务可能仍在运行";
                out.unknownOutcome = true;
            } else if (!WinHttpReceiveResponse(request, nullptr)) {
                const DWORD err = GetLastError();
                out.code = err == ERROR_WINHTTP_TIMEOUT ? "timeout" : "asr_disconnected";
                out.error = err == ERROR_WINHTTP_TIMEOUT
                    ? "等待自配服务响应超时，结果未知（可能已受理或计费），未自动重发"
                    : "自配字幕服务连接中断，结果未知（可能已受理或计费），未自动重发";
                out.unknownOutcome = true;
            } else {
                DWORD status = 0, size = sizeof(status);
                WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX);
                out.status = status;
                if (status == 413) {
                    out.code = "payload_too_large";
                    out.error = "自配服务拒绝该音频大小（HTTP 413），请缩短选区或调整服务限制";
                } else if (status == 401 || status == 403) {
                    out.code = "permission_denied";
                    out.error = "自配字幕服务拒绝授权（HTTP " + std::to_string(status) + "），请核对本机凭据";
                } else if (status < 200 || status >= 300) {
                    out.code = "custom_http_failed";
                    out.error = "自配字幕服务返回错误（HTTP " + std::to_string(status) + "）";
                    out.retryable = (status == 429 || status >= 500);
                } else {
                    DWORD avail = 0;
                    while (WinHttpQueryDataAvailable(request, &avail) && avail) {
                        if (cancel && cancel->load()) {
                            out.code = "cancelled";
                            out.error = "已停止等待，服务端任务可能仍在运行";
                            out.unknownOutcome = true;
                            out.body.clear();
                            break;
                        }
                        std::string chunk(avail, '\0');
                        DWORD got = 0;
                        if (!WinHttpReadData(request, chunk.data(), avail, &got) || got == 0) break;
                        chunk.resize(got);
                        out.body += chunk;
                        if (out.body.size() > 8 * 1024 * 1024) {
                            out.code = "response_too_large";
                            out.error = "自配字幕服务回执过大（超过 8 MiB）";
                            out.body.clear();
                            break;
                        }
                    }
                    if (out.code.empty()) out.ok = true;
                }
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return out;
}
#endif

}  // namespace

std::filesystem::path subtitleSourcesPath() {
    const auto overridePath = envUtf8("MANDUO_SUBTITLE_SOURCES");
    if (!overridePath.empty()) return pathFromUtf8(overridePath);
    const auto dir = userConfigDir();
    if (dir.empty()) return {};
    return dir / "subtitle-sources.json";
}

nlohmann::json listCustomSubtitleSources() {
    std::string error;
    const auto doc = loadSources(error);
    if (!error.empty()) return fail("custom_config_invalid", error);
    nlohmann::json rows = nlohmann::json::array();
    for (const auto& source : doc["sources"]) {
        if (!source.is_object() || !source["id"].is_string() || source["id"] == "") continue;
        std::string urlError;
        if (!source["baseUrl"].is_string() || !allowedUrl(source["baseUrl"].get<std::string>(), urlError))
            continue;
        rows.push_back({{"id", source["id"]},
                        {"name", source.value("name", source["id"].get<std::string>())},
                        {"configRevision", sourceRevision(source)}});
    }
    return {{"ok", true}, {"sources", rows}};
}

nlohmann::json listCustomSubtitleModels(const std::string& sourceId) {
    std::string error;
    const auto doc = loadSources(error);
    if (!error.empty()) return fail("custom_config_invalid", error);
    const auto* source = findSource(doc, sourceId);
    if (!source) return fail("custom_source_missing", "未找到该自配字幕服务，请刷新后重选");
    std::string urlError;
    if (!source->contains("baseUrl") || !(*source)["baseUrl"].is_string()
        || !allowedUrl((*source)["baseUrl"].get<std::string>(), urlError))
        return fail("custom_url_invalid", urlError.empty() ? "服务地址无效" : urlError);
    nlohmann::json models = nlohmann::json::array();
    if (!source->contains("models") || !(*source)["models"].is_array())
        return fail("custom_models_missing", "该服务未登记可用模型");
    const auto revision = sourceRevision(*source);
    int defaults = 0;
    const bool isCloud = source->value("baseUrl", "").rfind("https://", 0) == 0;
    for (const auto& model : (*source)["models"]) {
        if (!model.is_object() || !model["id"].is_string() || model["id"] == "") continue;
        nlohmann::json timings = nlohmann::json::array();
        if (model.contains("timings") && model["timings"].is_array()) {
            for (const auto& timing : model["timings"]) {
                if (timing == "segmentTimed" || timing == "unitTimed") timings.push_back(timing);
            }
        }
        if (timings.empty()) continue;
        const bool isDefault = model.value("isDefault", false);
        if (isDefault) ++defaults;
        nlohmann::json row = {
            {"id", model["id"]},
            {"name", model.value("name", model["id"].get<std::string>())},
            {"languages", model.value("languages", nlohmann::json::array({"zh"}))},
            {"timings", timings},
            {"isDefault", isDefault},
            {"canPrepare", true},
            {"installed", true},
            {"ready", true},
            {"inferenceReady", true},
            {"issues", nlohmann::json::array()},
            {"location", isCloud ? "cloud" : "local"},
            {"runtimeScope", isCloud ? "cloud" : "local"},
            {"configRevision", revision}
        };
        if (model.contains("maxInputBytes") && model["maxInputBytes"].is_number_unsigned())
            row["maxInputBytes"] = model["maxInputBytes"];
        else if (source->contains("maxInputBytes") && (*source)["maxInputBytes"].is_number_unsigned())
            row["maxInputBytes"] = (*source)["maxInputBytes"];
        if (model.contains("maxDurationMs") && model["maxDurationMs"].is_number_unsigned())
            row["maxDurationMs"] = model["maxDurationMs"];
        else if (source->contains("maxDurationMs") && (*source)["maxDurationMs"].is_number_unsigned())
            row["maxDurationMs"] = (*source)["maxDurationMs"];
        models.push_back(std::move(row));
    }
    if (defaults != 1) {
        for (auto& model : models) model["isDefault"] = false;
    }
    return {{"ok", true}, {"models", models}, {"configRevision", revision},
            {"sourceName", source->value("name", sourceId)}};
}

nlohmann::json transcribeCustomSubtitle(const std::string& sourceId, const std::string& modelId,
                                        const std::string& language, const std::filesystem::path& wavPath,
                                        const std::string& expectedRevision,
                                        const std::atomic_bool* cancel) {
#ifndef _WIN32
    (void)sourceId; (void)modelId; (void)language; (void)wavPath; (void)expectedRevision; (void)cancel;
    return fail("unsupported_platform", "自配字幕服务目前仅支持 Windows");
#else
    const auto catalog = listCustomSubtitleModels(sourceId);
    if (!catalog.value("ok", false)) return catalog;
    if (!expectedRevision.empty() && catalog.value("configRevision", "") != expectedRevision)
        return fail("config_changed", "自配服务配置已更新，请刷新后重选");
    const auto models = catalog["models"];
    const nlohmann::json* chosen = nullptr;
    int defaults = 0;
    for (const auto& model : models) {
        if (model.value("isDefault", false)) ++defaults;
        if (!modelId.empty() && model.value("id", "") == modelId) chosen = &model;
        if (modelId.empty() && model.value("isDefault", false)) chosen = &model;
    }
    if (!chosen) return fail("model_missing", modelId.empty() ? "请先选择自配识别模型" : "所选自配模型不存在");
    if (modelId.empty() && defaults != 1) return fail("model_missing", "没有唯一默认模型，请先选择");
    bool languageOk = false;
    for (const auto& item : (*chosen)["languages"]) if (item == language) languageOk = true;
    if (!languageOk) return fail("language_unsupported", "所选模型不支持该语言");

    std::string error;
    const auto doc = loadSources(error);
    const auto* source = findSource(doc, sourceId);
    if (!source) return fail("custom_source_missing", "未找到该自配字幕服务，请刷新后重选");
    const auto credRef = source->value("credentialRef", "");
    std::string secret;
    if (!credRef.empty()) {
        secret = readCredential(credRef, error);
        if (!error.empty()) return fail("credential_missing", error);
    }

    std::error_code szEc;
    if (!std::filesystem::is_regular_file(wavPath, szEc) || szEc)
        return fail("audio_missing", "识别音频不存在");
    const uint64_t wavSize = std::filesystem::file_size(wavPath, szEc);
    if (szEc || wavSize <= 44) return fail("audio_missing", "识别音频文件为空或损坏");

    if (chosen->contains("maxInputBytes") && (*chosen)["maxInputBytes"].is_number_unsigned()) {
        const uint64_t limit = (*chosen)["maxInputBytes"].get<uint64_t>();
        if (limit > 0 && wavSize > limit)
            return fail("payload_too_large", "混音音频超过自配服务单次上传上限，请缩短选区或启用分窗");
    }

    const std::string boundary = "----ManduoSubtitleBoundary7f3a";
    std::string prefix = "--" + boundary + "\r\nContent-Disposition: form-data; name=\"file\"; filename=\"clip.wav\"\r\n"
                         "Content-Type: audio/wav\r\n\r\n";
    auto makePart = [&](const char* name, const std::string& value) {
        return "--" + boundary + "\r\nContent-Disposition: form-data; name=\"" + name + "\"\r\n\r\n"
               + value + "\r\n";
    };
    std::string suffix = "\r\n" + makePart("model", (*chosen)["id"].get<std::string>())
                         + makePart("language", language)
                         + makePart("response_format", "verbose_json")
                         + "--" + boundary + "--\r\n";

    auto base = (*source)["baseUrl"].get<std::string>();
    while (!base.empty() && base.back() == '/') base.pop_back();
    UrlParts url;
    if (!parseUrl(base + "/audio/transcriptions", url, error)) return fail("custom_url_invalid", error);
    std::wstring headers = L"Content-Type: multipart/form-data; boundary=" + utf8ToWide(boundary) + L"\r\n";
    if (!secret.empty()) headers += L"Authorization: Bearer " + utf8ToWide(secret) + L"\r\n";
    const auto http = winHttpPostMultipartFile(url, prefix, wavPath, wavSize, suffix, headers, cancel);
    if (!http.ok) {
        auto r = fail(http.code.c_str(), http.error, http.retryable, http.unknownOutcome);
        if (http.code == "cancelled") r["stopConfirmed"] = !http.unknownOutcome;
        return r;
    }

    auto parsed = nlohmann::json::parse(http.body, nullptr, false);
    if (!parsed.is_object() || !parsed.contains("segments") || !parsed["segments"].is_array())
        return fail("custom_result_invalid", "自配服务未返回带时间码的字幕片段");
    if (parsed.contains("model") && parsed["model"].is_string()
        && parsed["model"] != (*chosen)["id"])
        return fail("asr_model_mismatch", "转写服务返回了其他模型，请核对所选模型。");
    if ((!parsed.contains("model") || !parsed["model"].is_string()) && models.size() != 1)
        return fail("custom_result_invalid", "服务未回显模型，且端点未绑定唯一模型");

    nlohmann::json segments = nlohmann::json::array();
    int idx = 0;
    for (const auto& row : parsed["segments"]) {
        if (!row.is_object() || !row.contains("start") || !row.contains("end") || !row.contains("text"))
            return fail("custom_result_invalid", "字幕片段缺少起止或文字");
        if (!row["start"].is_number() || !row["end"].is_number() || !row["text"].is_string())
            return fail("custom_result_invalid", "字幕片段格式无效");
        const double begin = row["start"].get<double>();
        const double end = row["end"].get<double>();
        const auto text = row["text"].get<std::string>();
        if (!std::isfinite(begin) || !std::isfinite(end) || begin < 0.0 || end <= begin || text.empty())
            return fail("custom_result_invalid", "字幕时间码或文字无效");
        segments.push_back({{"index", idx++}, {"beginSec", begin}, {"endSec", end},
                            {"originalText", text}, {"text", text}, {"words", nlohmann::json::array()},
                            {"speaker", nullptr}, {"confidence", nullptr}, {"manualOverride", false}});
    }
    if (segments.empty()) {
        // Explicit valid verbose_json response with empty segments array.
        return {{"ok", false}, {"code", "empty_transcript"}, {"noSpeech", true},
                {"message", "服务明确返回无语音"}, {"modelId", (*chosen)["id"]},
                {"modelName", (*chosen)["name"]}, {"timing", "segmentTimed"}};
    }
    return {{"ok", true}, {"segments", segments}, {"modelId", (*chosen)["id"]},
            {"modelName", (*chosen)["name"]}, {"timing", "segmentTimed"}};
#endif
}

}  // namespace manduo::application
