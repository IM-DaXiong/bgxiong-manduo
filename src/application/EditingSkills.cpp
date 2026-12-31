#include "application/EditingSkills.h"
#include "application/InstalledEditingSkills.h"

#include "common/PathUtf8.h"
#include <sqlite3.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace manduo::application {
namespace {

std::string getEnvStr(const char* name) {
#ifdef _WIN32
    char* buf = nullptr;
    size_t len = 0;
    if (_dupenv_s(&buf, &len, name) == 0 && buf) {
        std::string out(buf);
        std::free(buf);
        return out;
    }
    return {};
#else
    const char* v = std::getenv(name);
    return v ? std::string(v) : std::string{};
#endif
}

std::string readTextFile(const std::filesystem::path& p) {
#ifdef _WIN32
    // Read the current bytes even when a replacement preserved size, mtime
    // and version. A normal small rule needs one read, without iostreams.
    HANDLE raw = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return {};
    const std::unique_ptr<void, decltype(&CloseHandle)> file(raw, &CloseHandle);
    char buffer[16384];
    std::string bytes;
    for (;;) {
        DWORD n = 0;
        if (!ReadFile(raw, buffer, sizeof(buffer), &n, nullptr)) return {};
        bytes.append(buffer, n);
        if (n < sizeof(buffer)) return bytes;
    }
#else
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
#endif
}

bool isSafeRelativeAsset(const std::string& rel, const std::filesystem::path& baseDir) {
    if (rel.empty()) return false;
    if (rel.find("..") != std::string::npos) return false;
    std::filesystem::path rp = pathFromUtf8(rel);
    if (rp.is_absolute()) return false;
    std::error_code ec;
    auto baseCanon = std::filesystem::weakly_canonical(baseDir, ec);
    auto targetCanon = std::filesystem::weakly_canonical(baseDir / rp, ec);
    if (ec) return false;
    auto relative = targetCanon.lexically_relative(baseCanon);
    return !relative.empty() && !relative.is_absolute() && *relative.begin() != "..";
}

std::string extractFrontmatterDesc(const std::string& md) {
    if (md.rfind("---", 0) != 0) return {};
    const auto end = md.find("\n---", 3);
    if (end == std::string::npos) return {};
    const std::string fm = md.substr(3, end - 3);
    std::istringstream iss(fm);
    std::string line;
    while (std::getline(iss, line)) {
        const auto pos = line.find("description:");
        if (pos == 0) {
            std::string val = line.substr(12);
            while (!val.empty() && (val.front() == ' ' || val.front() == '"' || val.front() == '\'')) val.erase(val.begin());
            while (!val.empty() && (val.back() == ' ' || val.back() == '\r' || val.back() == '"' || val.back() == '\'')) val.pop_back();
            return val;
        }
    }
    return {};
}

std::vector<std::filesystem::path> skillSearchRoots(const std::filesystem::path& packageDir) {
    std::vector<std::filesystem::path> roots;
#ifdef _WIN32
    const std::string localAppData = getEnvStr("LOCALAPPDATA");
    if (!localAppData.empty()) roots.push_back(pathFromUtf8(localAppData) / "BGXiong" / "skills");
#endif
    if (!packageDir.empty()) {
        roots.push_back(packageDir / "skills");
        // Sibling dev repo layout: .../bgxiong-manduo or .../bgxiong-00-release/dev-bgxiong-manduo/.builds/<gen>
        auto cur = packageDir;
        for (int i = 0; i < 6; ++i) {
            const auto sib = cur / "bgxiong-content-skills" / "skills";
            std::error_code ec;
            if (std::filesystem::is_directory(sib, ec)) {
                roots.push_back(sib);
                break;
            }
            if (!cur.has_parent_path() || cur.parent_path() == cur) break;
            cur = cur.parent_path();
        }
    }
    return roots;
}

nlohmann::json selectDurationPreset(const nlohmann::json& profile, double targetDurationSec) {
    if (targetDurationSec <= 0.0 || !profile.contains("durationPresets") || !profile["durationPresets"].is_object()) {
        return nlohmann::json();
    }
    const auto& dp = profile["durationPresets"];
    const char* key = (targetDurationSec <= 20.0) ? "15" :
                      (targetDurationSec <= 45.0) ? "30" :
                      (targetDurationSec <= 90.0) ? "60" : "120";
    if (dp.contains(key)) return dp[key];
    return nlohmann::json();
}

}  // namespace

nlohmann::json neutralEditingProfile() {
    return {
        {"schema", "editing-skill/v1"},
        {"id", "freeform-edit"},
        {"version", "1.0.0"},
        {"displayName", "自由模式（无风格限制）"},
        {"mode", "neutral_guardrails_only"},
        {"sampling", {
            {"preferredStrategy", "uniform"},
            {"skipStaticLongClips", true},
            {"avoidObstructedFrames", true},
        }},
        {"camera", {
            {"highFpsSlowMo", "off"},
            {"logPreviewLut", "suggest_only"},
            {"smartReframe", "off"},
        }},
        {"audio", {
            {"preferBeatSync", false},
            {"keepDialogueHooks", true},
            {"duckingDb", -12},
        }},
        {"transitions", {
            {"allowed", nlohmann::json::array({"cut", "dissolve"})},
            {"maxDissolveRatio", 1.0},
            {"defaultDissolveFrames", 12},
        }},
        {"overridesAllowedByUser", true},
    };
}

bool validateEditingSkillProfile(const nlohmann::json& profile,
                                 const std::filesystem::path& skillDir,
                                 std::string& outError) {
    if (!profile.is_object()) { outError = "profile must be an object"; return false; }
    for (const auto key : {"schema", "id", "version", "displayName"}) {
        if (!profile.contains(key) || !profile[key].is_string()) { outError = std::string("missing or invalid ") + key; return false; }
    }
    for (const auto key : {"camera","audio","sampling","transitions","durationPresets","captions","assets"}) {
        if (profile.contains(key) && !profile[key].is_object()) { outError = std::string("invalid ") + key; return false; }
    }
    auto validField = [&](const char* group, const char* field, auto valid) {
        return !profile.contains(group) || !profile[group].contains(field) || valid(profile[group][field]);
    };
    auto text = [](const auto& v){return v.is_string();};
    auto range = [](double low,double high){return [=](const auto& v){return v.is_number() && v>=low && v<=high;};};
    if (!validField("audio","duckingDb",range(-40,0)) || !validField("audio","targetLufs",range(-30,-6)) ||
        !validField("transitions","maxDissolveRatio",range(0,1)) ||
        !validField("transitions","defaultDissolveFrames",range(0,120)) ||
        !validField("camera","logPreviewLut",text) || !validField("camera","highFpsSlowMo",text) ||
        !validField("camera","smartReframe",text) || !validField("sampling","preferredStrategy",text) ||
        !validField("captions","size",[](const auto& v){return v.is_number_integer() && v>0;}) ||
        !validField("captions","role",[](const auto& v){return v=="title" || v=="subtitle" || v=="name" || v=="text";}) ||
        !validField("captions","y",range(0,100)) || !validField("captions","background",[](const auto& v){return v.is_boolean();})) {
        outError="invalid editing profile parameters";
        return false;
    }
    if (profile.value("schema", "") != "editing-skill/v1") { outError = "schema must be editing-skill/v1"; return false; }
    const std::string id = profile.value("id", "");
    if (id.size() < 2 || id.size() > 64 || id.front() == '-' || id.front() == '_') { outError = "invalid skill id length"; return false; }
    for (char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) { outError = "skill id must be lowercase alphanumeric, '-' or '_'"; return false; }
    }
    if (profile.value("version", "").empty()) { outError = "missing version"; return false; }
    if (profile.value("displayName", "").empty()) { outError = "missing displayName"; return false; }
    if (profile.contains("assets") && profile["assets"].is_object()) {
        for (const auto& [k, v] : profile["assets"].items()) {
            (void)k;
            if (!v.is_string() || !isSafeRelativeAsset(v.get<std::string>(), skillDir)) {
                outError = "unsafe asset path rejected";
                return false;
            }
        }
    }
    return true;
}

bool officialProgramSkill(const std::string& id) {
    static const std::set<std::string> styles={"event-recap-fast","highlight-cinematic",
        "interview-soundbite","minimal-product-reel","vlog-storyteller"};
    return styles.contains(id);
}

static bool declaresProgram(const EditingSkillInfo& skill) {
    if(!officialProgramSkill(skill.id))return true;
    if(!skill.profile.contains("minProgramVersion") || !skill.profile.at("minProgramVersion").is_number_integer() ||
       skill.profile.at("minProgramVersion")!=1)return false;
    std::istringstream lines(skill.skillMarkdown);
    std::string line;
    bool first=true,metadata=false,version=false,program=false;
    while(std::getline(lines,line)) {
        if(!line.empty() && line.back()=='\r')line.pop_back();
        if(first) {
            if(line!="---")return false;
            first=false;
        } else if(line=="---")return version && program;
        else if(!line.empty() && line.front()!=' ')metadata=line=="metadata:";
        else if(metadata && line.starts_with("  bgx-min-program-version:")) {
            if(program || line!="  bgx-min-program-version: \"1\"")return false;
            program=true;
        } else if(metadata && line.starts_with("  version:")) {
            if(version || line!="  version: \""+skill.version+"\"")return false;
            version=true;
        }
    }
    return false;
}

std::vector<EditingSkillInfo> listEditingSkills(const std::filesystem::path& packageDir,
                                                EditingProfileCache* cache, EditingSkillView view) {
    std::vector<EditingSkillInfo> out;
    std::set<std::string> seenIds;
    std::error_code ec;
    auto append = [&](const std::filesystem::path& dir) {
        const auto profPath = dir / "profile.json";
        if (!std::filesystem::is_regular_file(profPath, ec)) return;
        std::string raw = readTextFile(profPath);
        nlohmann::json local;
        const nlohmann::json* parsed=nullptr;
        if(cache) {
            auto hit=cache->parsed.find(raw);
            if(hit!=cache->parsed.end())parsed=&hit->second;
        }
        std::string err;
        if(!parsed) {
            local=nlohmann::json::parse(raw,nullptr,false);
            if(local.is_discarded() || !validateEditingSkillProfile(local, dir, err))return;
            parsed=&local;
            // Bound retained parsing work without restricting accepted packs.
            if(cache && raw.size()<=256*1024) {
                if(cache->bytes+raw.size()>256*1024 || cache->parsed.size()>=32)*cache={};
                cache->bytes+=raw.size();
                parsed=&cache->parsed.emplace(std::move(raw),std::move(local)).first->second;
            }
        } else if (parsed->contains("assets") && !validateEditingSkillProfile(*parsed, dir, err)) {
            // Even identical bytes can point at a different or replaced asset.
            return;
        }
        // A higher priority pack (or an explicit suppression) already owns
        // this id. Its shadowed presets cannot participate in the resolution.
        const auto id = parsed->at("id").get<std::string>();
        if (seenIds.count(id)) return;
        auto prof=parsed==&local?std::move(local):*parsed;
        if(std::filesystem::is_directory(dir/"presets",ec)) for (const auto seconds : {"15","30","60","120"}) {
            const auto rel = std::string("presets/pacing-") + seconds + "s.json";
            if (!std::filesystem::exists(dir / rel, ec)) continue;
            if (!isSafeRelativeAsset(rel,dir)) return;
            auto preset = nlohmann::json::parse(readTextFile(dir / rel), nullptr, false);
            if (!preset.is_object()) return;
            prof["durationPresets"][seconds] = std::move(preset);
        }
        seenIds.insert(id);

        EditingSkillInfo info;
        info.id = id;
        info.version = prof.value("version", "1.0.0");
        info.profile = std::move(prof);
        const auto mdPath = dir / "SKILL.md";
        if (std::filesystem::is_regular_file(mdPath, ec)) {
            info.skillMarkdown = readTextFile(mdPath);
        }
        info.programCompatible=declaresProgram(info);
        if (view == EditingSkillView::Full) {
            info.dir = dir;
            info.displayName = info.profile.value("displayName", id);
            info.description = extractFrontmatterDesc(info.skillMarkdown);
            info.hasSqlRules = std::filesystem::is_regular_file(dir / "resources" / "select-candidates.sql", ec);
        }
        out.push_back(std::move(info));
    };
    auto appendRoot = [&](const std::filesystem::path& root) {
        if (!std::filesystem::is_directory(root, ec)) return;
        std::filesystem::directory_iterator it(root, ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            if (it->is_directory(ec)) append(it->path());
        }
    };
    // Explicit developer override, live Creator registry, then offline copies.
    const auto overrideDir = getEnvStr("MANDUO_SKILLS_DIR");
    if (!overrideDir.empty()) appendRoot(pathFromUtf8(overrideDir));
    for (const auto& [name, dir] : installedEditingSkills()) {
        if (dir.empty()) seenIds.insert(name);
        else append(dir);
    }
    for (const auto& root : skillSearchRoots(packageDir)) appendRoot(root);
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
    return out;
}

nlohmann::json resolveEditingSkillJson(const std::string& skillId,
                                       double targetDurationSec,
                                       const std::filesystem::path& packageDir) {
    if (skillId.empty() || skillId == "freeform-edit" || skillId == "none") {
        auto prof = neutralEditingProfile();
        return {
            {"ok", true},
            {"skillId", "freeform-edit"},
            {"isNeutralDefault", true},
            {"profile", prof},
            {"skillMarkdown", "未指定风格 Skill。仅遵循用户当前自然语言指令与漫朵中立技术护栏（避免黑帧、严重爆音与无效空段），镜头节奏与创意完全由模型自主判断。"},
        };
    }
    for (const auto& s : listEditingSkills(packageDir)) {
        if (s.id == skillId) {
            if(!s.programCompatible)return {{"ok",false},{"code","skill_update_required"},
                {"skillId",s.id},{"version",s.version},{"displayName",s.displayName},
                {"message","请在比格熊的创作技能管理中更新“"+s.displayName+"”后再使用。"}};
            nlohmann::json out = {
                {"ok", true},
                {"skillId", s.id},
                {"version", s.version},
                {"displayName", s.displayName},
                {"description", s.description},
                {"isNeutralDefault", false},
                {"skillDir", pathToUtf8(s.dir)},
                {"profile", s.profile},
                {"skillMarkdown", s.skillMarkdown},
                {"hasSqlRules", s.hasSqlRules},
            };
            const auto preset = selectDurationPreset(s.profile, targetDurationSec);
            if (!preset.is_null()) out["durationPreset"] = preset;
            return out;
        }
    }
    return {{"ok", false}, {"code", "skill_not_found"}, {"message", "editing skill not found: " + skillId}};
}

namespace {

int readonlyCandidateAuthorizer(void*, int action, const char* arg1, const char*, const char*, const char*) {
    switch (action) {
        case SQLITE_SELECT:
        case SQLITE_READ:
        case SQLITE_FUNCTION:
            return SQLITE_OK;
        default:
            (void)arg1;
            return SQLITE_DENY;
    }
}

struct SqliteHandle {
    sqlite3* db{nullptr};
    ~SqliteHandle() { if (db) sqlite3_close(db); }
};

bool initCandidatesSchema(sqlite3* db, std::string& outError) {
    const char* ddl =
        "CREATE TABLE candidates("
        "candidate_id TEXT PRIMARY KEY,"
        "asset_version_id TEXT NOT NULL,"
        "source_node_id TEXT NOT NULL,"
        "duration_sec REAL NOT NULL,"
        "is_current INTEGER NOT NULL,"
        "available INTEGER NOT NULL,"
        "description TEXT,"
        "tags_json TEXT);";
    char* err = nullptr;
    if (sqlite3_exec(db, ddl, nullptr, nullptr, &err) != SQLITE_OK) {
        outError = err ? err : sqlite3_errmsg(db);
        if (err) sqlite3_free(err);
        return false;
    }
    return true;
}

}  // namespace

bool validateSkillCandidateSql(const std::string& sqlText, std::string& outError) {
    if (sqlText.empty()) {
        outError = "candidate SQL is empty";
        return false;
    }
    SqliteHandle h;
    if (sqlite3_open(":memory:", &h.db) != SQLITE_OK) {
        outError = "failed to open in-memory sqlite";
        return false;
    }
    if (!initCandidatesSchema(h.db, outError)) return false;
    sqlite3_set_authorizer(h.db, readonlyCandidateAuthorizer, nullptr);
    sqlite3_stmt* stmt = nullptr;
    const char* tail = nullptr;
    const int rc = sqlite3_prepare_v2(h.db, sqlText.c_str(), -1, &stmt, &tail);
    if (stmt) sqlite3_finalize(stmt);
    if (rc != SQLITE_OK) {
        outError = sqlite3_errmsg(h.db);
        return false;
    }
    if (tail) {
        while (*tail == ' ' || *tail == '\t' || *tail == '\r' || *tail == '\n' || *tail == ';') ++tail;
        if (*tail != '\0') {
            outError = "only a single SELECT statement is allowed";
            return false;
        }
    }
    return true;
}

nlohmann::json rankCandidatesWithSkillSql(const std::string& skillId,
                                          const std::string& sqlText,
                                          const std::vector<SkillCandidate>& candidates,
                                          double targetDurationSec,
                                          double toleranceSec,
                                          int limit) {
    std::string err;
    SqliteHandle h;
    if (sqlite3_open(":memory:", &h.db) != SQLITE_OK) {
        return {{"ok", false}, {"code", "sqlite_open_failed"}};
    }
    if (!initCandidatesSchema(h.db, err)) {
        return {{"ok", false}, {"code", "sqlite_ddl_failed"}, {"message", err}};
    }
    sqlite3_stmt* ins = nullptr;
    if (sqlite3_prepare_v2(
            h.db,
            "INSERT INTO candidates(candidate_id,asset_version_id,source_node_id,duration_sec,is_current,available,description,tags_json)"
            " VALUES(?,?,?,?,?,?,?,?)",
            -1, &ins, nullptr) != SQLITE_OK) {
        return {{"ok", false}, {"code", "sqlite_prepare_failed"}, {"message", sqlite3_errmsg(h.db)}};
    }
    for (const auto& c : candidates) {
        sqlite3_reset(ins);
        sqlite3_clear_bindings(ins);
        sqlite3_bind_text(ins, 1, c.candidateId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, c.assetVersionId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, c.sourceNodeId.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(ins, 4, c.durationSec);
        sqlite3_bind_int(ins, 5, c.isCurrent ? 1 : 0);
        sqlite3_bind_int(ins, 6, c.available ? 1 : 0);
        sqlite3_bind_text(ins, 7, c.description.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 8, c.tagsJson.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(ins) != SQLITE_DONE) {
            err = sqlite3_errmsg(h.db);
            sqlite3_finalize(ins);
            return {{"ok", false}, {"code", "sqlite_insert_failed"}, {"message", err}};
        }
    }
    sqlite3_finalize(ins);

    sqlite3_set_authorizer(h.db, readonlyCandidateAuthorizer, nullptr);
    sqlite3_stmt* stmt = nullptr;
    const char* tail = nullptr;
    if (sqlite3_prepare_v2(h.db, sqlText.c_str(), -1, &stmt, &tail) != SQLITE_OK) {
        return {{"ok", false}, {"code", "invalid_skill_sql"}, {"message", sqlite3_errmsg(h.db)}};
    }
    if (tail) {
        while (*tail == ' ' || *tail == '\t' || *tail == '\r' || *tail == '\n' || *tail == ';') ++tail;
        if (*tail != '\0') {
            sqlite3_finalize(stmt);
            return {{"ok", false}, {"code", "invalid_skill_sql"}, {"message", "only a single SELECT statement is allowed"}};
        }
    }
    const int n = sqlite3_bind_parameter_count(stmt);
    for (int i = 1; i <= n; ++i) {
        const char* name = sqlite3_bind_parameter_name(stmt, i);
        const std::string key = name ? name : "";
        if (key == ":target_duration_sec") sqlite3_bind_double(stmt, i, targetDurationSec);
        else if (key == ":tolerance_sec") sqlite3_bind_double(stmt, i, toleranceSec);
        else if (key == ":limit") sqlite3_bind_int(stmt, i, limit);
        else sqlite3_bind_null(stmt, i);
    }

    nlohmann::json rows = nlohmann::json::array();
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        auto textCol = [&](int idx) -> std::string {
            const auto* p = sqlite3_column_text(stmt, idx);
            return p ? reinterpret_cast<const char*>(p) : std::string{};
        };
        rows.push_back({
            {"candidateId", textCol(0)},
            {"assetVersionId", textCol(1)},
            {"sourceNodeId", textCol(2)},
            {"durationSec", sqlite3_column_double(stmt, 3)},
            {"rank", sqlite3_column_int64(stmt, 4)},
        });
    }
    sqlite3_finalize(stmt);
    return {
        {"ok", true},
        {"skillId", skillId},
        {"targetDurationSec", targetDurationSec},
        {"rows", std::move(rows)},
    };
}

}  // namespace manduo::application
