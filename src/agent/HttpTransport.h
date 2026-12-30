#pragma once

#include "application/ToolCatalog.h"
#include <string>
#include <vector>

namespace manduo::agent {

struct HttpServerOptions {
    int port{0};
    bool stopOnStdinClose{false};
    std::string token;
    application::ToolProfile profile{application::ToolProfile::Lite};
    std::vector<std::string> allowedDirs;
};

// Runs a loopback-only (127.0.0.1) Streamable HTTP MCP server using Qt6::Network.
// Requires Authorization: Bearer <token> on POST /mcp; GET /health exposes only non-secret status.
int runHttpServer(application::ToolCatalog& catalog, const HttpServerOptions& opts);

}  // namespace manduo::agent
