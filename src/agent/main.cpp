#include "agent/HttpTransport.h"
#include "agent/OffscreenGuiApp.h"
#include "application/ToolCatalog.h"
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    manduo::agent::OffscreenGuiAppGuard guiGuard(argc, argv);

    manduo::application::ToolCatalog catalog;
    bool httpMode = false;
    manduo::agent::HttpServerOptions httpOpts;
    httpOpts.profile = manduo::application::ToolProfile::Full;

    if (const char* envProf = std::getenv("MANDUO_TOOL_PROFILE"); envProf && *envProf) {
        httpOpts.profile = manduo::application::parseToolProfile(envProf);
    }

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--http") {
            httpMode = true;
        } else if (arg == "--port" && i + 1 < argc) {
            httpOpts.port = std::stoi(argv[++i]);
        } else if (arg == "--profile" && i + 1 < argc) {
            httpOpts.profile = manduo::application::parseToolProfile(argv[++i]);
        } else if (arg == "--token" && i + 1 < argc) {
            httpOpts.token = argv[++i];
        } else if (arg == "--allow-dir" && i + 1 < argc) {
            httpOpts.allowedDirs.push_back(argv[++i]);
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
        auto response = catalog.rpc(nlohmann::json::parse(line, nullptr, false));
        if (!response.is_null()) std::cout << response.dump() << '\n' << std::flush;
    }
    return 0;
}
