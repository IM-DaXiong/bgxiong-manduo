#include "agent/HttpTransport.h"
#include "agent/OffscreenGuiApp.h"
#include "application/ToolCatalog.h"
#include "application/ProgramExpr.h"
#include "application/PythonSession.h"
#include <cstdlib>
#include <iostream>
#include <string>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

int main(int argc, char** argv) try {
    manduo::agent::OffscreenGuiAppGuard guiGuard(argc, argv);
    struct IdleCleanup {
        ~IdleCleanup() { manduo::program::python::stopPythonWorkers(); }
    } workerCleanup;

    manduo::application::ToolCatalog catalog;
    bool httpMode = false;
    manduo::agent::HttpServerOptions httpOpts;
    httpOpts.profile = manduo::application::ToolProfile::Full;

    if (const char* envProf = std::getenv("MANDUO_TOOL_PROFILE"); envProf) {
        httpOpts.profile = manduo::application::parseToolProfile(envProf);
    }

    // On Windows argv may use the ANSI code page. Qt reads the Unicode command line.
#ifdef MANDUO_CAPTIONS
    const auto arguments = QCoreApplication::arguments();
    const auto argument = [&](int i) { return arguments.at(i).toStdString(); };
    const int count = static_cast<int>(arguments.size());
#else
    const auto argument = [&](int i) { return std::string(argv[i]); };
    const int count = argc;
#endif
    for (int i = 1; i < count; ++i) {
        const std::string arg = argument(i);
        if (arg == "--http") {
            httpMode = true;
        } else if (arg == "--parent-stdio") {
            httpOpts.stopOnStdinClose = true;
        } else if (arg == "--port" && i + 1 < count) {
            httpOpts.port = std::stoi(argument(++i));
        } else if (arg == "--profile") {
            if (i+1 >= count) throw std::invalid_argument("Expected a profile");
            httpOpts.profile = manduo::application::parseToolProfile(argument(++i));
        } else if (arg == "--token" && i + 1 < count) {
            httpOpts.token = argument(++i);
        } else if (arg == "--allow-dir" && i + 1 < count) {
            httpOpts.allowedDirs.push_back(argument(++i));
        }
    }

    catalog.setProfile(httpOpts.profile);
    catalog.setTransport("stdio");
    if (!httpOpts.allowedDirs.empty()) catalog.setAllowedDirectories(httpOpts.allowedDirs);

    if (httpMode) {
        return manduo::agent::runHttpServer(catalog, httpOpts);
    }

    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);
    // Keep the catalog and all Qt dispatch on this thread. During an active
    // operation, only authenticated status/page/cancel and export status may
    // bypass the ordinary FIFO. A closed input still drains accepted requests.
    using Json=nlohmann::json;
    struct Message {Json request;size_t bytes;};
    std::deque<Message> queue;
    std::mutex mutex;
    std::condition_variable changed;
    bool closed=false;
    size_t pendingBytes=0;
    std::jthread receiver([&]{
        std::string line;
        while(std::getline(std::cin,line)){
            auto request=manduo::program::decode(line);
            std::unique_lock lock(mutex);
            changed.wait(lock,[&]{return queue.empty() || (queue.size()<32 && pendingBytes+line.size()<=8*1024*1024);});
            pendingBytes+=line.size();
            queue.push_back({std::move(request),line.size()});
            changed.notify_all();
        }
        std::lock_guard lock(mutex);
        closed=true;
        changed.notify_all();
    });
    auto dispatch=[&](bool controls){
        std::unique_lock lock(mutex);
        if(!controls)changed.wait(lock,[&]{return closed || !queue.empty();});
        if(queue.empty())return false;
        auto item=queue.begin();
        if(controls) {
            item=std::find_if(item,queue.end(),[&](const Message& m){
                return catalog.isExportStatusRead(m.request);
            });
            if(item==queue.end())return false;
        }
        auto message=std::move(*item);
        pendingBytes-=message.bytes;
        queue.erase(item);
        lock.unlock();
        changed.notify_all();
        auto response=catalog.rpc(message.request);
        if(!response.is_null())std::cout<<response.dump()<<'\n'<<std::flush;
        return true;
    };
    catalog.setExportStatusPump([&]{dispatch(true);});
    while(dispatch(false)){}
    catalog.setExportStatusPump({});
    return 0;
} catch(const std::invalid_argument& error) {
    std::cerr<<error.what()<<'\n';
    return 2;
}
