#pragma once
#include <atomic>
#include <nlohmann/json.hpp>
namespace manduo::application { class ToolCatalog; }
namespace manduo::agent {
nlohmann::json runAudio(application::ToolCatalog&,const nlohmann::json&,const std::atomic_bool&);
}
