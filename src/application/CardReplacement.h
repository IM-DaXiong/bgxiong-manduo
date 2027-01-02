#pragma once
#include "project/ProjectStore.h"

namespace manduo::application {
nlohmann::json cardPlanSchema();
nlohmann::json cardVerifySchema();
nlohmann::json planCardReplacement(project::ProjectStore&, const Sequence&, const nlohmann::json&);
nlohmann::json verifyCardReplacement(project::ProjectStore&, const Sequence&, const nlohmann::json&);
}
