#include "SpeechAnalysis.h"
#include "application/SubtitleSource.h"
#include "application/AsrBatch.h"
#include "application/RuntimeRegistry.h"
#include "application/TimelineMap.h"
#include "domain/SpeedMap.h"
#include "media/MediaProbe.h"
#include "project/JsonCodec.h"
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
                         bool desktopSubtitle = false) {
    std::wstring grant;
    if (desktopSubtitle) {
        const auto token = readDesktopSubtitleGrant();
        if (token.empty()) return {false,false,false,"asr_service_unavailable","请先打开比格熊后再读取字幕模型"};
        grant.assign(token.begin(), token.end());
    }
    auto environment=asrEnvironment(inDir,outDir,grant);
    if (environment.empty()) return {false,false,false,"asr_environment_error","无法准备转写进程环境"};
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE childStdinR = nullptr, childStdinW = nullptr;
    HANDLE childStdoutR = nullptr, childStdoutW = nullptr;
    if (!CreatePipe(&childStdinR, &childStdinW, &sa, 0) ||
        !CreatePipe(&childStdoutR, &childStdoutW, &sa, 0)) {
        if (childStdinR) CloseHandle(childStdinR);
        if (childStdinW) CloseHandle(childStdinW);
        return {false, false, false, "pipe_error", "cannot create stdio pipes"};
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
        return {false, false, false, "asr_service_unavailable", "failed to start ASR service process"};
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
    auto rpc = [&](const std::string& method, const nlohmann::json& params) -> nlohmann::json {
        if (cancel && cancel->load()) return {};
        const int id = ++reqId;
        std::string line = nlohmann::json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump() + "\n";
        DWORD written = 0;
        if (!WriteFile(childStdinW, line.data(), static_cast<DWORD>(line.size()), &written, nullptr)) return {};
        auto t0 = std::chrono::steady_clock::now();
        while (!(cancel && cancel->load())) {
            const auto nl = readBuf.find('\n');
            if (nl != std::string::npos) {
                std::string one = readBuf.substr(0, nl);
                readBuf.erase(0, nl + 1);
                auto j = nlohmann::json::parse(one, nullptr, false);
                if (j.is_object() && j.contains("id") && j["id"]==id && j["result"].is_object()) return j["result"];
                continue;
            }
            DWORD avail = 0;
            if (!PeekNamedPipe(childStdoutR, nullptr, 0, nullptr, &avail, nullptr)) break;
            if (avail > 0) {
                char tmp[4096];
                DWORD got = 0;
                if (!ReadFile(childStdoutR, tmp, std::min<DWORD>(avail, sizeof(tmp)), &got, nullptr) || got == 0) break;
                if (readBuf.size() + got > 8*1024*1024) return {};
                readBuf.append(tmp, got);
            } else {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0).count();
                if (elapsed > 45000) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        return {};
    };

    auto cancelledNow = [&] { return cancel && cancel->load(); };
    auto stopCancelled = [&]() -> RpcResult {
        const bool term = shutdown(true);
        return {false, true, term, "cancelled", "stopped waiting for Any2Text result"};
    };
    auto init = rpc("initialize", {{"protocolVersion", "2025-11-25"}, {"capabilities", nlohmann::json::object()},
                                   {"clientInfo", {{"name", "Manduo"}, {"version", "1"}}}});
    if (cancelledNow()) return stopCancelled();
    if (!init.contains("capabilities")) {
        bool term = shutdown(true);
        return {false, false, term, "asr_protocol_error", "ASR service did not return capabilities"};
    }
    std::string notif = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n";
    DWORD nw = 0;
    WriteFile(childStdinW, notif.data(), static_cast<DWORD>(notif.size()), &nw, nullptr);

    auto callTool = [&](const std::string& tool, const nlohmann::json& a) -> nlohmann::json {
        auto rep = rpc("tools/call", {{"name", "any2text_" + tool}, {"arguments", a}});
        if (!rep.is_object() || !rep["content"].is_array() || rep["content"].empty() ||
            !rep["content"][0].is_object() || !rep["content"][0]["text"].is_string()) return nlohmann::json::object();
        const auto text=rep["content"][0]["text"].get<std::string>();
        if (rep["isError"]!=false) return {{"error",text}};
        auto parsed=nlohmann::json::parse(text,nullptr,false);
        if (tool=="models" && parsed.is_array()) return parsed;
        return parsed.is_object()?parsed:nlohmann::json::object();
    };
    auto detail=[](const nlohmann::json& result,const std::string& fallback) {
        return result.contains("error") && result["error"].is_string() && result["error"]!="" ?
            result["error"].get<std::string>():fallback;
    };

    if (catalog) {
        auto rows = callTool("models", nlohmann::json::object());
        if (cancelledNow()) return stopCancelled();
        const bool term = shutdown(true);
        if (!rows.is_array() || !std::all_of(rows.begin(), rows.end(), [](const auto& m) {
                return m.is_object() && m.contains("id") && m["id"].is_string() && m["id"] != "" &&
                    m.contains("name") && m["name"].is_string() && m.contains("isDefault") && m["isDefault"].is_boolean() &&
                    m.contains("canPrepare") && m["canPrepare"].is_boolean() && m.contains("languages") &&
                    m["languages"].is_array() && m.contains("timings") && m["timings"].is_array();
            })) return {false,false,term,"asr_catalog_error",detail(rows,"比格熊识别模型列表不完整")};
        *catalog = std::move(rows);
        return {true,false,term,"ok","ok"};
    }

    nlohmann::json params={{"inputDir","."},{"outputDir","."},{"language",language}};
    if (!modelId.empty()) params["modelId"]=modelId;
    auto startRes=callTool("start",params);
    if (cancelledNow()) return stopCancelled();
    if (!startRes["batchId"].is_string() || startRes["batchId"]=="" || startRes["total"]!=1 ||
        !startRes["running"].is_boolean()) {
        bool term = shutdown(true);
        return {false, false, term, "asr_start_failed", detail(startRes,"请启动比格熊并检查已安装的本地转写模型")};
    }
    const auto identity = [](const nlohmann::json& row) {
        auto text = [&](const char* name) {
            const auto entry = row.find(name);
            return entry!=row.end() && entry->is_string() ? entry->get<std::string>() : std::string{};
        };
        return AsrBatch{text("batchId"),text("modelId"),text("modelName"),text("modelSelection"),text("timing")};
    };
    const auto batch = identity(startRes);
    const auto& activeModel = batch.modelId;
    if (!batch.validFor(modelId))
        return {false,false,shutdown(true),"asr_protocol_error","识别模型回执不完整或选择方式不符",activeModel};
    if (!modelId.empty() && modelId!=activeModel)
        return {false,false,shutdown(true),"asr_model_mismatch","转写服务返回了其他模型，请核对所选模型。",activeModel};

    auto res = startRes;
    auto pollStart = std::chrono::steady_clock::now();
    while (res.value("running", false)) {
        if (cancel && cancel->load()) {
            bool term = shutdown(true);
            return {false, true, term, "cancelled", "stopped waiting for Any2Text result"};
        }
        const auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::steady_clock::now() - pollStart).count();
        if (elapsed > 300) {
            bool term = shutdown(true);
            return {false, true, term, "timeout", "ASR polling timed out"};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        res = callTool("status", {{"batchId", batch.batchId}});
        if (cancelledNow()) return stopCancelled();
        if (!res["running"].is_boolean() || identity(res)!=batch) {
            bool term = shutdown(true);
            return {false, false, term, "asr_disconnected", detail(res,"转写连接中断，请检查比格熊后重试。"),activeModel};
        }
    }
    bool term = shutdown(true);
    const auto srt = outDir / "clip.wav.srt";
    const auto& files=res["files"];
    if (!files.is_array() || files.size()!=1 || !files[0].is_object() || !files[0].contains("status"))
        return {false,false,term,"asr_protocol_error","转写服务未返回单个音频文件的处理结果。",activeModel};
    const auto& item=files[0];
    if (item["status"]!="saved") {
        const auto reason=detail(item,"转写未成功，请检查原声区间及模型。");
        return {false,false,term,reason=="未识别到语音"?"empty_transcript":"asr_file_failed",reason,activeModel};
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(srt,ec) || std::filesystem::is_symlink(srt,ec) || ec)
        return {false,false,term,"asr_no_output","服务报告已保存，但未找到本次转写的字幕文件。",activeModel};
    if (item.contains("output") && (!item["output"].is_string() ||
        !std::filesystem::equivalent(srt,pathFromUtf8(item["output"].get<std::string>()),ec)))
        return {false,false,term,"asr_output_mismatch","转写字幕与本次任务不匹配。",activeModel};
    return {true, false, term, "ok", "ok", activeModel, batch.modelName, batch.timing};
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
        custom = transcribeCustomSubtitle(opts.sourceId, opts.modelId, opts.language, wavPath, opts.configRevision);
        rpcRes.ok = custom.value("ok", false);
        rpcRes.code = custom.value("code", rpcRes.ok ? "ok" : "asr_file_failed");
        rpcRes.message = custom.value("message", "");
        rpcRes.modelId = custom.value("modelId", opts.modelId);
        rpcRes.modelName = custom.value("modelName", "");
        rpcRes.timing = custom.value("timing", "segmentTimed");
    } else {
        rpcRes = runAny2TextRpc(resolvedCommand, resolvedArgs, stageDir, inDir, outDir, opts.language, opts.modelId, externalCancel, nullptr, opts.desktopSubtitle);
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
