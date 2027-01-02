#pragma once
#include <nlohmann/json.hpp>
#include <memory>
#include <functional>
#include <string>

namespace manduo::application {
enum class ToolProfile { Full, Standard, Lite };
ToolProfile parseToolProfile(const std::string& name);
std::string toolProfileName(ToolProfile profile);

class ToolCatalog {
public:
    ToolCatalog();
    ~ToolCatalog();
    void setProfile(ToolProfile profile);
    ToolProfile profile() const noexcept;
    void setTransport(const std::string& transport);
    bool isExportStatusRead(const nlohmann::json& request) const;
    void setPrincipal(const std::string& bearer);
    std::function<bool()> exchangeDisconnect(std::function<bool()> probe);
    void setExportStatusPump(std::function<void()> pump);
    void setAllowedDirectories(const std::vector<std::string>& dirs);
    nlohmann::json rpc(const nlohmann::json& request);
    nlohmann::json rpc(const nlohmann::json& request, const std::string& sessionId);
    // Short-lived command clients share the same program compiler and native effects.
    void setCommandProject(const std::string& path);
    nlohmann::json api(const std::string& entry,const nlohmann::json& input);
    nlohmann::json single(const std::string& operationId,const nlohmann::json& args);
    void cancel() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> state_;
};
}
