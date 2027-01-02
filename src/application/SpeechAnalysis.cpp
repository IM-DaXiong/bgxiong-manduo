#include "SpeechAnalysis.h"
#include "application/SubtitleSource.h"
#include "application/AsrBatch.h"
#include "application/RuntimeRegistry.h"
#include "application/TimelineMap.h"
#include "domain/SpeedMap.h"
#include "media/Engine.h"
#include "media/MediaProbe.h"
#include "project/JsonCodec.h"
#include <cmath>
#include <cstdint>
#include <iostream>
#include <set>
#include <unordered_set>
#include <unordered_map>
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <sstream>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace manduo::application {
namespace {

double parseSrtTimestamp(const std::string& ts) {
    int h = 0, m = 0, s = 0, ms = 0;
    char sep = ',';
    if (std::sscanf(ts.c_str(), "%d:%d:%d%c%d", &h, &m, &s, &sep, &ms) >= 4) {
        return h * 3600.0 + m * 60.0 + s + ms / 1000.0;
    }
    return 0.0;
}

std::string trimStr(std::string s) {
    while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) ++i;
    return s.substr(i);
}

nlohmann::json parseSrtFile(const std::filesystem::path& srtPath, double baseOffsetSec) {
    nlohmann::json segments = nlohmann::json::array();
    std::ifstream in(srtPath, std::ios::binary);
    if (!in) return segments;
    std::string line;
    int idx = 0;
    while (std::getline(in, line)) {
        line = trimStr(line);
        if (line.empty()) continue;
        bool allDigits = !line.empty() && std::all_of(line.begin(), line.end(), [](unsigned char c) { return std::isdigit(c); });
        if (allDigits && !std::getline(in, line)) break;
        line = trimStr(line);
        const auto arrow = line.find("-->");
        if (arrow == std::string::npos) continue;
        const double beginSec = baseOffsetSec + parseSrtTimestamp(trimStr(line.substr(0, arrow)));
        const double endSec = baseOffsetSec + parseSrtTimestamp(trimStr(line.substr(arrow + 3)));
        std::string text;
        while (std::getline(in, line)) {
            auto t = trimStr(line);
            if (t.empty()) break;
            if (!text.empty()) text += "\n";
            text += t;
        }
        if (!text.empty() && endSec > beginSec) {
            segments.push_back({
                {"index", idx++},
                {"beginSec", beginSec},
                {"endSec", endSec},
                {"originalText", text},
                {"text", text},
                {"words", nlohmann::json::array()},
                {"speaker", nullptr},
                {"confidence", nullptr},
                {"manualOverride", false}
            });
        }
    }
    return segments;
}

#ifdef _WIN32
std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring quoteWinArg(const std::wstring& arg) {
    if (arg.find_first_of(L" \t\"") == std::wstring::npos && !arg.empty()) return arg;
    std::wstring out = L"\"";
    for (size_t i = 0; i < arg.size(); ++i) {
        size_t bs = 0;
        while (i < arg.size() && arg[i] == L'\\') { ++bs; ++i; }
        if (i == arg.size()) {
            out.append(bs * 2, L'\\');
            break;
        }
        if (arg[i] == L'"') {
            out.append(bs * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(bs, L'\\');
            out.push_back(arg[i]);
        }
    }
    out.push_back(L'"');
    return out;
}

int runProcessSync(const std::vector<std::string>& argv,
                   const std::filesystem::path& workDir,
                   int timeoutMs,
                   const std::atomic_bool* cancel) {
    std::wstring cmd;
    for (size_t i = 0; i < argv.size(); ++i) {
        if (i) cmd.push_back(L' ');
        cmd += quoteWinArg(utf8ToWide(argv[i]));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring wd = workDir.empty() ? L"" : workDir.wstring();
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, wd.empty() ? nullptr : wd.c_str(), &si, &pi)) {
        return -1;
    }
    auto start = std::chrono::steady_clock::now();
    DWORD exitCode = 1;
    while (true) {
        DWORD w = WaitForSingleObject(pi.hProcess, 100);
        if (w == WAIT_OBJECT_0) {
            GetExitCodeProcess(pi.hProcess, &exitCode);
            break;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        if ((cancel && cancel->load()) || elapsed > timeoutMs) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 2000);
            exitCode = 999;
            break;
        }
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(exitCode);
}

struct RpcResult {
    bool ok{false};
    bool waitStopped{false};
    bool serviceTerminated{false};
    bool stopConfirmed{false};
    bool noSpeech{false};
    bool retryable{false};
    bool unknownOutcome{false};
    int reportedSegments{-1};
    std::string timingPath;
    std::string code;
    std::string message;
    std::string modelId;
    std::string modelName;
    std::string timing;
};

// Each child gets isolated roots. Concurrent jobs never mutate process-wide state.
std::vector<wchar_t> asrEnvironment(const std::filesystem::path& input,const std::filesystem::path& output,
                                  const std::wstring& desktopGrant) {
    auto* inherited=GetEnvironmentStringsW();
    if (!inherited) return {};
    std::vector<std::wstring> items;
    for (const wchar_t* entry=inherited;*entry;entry+=std::wcslen(entry)+1) {
        if (_wcsnicmp(entry,L"ANY2TEXT_INPUT_ROOT=",20)!=0 &&
            _wcsnicmp(entry,L"ANY2TEXT_OUTPUT_ROOT=",21)!=0 &&
            _wcsnicmp(entry,L"MANDUO_SUBTITLE_GRANT=",22)!=0) items.emplace_back(entry);
    }
    FreeEnvironmentStringsW(inherited);
    items.push_back(L"ANY2TEXT_INPUT_ROOT="+input.wstring());
    items.push_back(L"ANY2TEXT_OUTPUT_ROOT="+output.wstring());
    if (!desktopGrant.empty()) items.push_back(L"MANDUO_SUBTITLE_GRANT="+desktopGrant);
    std::sort(items.begin(),items.end(),[](const auto& a,const auto& b){return _wcsicmp(a.c_str(),b.c_str())<0;});
    std::vector<wchar_t> block;
    for (const auto& entry:items) block.insert(block.end(),entry.c_str(),entry.c_str()+entry.size()+1);
    block.push_back(0);
    return block;
}

RpcResult runAny2TextRpc(const std::string& command,
                         const std::vector<std::string>& args,
                         const std::filesystem::path& stageDir,
                         const std::filesystem::path& inDir,
                         const std::filesystem::path& outDir,
                         const std::string& language,
                         const std::string& modelId,
                         const std::atomic_bool* cancel,
                         nlohmann::json* catalog = nullptr,
                         bool desktopSubtitle = false,
                         const std::string& configRevision = {},
                         const std::string& expectedLocation = {},
                         const std::string& wavName = "clip.wav") {
    std::wstring grant;
    if (desktopSubtitle) {
        const auto token = readDesktopSubtitleGrant();
        if (token.empty()) return {false,false,false,false,false,false,false,-1,{},"asr_service_unavailable","请先打开比格熊后再读取字幕模型"};
        grant.assign(token.begin(), token.end());
    }
    auto environment=asrEnvironment(inDir,outDir,grant);
    if (environment.empty()) return {false,false,false,false,false,false,false,-1,{},"asr_environment_error","无法准备转写进程环境"};
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childStdinR = nullptr, childStdinW = nullptr;
    HANDLE childStdoutR = nullptr, childStdoutW = nullptr;
    if (!CreatePipe(&childStdinR, &childStdinW, &sa, 0) ||
        !CreatePipe(&childStdoutR, &childStdoutW, &sa, 0)) {
        if (childStdinR) CloseHandle(childStdinR);
        if (childStdinW) CloseHandle(childStdinW);
        return {false, false, false, false, false, false, false, -1, {}, "pipe_error", "cannot create stdio pipes"};
    }
    SetHandleInformation(childStdinW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(childStdoutR, HANDLE_FLAG_INHERIT, 0);

    std::wstring cmd = quoteWinArg(utf8ToWide(command));
    for (const auto& a : args) {
        cmd.push_back(L' ');
        cmd += quoteWinArg(utf8ToWide(a));
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = childStdinR;
    si.hStdOutput = childStdoutW;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                        environment.data(), stageDir.wstring().c_str(), &si, &pi);
    CloseHandle(childStdinR);
    CloseHandle(childStdoutW);
    if (!started) {
        CloseHandle(childStdinW);
        CloseHandle(childStdoutR);
        return {false, false, false, false, false, false, false, -1, {}, "asr_service_unavailable", "failed to start ASR service process"};
    }

    auto shutdown = [&](bool forceKill) -> bool {
        if (childStdinW) { CloseHandle(childStdinW); childStdinW = nullptr; }
        DWORD w = WaitForSingleObject(pi.hProcess, 1000);
        bool terminated = (w == WAIT_OBJECT_0);
        if (!terminated && forceKill) {
            TerminateProcess(pi.hProcess, 1);
            terminated = (WaitForSingleObject(pi.hProcess, 2000) == WAIT_OBJECT_0);
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(childStdoutR);
        return terminated;
    };

    std::string readBuf;
    int reqId = 0;
    auto sendRequest = [&](const std::string& method, const nlohmann::json& params) -> int {
        const int id = ++reqId;
        std::string line = nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump() + "\n";
        DWORD written = 0;
        if (!WriteFile(childStdinW, line.data(), static_cast<DWORD>(line.size()), &written, nullptr)) return -1;
        return id;
    };
    auto readResponse = [&](int id, int timeoutMs, bool abortOnCancel, int cancelGraceMs = 0) -> nlohmann::json {
        if (id <= 0) return {};
        auto t0 = std::chrono::steady_clock::now();
        bool sawCancel = false;
        auto cancelT0 = t0;
        while (!(abortOnCancel && cancel && cancel->load())) {
            if (!abortOnCancel && cancelGraceMs > 0 && cancel && cancel->load()) {
                if (!sawCancel) {
                    sawCancel = true;
                    cancelT0 = std::chrono::steady_clock::now();
                } else if (std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - cancelT0).count() > cancelGraceMs) {
                    break;
                }
            }
            const auto nl = readBuf.find('\n');
            if (nl != std::string::npos) {
                std::string one = readBuf.substr(0, nl);
                readBuf.erase(0, nl + 1);
                auto j = nlohmann::json::parse(one, nullptr, false);
                if (j.is_object() && j.contains("id") && j["id"] == id) {
                    return j.contains("result") && j["result"].is_object() ? j["result"] : nlohmann::json::object();
                }
                continue;
            }
            DWORD avail = 0;
            if (!PeekNamedPipe(childStdoutR, nullptr, 0, nullptr, &avail, nullptr)) break;
            if (avail > 0) {
                char tmp[4096];
                DWORD got = 0;
                if (!ReadFile(childStdoutR, tmp, std::min<DWORD>(avail, sizeof(tmp)), &got, nullptr) || got == 0) break;
                if (readBuf.size() + got > 8 * 1024 * 1024) return {};
                readBuf.append(tmp, got);
            } else {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0).count();
                if (elapsed > timeoutMs) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
        }
        return {};
    };
    auto rpc = [&](const std::string& method, const nlohmann::json& params, int timeoutMs = 45000, bool abortOnCancel = true) -> nlohmann::json {
        if (abortOnCancel && cancel && cancel->load()) return {};
        const int id = sendRequest(method, params);
        return readResponse(id, timeoutMs, abortOnCancel);
    };

    auto cancelledNow = [&] { return cancel && cancel->load(); };
    auto stopCancelled = [&](bool confirmed, bool unknown, const std::string& msg) -> RpcResult {
        const bool term = shutdown(true);
        RpcResult r;
        r.ok = false;
        r.waitStopped = true;
        r.serviceTerminated = term;
        r.stopConfirmed = confirmed;
        r.unknownOutcome = unknown;
        r.code = "cancelled";
        r.message = msg;
        return r;
    };
    auto init = rpc("initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", nlohmann::json::object()},
                                   {"clientInfo", {{"name", "Manduo"}, {"version", "1"}}}});
    if (cancelledNow()) return stopCancelled(true, false, "已在提交前停止");
    if (!init.contains("capabilities")) {
        bool term = shutdown(true);
        return {false, false, term, false, false, false, false, -1, {}, "asr_protocol_error", "ASR service did not return capabilities"};
    }
    std::string notif = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n";
    DWORD nw = 0;
    WriteFile(childStdinW, notif.data(), static_cast<DWORD>(notif.size()), &nw, nullptr);

    // D14: Probe tools/list once to detect whether this session advertises any2text_cancel.
    bool supportsCancel = false;
    auto toolsRes = rpc("tools/list", nlohmann::json::object(), 10000, true);
    if (cancelledNow()) return stopCancelled(true, false, "已在提交前停止");
    if (toolsRes.is_object() && toolsRes.contains("tools") && toolsRes["tools"].is_array()) {
        for (const auto& t : toolsRes["tools"]) {
            if (t.is_object() && t.value("name", std::string{}) == "any2text_cancel") {
                supportsCancel = true;
                break;
            }
        }
    }

    auto parseToolReply = [](const std::string& tool, const nlohmann::json& rep) -> nlohmann::json {
        if (!rep.is_object() || !rep["content"].is_array() || rep["content"].empty() ||
            !rep["content"][0].is_object() || !rep["content"][0]["text"].is_string()) return nlohmann::json::object();
        const auto text = rep["content"][0]["text"].get<std::string>();
        if (rep["isError"] != false) return {{"error", text}};
        auto parsed = nlohmann::json::parse(text, nullptr, false);
        if (tool == "models" && parsed.is_array()) return parsed;
        return parsed.is_object() ? parsed : nlohmann::json::object();
    };
    auto callTool = [&](const std::string& tool, const nlohmann::json& a, int timeoutMs = 45000, bool abortOnCancel = true) -> nlohmann::json {
        auto rep = rpc("tools/call", {{"name", "any2text_" + tool}, {"arguments", a}}, timeoutMs, abortOnCancel);
        return parseToolReply(tool, rep);
    };
    auto detail=[](const nlohmann::json& result,const std::string& fallback) {
        return result.contains("error") && result["error"].is_string() && result["error"]!="" ?
            result["error"].get<std::string>():fallback;
    };

    if (catalog) {
        auto rows = callTool("models", nlohmann::json::object());
        if (cancelledNow()) return stopCancelled(true, false, "已停止读取模型列表");
        const bool term = shutdown(true);
        if (!rows.is_array() || !std::all_of(rows.begin(), rows.end(), [](const auto& m) {
                return m.is_object() && m.contains("id") && m["id"].is_string() && m["id"] != "" &&
                    m.contains("name") && m["name"].is_string() && m.contains("isDefault") && m["isDefault"].is_boolean() &&
                    m.contains("canPrepare") && m["canPrepare"].is_boolean() && m.contains("languages") &&
                    m["languages"].is_array() && m.contains("timings") && m["timings"].is_array();
            })) return {false,false,term,false,false,false,false,-1,{},"asr_catalog_error",detail(rows,"比格熊识别模型列表不完整")};
        *catalog = std::move(rows);
        return {true,false,term,false,false,false,false,-1,{},"ok","ok"};
    }

    if (cancelledNow()) return stopCancelled(true, false, "已在提交前停止");

    nlohmann::json params={{"inputDir","."},{"outputDir","."},{"language",language}};
    if (!modelId.empty()) params["modelId"]=modelId;
    if (desktopSubtitle && !configRevision.empty()) params["configRevision"]=configRevision;
    if (desktopSubtitle && !expectedLocation.empty()) params["expectedLocation"]=expectedLocation;
    // Send start and digest its matching JSON-RPC reply even if cancel is toggled mid-flight
    // so we can capture batchId and deliver a single any2text_cancel instead of leaking the job.
    const int startReqId = sendRequest("tools/call", {{"name", "any2text_start"}, {"arguments", params}});
    auto startRep = readResponse(startReqId, 45000, false, 5000);
    auto startRes = parseToolReply("start", startRep);
    const auto identity = [](const nlohmann::json& row) {
        auto text = [&](const char* name) {
            const auto entry = row.find(name);
            return entry!=row.end() && entry->is_string() ? entry->get<std::string>() : std::string{};
        };
        return AsrBatch{text("batchId"),text("modelId"),text("modelName"),text("modelSelection"),text("timing")};
    };
    const auto batch = identity(startRes);
    const auto& activeModel = batch.modelId;

    auto sendCancelAndConfirm = [&]() -> RpcResult {
        if (!supportsCancel || batch.batchId.empty()) {
            return stopCancelled(false, true, "已停止等待，本次结果不会写入，服务可能仍在运行或计费");
        }
        auto cancelReply = callTool("cancel", {{"batchId", batch.batchId}}, 5000, false);
        if (cancelReply.contains("error")) {
            return stopCancelled(false, true, "已停止等待，本次结果不会写入，服务可能仍在运行或计费");
        }
        if (cancelReply.value("status", std::string{}) == "cancelled") {
            return stopCancelled(true, false, "已停止识别");
        }
        // Poll status for up to 8 seconds (ignoring the already-set cancel flag) to confirm cancelled.
        auto confirmStart = std::chrono::steady_clock::now();
        while (std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now() - confirmStart).count() < 8000) {
            auto st = callTool("status", {{"batchId", batch.batchId}}, 4000, false);
            if (st.is_object() && st.contains("running") && st["running"].is_boolean() && !st["running"].get<bool>()) {
                const bool batchCancelled = st.value("cancelStatus", std::string{}) == "cancelled";
                bool fileCancelled = false;
                if (st.contains("files") && st["files"].is_array() && !st["files"].empty() && st["files"][0].is_object()) {
                    fileCancelled = st["files"][0].value("status", std::string{}) == "cancelled";
                }
                if (batchCancelled || fileCancelled) {
                    return stopCancelled(true, false, "已停止识别");
                }
                return stopCancelled(false, true, "已停止等待，本次结果不会写入，服务可能仍在运行或计费");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        return stopCancelled(false, true, "已停止等待，本次结果不会写入，服务可能仍在运行或计费");
    };

    if (!startRes["batchId"].is_string() || startRes["batchId"]=="" || startRes["total"]!=1 ||
        !startRes["running"].is_boolean()) {
        if (cancelledNow()) return stopCancelled(false, true, "已停止等待，本次结果不会写入，服务可能仍在运行或计费");
        bool term = shutdown(true);
        return {false, false, term, false, false, false, false, -1, {}, "asr_start_failed", detail(startRes,"请启动比格熊并检查已安装的本地转写模型")};
    }
    if (cancelledNow()) {
        auto r = sendCancelAndConfirm();
        r.modelId = activeModel;
        return r;
    }
    if (!batch.validFor(modelId))
        return {false,false,shutdown(true),false,false,false,false,-1,{},"asr_protocol_error","识别模型回执不完整或选择方式不符",activeModel};
    if (!modelId.empty() && modelId!=activeModel)
        return {false,false,shutdown(true),false,false,false,false,-1,{},"asr_model_mismatch","转写服务返回了其他模型，请核对所选模型。",activeModel};

    auto res = startRes;
    auto pollStart = std::chrono::steady_clock::now();
    int consecutiveMisses = 0;
    while (res.value("running", false)) {
        if (cancelledNow()) {
            auto r = sendCancelAndConfirm();
            r.modelId = activeModel;
            return r;
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - pollStart).count();
        // Follow host 7200s execution budget instead of cutting off long audio at 300s.
        if (elapsed > 7200) {
            bool term = shutdown(true);
            return {false, true, term, false, false, false, true, -1, {}, "timeout", "等待转写服务超过执行预算，结果未知（可能仍在运行或计费）", activeModel};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        auto nextRes = callTool("status", {{"batchId", batch.batchId}});
        if (cancelledNow()) {
            auto r = sendCancelAndConfirm();
            r.modelId = activeModel;
            return r;
        }
        if (!nextRes["running"].is_boolean() || identity(nextRes)!=batch) {
            if (++consecutiveMisses < 3) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                continue;
            }
            bool term = shutdown(true);
            return {false, false, term, false, false, false, true, -1, {}, "asr_disconnected", detail(nextRes,"转写连接中断，结果未知（可能已受理或计费），未自动重发。"),activeModel};
        }
        consecutiveMisses = 0;
        res = std::move(nextRes);
    }
    bool term = shutdown(true);
    const auto srt = outDir / (wavName + ".srt");
    const auto& files=res["files"];
    if (!files.is_array() || files.size()!=1 || !files[0].is_object() || !files[0].contains("status"))
        return {false,false,term,false,false,false,false,-1,{},"asr_protocol_error","转写服务未返回单个音频文件的处理结果。",activeModel};
    const auto& item=files[0];
    const std::string fileStatus = item.value("status", std::string{});
    if (fileStatus == "cancelled") {
        return {false,true,term,true,false,false,false,-1,{},"cancelled","已停止识别",activeModel,batch.modelName,batch.timing};
    }
    if (fileStatus == "empty") {
        const bool verifiedNoSpeech = item.value("errorCode", std::string{}) == "no_speech";
        if (verifiedNoSpeech)
            return {false,false,term,false,true,false,false,0,{},"empty_transcript","服务明确返回无语音",activeModel,batch.modelName,batch.timing};
        return {false,false,term,false,false,false,false,-1,{},"asr_no_valid_segments",detail(item,"服务未返回有效句段"),activeModel,batch.modelName,batch.timing};
    }
    if (fileStatus!="saved") {
        const auto reason=detail(item,"转写未成功，请检查原声区间及模型。");
        if (desktopSubtitle) {
            // D15: Consume structured receipt fields directly. Never infer retryable from generic errors.
            const std::string rawCode = item.value("errorCode", std::string{});
            const bool isNoSpeech = (rawCode == "no_speech");
            const bool isUnknown = item.value("unknownOutcome", false);
            const bool isRetryable = !isNoSpeech && !isUnknown && item.value("retryable", false);
            const std::string code = isNoSpeech ? "empty_transcript" : (rawCode.empty() ? "asr_file_failed" : rawCode);
            return {false,false,term,false,isNoSpeech,isRetryable,isUnknown,isNoSpeech?0:-1,{},code,reason,activeModel,batch.modelName,batch.timing};
        }
        return {false,false,term,false,reason=="未识别到语音",false,false,-1,{},reason=="未识别到语音"?"empty_transcript":"asr_file_failed",reason,activeModel,batch.modelName,batch.timing};
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(srt,ec) || std::filesystem::is_symlink(srt,ec) || ec)
        return {false,false,term,false,false,false,false,-1,{},"asr_no_output","服务报告已保存，但未找到本次转写的字幕文件。",activeModel};
    if (item.contains("output") && (!item["output"].is_string() ||
        !std::filesystem::equivalent(srt,pathFromUtf8(item["output"].get<std::string>()),ec)))
        return {false,false,term,false,false,false,false,-1,{},"asr_output_mismatch","转写字幕与本次任务不匹配。",activeModel};
    std::string timingPath;
    if (item.contains("timingPath") && item["timingPath"].is_string()) {
        timingPath = item["timingPath"].get<std::string>();
    }
    const int reportedSegments = item.contains("segments") && item["segments"].is_number_integer()
        ? item["segments"].get<int>() : -1;
    return {true, false, term, false, false, false, false, reportedSegments, timingPath, "ok", "ok", activeModel, batch.modelName, batch.timing};
}
#endif

std::string configuredAny2Text() {
#ifdef _WIN32
    if (const auto* command = _wgetenv(L"MANDUO_ANY2TEXT"); command && *command) return pathToUtf8(command);
#else
    if (const auto* command = std::getenv("MANDUO_ANY2TEXT"); command && *command) return command;
#endif
    const auto disc = discoverRuntime();
    if (!disc.any2textExe.empty()) return pathToUtf8(disc.any2textExe);
    return {};
}

std::filesystem::path bridgeRegistryDir() {
#ifdef _WIN32
    if (const auto* dir = _wgetenv(L"BGXIONG_BRIDGE_REGISTRY_DIR"); dir && *dir) return dir;
    wchar_t local[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return std::filesystem::path(local) / L"BigBear" / L"local-bridge";
#endif
    return {};
}

}  // namespace

std::string discoverAny2Text() {
    return configuredAny2Text();
}

std::string readDesktopSubtitleGrant() {
    const auto dir = bridgeRegistryDir();
    if (dir.empty()) return {};
    std::ifstream in(dir / "manduo-subtitle.grant", std::ios::binary);
    if (!in) return {};
    std::string grant((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    while (!grant.empty() && (grant.back()=='\n' || grant.back()=='\r' || grant.back()==' ')) grant.pop_back();
    if (grant.size()!=64 || !std::all_of(grant.begin(), grant.end(), [](unsigned char c){
            return (c>='0'&&c<='9')||(c>='a'&&c<='f');
        })) return {};
    return grant;
}

nlohmann::json listSpeechModels() {
#ifdef _WIN32
    const auto command = configuredAny2Text();
    if (command.empty()) return {{"ok",false},{"code","asr_service_unavailable"},{"message","请配置比格熊 Any2Text 入口"}};
    nlohmann::json models;
    const auto result = runAny2TextRpc(command, {"--mcp"}, pathFromUtf8(command).parent_path(),
        {}, {}, {}, {}, nullptr, &models, false);
    if (!result.ok) return {{"ok",false},{"code",result.code},{"message",result.message}};
    return {{"ok",true},{"models",std::move(models)}};
#else
    return {{"ok",false},{"code","unsupported_platform"}};
#endif
}

nlohmann::json listSubtitleModels() {
#ifdef _WIN32
    const auto command = configuredAny2Text();
    if (command.empty()) return {{"ok",false},{"code","asr_service_unavailable"},{"message","请配置比格熊 Any2Text 入口"}};
    if (readDesktopSubtitleGrant().empty())
        return {{"ok",false},{"code","asr_service_unavailable"},{"message","请先打开比格熊后再读取字幕模型"}};
    nlohmann::json models;
    const auto result = runAny2TextRpc(command, {"--mcp"}, pathFromUtf8(command).parent_path(),
        {}, {}, {}, {}, nullptr, &models, true);
    if (!result.ok) return {{"ok",false},{"code",result.code},{"message",result.message}};
    nlohmann::json timed = nlohmann::json::array();
    for (auto& model : models) {
        if (!model.contains("timings") || !model["timings"].is_array()) continue;
        const bool timedOk = std::any_of(model["timings"].begin(), model["timings"].end(), [](const auto& timing) {
            return timing == "segmentTimed" || timing == "unitTimed";
        });
        if (!timedOk) continue;
        timed.push_back(std::move(model));
    }
    nlohmann::json revision;
    if (!timed.empty() && timed.front().contains("configRevision")) revision = timed.front()["configRevision"];
    auto report = nlohmann::json{{"ok",true},{"models",std::move(timed)}};
    if (!revision.is_null()) report["configRevision"] = revision;
    return report;
#else
    return {{"ok",false},{"code","unsupported_platform"}};
#endif
}

nlohmann::json runSpeechAnalysis(project::ProjectStore& store,
                                 const SpeechAnalysisOptions& opts,
                                 const std::atomic_bool* externalCancel) {
    const auto asset = store.getAsset(opts.assetVersionId);
    if (!asset || !asset->originalPath || asset->originalPath->empty()) {
        return {{"ok", false}, {"code", "asset_not_found"}, {"message", "asset has no local media path"}};
    }
    const auto mediaPath = std::filesystem::path(pathFromUtf8(*asset->originalPath));
    if (!std::filesystem::exists(mediaPath)) {
        return {{"ok", false}, {"code", "media_offline"}, {"message", "media file does not exist"}};
    }
    const bool customSource = !opts.sourceId.empty() && opts.sourceId != "bigbear";
    const auto resolvedCommand = opts.asrCommand.empty() ? configuredAny2Text() : opts.asrCommand;
    if (!customSource && resolvedCommand.empty()) {
        return {{"ok", false}, {"code", "asr_service_unavailable"},
                {"message", "no ASR service command configured (user-initiated Any2Text endpoint required)"}};
    }
    if (!customSource && opts.desktopSubtitle && readDesktopSubtitleGrant().empty()) {
        return {{"ok", false}, {"code", "asr_service_unavailable"},
                {"message", "请先打开比格熊后再识别字幕"}};
    }
    std::vector<std::string> resolvedArgs = opts.asrArgs;
    if (!customSource) {
        std::string fname = pathToUtf8(pathFromUtf8(resolvedCommand).filename());
        std::transform(fname.begin(), fname.end(), fname.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (fname == "bgxiong-any2text.exe" || fname == "bgxiong-any2text" || fname == "any2text.exe") {
            const bool hasMcp = std::find(resolvedArgs.begin(), resolvedArgs.end(), "--mcp") != resolvedArgs.end();
            if (!hasMcp) resolvedArgs.insert(resolvedArgs.begin(), "--mcp");
        }
    }

    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto stageDir = store.root() / "cache" / ("speech-stage-" + stamp);
    const auto inDir = stageDir / "input";
    const auto outDir = stageDir / "output";
    std::error_code ec;
    std::filesystem::create_directories(inDir, ec);
    std::filesystem::create_directories(outDir, ec);
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() {
            std::error_code e;
            std::filesystem::remove_all(dir, e);
        }
    } cleanup{stageDir};

    const auto wavPath = inDir / "clip.wav";
    const double s0 = std::max(0.0, opts.startSec);
    std::vector<std::string> ffArgs = {
        opts.ffmpegExecutable.empty() ? "ffmpeg" : opts.ffmpegExecutable,
        "-nostdin", "-v", "error", "-y",
        "-ss", std::to_string(s0),
        "-i", pathToUtf8(mediaPath)
    };
    if (opts.durationSec > 0.0) {
        ffArgs.push_back("-t");
        ffArgs.push_back(std::to_string(opts.durationSec));
    }
    AudioParams route;
    route.audioStreamIndex=opts.audioStreamIndex;
    route.channel=opts.channel;
    const auto args=asrRoute(opts.audioStreamIndex,opts.channel);
    if (args.empty() || media::streamNumber(media::probeAudioStreams(mediaPath),route)<0)
        return {{"ok",false},{"code","audio_extract_failed"},{"message","所选音流或声道不可用，请重新选择"}};
    ffArgs.insert(ffArgs.end(),args.begin(),args.end());
    ffArgs.insert(ffArgs.end(), {"-vn", "-map_metadata", "-1", "-ac", "1", "-ar", "16000", "-c:a", "pcm_s16le", pathToUtf8(wavPath)});

#ifdef _WIN32
    const int ffRc = runProcessSync(ffArgs, stageDir, 120000, externalCancel);
    if (ffRc != 0 || !std::filesystem::exists(wavPath) || std::filesystem::file_size(wavPath, ec) <= 80) {
        return {{"ok", false}, {"code", "audio_extract_failed"},
                {"audioStreamIndex", opts.audioStreamIndex},
                {"message", "failed to extract selected audio stream 0:a:" + std::to_string(opts.audioStreamIndex)}};
    }

    nlohmann::json custom;
    RpcResult rpcRes;
    if (!opts.sourceId.empty() && opts.sourceId != "bigbear") {
        custom = transcribeCustomSubtitle(opts.sourceId, opts.modelId, opts.language, wavPath, opts.configRevision, externalCancel);
        rpcRes.ok = custom.value("ok", false);
        rpcRes.code = custom.value("code", rpcRes.ok ? "ok" : "asr_file_failed");
        rpcRes.message = custom.value("message", "");
        rpcRes.modelId = custom.value("modelId", opts.modelId);
        rpcRes.modelName = custom.value("modelName", "");
        rpcRes.timing = custom.value("timing", "segmentTimed");
        rpcRes.noSpeech = custom.value("noSpeech", false);
        rpcRes.retryable = custom.value("retryable", false);
        rpcRes.unknownOutcome = custom.value("unknownOutcome", false);
    } else {
        rpcRes = runAny2TextRpc(resolvedCommand, resolvedArgs, stageDir, inDir, outDir, opts.language, opts.modelId, externalCancel, nullptr, opts.desktopSubtitle, opts.configRevision, opts.expectedLocation);
    }
    if (!rpcRes.ok) {
        return {{"ok", false},
                {"code", rpcRes.code},
                {"message", rpcRes.message},
                {"modelId",rpcRes.modelId},
                {"waitStopped", rpcRes.waitStopped},
                {"serviceTerminated", rpcRes.serviceTerminated},
                {"tempCleaned", true}};
    }

    if (externalCancel && externalCancel->load()) {
        return {{"ok", false},
                {"code", "late_write_refused"},
                {"message", "analysis cancelled before write; late result discarded"},
                {"waitStopped", true},
                {"serviceTerminated", rpcRes.serviceTerminated},
                {"tempCleaned", true}};
    }

    nlohmann::json segments = custom.contains("segments") ? custom["segments"] : parseSrtFile(outDir / "clip.wav.srt", s0);
    if (custom.contains("segments")) {
        for (auto& seg : segments) {
            seg["beginSec"] = seg.value("beginSec", 0.0) + s0;
            seg["endSec"] = seg.value("endSec", 0.0) + s0;
        }
    }
    if (segments.empty()) {
        return {{"ok", false},
                {"code", "empty_transcript"},
                {"message", "ASR produced no valid speech segments; refusing to write empty captions"},
                {"tempCleaned", true}};
    }

    for (const auto& seg:segments) {
        if (seg.at("beginSec").get<double>() < s0 ||
            (opts.durationSec>0 && seg.at("endSec").get<double>() > s0+opts.durationSec+.001))
            return {{"ok",false},{"code","asr_range_error"},{"message","字幕时间超出所选音频区间，未写入分析。"},
                    {"modelId",rpcRes.modelId},{"tempCleaned",true}};
    }
    std::string fullText;
    for (const auto& seg : segments) {
        if (!fullText.empty()) fullText += " ";
        fullText += seg.value("text", "");
    }

    nlohmann::json capabilityGaps = nlohmann::json::array();
    capabilityGaps.push_back("word_alignment");
    capabilityGaps.push_back("speaker_diarization");

    // A different model or recognition result is a distinct take. Identical takes retain human edits.
    auto keyInput = nlohmann::json::array({opts.assetVersionId, opts.audioStreamIndex,
        s0, opts.durationSec, opts.language, rpcRes.modelId, segments});
    // Keep existing stereo analysis IDs and their manual transcript corrections.
    if (opts.channel!="stereo") keyInput.push_back(opts.channel);
    const std::string analysisId = "speech-" + project::sha256Bytes(keyInput.dump()).substr(0, 16);

    nlohmann::json payload = {
        {"analysisId", analysisId},
        {"assetVersionId", opts.assetVersionId},
        {"audioStreamIndex", opts.audioStreamIndex},
        {"channel",opts.channel},
        {"language", opts.language},
        {"modelId",rpcRes.modelId},
        {"modelName",rpcRes.modelName},
        {"modelSelection",opts.modelId.empty() ? "default" : "explicit"},
        {"requestedTiming",rpcRes.timing},
        {"startSec", s0},
        {"durationSec", opts.durationSec},
        {"transcript", fullText},
        {"segments", segments},
        {"unknowns", nlohmann::json::array()},
        {"capabilityGaps", capabilityGaps}
    };

    if (opts.saveToAnalysis) {
        project::AnalysisRecord rec;
        rec.analysisId = analysisId;
        rec.assetVersionId = opts.assetVersionId;
        rec.kind = "speech_transcript";
        rec.algorithmVersion = "any2text-srt-v1";
        rec.confidence = 0.8;
        rec.timeBase = {1, 1000};
        rec.startPts = static_cast<int64_t>(s0 * 1000.0);
        const double endSec = segments.back().value("endSec", s0 + opts.durationSec);
        rec.endPts = static_cast<int64_t>(endSec * 1000.0);
        rec.payload = payload.dump();
        if (!store.upsertAnalysis(rec, false)) {
            auto saved = store.getAnalysis(analysisId);
            if (!saved || saved->kind!="speech_transcript" || saved->assetVersionId!=opts.assetVersionId)
                return {{"ok",false},{"code","analysis_conflict"},{"message","无法读取已有转写"}};
            auto existing = nlohmann::json::parse(saved->payload, nullptr, false);
            if (!existing.is_object() || !existing["segments"].is_array() || !existing["transcript"].is_string())
                return {{"ok",false},{"code","invalid_payload"},{"message","已有转写内容不可用"}};
            payload["segments"] = std::move(existing["segments"]);
            payload["transcript"] = std::move(existing["transcript"]);
            payload["reusedAnalysis"] = true;
        }
    }

    payload["ok"] = true;
    payload["savedToAnalysis"] = opts.saveToAnalysis;
    payload["serviceTerminated"] = rpcRes.serviceTerminated;
    payload["tempCleaned"] = true;
    return payload;
#else
    return {{"ok", false}, {"code", "unsupported_platform"}, {"message", "SpeechAnalysis currently implemented for Windows"}};
#endif
}

nlohmann::json timelineSpeech(project::ProjectStore& store,const nlohmann::json& request,
                              SpeechAnalysisOptions opts,const std::atomic_bool* cancel,
                              const SpeechProgress& progress) {
    using J=nlohmann::json;
    auto fail=[](const char* code,const std::string& message) -> J {
        return {{"ok",false},{"code",code},{"message",message},{"cues",J::array()}};
    };
    const auto seq=store.loadSequence(store.resolveSequence(request.value("sequenceId","")));
    const auto stale=[&]{return store.currentRevision()!=seq.revision ||
        request.at("expectedRevision").get<int64_t>()!=seq.revision;};
    const auto scope=request.at("scope").get<std::string>();
    if (scope!="clip" && scope!="range" && scope!="track")
        return fail("invalid_scope","请选择片段、选区或整轨");
    const auto lo=scope=="range"?request.at("beginFrame").get<int64_t>():int64_t{0};
    const auto hi=scope=="range"?request.at("endFrame").get<int64_t>():int64_t{INT32_MAX};
    if (lo<0 || hi<=lo) return fail("invalid_range","请先设置时间线入出点");
    auto selected=findClip(seq,request.at("clipId").get<std::string>());
    if (!selected) return fail("clip_not_found","请先选择要识别的片段或音轨");
    auto track=findTrack(seq,selected->trackId);
    // A video and its linked source may now refer to different takes or J/L cuts.
    if (track && track->kind==TrackKind::Video && selected->linkGroupId) {
        const Clip* peer=nullptr;
        for (const auto& t:seq.audioTracks) for (const auto& c:t.clips)
            if (c.linkGroupId==selected->linkGroupId) {
                if (peer) return fail("ambiguous_audio","请选择具体的声音片段");
                peer=&c;
            }
        if (!peer) return fail("missing_audio","请选择已连接的声音片段");
        selected=peer;
        track=findTrack(seq,peer->trackId);
    }
    if (!track || track->muted) return fail("track_muted","请先选择未静音的轨道");
    const auto retry=request.value("retryClipIds",std::unordered_set<Id>{});
    std::vector<Cue> cues;
    J failures=J::array(), parts=J::array();
    const auto fps=seq.frameRate.toDouble();
    std::unordered_map<Id,bool> verified;
    std::unordered_map<std::string,J> takes;
    opts.saveToAnalysis=false;
    opts.sourceId=request.value("sourceId", opts.sourceId);
    opts.configRevision=request.value("configRevision", opts.configRevision);
    if (request.contains("modelId") && request["modelId"].is_string())
        opts.modelId=request["modelId"].get<std::string>();
    opts.desktopSubtitle=request.value("desktopSubtitle", opts.desktopSubtitle);
    int total=0, done=0;
    for (const auto& clip:track->clips) {
        if ((scope=="clip" && clip.clipId!=selected->clipId) || !clip.enabled || clip.audio.muted ||
            (track->kind==TrackKind::Video && (clip.pictureOnly || clip.linkGroupId)) ||
            (!retry.empty() && !retry.contains(clip.clipId))) continue;
        const auto begin=std::max(lo,clip.timeline.begin),end=std::min(hi,clip.timeline.end);
        if (end<=begin) continue;
        ++total;
    }
    if (progress) progress(0, total, "prepare");
    for (const auto& clip:track->clips) {
        if ((scope=="clip" && clip.clipId!=selected->clipId) || !clip.enabled || clip.audio.muted ||
            (track->kind==TrackKind::Video && (clip.pictureOnly || clip.linkGroupId)) ||
            (!retry.empty() && !retry.contains(clip.clipId))) continue;
        const auto begin=std::max(lo,clip.timeline.begin),end=std::min(hi,clip.timeline.end);
        if (end<=begin) continue;
        if (cancel && *cancel) return fail("cancelled","已停止转写");
        if (stale()) return fail("revision_conflict","工程有新编辑，请重新选择片段");
        const auto frame=[&](const SourceTime& p){return ticksToProjectFrameDouble(p.pts,p.timeBase,seq.frameRate);};
        const auto u0=frame(clip.sourceStart),u1=frame(clip.sourceEnd);
        SpeedMap map(clip.speed,u0,u1);
        const auto [a,b]=sourceFramesInRange(clip,begin,end,seq.frameRate);
        if (b-a<1.e-8) { ++done; if (progress) progress(done, total, "recognize"); continue; } // Range wholly inside a silent freeze.
        if (progress) progress(done, total, "recognize");
        opts.assetVersionId=clip.assetVersionId;
        opts.audioStreamIndex=clip.audio.audioStreamIndex;
        opts.channel=clip.audio.channel;
        opts.startSec=a/fps;
        opts.durationSec=(b-a)/fps;
        const auto key=J::array({opts.assetVersionId,opts.audioStreamIndex,opts.channel,a,b}).dump();
        if (!takes.contains(key)) {
            try {
                if (!verified.contains(clip.assetVersionId)) {
                    const auto asset=store.getAsset(clip.assetVersionId);
                    verified[clip.assetVersionId]=asset && asset->originalPath &&
                        (!asset->sha256 || project::sha256File(pathFromUtf8(*asset->originalPath))==*asset->sha256);
                }
                takes[key]=verified[clip.assetVersionId]?runSpeechAnalysis(store,opts,cancel):
                    fail("media_offline","素材已改变，请重新链接");
            } catch (const std::exception&) {takes[key]=fail("source_error","请检查原件和识别服务");}
        }
        const auto& result=takes.at(key);
        if (!result.value("ok",false)) {
            if (result.value("code","")!="empty_transcript")
                failures.push_back({{"clipId",clip.clipId},{"code",result.value("code","source_error")},
                                    {"message",result.value("message","请检查识别服务")}});
            ++done;
            if (progress) progress(done, total, "recognize");
            continue;
        }
        parts.push_back({{"clipId",clip.clipId},{"audioStreamIndex",opts.audioStreamIndex},
                         {"channel",opts.channel},{"modelId",result.at("modelId")},{"startSec",opts.startSec},
                         {"durationSec",opts.durationSec}});
        // A freeze maps many timeline positions to the same source sample. Use the
        // trailing edge for speech onset and the leading edge for speech end.
        const auto project=[&](double sec,bool onset) {
            const double u=std::clamp(sec*fps,a,b);
            double t=map.timelineAtSource(u);
            if (clip.speed) for (const auto& k:clip.speed->keys)
                if (k.holdFrames>0 && std::abs(k.source-u)<1.e-7) {
                    const auto start=k.source<=u0+1.e-7?0.:map.timelineAtSource(k.source)-k.holdFrames;
                    t=start+(onset?k.holdFrames:0.);
                }
            return std::clamp(clip.timeline.begin+int64_t(std::llround(t)),begin,end);
        };
        for (const auto& row:result.at("segments")) {
            Cue c;
            c.begin=project(row.at("beginSec").get<double>(),true);
            c.end=project(row.at("endSec").get<double>(),false);
            if (c.end<=c.begin) continue;
            c.text=row.at("text").get<std::string>();
            c.language=opts.language;
            c.binding="clip";
            c.clipId=clip.clipId;
            cues.push_back(std::move(c));
        }
        ++done;
        if (progress) progress(done, total, "recognize");
    }
    if (cancel && *cancel) return fail("cancelled","已停止转写");
    if (stale()) return fail("revision_conflict","工程有新编辑，请重新选择片段");
    const bool empty=cues.empty(), partial=!failures.empty();
    return {{"ok",!empty},{"code",partial?"partial":empty?"empty_transcript":"ok"},
            {"message",partial?failures.front().at("message").get<std::string>():empty?"未识别到语音":""},
            {"revision",seq.revision},{"trackId",track->trackId},{"cues",cues},{"failures",failures},{"parts",parts}};
}

namespace {

struct MixdownPlanData {
    bool ok{false};
    std::string code;
    std::string message;
    Sequence sequence;
    std::vector<std::string> selectedTrackIds;
    std::string scope;
    std::string explicitClipId;
    int64_t f0{0};
    int64_t f1{0};
    int64_t totalSamples{0};
    int64_t durationMs{0};
    uint64_t estimatedBytes{0};
    int estimatedRequests{1};
    bool exceedsSingleLimit{false};
    bool exceedsRiffLimit{false};
    nlohmann::json tracks = nlohmann::json::array();
    nlohmann::json excluded = nlohmann::json::array();
};

MixdownPlanData computeMixdownPlan(project::ProjectStore& store, const nlohmann::json& request) {
    MixdownPlanData out;
    const std::string seqId = request.value("sequenceId", std::string{});
    Sequence seq;
    try {
        seq = store.renderSequence(seqId.empty() ? store.resolveSequence() : store.resolveSequence(seqId));
    } catch (const std::exception& e) {
        out.code = "sequence_not_found";
        out.message = e.what();
        return out;
    }
    if (request.contains("expectedRevision") && request["expectedRevision"].is_number_integer()) {
        if (seq.revision != request["expectedRevision"].get<int64_t>()) {
            out.code = "revision_conflict";
            out.message = "工程或序列已变化，请重新打开识别";
            return out;
        }
    }
    out.sequence = seq;
    out.scope = request.value("scope", std::string("track"));
    if (out.scope != "track" && out.scope != "range" && out.scope != "clip") {
        out.code = "invalid_scope";
        out.message = "请选择整轨、选区或片段";
        return out;
    }

    bool anySolo = false;
    for (const auto* list : {&seq.videoTracks, &seq.audioTracks})
        for (const auto& t : *list) anySolo |= t.solo;

    // Build candidate tracks list (audio tracks + video tracks that carry independent embedded audio).
    auto addTrackSummary = [&](const Track& t, int ordinal) {
        int includedClips = 0;
        int64_t minB = INT64_MAX, maxE = 0;
        int64_t durFrames = 0;
        const bool audibleBySoloMute = !t.muted && (!anySolo || t.solo);
        std::string reason;
        if (t.muted) reason = "已静音";
        else if (anySolo && !t.solo) reason = "未独奏";
        for (const auto& c : t.clips) {
            if (!c.enabled || c.audio.muted) continue;
            if (t.kind == TrackKind::Video && (c.pictureOnly || c.linkGroupId.has_value())) continue;
            ++includedClips;
            minB = std::min(minB, c.timeline.begin);
            maxE = std::max(maxE, c.timeline.end);
            durFrames += c.timeline.duration();
        }
        const bool available = audibleBySoloMute && includedClips > 0;
        if (reason.empty() && includedClips == 0) reason = t.kind == TrackKind::Video ? "无独立声音片段" : "无有效声音片段";
        out.tracks.push_back({
            {"trackId", t.trackId},
            {"kind", t.kind == TrackKind::Audio ? "audio" : "video"},
            {"label", (t.kind == TrackKind::Audio ? "A" : "V") + std::to_string(ordinal)},
            {"name", t.name.empty() ? t.trackId : t.name},
            {"clipCount", includedClips},
            {"durationMs", seq.frameRate.num > 0 ? mulDivRound(durFrames, 1000LL * seq.frameRate.den, seq.frameRate.num) : 0},
            {"beginFrame", includedClips > 0 ? minB : 0},
            {"endFrame", includedClips > 0 ? maxE : 0},
            {"muted", t.muted},
            {"solo", t.solo},
            {"locked", t.locked},
            {"available", available},
            {"reason", reason}
        });
    };
    int aIdx = 0;
    for (const auto& t : seq.audioTracks) addTrackSummary(t, ++aIdx);
    int vIdx = 0;
    for (const auto& t : seq.videoTracks) {
        ++vIdx;
        bool hasIndep = false;
        for (const auto& c : t.clips) {
            if (c.enabled && !c.audio.muted && !c.pictureOnly && !c.linkGroupId.has_value()) {
                hasIndep = true;
                break;
            }
        }
        if (hasIndep) addTrackSummary(t, vIdx);
    }

    // Resolve requested tracks/clip.
    std::set<std::string> requestedIds;
    if (request.contains("trackIds") && request["trackIds"].is_array()) {
        for (const auto& item : request["trackIds"]) {
            if (item.is_string() && !item.get<std::string>().empty()) {
                requestedIds.insert(item.get<std::string>());
            }
        }
    }

    int64_t f0 = INT64_MAX;
    int64_t f1 = 0;
    if (out.scope == "clip") {
        const std::string cid = request.value("clipId", std::string{});
        const Clip* hit = cid.empty() ? nullptr : findClip(seq, cid);
        if (!hit) {
            out.code = "clip_not_found";
            out.message = "片段模式下请先明确选择一个声音片段";
            return out;
        }
        const Track* tr = findTrack(seq, hit->trackId);
        if (tr && tr->kind == TrackKind::Video && hit->linkGroupId) {
            const Clip* peer = nullptr;
            for (const auto& at : seq.audioTracks) {
                for (const auto& ac : at.clips) {
                    if (ac.linkGroupId == hit->linkGroupId) {
                        if (peer) {
                            out.code = "ambiguous_audio";
                            out.message = "该画面关联了多条音轨，请直接选择具体声音片段";
                            return out;
                        }
                        peer = &ac;
                    }
                }
            }
            if (!peer) {
                out.code = "missing_audio";
                out.message = "未找到该画面关联的声音片段";
                return out;
            }
            hit = peer;
            tr = findTrack(seq, peer->trackId);
        }
        if (!tr || !hit->enabled || hit->audio.muted || tr->muted || (anySolo && !tr->solo)) {
            out.code = "track_muted";
            out.message = "所选片段当前无有效声音输出（已静音/禁用/未独奏）";
            return out;
        }
        out.explicitClipId = hit->clipId;
        out.selectedTrackIds = {tr->trackId};
        f0 = hit->timeline.begin;
        f1 = hit->timeline.end;
    } else {
        if (requestedIds.empty()) {
            out.code = "no_tracks_selected";
            out.message = "请至少勾选一条有效声音轨";
            return out;
        }
        int64_t rLo = 0, rHi = INT64_MAX;
        if (out.scope == "range") {
            rLo = request.value("beginFrame", int64_t{0});
            rHi = request.value("endFrame", int64_t{0});
            if (rLo < 0 || rHi <= rLo) {
                out.code = "invalid_range";
                out.message = "请先设置有效的时间线入出点";
                return out;
            }
        }
        int usableClips = 0;
        for (const auto* list : {&seq.audioTracks, &seq.videoTracks}) {
            for (const auto& t : *list) {
                if (!requestedIds.contains(t.trackId)) continue;
                if (t.muted) {
                    out.excluded.push_back({{"trackId", t.trackId}, {"reason", "已静音"}});
                    continue;
                }
                if (anySolo && !t.solo) {
                    out.excluded.push_back({{"trackId", t.trackId}, {"reason", "其他轨处于独奏"}});
                    continue;
                }
                out.selectedTrackIds.push_back(t.trackId);
                for (const auto& c : t.clips) {
                    if (!c.enabled || c.audio.muted) continue;
                    if (t.kind == TrackKind::Video && (c.pictureOnly || c.linkGroupId.has_value())) continue;
                    const int64_t b = std::max(rLo, c.timeline.begin);
                    const int64_t e = std::min(rHi, c.timeline.end);
                    if (e <= b) continue;
                    ++usableClips;
                    f0 = std::min(f0, b);
                    f1 = std::max(f1, e);
                }
            }
        }
        if (out.selectedTrackIds.empty() || usableClips == 0) {
            out.code = "empty_audio_selection";
            out.message = "所选轨道在当前范围内没有可识别的有效声音";
            return out;
        }
        if (out.scope == "range") {
            f0 = rLo;
            f1 = rHi;
        }
    }

    if (f1 <= f0) {
        out.code = "invalid_range";
        out.message = "混音区间为空";
        return out;
    }
    out.f0 = f0;
    out.f1 = f1;
    out.totalSamples = mulDivRound(f1 - f0, 16000LL * seq.frameRate.den, seq.frameRate.num);
    out.durationMs = mulDivRound(out.totalSamples, 1000LL, 16000LL);
    out.estimatedBytes = static_cast<uint64_t>(44 + std::max<int64_t>(0, out.totalSamples) * 2);

    uint64_t maxBytes = request.value("maxInputBytes", uint64_t{0});
    uint64_t maxDurMs = request.value("maxDurationMs", uint64_t{0});
    if (const char* envMaxB = std::getenv("MANDUO_ASR_TEST_MAX_BYTES"); envMaxB && *envMaxB) {
        const auto v = std::strtoull(envMaxB, nullptr, 10);
        if (v > 0) maxBytes = (maxBytes == 0) ? v : std::min(maxBytes, v);
    }
    if (const char* envMaxD = std::getenv("MANDUO_ASR_TEST_MAX_DURATION_MS"); envMaxD && *envMaxD) {
        const auto v = std::strtoull(envMaxD, nullptr, 10);
        if (v > 0) maxDurMs = (maxDurMs == 0) ? v : std::min(maxDurMs, v);
    }
    constexpr uint64_t kRiffMax = static_cast<uint64_t>(UINT32_MAX - 36);
    out.exceedsRiffLimit = out.estimatedBytes > kRiffMax;
    const bool overBytes = (maxBytes > 0 && out.estimatedBytes > maxBytes);
    const bool overDur = (maxDurMs > 0 && static_cast<uint64_t>(out.durationMs) > maxDurMs);
    out.exceedsSingleLimit = out.exceedsRiffLimit || overBytes || overDur;
    if (out.exceedsSingleLimit) {
        uint64_t limitBytes = kRiffMax;
        if (maxBytes > 0) limitBytes = std::min(limitBytes, maxBytes);
        uint64_t limitDurBytes = maxDurMs > 0 ? (44 + (maxDurMs * 16000ULL / 1000ULL) * 2ULL) : kRiffMax;
        limitBytes = std::min(limitBytes, limitDurBytes);
        const uint64_t usable = limitBytes > 4096 ? limitBytes - 4096 : 16000;
        out.estimatedRequests = static_cast<int>(std::max<uint64_t>(1, (out.estimatedBytes + usable - 1) / usable));
    } else {
        out.estimatedRequests = 1;
    }
    out.ok = true;
    out.code = "ok";
    return out;
}

bool parseSrtAndTimingStrict(const std::filesystem::path& srtPath,
                             const std::string& timingPathStr,
                             int reportedSegments,
                             int64_t windowDurationMs,
                             nlohmann::json& outSegments,
                             std::string& errCode,
                             std::string& errMessage) {
    outSegments = nlohmann::json::array();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(srtPath, ec) || std::filesystem::is_symlink(srtPath, ec) || ec) {
        errCode = "asr_no_output";
        errMessage = "未找到本次识别的 SRT 文件";
        return false;
    }
    std::ifstream in(srtPath, std::ios::binary);
    if (!in) {
        errCode = "asr_no_output";
        errMessage = "无法读取 SRT 字幕文件";
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // Normalize line endings and strip UTF-8 BOM.
    if (raw.size() >= 3 && static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB && static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }
    std::string normalized;
    normalized.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] == '\r') {
            if (i + 1 < raw.size() && raw[i + 1] == '\n') continue;
            normalized.push_back('\n');
        } else {
            normalized.push_back(raw[i]);
        }
    }
    auto parseMs = [](const std::string& ts, int64_t& msOut) -> bool {
        int h = 0, m = 0, s = 0, ms = 0;
        char sep = ',';
        if (std::sscanf(ts.c_str(), "%d:%d:%d%c%d", &h, &m, &s, &sep, &ms) != 5) return false;
        if (h < 0 || m < 0 || m > 59 || s < 0 || s > 59 || ms < 0 || ms > 999 || (sep != ',' && sep != '.')) return false;
        msOut = (int64_t(h) * 3600 + int64_t(m) * 60 + int64_t(s)) * 1000 + ms;
        return true;
    };

    std::istringstream iss(normalized);
    std::string line;
    int idx = 0;
    while (std::getline(iss, line)) {
        line = trimStr(line);
        if (line.empty()) continue;
        bool allDigits = std::all_of(line.begin(), line.end(), [](unsigned char c) { return std::isdigit(c); });
        if (allDigits && !std::getline(iss, line)) {
            errCode = "asr_srt_invalid";
            errMessage = "SRT 字幕块缺少时间码";
            return false;
        }
        line = trimStr(line);
        const auto arrow = line.find("-->");
        if (arrow == std::string::npos) {
            errCode = "asr_srt_invalid";
            errMessage = "SRT 时间码格式无效";
            return false;
        }
        int64_t bMs = 0, eMs = 0;
        if (!parseMs(trimStr(line.substr(0, arrow)), bMs) || !parseMs(trimStr(line.substr(arrow + 3)), eMs)) {
            errCode = "asr_srt_invalid";
            errMessage = "SRT 时间戳解析失败";
            return false;
        }
        if (bMs < 0 || eMs <= bMs || (windowDurationMs > 0 && eMs > windowDurationMs + 1)) {
            errCode = "asr_range_error";
            errMessage = "字幕时间超出混音音频区间，已整批拒收";
            return false;
        }
        std::string text;
        while (std::getline(iss, line)) {
            auto t = trimStr(line);
            if (t.empty()) break;
            if (!text.empty()) text += "\n";
            text += t;
        }
        if (text.empty()) {
            errCode = "asr_srt_invalid";
            errMessage = "SRT 包含空文字句段";
            return false;
        }
        outSegments.push_back({
            {"index", idx++},
            {"startMs", bMs},
            {"endMs", eMs},
            {"beginSec", bMs / 1000.0},
            {"endSec", eMs / 1000.0},
            {"text", text},
            {"units", nlohmann::json::array()}
        });
    }
    if (reportedSegments >= 0 && static_cast<int>(outSegments.size()) != reportedSegments) {
        errCode = "asr_segment_count_mismatch";
        errMessage = "回执声明句数与 SRT 实际条数不一致";
        return false;
    }
    if (outSegments.empty()) {
        errCode = "asr_no_valid_segments";
        errMessage = "服务未返回有效句段";
        return false;
    }

    // Validate companion .timing.json when delivered.
    if (!timingPathStr.empty()) {
        const auto timingPath = pathFromUtf8(timingPathStr);
        if (!std::filesystem::is_regular_file(timingPath, ec) || std::filesystem::is_symlink(timingPath, ec) || ec) {
            errCode = "asr_timing_invalid";
            errMessage = "时间附件缺失或不可读";
            return false;
        }
        auto srtParent = std::filesystem::weakly_canonical(srtPath.parent_path(), ec);
        auto tParent = std::filesystem::weakly_canonical(timingPath.parent_path(), ec);
        if (ec || srtParent != tParent) {
            errCode = "asr_timing_invalid";
            errMessage = "时间附件与 SRT 不在同一输出目录";
            return false;
        }
        std::ifstream tin(timingPath, std::ios::binary);
        auto doc = nlohmann::json::parse(tin, nullptr, false);
        if (!doc.is_object() || doc.value("schemaVersion", 0) != 1 || !doc["cues"].is_array()) {
            errCode = "asr_timing_invalid";
            errMessage = "时间附件格式无效（schemaVersion != 1）";
            return false;
        }
        const auto& cues = doc["cues"];
        if (cues.size() != outSegments.size()) {
            errCode = "asr_timing_mismatch";
            errMessage = "时间附件条数与 SRT 不一致";
            return false;
        }
        for (size_t i = 0; i < cues.size(); ++i) {
            const auto& c = cues[i];
            auto& seg = outSegments[i];
            if (!c.is_object() || !c["startMs"].is_number_integer() || !c["endMs"].is_number_integer()
                || !c["text"].is_string() || !c["units"].is_array()) {
                errCode = "asr_timing_invalid";
                errMessage = "时间附件句段字段缺失";
                return false;
            }
            const int64_t cs = c["startMs"].get<int64_t>();
            const int64_t ce = c["endMs"].get<int64_t>();
            if (cs != seg["startMs"].get<int64_t>() || ce != seg["endMs"].get<int64_t>()) {
                errCode = "asr_timing_mismatch";
                errMessage = "时间附件起止时间与 SRT 不一致";
                return false;
            }
            nlohmann::json validUnits = nlohmann::json::array();
            for (const auto& u : c["units"]) {
                if (!u.is_object() || !u["startMs"].is_number_integer() || !u["endMs"].is_number_integer() || !u["text"].is_string()) {
                    errCode = "asr_timing_invalid";
                    errMessage = "时间附件词级单元字段无效";
                    return false;
                }
                const int64_t us = u["startMs"].get<int64_t>();
                const int64_t ue = u["endMs"].get<int64_t>();
                const std::string ut = u["text"].get<std::string>();
                if (ut.empty() || us < cs - 1 || ue > ce + 1 || ue < us) {
                    errCode = "asr_timing_invalid";
                    errMessage = "时间附件词级单元超出句段范围";
                    return false;
                }
                validUnits.push_back({{"startMs", us}, {"endMs", ue}, {"text", ut}});
            }
            seg["units"] = std::move(validUnits);
        }
    }
    return true;
}

bool writeWavSliceFromContinuous(const std::filesystem::path& fullWav,
                                 const std::filesystem::path& outWav,
                                 int64_t startSample,
                                 int64_t sampleCount) {
    if (sampleCount <= 0) return false;
    std::ifstream in(fullWav, std::ios::binary);
    if (!in) return false;
    in.seekg(44 + startSample * 2, std::ios::beg);
    if (!in) return false;
    std::ofstream out(outWav, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    auto put = [&](uint32_t n, int bytes = 4) {
        for (int i = 0; i < bytes; ++i) out.put(static_cast<char>((n >> (8 * i)) & 255));
    };
    out.write("RIFF", 4); put(static_cast<uint32_t>(36 + sampleCount * 2));
    out.write("WAVEfmt ", 8); put(16); put(1, 2); put(1, 2); put(16000);
    put(32000); put(2, 2); put(16, 2);
    out.write("data", 4); put(static_cast<uint32_t>(sampleCount * 2));
    std::vector<char> buf(65536);
    int64_t remain = sampleCount * 2;
    while (remain > 0 && in && out) {
        const auto chunk = static_cast<std::streamsize>(std::min<int64_t>(remain, buf.size()));
        in.read(buf.data(), chunk);
        const auto got = in.gcount();
        if (got <= 0) break;
        out.write(buf.data(), got);
        remain -= got;
    }
    out.close();
    std::error_code ec;
    return remain == 0 && std::filesystem::file_size(outWav, ec) == static_cast<uint64_t>(44 + sampleCount * 2);
}

int64_t findLowEnergyPause(const std::filesystem::path& fullWav, int64_t nearSample, int64_t minSample, int64_t maxSample) {
    const int64_t lo = std::max(minSample, nearSample - 16000 * 10);
    const int64_t hi = std::min(maxSample, nearSample + 16000 * 10);
    if (hi <= lo + 1600) return std::clamp(nearSample, minSample, maxSample);
    std::ifstream in(fullWav, std::ios::binary);
    if (!in) return std::clamp(nearSample, minSample, maxSample);
    constexpr int64_t kWin = 1600; // 100 ms
    std::vector<int16_t> samples(kWin);
    int64_t bestPos = std::clamp(nearSample, minSample, maxSample);
    double bestEnergy = 1e30;
    for (int64_t pos = lo; pos + kWin <= hi; pos += kWin / 2) {
        in.seekg(44 + pos * 2, std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(samples.data()), kWin * 2)) break;
        double e = 0.0;
        for (int16_t s : samples) e += double(s) * double(s);
        if (e < bestEnergy) {
            bestEnergy = e;
            bestPos = pos + kWin / 2;
        }
    }
    return bestPos;
}

}  // namespace

nlohmann::json planDesktopSpeechMixdown(project::ProjectStore& store, const nlohmann::json& request) {
    const auto plan = computeMixdownPlan(store, request);
    nlohmann::json result = {
        {"ok", plan.ok},
        {"code", plan.code},
        {"message", plan.message},
        {"scope", plan.scope},
        {"tracks", plan.tracks},
        {"excluded", plan.excluded},
        {"selectedTrackIds", plan.selectedTrackIds},
        {"explicitClipId", plan.explicitClipId},
        {"beginFrame", plan.ok ? plan.f0 : 0},
        {"endFrame", plan.ok ? plan.f1 : 0},
        {"totalSamples", plan.totalSamples},
        {"durationMs", plan.durationMs},
        {"estimatedBytes", plan.estimatedBytes},
        {"estimatedRequests", plan.estimatedRequests},
        {"exceedsSingleLimit", plan.exceedsSingleLimit},
        {"exceedsRiffLimit", plan.exceedsRiffLimit},
        {"sequenceId", plan.sequence.sequenceId},
        {"revision", plan.sequence.revision}
    };
    return result;
}

nlohmann::json runDesktopMixdownSpeech(project::ProjectStore& store,
                                       const nlohmann::json& request,
                                       SpeechAnalysisOptions opts,
                                       const std::atomic_bool* cancel,
                                       const SpeechProgress& progress,
                                       const nlohmann::json& retryWindowState) {
    using J = nlohmann::json;
    const auto batchStart = std::chrono::steady_clock::now();
    auto failRes = [&](const std::string& code, const std::string& msg, const J& extra = J::object()) -> J {
        J res = {{"ok", false}, {"code", code}, {"message", msg}, {"segments", J::array()},
                 {"windows", J::array()}, {"failedWindows", J::array()}, {"tempCleaned", true}};
        if (extra.is_object()) for (auto it = extra.begin(); it != extra.end(); ++it) res[it.key()] = it.value();
        return res;
    };
    if (progress) progress(0, 100, "prepare");
    const auto plan = computeMixdownPlan(store, request);
    if (!plan.ok) return failRes(plan.code, plan.message);
    if (cancel && cancel->load()) return failRes("cancelled", "已停止识别");

    uint64_t maxBytes = request.value("maxInputBytes", uint64_t{0});
    uint64_t maxDurMs = request.value("maxDurationMs", uint64_t{0});
    if (const char* envMaxB = std::getenv("MANDUO_ASR_TEST_MAX_BYTES"); envMaxB && *envMaxB) {
        const auto v = std::strtoull(envMaxB, nullptr, 10);
        if (v > 0) maxBytes = (maxBytes == 0) ? v : std::min(maxBytes, v);
    }
    if (const char* envMaxD = std::getenv("MANDUO_ASR_TEST_MAX_DURATION_MS"); envMaxD && *envMaxD) {
        const auto v = std::strtoull(envMaxD, nullptr, 10);
        if (v > 0) maxDurMs = (maxDurMs == 0) ? v : std::min(maxDurMs, v);
    }
    const bool allowChunking = request.value("allowChunking", false);
    if (plan.exceedsSingleLimit && !allowChunking) {
        return failRes("exceeds_single_limit",
                       "混音音频超出当前模型单次传输上限，请缩短选区或确认按停顿分窗",
                       {{"exceedsSingleLimit", true}, {"estimatedRequests", plan.estimatedRequests},
                        {"estimatedBytes", plan.estimatedBytes}, {"durationMs", plan.durationMs}});
    }

    const bool customSource = !opts.sourceId.empty() && opts.sourceId != "bigbear";
    if (!customSource) {
        if (opts.asrCommand.empty()) opts.asrCommand = configuredAny2Text();
        if (opts.asrCommand.empty()) return failRes("asr_service_unavailable", "请先打开比格熊后再识别字幕");
        if (opts.desktopSubtitle && readDesktopSubtitleGrant().empty())
            return failRes("asr_service_unavailable", "请先打开比格熊后再识别字幕");
        if (opts.asrArgs.empty()) opts.asrArgs = {"--mcp"};
    }

    // Build an isolated sequence copy keeping ONLY selected tracks (or single explicit clip).
    Sequence mixSeq = plan.sequence;
    std::set<std::string> selectedSet(plan.selectedTrackIds.begin(), plan.selectedTrackIds.end());
    auto filterTracks = [&](std::vector<Track>& tracks, bool isAudio) {
        for (auto it = tracks.begin(); it != tracks.end(); ) {
            if (!selectedSet.contains(it->trackId)) {
                it = tracks.erase(it);
                continue;
            }
            // Solo was already resolved globally in computeMixdownPlan; clear flags so excluded
            // solo tracks cannot silence the isolated selected tracks.
            it->muted = false;
            it->solo = false;
            it->hidden = true;
            if (plan.scope == "clip" && !plan.explicitClipId.empty()) {
                it->clips.erase(std::remove_if(it->clips.begin(), it->clips.end(),
                    [&](const Clip& c) { return c.clipId != plan.explicitClipId; }), it->clips.end());
                // Clear transition metadata on single-clip isolation so missing incoming clips do not abort buildGraph.
                for (auto& c : it->clips) c.transform.transition = {};
            } else if (!isAudio) {
                it->clips.erase(std::remove_if(it->clips.begin(), it->clips.end(),
                    [](const Clip& c) { return c.pictureOnly || c.linkGroupId.has_value(); }), it->clips.end());
            }
            if (it->clips.empty()) it = tracks.erase(it);
            else ++it;
        }
    };
    filterTracks(mixSeq.audioTracks, true);
    filterTracks(mixSeq.videoTracks, false);
    if (mixSeq.audioTracks.empty() && mixSeq.videoTracks.empty()) {
        return failRes("empty_audio_selection", "所选轨道在当前范围内没有可识别的有效声音");
    }

    // Gather and verify required media inputs (mirroring ExportJob.cpp).
    media::MediaInputs inputs;
    std::set<Id> usedAssets;
    for (const auto* list : {&mixSeq.videoTracks, &mixSeq.audioTracks})
        for (const auto& t : *list)
            for (const auto& c : t.clips)
                if (c.enabled && !c.assetVersionId.empty()) usedAssets.insert(c.assetVersionId);
    for (const auto& aid : usedAssets) {
        const auto asset = store.getAsset(aid);
        if (!asset) return failRes("media_offline", "所选轨包含缺失素材，请重新链接");
        std::filesystem::path p;
        if (asset->relativePath && !asset->relativePath->empty()) p = store.root() / pathFromUtf8(*asset->relativePath);
        else if (asset->originalPath && !asset->originalPath->empty()) p = pathFromUtf8(*asset->originalPath);
        std::error_code ec;
        if (p.empty() || !std::filesystem::is_regular_file(p, ec) || ec)
            return failRes("media_offline", "所选轨包含离线素材，请重新链接");
        if (asset->sha256 && asset->sha256->size() == 64 && project::sha256File(p) != *asset->sha256)
            return failRes("media_altered", "所选轨包含已更改的素材，请重新链接");
        inputs[aid] = media::MediaInput{p, asset->kindName(), asset->hasAudio};
    }

    const auto stamp = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    const auto stageDir = store.root() / "cache" / ("mixdown-asr-" + stamp);
    std::error_code ec;
    std::filesystem::create_directories(stageDir, ec);
    struct Cleanup {
        std::filesystem::path dir;
        ~Cleanup() {
            std::error_code e;
            std::filesystem::remove_all(dir, e);
        }
    } cleanup{stageDir};

    const auto fullWav = stageDir / "mixdown.wav";
    media::Engine engine;
    engine.setMediaInputs(inputs);
    if (!engine.buildGraph(mixSeq)) {
        return failRes("graph_incomplete", "混音图构建失败，请检查所选轨道的素材和音流");
    }
    const auto mixReport = engine.exportMixdownWav(fullWav, plan.f0, plan.f1, cancel,
        [&](int64_t done, int64_t total) {
            if (progress && total > 0) {
                progress(static_cast<int>(done * 100 / total), 100, "mix");
            }
        });
    if (!mixReport.ok) {
        return failRes(mixReport.code, mixReport.message);
    }

    // S7.4 sanitized diagnostics (never log audio content, paths, transcript text, or credentials).
    const auto diag = J{
        {"batchId", "mix-" + stamp},
        {"scope", plan.scope},
        {"trackCount", plan.selectedTrackIds.size()},
        {"excludedCount", plan.excluded.size()},
        {"f0", plan.f0},
        {"f1", plan.f1},
        {"totalSamples", mixReport.metrics.totalSamples},
        {"sourceChannels", mixReport.metrics.sourceChannels},
        {"prePeak", mixReport.metrics.prePeak},
        {"preRms", mixReport.metrics.preRms},
        {"postPeak", mixReport.metrics.postPeak},
        {"postRms", mixReport.metrics.postRms},
        {"digitalSilence", mixReport.metrics.digitalSilence},
        {"suspectedPhaseCancel", mixReport.metrics.suspectedPhaseCancel},
        {"modelId", opts.modelId.empty() ? "default" : opts.modelId}
    };
    std::cerr << "[MANDUO_ASR_DIAG] " << diag.dump() << std::endl;

    if (mixReport.metrics.digitalSilence) {
        return failRes("digital_silence", "所选轨道在当前区间为数字静音，未发送到识别服务",
                       {{"noSpeech", true}, {"diagnostics", diag}});
    }

    // Build window list: 1 window unless exceeding single limit and user confirmed pause chunking.
    struct WindowSpec {
        std::string key;
        int64_t sampleStart{0};
        int64_t sampleCount{0};
        int64_t ownStartMs{0};
        int64_t ownEndMs{0};
    };
    std::vector<WindowSpec> windows;
    const int64_t totalSamples = mixReport.metrics.totalSamples;
    if (!plan.exceedsSingleLimit) {
        windows.push_back({"w-0-" + std::to_string(totalSamples), 0, totalSamples, 0, plan.durationMs});
    } else {
        int64_t maxWinSamples = totalSamples;
        if (maxBytes > 4096) maxWinSamples = std::min<int64_t>(maxWinSamples, static_cast<int64_t>((maxBytes - 4096) / 2));
        if (maxDurMs > 0) maxWinSamples = std::min<int64_t>(maxWinSamples, static_cast<int64_t>(maxDurMs * 16));
        maxWinSamples = std::min<int64_t>(maxWinSamples, static_cast<int64_t>((UINT32_MAX - 4096) / 2));
        if (maxWinSamples < 16000) return failRes("limit_too_small", "模型传输上限过小，无法切片");
        constexpr int64_t kOverlap = 16000 * 2; // 2s overlap context
        int64_t cur = 0;
        int wIdx = 0;
        while (cur < totalSamples) {
            const int64_t idealEnd = std::min(totalSamples, cur + maxWinSamples);
            int64_t splitAt = idealEnd;
            if (idealEnd < totalSamples) {
                splitAt = findLowEnergyPause(fullWav, idealEnd - kOverlap, cur + std::min<int64_t>(maxWinSamples / 2, 16000), idealEnd);
                if (splitAt <= cur) splitAt = idealEnd;
            }
            const int64_t ctxStart = std::max<int64_t>(0, cur - (wIdx > 0 ? kOverlap / 2 : 0));
            const int64_t ctxEnd = std::min(totalSamples, splitAt + (splitAt < totalSamples ? kOverlap / 2 : 0));
            int64_t realEnd = ctxEnd;
            if (realEnd - ctxStart > maxWinSamples) realEnd = ctxStart + maxWinSamples;
            WindowSpec w;
            w.key = "w-" + std::to_string(ctxStart) + "-" + std::to_string(realEnd);
            w.sampleStart = ctxStart;
            w.sampleCount = realEnd - ctxStart;
            w.ownStartMs = mulDivRound(cur, 1000LL, 16000LL);
            w.ownEndMs = mulDivRound(splitAt, 1000LL, 16000LL);
            windows.push_back(w);
            cur = splitAt;
            ++wIdx;
        }
    }

    // D15: Compute mixdown SHA-256 and exact window specs so retry NEVER reuses stale results
    // from a modified audio file (even if the replacement has the same length).
    const std::string mixdownSha256 = project::sha256File(fullWav);
    J windowSpecs = J::array();
    for (const auto& w : windows) {
        windowSpecs.push_back({{"key", w.key}, {"sampleStart", w.sampleStart},
                               {"sampleCount", w.sampleCount}, {"ownStartMs", w.ownStartMs},
                               {"ownEndMs", w.ownEndMs}});
    }
    const bool priorFingerprintMatches = retryWindowState.is_object()
        && retryWindowState.value("mixdownSha256", std::string{}) == mixdownSha256
        && retryWindowState.contains("windowSpecs")
        && retryWindowState["windowSpecs"] == windowSpecs;
    J windowResults = priorFingerprintMatches && retryWindowState.contains("results") && retryWindowState["results"].is_object()
        ? retryWindowState["results"] : J::object();
    if (retryWindowState.is_object() && !retryWindowState.empty() && !priorFingerprintMatches && !retryWindowState.contains("results")) {
        // Reject legacy retry cache lacking mixdownSha256 verification.
        windowResults = J::object();
    }
    auto packRetryState = [&](const J& resMap) -> J {
        return J{{"mixdownSha256", mixdownSha256}, {"windowSpecs", windowSpecs}, {"results", resMap}};
    };
    J failedWindows = J::array();
    int doneCount = 0;
    const int winTotal = static_cast<int>(windows.size());
    bool anyUnknown = false;
    bool allNoSpeech = true;
    bool stopConfirmedOut = false;
    bool wasCancelled = false;
    std::string activeModelId = opts.modelId;

    for (size_t wi = 0; wi < windows.size(); ++wi) {
        const auto& w = windows[wi];
        if (windowResults.contains(w.key) && windowResults[w.key].value("ok", false)) {
            if (!windowResults[w.key].value("noSpeech", false)) allNoSpeech = false;
            ++doneCount;
            continue;
        }
        if (cancel && cancel->load()) {
            wasCancelled = true;
            stopConfirmedOut = true;
            break;
        }
        if (progress) progress(doneCount, winTotal, "recognize");

        const auto wDir = stageDir / ("win-" + std::to_string(wi));
        const auto inDir = wDir / "input";
        const auto outDir = wDir / "output";
        std::filesystem::create_directories(inDir, ec);
        std::filesystem::create_directories(outDir, ec);
        const auto wWav = inDir / "clip.wav";
        if (windows.size() == 1) {
            std::filesystem::copy_file(fullWav, wWav, std::filesystem::copy_options::overwrite_existing, ec);
            if (ec) return failRes("io_error", "无法准备识别音频");
        } else if (!writeWavSliceFromContinuous(fullWav, wWav, w.sampleStart, w.sampleCount)) {
            return failRes("io_error", "无法切片连续混音音频");
        }

        const int64_t wDurMs = mulDivRound(w.sampleCount, 1000LL, 16000LL);
        const int64_t wOffsetMs = mulDivRound(w.sampleStart, 1000LL, 16000LL);
        J wSegs = J::array();
        bool wOk = false;
        bool wNoSpeech = false;
        bool wRetryable = false;
        bool wUnknown = false;
        bool wCancelled = false;
        bool wStopConfirmed = false;
        std::string wCode, wMsg;

        if (customSource) {
            const auto custom = transcribeCustomSubtitle(opts.sourceId, opts.modelId, opts.language, wWav, opts.configRevision, cancel);
            wOk = custom.value("ok", false);
            wNoSpeech = custom.value("noSpeech", false);
            wRetryable = !wNoSpeech && !custom.value("unknownOutcome", false) && custom.value("retryable", false);
            wUnknown = custom.value("unknownOutcome", false);
            wCode = custom.value("code", wOk ? "ok" : "asr_file_failed");
            wMsg = custom.value("message", "");
            if (wCode == "cancelled") {
                wCancelled = true;
                wStopConfirmed = custom.value("stopConfirmed", false);
            }
            if (custom.contains("modelId") && custom["modelId"].is_string()) activeModelId = custom["modelId"].get<std::string>();
            if (wOk && custom.contains("segments") && custom["segments"].is_array()) {
                for (const auto& s : custom["segments"]) {
                    const int64_t sMs = static_cast<int64_t>(std::llround(s.value("beginSec", 0.0) * 1000.0));
                    const int64_t eMs = static_cast<int64_t>(std::llround(s.value("endSec", 0.0) * 1000.0));
                    if (sMs < 0 || eMs <= sMs || eMs > wDurMs + 1) {
                        wOk = false; wCode = "asr_range_error"; wMsg = "自配服务返回的时间码超出混音边界"; break;
                    }
                    wSegs.push_back({{"startMs", wOffsetMs + sMs}, {"endMs", wOffsetMs + eMs},
                                     {"text", s.value("text", "")}, {"units", J::array()}});
                }
            }
        } else {
            const auto rpc = runAny2TextRpc(opts.asrCommand, opts.asrArgs, wDir, inDir, outDir,
                                            opts.language, opts.modelId, cancel, nullptr,
                                            opts.desktopSubtitle, opts.configRevision, opts.expectedLocation);
            activeModelId = rpc.modelId.empty() ? activeModelId : rpc.modelId;
            if (!rpc.ok) {
                wOk = false;
                wNoSpeech = rpc.noSpeech;
                wRetryable = rpc.retryable;
                wUnknown = rpc.unknownOutcome;
                wCode = rpc.code;
                wMsg = rpc.message;
                if (rpc.code == "cancelled") {
                    wCancelled = true;
                    wStopConfirmed = rpc.stopConfirmed;
                }
            } else {
                J parsedSegs;
                if (!parseSrtAndTimingStrict(outDir / "clip.wav.srt", rpc.timingPath, rpc.reportedSegments, wDurMs, parsedSegs, wCode, wMsg)) {
                    wOk = false;
                } else {
                    wOk = true;
                    for (auto seg : parsedSegs) {
                        seg["startMs"] = seg["startMs"].get<int64_t>() + wOffsetMs;
                        seg["endMs"] = seg["endMs"].get<int64_t>() + wOffsetMs;
                        if (seg.contains("units") && seg["units"].is_array()) {
                            for (auto& u : seg["units"]) {
                                u["startMs"] = u["startMs"].get<int64_t>() + wOffsetMs;
                                u["endMs"] = u["endMs"].get<int64_t>() + wOffsetMs;
                            }
                        }
                        wSegs.push_back(std::move(seg));
                    }
                }
            }
        }

        if (wCancelled) {
            wasCancelled = true;
            stopConfirmedOut = wStopConfirmed;
            anyUnknown |= wUnknown;
            failedWindows.push_back({{"key", w.key}, {"code", wCode}, {"message", wMsg},
                                     {"retryable", false}, {"unknownOutcome", wUnknown}});
            break;
        }
        if (wOk) {
            allNoSpeech = false;
            windowResults[w.key] = {{"ok", true}, {"noSpeech", false}, {"ownStartMs", w.ownStartMs},
                                    {"ownEndMs", w.ownEndMs}, {"segments", std::move(wSegs)}};
        } else if (wNoSpeech) {
            windowResults[w.key] = {{"ok", true}, {"noSpeech", true}, {"ownStartMs", w.ownStartMs},
                                    {"ownEndMs", w.ownEndMs}, {"segments", J::array()}};
        } else {
            anyUnknown |= wUnknown;
            failedWindows.push_back({{"key", w.key}, {"code", wCode}, {"message", wMsg},
                                     {"retryable", wRetryable}, {"unknownOutcome", wUnknown}});
            // D15: Stop dispatching subsequent windows immediately when outcome is unknown!
            if (wUnknown) break;
        }
        ++doneCount;
    }

    if (wasCancelled || (cancel && cancel->load())) {
        const std::string cancelMsg = stopConfirmedOut
            ? "已停止识别"
            : "已停止等待，本次结果不会写入，服务可能仍在运行或计费";
        return failRes("cancelled", cancelMsg,
                       {{"windowResults", packRetryState(windowResults)},
                        {"stopConfirmed", stopConfirmedOut},
                        {"unknownOutcome", !stopConfirmedOut},
                        {"diagnostics", diag}});
    }
    if (!failedWindows.empty()) {
        const auto& firstErr = failedWindows.front();
        return failRes(anyUnknown ? "unknown_outcome" : firstErr.value("code", "asr_failed"),
                       firstErr.value("message", "部分窗口识别失败"),
                       {{"windowResults", packRetryState(windowResults)}, {"failedWindows", failedWindows},
                        {"unknownOutcome", anyUnknown}, {"diagnostics", diag}});
    }

    // Merge succeeded windows; deduplicate only in adjacent overlap bands using midpoint ownership.
    J mergedSegments = J::array();
    for (const auto& w : windows) {
        if (!windowResults.contains(w.key) || !windowResults[w.key].value("ok", false)) {
            return failRes("missing_window_receipt", "窗口回执不完整，已拒绝写入");
        }
        for (const auto& seg : windowResults[w.key]["segments"]) {
            const int64_t sMs = seg["startMs"].get<int64_t>();
            const int64_t eMs = seg["endMs"].get<int64_t>();
            const int64_t mid = (sMs + eMs) / 2;
            if (windows.size() > 1 && (mid < w.ownStartMs || mid >= w.ownEndMs)) continue;
            // Guard exact overlap duplicate against the immediately preceding kept segment.
            if (windows.size() > 1 && !mergedSegments.empty()) {
                const auto& prev = mergedSegments.back();
                const int64_t ps = prev["startMs"].get<int64_t>();
                const int64_t pe = prev["endMs"].get<int64_t>();
                if (sMs < pe && eMs > ps && prev["text"] == seg["text"]) continue;
            }
            mergedSegments.push_back(seg);
        }
    }

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - batchStart).count();
    if (allNoSpeech || mergedSegments.empty()) {
        return failRes("empty_transcript", "所选音频经模型确认无语音",
                       {{"noSpeech", true}, {"diagnostics", diag}, {"elapsedMs", elapsedMs}});
    }
    return {
        {"ok", true},
        {"code", "ok"},
        {"message", ""},
        {"modelId", activeModelId},
        {"sequenceId", plan.sequence.sequenceId},
        {"revision", plan.sequence.revision},
        {"scope", plan.scope},
        {"clipId", plan.explicitClipId},
        {"f0", plan.f0},
        {"f1", plan.f1},
        {"segments", mergedSegments},
        {"windowCount", windows.size()},
        {"windowResults", windowResults},
        {"failedWindows", J::array()},
        {"diagnostics", diag},
        {"elapsedMs", elapsedMs},
        {"tempCleaned", true}
    };
}

nlohmann::json reviseSpeechSegment(project::ProjectStore& store,
                                   const std::string& analysisId,
                                   int segmentIndex,
                                   const std::string& revisedText,
                                   const std::string& speaker,
                                   const std::string& note) {
    auto rec = store.getAnalysis(analysisId);
    if (!rec || rec->kind != "speech_transcript") {
        return {{"ok", false}, {"code", "analysis_not_found"}, {"message", "speech_transcript analysis not found"}};
    }
    auto payload = nlohmann::json::parse(rec->payload, nullptr, false);
    if (payload.is_discarded() || !payload.contains("segments") || !payload["segments"].is_array()) {
        return {{"ok", false}, {"code", "invalid_payload"}, {"message", "corrupt speech payload"}};
    }
    auto& segs = payload["segments"];
    if (segmentIndex < 0 || segmentIndex >= static_cast<int>(segs.size())) {
        return {{"ok", false}, {"code", "segment_out_of_range"}, {"message", "segmentIndex out of range"}};
    }
    auto& seg = segs[segmentIndex];
    if (!revisedText.empty()) {
        seg["text"] = revisedText;
        seg["manualOverride"] = true;
    }
    if (!speaker.empty()) seg["speaker"] = speaker;
    if (!note.empty()) seg["note"] = note;

    std::string fullText;
    for (const auto& s : segs) {
        if (!fullText.empty()) fullText += " ";
        fullText += s.value("text", "");
    }
    payload["transcript"] = fullText;
    rec->payload = payload.dump();
    store.upsertAnalysis(*rec);
    return {{"ok", true}, {"analysisId", analysisId}, {"segment", seg}, {"transcript", fullText}};
}

}  // namespace manduo::application
