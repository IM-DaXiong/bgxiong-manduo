#include "agent/HttpTransport.h"
#include "agent/OffscreenGuiApp.h"
#include "application/ToolCatalog.h"
#include "application/ProgramExpr.h"
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) try {
    manduo::agent::OffscreenGuiAppGuard guiGuard(argc, argv);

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
    if (!httpOpts.allowedDirs.empty()) catalog.setAllowedDirectories(httpOpts.allowedDirs);

    if (httpMode) {
        return manduo::agent::runHttpServer(catalog, httpOpts);
    }

    std::ios::sync_with_stdio(false);
    std::string line;
    while (std::getline(std::cin, line)) {
        auto response = catalog.rpc(manduo::program::decode(line));
        if (!response.is_null()) std::cout << response.dump() << '\n' << std::flush;
    }
    return 0;
} catch(const std::invalid_argument& error) {
    std::cerr<<error.what()<<'\n';
    return 2;
}
