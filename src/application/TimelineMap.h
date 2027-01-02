#pragma once

#include "domain/Model.h"
#include <nlohmann/json.hpp>

namespace manduo::application {

nlohmann::json timelineMapSchema();
nlohmann::json mapTimeline(const Sequence& seq, const nlohmann::json& args);

}  // namespace manduo::application
