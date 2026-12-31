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
    bool isExportStatusRead(const nlohmann::json& request) const;
    void setExportStatusPump(std::function<void()> pump);
    void setAllowedDirectories(const std::vector<std::string>& dirs);
    nlohmann::json rpc(const nlohmann::json& request);
    nlohmann::json list();
    // Internal CLI setup, not a user-requested open_project step.
    nlohmann::json attachProject(const std::string& path);
    nlohmann::json call(const std::string& name,const nlohmann::json& args);
    void cancel() noexcept;
private:
    struct Impl;
    std::unique_ptr<Impl> state_;
};
}
