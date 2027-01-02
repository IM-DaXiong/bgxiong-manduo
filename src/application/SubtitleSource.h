#pragma once
#include <atomic>
#include <nlohmann/json.hpp>
#include <filesystem>
#include <string>

namespace manduo::application {

nlohmann::json listCustomSubtitleSources();
nlohmann::json listCustomSubtitleModels(const std::string& sourceId);
nlohmann::json transcribeCustomSubtitle(const std::string& sourceId,
                                        const std::string& modelId,
                                        const std::string& language,
                                        const std::filesystem::path& wavPath,
                                        const std::string& expectedRevision,
                                        const std::atomic_bool* cancel = nullptr);

std::filesystem::path subtitleSourcesPath();

}  // namespace manduo::application
