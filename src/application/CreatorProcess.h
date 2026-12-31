#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace manduo::application {
nlohmann::json creatorFind(const nlohmann::json& filters);
nlohmann::json creatorRules(const std::string& catalogRev, const nlohmann::json& query);
nlohmann::json creatorProcess(const std::string& operation,nlohmann::json args,
                              bool media=false,bool readOnly=false);
}
