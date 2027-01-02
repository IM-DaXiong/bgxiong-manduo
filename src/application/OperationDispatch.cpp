#include "OperationCatalog.h"
#include "MotionProjectClient.h"
#include <algorithm>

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
       name=="manduo_duck_audio" || name=="manduo_transcribe_source") return Effect::Mixed;
    return declaredRead ? Effect::Read : Effect::Commit;
}

Effect Operation::effective(const Json& args) const {
    if(effect!=Effect::Mixed) return effect;
    // Unresolved selectors are always admitted under the strictest effect.
    const auto action=args.contains("action") && args.at("action").is_string() ?
        args.at("action").get<std::string>() : std::string{};
    if(name=="manduo_transcribe_source") {
        // Read-only only when the caller neither supplies a custom ASR process nor asks to persist.
        const bool custom=args.contains("asrCommand") || args.contains("asrArgs");
        const bool scoped=args.contains("scope") && args.at("scope").is_string();
        const bool unsaved=args.contains("saveToAnalysis") && args.at("saveToAnalysis").is_boolean() &&
            args.at("saveToAnalysis")==false;
        if(!custom && (scoped || unsaved)) return Effect::Read;
        return Effect::Commit;
    }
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

std::string clipUtf8(std::string text, size_t limit) {
    if(text.size()<=limit) return text;
    size_t cut=limit;
    while(cut>0 && (static_cast<unsigned char>(text[cut])&0xc0)==0x80) --cut;
    text.resize(cut);
    return text;
}

Json explain(const std::string& code, const std::string& detail) {
    struct Row { const char* code; const char* message; const char* next; };
    static const Row rows[]={
        {"PROJECT_REQUIRED","No project is open in this session. Call manduo_open_project or manduo_create_project first, or pass --project in the CLI.","review"},
        {"TARGET_REQUIRED","This operation does not accept the given target kind.","review"},
        {"TARGET_MISMATCH","The target does not match what this session is bound to.","review"},
        {"STALE_CATALOG","The catalog changed with the profile, allowed directories or project. Use the returned catalogRev.","describe"},
        {"STALE_RULES","Editing rules changed. Read view=rules and use the returned rulesRev.","describe"},
        {"READ_ONLY","manduo_read only runs read operations. Use manduo_run, or arguments that make the operation read-only.","review"},
        {"EFFECT_ID_REQUIRED","Writes from Python need effect_id.","review"},
        {"ISOLATION_UNAVAILABLE","The isolated Python runner stopped before finishing.","review"},
        {"RUNTIME_REQUIRED","Python is not installed.","installPython"},
        {"PROGRAM_UNKNOWN","The write result is unknown. Query it before doing anything else.","status"},
        {"NATIVE_ERROR","The operation failed.","review"},
        {"OPERATION_EXCEPTION","The operation failed.","review"},
        {"INVALID_ARGUMENTS","The arguments do not match the operation schema.","review"},
        {"CANCELLED","The operation was cancelled.","review"},
    };
    std::string message="Program failed with "+code;
    const char* next="review";
    for(const auto& row:rows) if(code==row.code) { message=row.message; next=row.next; break; }
    if(!detail.empty()) message+=" "+detail;
    if(message.empty()) message="Program failed with "+code;
    return {{"message",message},{"nextAction",next}};
}

std::vector<std::string> targetKinds(const Operation& op) {
    if(op.name=="manduo_begin_editing" || op.name=="manduo_import_status" || op.name=="manduo_import_directory")
        return {"workspace"};
    if(op.effect==Effect::Open) return {"host"};
    if(op.name=="manduo_capabilities" || op.name=="manduo_connection_status" || op.name=="manduo_list_skills" ||
       op.name=="manduo_get_skill" || op.name=="manduo_list_workspaces" || op.name=="manduo_update_status" ||
       op.name=="manduo_asr_models")
        return {"host","project"};
    return {"project"};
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
