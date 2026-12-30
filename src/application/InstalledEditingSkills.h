#pragma once

#include <filesystem>
#include <map>
#include <string>

namespace manduo::application {
// An empty directory denotes an explicitly disabled or removed built-in.
std::map<std::string, std::filesystem::path> installedEditingSkills();
}
