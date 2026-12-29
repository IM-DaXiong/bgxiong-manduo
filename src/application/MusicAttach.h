#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <string>

namespace manduo::application {

/** Register one audio version and commit it onto the run's sequence, or refuse. */
nlohmann::json attachMusic(project::ProjectStore& store, const nlohmann::json& args);

}  // namespace manduo::application
