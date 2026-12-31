#include "OperationCatalog.h"
#include "MotionProjectClient.h"

namespace manduo::program {
Effect classify(const std::string& name,bool declaredRead) {
    if(name=="manduo_create_project" || name=="manduo_open_project" || name=="manduo_import_directory") return Effect::Open;
    if(name=="manduo_begin_editing" || name=="manduo_export_snapshot" || name=="manduo_open_in_editor") return Effect::Host;
    if(name=="manduo_plan_decisions") return Effect::Preview;
    if(name=="manduo_export_job" || name=="manduo_shot_analysis_start") return Effect::Job;
    if(name=="manduo_sequence" || name=="manduo_run_status" || name=="manduo_motion_project" ||
       name=="manduo_package" || name=="manduo_multicam" || name=="manduo_timeline_exchange" ||
       name=="manduo_music_budget" || name=="manduo_speech" || name=="manduo_music" ||
       name=="manduo_revert_edit" || name=="manduo_apply_cuts" || name=="manduo_attach_sfx" ||
       name=="manduo_duck_audio") return Effect::Mixed;
    return declaredRead ? Effect::Read : Effect::Commit;
}

Effect Operation::effective(const Json& args) const {
    if(effect!=Effect::Mixed) return effect;
    // Unresolved selectors are always admitted under the strictest effect.
    const auto action=args.contains("action") && args.at("action").is_string() ?
        args.at("action").get<std::string>() : std::string{};
    if(name=="manduo_run_status" && (!args.contains("bind") || args.at("bind")==false)) return Effect::Read;
    if(name=="manduo_sequence" && action=="list") return Effect::Read;
    if(name=="manduo_package" && args.contains("checkOnly") && args.at("checkOnly")==true) return Effect::Read;
    if(name=="manduo_music_budget" && (action=="status" || action=="reconcile")) return Effect::Read;
    if(name=="manduo_multicam" && (action=="inspect" || action=="align" || action=="suggest")) return Effect::Read;
    if(name=="manduo_motion_project" && (action=="local.media" || action=="local.references" ||
       action=="capabilities" || MotionProjectClient::readOnlyAction(action))) return Effect::Read;
    if(name=="manduo_music" || name=="manduo_speech") {
        if(action=="rules" || action=="describe" || action=="models" || action=="voices" ||
           action=="candidates" || action=="planGet") return Effect::Read;
        if(action=="generate" || action=="batchSubmit") return Effect::Job;
    }
    if(action=="preview" || (args.contains("mode") && args.at("mode")=="preview") ||
       (args.contains("preview") && args.at("preview")==true)) return Effect::Preview;
    return Effect::Commit;
}

const char* effectName(Effect effect) {
    switch(effect) {
        case Effect::Read: return "read";
        case Effect::Open: return "open";
        case Effect::Preview: return "preview";
        case Effect::Commit: return "commit";
        case Effect::Mixed: return "mixed";
        case Effect::Host: return "workspace";
        case Effect::Job: return "job";
    }
    throw Error("UNKNOWN_EFFECT");
}
}
