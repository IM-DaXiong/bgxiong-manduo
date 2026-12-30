#pragma once
#include "project/ProjectStore.h"
#include <nlohmann/json.hpp>
#include <string>
#include <functional>

namespace manduo::application {

using MusicEnvelopePlanner = std::function<nlohmann::json(const Sequence&, const Id&, const Id&, std::vector<Command>&)>;

/** Register one audio version and commit it onto the run's sequence, or refuse. */
nlohmann::json attachMusic(project::ProjectStore& store, const nlohmann::json& args, const MusicEnvelopePlanner& planEnvelope = {});

}  // namespace manduo::application
