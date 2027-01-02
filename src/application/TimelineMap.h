#pragma once

#include "domain/Model.h"
#include <nlohmann/json.hpp>
#include <utility>

namespace manduo::application {

nlohmann::json timelineMapSchema();
nlohmann::json mapTimeline(const Sequence& seq, const nlohmann::json& args);
// Source frames covering timeline [begin,end), matching timeline speech mapping.
std::pair<double,double> sourceFramesInRange(const Clip& clip, int64_t begin, int64_t end, const Rational& fps);

}  // namespace manduo::application
