#include "application/ToolCatalog.h"
#include "application/ProgramExpr.h"
#include "application/OperationCatalog.h"
#include <map>
#include <cstdlib>
#if defined(MANDUO_CAPTIONS) && defined(MANDUO_HAS_MEDIA)
#include "agent/audio/Agent.h"
#include "agent/OffscreenGuiApp.h"
#endif
#include <csignal>
#include <algorithm>
#include "application/Session.h"
#include "common/PathUtf8.h"
#include <atomic>
#include <fstream>
#include <sstream>
#include <iostream>
#include <nlohmann/json.hpp>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using manduo::application::SessionRegistry;
using Json = nlohmann::json;
#ifdef _WIN32
static BOOL WINAPI consoleInterrupt(DWORD type);
#endif

static int fail(const std::string& code, const std::string& message, int status = 2, Json extra = Json::object()) {
    Json j = {{"ok", false}, {"code", code}, {"message", message}};
    if(extra.is_object()) for(auto it=extra.begin(); it!=extra.end(); ++it) j[it.key()]=it.value();
    std::cout << j.dump() << "\n";
    return status;
}

static int apiHelp(const char* entry) {
    Json help={{"ok",true},{"usage","manduo-cli api find|describe|check|read|run [--project PATH] [--profile lite|standard|full] [--allow-dir DIR] [--file PATH|- | --args JSON]"},
               {"profiles",{"lite","standard","full"}},
               {"example",{{"programVersion",1},{"catalogRev","CURRENT"},{"programId","connection-check"},
                           {"steps",Json::array({{{"id","s"},{"op","manduo_connection_status"},{"args",Json::object()}}})},
                           {"return",{{"$ref","s#"}}}}}};
    if(entry) help["entry"]=entry;
    std::cout<<help.dump()<<"\n";
    return 0;
}

static std::string slurp(const std::string& path) {
    if (path == "-") {
        std::ostringstream os;
        os << std::cin.rdbuf();
        return os.str();
    }
    std::ifstream in(manduo::pathFromUtf8(path), std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path);
    std::ostringstream os;
    os << in.rdbuf();
    return os.str();
}

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")
#include <vector>
static std::vector<std::string> utf8Args;
static std::vector<char*> utf8Argv;
static int makeUtf8Argv(char** argvFallback, char*** outArgv) {
    int wargc = 0;
    wchar_t** wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
    if (!wargv) { *outArgv = argvFallback; return 0; }
    utf8Args.resize(static_cast<size_t>(wargc));
    utf8Argv.resize(static_cast<size_t>(wargc));
    for (int i = 0; i < wargc; ++i) {
        const int needed = WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string& slot = utf8Args[static_cast<size_t>(i)];
        slot.assign(needed > 0 ? static_cast<size_t>(needed - 1) : 0, static_cast<char>(0));
        if (needed > 1) WideCharToMultiByte(CP_UTF8, 0, wargv[i], -1, slot.data(), needed, nullptr, nullptr);
        utf8Argv[static_cast<size_t>(i)] = slot.data();
    }
    LocalFree(wargv);
    *outArgv = utf8Argv.data();
    return wargc;
}
#endif

static Json parseInput(const std::string& data) {
    auto input=manduo::program::decode(data);
    if(input.is_discarded()) throw manduo::program::Error("INVALID_JSON");
    return input;
}

static int programCommand(manduo::application::ToolCatalog& catalog,int argc,char** argv) {
    static const std::map<std::string,std::string> entries={
        {"find","manduo_find"},{"describe","manduo_describe"},{"check","manduo_check"},
        {"read","manduo_read"},{"run","manduo_run"}};
    if(argc>=3 && (std::string(argv[2])=="--help" || std::string(argv[2])=="-h")) return apiHelp(nullptr);
    if(argc<3 || !entries.contains(argv[2])) return fail("unknown_entry","Expected find, describe, check, read or run");
    const auto& entry=entries.at(argv[2]);
    std::string project,sourceFile,inputsFile,target,programId;
    Json input;
    bool supplied=false,selected=false,profile=false;
    std::vector<std::string> dirs;
    for(int i=3;i<argc;++i) {
        const std::string flag=argv[i];
        if(flag=="--help" || flag=="-h") return apiHelp(argv[2]);
        if(++i==argc) return fail("missing_argument",flag);
        const std::string item=argv[i];
        if(flag=="--file" || flag=="--args") {
            if(supplied) return fail("conflicting_inputs","Choose one JSON input");
            supplied=true;
            input=parseInput(flag=="--file" ? slurp(item) : item);
        } else if(flag=="--source-file" && sourceFile.empty() && !item.empty()) sourceFile=item;
        else if(flag=="--inputs-file" && inputsFile.empty() && !item.empty()) inputsFile=item;
        else if(flag=="--target" && target.empty() && !item.empty()) target=item;
        else if(flag=="--program-id" && programId.empty() && !item.empty()) programId=item;
        else if(flag=="--project" && !selected && !item.empty()) {
            selected=true;
            project=item;
        } else if(flag=="--profile" && !profile) {
            profile=true;
            catalog.setProfile(manduo::application::parseToolProfile(item));
        } else if(flag=="--allow-dir" && !item.empty()) dirs.push_back(item);
        else return fail("invalid_argument",flag);
    }
    catalog.setAllowedDirectories(dirs);
    catalog.setCommandProject(project);
    if(!sourceFile.empty() || !inputsFile.empty() || !target.empty() || !programId.empty()) {
        if(supplied || sourceFile.empty() || target.empty() || programId.empty() || (sourceFile=="-"&&inputsFile=="-") ||
           entry=="manduo_find" || entry=="manduo_describe")
            return fail("invalid_source","Use --source-file, --program-id and --target host|project:ID|workspace:ID");
        Json binding={{"kind","host"}};
        if(target.starts_with("project:")&&target.size()>8)binding={{"kind","project"},{"id",target.substr(8)}};
        else if(target.starts_with("workspace:")&&target.size()>10)binding={{"kind","workspace"},{"id",target.substr(10)}};
        else if(target!="host")return fail("invalid_target","Expected host, workspace:ID or project:ID");
        const auto live=catalog.api("manduo_describe",{{"view","version"}});
        input={{"scriptVersion",1},{"language","python"},{"action","execute"},{"source",slurp(sourceFile)},
               {"programId",programId},{"target",binding},{"apiRev",live.at("python").at("apiRev")},
               {"catalogRev",live.at("catalogRev")},{"rulesRev",live.at("rulesRev")}};
        if(!inputsFile.empty()) input["inputs"]=parseInput(slurp(inputsFile));
        supplied=true;
    }
    if(!supplied) {
        if(entry=="manduo_find") input=Json::object();
        else if(entry=="manduo_describe") input={{"view","version"}};
        else return fail("input_required","Use --file or --args");
    }
    if(!input.is_object()) return fail("invalid_input","Expected an object");
    Json result;
    try {
#ifdef _WIN32
        SetConsoleCtrlHandler(nullptr, FALSE);
        SetConsoleCtrlHandler(consoleInterrupt, TRUE);
#endif
        result=catalog.api(entry,input);
    } catch(const manduo::program::Error& error) {
        auto explained=manduo::program::explain(error.what(), error.detail);
        Json extra={{"nextAction", explained.at("nextAction")}};
        if(std::string(error.what())=="STALE_CATALOG" || std::string(error.what())=="STALE_RULES") {
            auto version=catalog.api("manduo_describe", {{"view","version"}});
            extra["catalogRev"]=version.at("catalogRev");
            extra["rulesRev"]=version.at("rulesRev");
        }
        return fail(error.what(), explained.at("message").get<std::string>(), 2, extra);
    }
    std::cout<<result.dump()<<'\n';
    auto state=result.value("state","");
    if(state=="unknown") return 5;
    if(state=="paused" || state=="pending") return 4;
    if(state=="failed" || state=="cancelled") return 3;
    return 0;
}

static int emitResult(const Json& result,int error=3) {
    std::cout << result.dump() << "\n";
    return result.value("ok",true)?0:error;
}
static std::atomic<manduo::application::ToolCatalog*> activeCatalog{};
static std::atomic_bool cancelRecovery{};
static void interrupt(int) { cancelRecovery=true; if(auto* live=activeCatalog.load()) live->cancel(); }
#ifdef _WIN32
static BOOL WINAPI consoleInterrupt(DWORD type) {
    if(type==CTRL_C_EVENT || type==CTRL_BREAK_EVENT || type==CTRL_CLOSE_EVENT) {
        interrupt(0);
        return TRUE;
    }
    return FALSE;
}
#endif
struct ClearHandler {
    ~ClearHandler() {
        activeCatalog.store(nullptr);
        std::signal(SIGINT,SIG_DFL);
#ifdef _WIN32
        std::signal(SIGBREAK,SIG_DFL);
        SetConsoleCtrlHandler(consoleInterrupt, FALSE);
#endif
    }
};

int main(int argc, char** argv) {
#ifdef _WIN32
    const int utf8Argc = makeUtf8Argv(argv, &argv);
    if (utf8Argc > 0) argc = utf8Argc;
#endif

    try {
        if (argc < 2) {
            std::cerr << "manduo-cli api find|describe|check|read|run [--project PATH] [--file PATH|- | --args JSON]\n";
            return 1;
        }
        const std::string cmd = argv[1];
        auto require = [&](int n, const std::string& usage) {
            if (argc < n) throw std::runtime_error(usage);
        };
        manduo::application::ToolCatalog catalog;
        if(const auto* env=std::getenv("MANDUO_TOOL_PROFILE")) catalog.setProfile(manduo::application::parseToolProfile(env));
        ClearHandler cleanup;
        activeCatalog=&catalog;
        std::signal(SIGINT,interrupt);
#ifdef _WIN32
        std::signal(SIGBREAK,interrupt);
#endif
#if defined(MANDUO_CAPTIONS) && defined(MANDUO_HAS_MEDIA)
        manduo::agent::OffscreenGuiAppGuard guiGuard(argc,argv);
        if(cmd=="auto-audio") {
            if(argc!=2)return emitResult({{"ok",false},{"error","请通过标准输入提供单个任务"}});
            return emitResult(manduo::agent::runAudio(catalog,parseInput(slurp("-")),cancelRecovery));
        }
#endif
#ifdef _WIN32
        // Qt may replace the CRT handler; keep cancel on the catalog after the GUI app exists.
        SetConsoleCtrlHandler(nullptr, FALSE);
        SetConsoleCtrlHandler(consoleInterrupt, TRUE);
#endif
        if(cmd=="api") return programCommand(catalog,argc,argv);
        if(cmd=="--help" || cmd=="help") {
            return emitResult({{"usage","manduo-cli api find|describe|check|read|run [--project PATH] [--file PATH|- | --args JSON]"},
                {"shortcuts",{"plan-decisions","review-assets","export-job","verify-delivery","quality-check",
                "edit-history","revert-edit","speech","multicam","timeline-exchange","recovery-list","recovery-restore","package"}},
                {"maintenanceOnly",{"seed-index"}}});
        }
        auto invoke=[&](const std::string& name,Json args,int code=3) {
            catalog.setCommandProject(argv[2]);
            return emitResult(catalog.single(name,args),code);
        };
        if(cmd=="plan-decisions" || cmd=="review-assets" || cmd=="export-job" || cmd=="verify-delivery" ||
           cmd=="quality-check" || cmd=="timeline-exchange" || cmd=="multicam" || cmd=="edit-history" ||
           cmd=="revert-edit" || cmd=="speech") {
            require(4,cmd+" <dir> <request.json|->");
            static const std::map<std::string,std::string> ids={
                {"plan-decisions","manduo_plan_decisions"},{"review-assets","manduo_read_source_frames"},
                {"export-job","manduo_export_job"},{"verify-delivery","manduo_verify_delivery"},
                {"quality-check","manduo_quality_check"},{"timeline-exchange","manduo_timeline_exchange"},
                {"multicam","manduo_multicam"},{"edit-history","manduo_edit_history"},
                {"revert-edit","manduo_revert_edit"},{"speech","manduo_speech"}};
            return invoke(ids.at(cmd),parseInput(slurp(argv[3])));
        }
        if (cmd == "export-snapshot") {
            require(4, "export-snapshot <snapshot.json|-> <output.mp4>");
            return emitResult(catalog.single("manduo_export_snapshot",{{"snapshot",parseInput(slurp(argv[2]))},{"outputPath",argv[3]}}),2);
        }
        if (cmd == "create") {
            require(4, "create <dir> <projectId> [name] [rateNum] [rateDen] [width height]");
            const auto name = argc > 4 ? argv[4] : "Untitled";
            manduo::Rational rate{25, 1};
            if (argc > 6) rate = manduo::Rational::reduced(std::stoll(argv[5]), std::stoll(argv[6]));
            if (argc==8) return fail("invalid_size","Provide width and height together");
            const int w=argc>8?std::stoi(argv[7]):1920,h=argc>8?std::stoi(argv[8]):1080;
            if (w<16 || h<16 || (w%2) || (h%2) || w>8192 || h>8192) return fail("invalid_size","Use even dimensions from 16 to 8192");
            return emitResult(catalog.single("manduo_create_project",{{"path",argv[2]},{"projectId",argv[3]},
                {"name",name},{"fpsNum",rate.num},{"fpsDen",rate.den},{"width",w},{"height",h}}),2);
        }
        require(3,cmd+" <dir> ...");
        if (cmd=="motion") {
            require(4,"motion <dir> <request.json|->");
            return invoke("manduo_motion_project",parseInput(slurp(argv[3])),2);
        }
        if (cmd=="open" || cmd=="status") return invoke("manduo_project_status",Json::object());
        if (cmd=="dump-sequence") {
            Json args=Json::object();
            for(int i=3;i<argc;++i) {
                if(std::string(argv[i])=="--summary") args["summaryOnly"]=true;
                else args["sequenceId"]=argv[i];
            }
            return invoke("manduo_dump_sequence",args);
        }
        if (cmd=="attach-sfx") {
            require(4,"attach-sfx <dir> <request.json|->");
            return invoke("manduo_attach_sfx",parseInput(slurp(argv[3])),1);
        }
        if (cmd=="preview" || cmd=="commit") {
            require(4,cmd+" <dir> <batch.json|->");
            return invoke(cmd=="preview"?"manduo_preview_edit":"manduo_commit_edit",{{"batch",parseInput(slurp(argv[3]))}});
        }
        if (cmd=="undo" || cmd=="redo") {
            require(5,cmd+" <dir> <token> <requestId>");
            return invoke(cmd=="undo"?"manduo_undo":"manduo_redo",{{"undoToken",argv[3]},{"requestId",argv[4]}});
        }
        if (cmd == "import-asset") {
            require(6, "import-asset <dir> <assetVersionId> <alias> <mediaPath> [jsonMeta]");
            Json args=Json::object();
            if(argc>6) {
                const std::string meta=argv[6];
                args=parseInput(meta.starts_with("{")?meta:slurp(meta));
                if(!args.is_object()) return fail("invalid_metadata","Expected object metadata");
            }
            args["assetVersionId"]=argv[3]; args["alias"]=argv[4]; args["mediaPath"]=argv[5];
            return invoke("manduo_import_asset",args,2);
        }
        if (cmd == "search") {
            require(4, "search <dir> <text> [scope] [limit]");
            Json query={{"text",argv[3]}};
            if(argc>4) query["scope"]=argv[4];
            if(argc>5) query["limit"]=std::stoi(argv[5]);
            return invoke("manduo_search",query);
        }
        if (cmd=="save-as") {
            require(4,"save-as <dir> <destDir>");
            return invoke("manduo_save_as",{{"path",argv[3]}},2);
        }
        if(cmd=="collect") return invoke("manduo_collect",Json::object());
        if(cmd=="recovery-list" || cmd=="recovery-restore") {
            using Store=manduo::project::ProjectStore;
            if (cmd=="recovery-list") {
                require(3,"recovery-list <originalDir>");
                return emitResult({{"ok",true},{"points",Store::inspectRecovery(manduo::pathFromUtf8(argv[2]))}});
            }
            require(5,"recovery-restore <originalDir> <pointId> <newDir>");
            Store::recoverAt(manduo::pathFromUtf8(argv[2]),argv[3],manduo::pathFromUtf8(argv[4]),&cancelRecovery);
            return emitResult({{"ok",true},{"path",argv[4]}});
        }
        if(cmd=="package") {
            require(4,"package <dir> <newDir> [--used <sequenceId>] [--check]");
            Json args={{"path",argv[3]}};
            for (int i=4;i<argc;++i) {
                const std::string flag=argv[i];
                if (flag=="--used" && i+1<argc) {args["mode"]="used";args["sequenceId"]=argv[++i];}
                else if (flag=="--check") args["checkOnly"]=true;
                else return fail("invalid_argument","Expected --used <sequenceId> or --check");
            }
            return invoke("manduo_package",args,2);
        }
        if(cmd=="relink") {
            require(4,cmd+" <dir> <path>");
            return invoke("manduo_relink",{{"path",argv[3]}},2);
        }
        if (cmd == "import-canvas") {
            require(4, "import-canvas <dir> <snapshot.json>");
            return invoke("manduo_import_canvas",{{"snapshot",parseInput(slurp(argv[3]))}});
        }
        if (cmd == "episode-context") {
            require(5, "episode-context <dir> <contextId> <section> [cursor] [limit]");
            const std::string contextId = argv[3];
            const std::string section = argv[4];
            const std::string cursor = argc > 5 ? argv[5] : "";
            const int limit = argc > 6 ? std::stoi(argv[6]) : 0;
            return invoke("manduo_get_episode_context",{{"contextId",contextId},{"section",section},{"cursor",cursor},{"limit",limit}});
        }
        if (cmd == "asset-detail") {
            require(4, "asset-detail <dir> <assetVersionId> [--analysis]");
            const std::string id = argv[3];
            bool includeAnalysis = false;
            for (int i = 4; i < argc; ++i) {
                if (std::string(argv[i]) == "--analysis") includeAnalysis = true;
            }
            return invoke("manduo_asset_detail",{{"assetVersionId",id},{"includeAnalysis",includeAnalysis}});
        }
        if (cmd == "set-asset-intent") {
            require(6, "set-asset-intent <dir> <assetVersionId> <expectedRevision> <editorNotes> [author]");
            const std::string id = argv[3];
            const int expectedRev = std::stoi(argv[4]);
            const std::string notes = argv[5];
            const std::string author = argc > 6 ? argv[6] : "user";
            return invoke("manduo_set_asset_intent",{{"assetVersionId",id},{"expectedRevision",expectedRev},{"editorNotes",notes},{"author",author}});
        }
        if (cmd == "seed-index") {
            require(4, "seed-index <dir> <count> [prefix]");
            const int count = std::stoi(argv[3]);
            const std::string prefix = argc > 4 ? argv[4] : "av-";
            auto session=SessionRegistry::instance().openExisting(manduo::pathFromUtf8(argv[2]));
            const int n = session->store().seedIndex(count, prefix);
            std::cout << Json({{"ok", true}, {"seeded", n}}).dump() << "\n";
            return 0;
        }
#ifdef MANDUO_HAS_MEDIA
        if (cmd == "detect-cuts") {
            require(4, "detect-cuts <dir> <assetVersionId> [threshold]");
            const double threshold = argc > 4 ? std::stod(argv[4]) : 0.35;
            return invoke("manduo_detect_cuts",{{"assetVersionId",argv[3]},{"threshold",threshold}});
        }
        if (cmd == "apply-cuts") {
            require(5, "apply-cuts <dir> <analysisId> <preview|commit> [sequenceId] [requestId] [candidateIdsComma]");
            const std::string mode = argv[4];
            const std::string sequenceId = argc > 5 ? argv[5] : "";
            const std::string requestId = argc > 6 ? argv[6] : "";
            std::vector<std::string> ids;
            if (argc > 7 && argv[7][0] != '\0' && std::string(argv[7]) != "all") {
                std::stringstream ss(argv[7]);
                std::string item;
                while (std::getline(ss, item, ',')) if (!item.empty()) ids.push_back(item);
            }
            Json req={{"analysisId",argv[3]},{"mode",mode},{"sequenceId",sequenceId},{"requestId",requestId}};
            if(!ids.empty()) req["candidateIds"]=ids;
            return invoke("manduo_apply_cuts",req);
        }
        if(cmd=="shot-analysis-start" || cmd=="shot-analysis-revise" || cmd=="shot-frames-export") {
            require(4,cmd+" <dir> <request.json|inline|->");
            const std::string raw=argv[3];
            const auto name=cmd=="shot-analysis-start" ? "manduo_shot_analysis_start" :
                (cmd=="shot-analysis-revise" ? "manduo_shot_analysis_revise" : "manduo_shot_frames_export");
            return invoke(name,parseInput(raw.find_first_not_of(" \t\r\n")==raw.find('{') && raw.find('{')!=std::string::npos ? raw : slurp(raw)));
        }
        if (cmd=="shot-analysis-read") {
            require(4,"shot-analysis-read <dir> <analysisRef> [revision] [view] [cursor] [limit]");
            return invoke("manduo_shot_analysis_read",{{"analysisRef",argv[3]},{"revision",argc>4?std::stoll(argv[4]):0},
                {"view",argc>5?argv[5]:"summary"},{"cursor",argc>6?argv[6]:""},{"limit",argc>7?std::stoi(argv[7]):50}});
        }
        if(cmd=="list-analysis") return invoke("manduo_list_analysis",{{"assetVersionId",argc>3?argv[3]:""},{"kind",argc>4?argv[4]:""}});
#endif
        return fail("unknown_command", cmd, 1);


    } catch (const manduo::program::Error& error) {
        auto explained=manduo::program::explain(error.what(), error.detail);
        return fail(error.what(), explained.at("message").get<std::string>(), 2, {{"nextAction", explained.at("nextAction")}});
    } catch (const std::invalid_argument& ex) {
        const std::string text=ex.what();
        if(text.find("Unknown profile")!=std::string::npos)
            return fail("invalid_profile", "Unknown profile. Use lite, standard or full");
        return fail("exception", text);
    } catch (const std::exception& ex) {
        return fail("exception", ex.what());
    }
}
