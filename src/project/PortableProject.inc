// Included in ProjectOps.cpp, inside manduo::project.
namespace {
namespace fs=std::filesystem;
using Json=nlohmann::json;

void checkCopy(const std::atomic_bool* cancelled) {
    if (cancelled && *cancelled) throw std::runtime_error("已取消复制");
}

// The only directory ever recursively removed is our own, newly created sibling.
struct CopyStage {
    fs::path path;
    explicit CopyStage(const fs::path& destination,bool recover=false) {
        if (destination.empty() || fs::exists(destination) || fs::is_symlink(destination))
            throw std::runtime_error("Refusing to overwrite project");
        const auto parent=fs::absolute(destination).parent_path();
        fs::create_directories(parent);
        path=parent/((recover?".manduo-recovery-":".manduo-packing-")+
            std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        if (!fs::create_directory(path)) throw std::runtime_error("Copy already in progress");
    }
    ~CopyStage() { std::error_code ec; if (!path.empty()) fs::remove_all(path,ec); }
    void publish(const fs::path& destination,const std::atomic_bool* cancelled) {
        checkCopy(cancelled);
        if (fs::exists(destination) || fs::is_symlink(destination)) throw std::runtime_error("Refusing to overwrite project");
        fs::rename(path,destination);
        path.clear();
    }
};

bool validPoint(const std::string& id) {
    return id.size()==51 && id[0]=='r' && id[18]=='-' &&
        id.find_first_not_of("0123456789",1)==18 &&
        id.find_first_not_of("0123456789abcdef",19)==std::string::npos;
}

Json checkPoint(const fs::path& root,const std::string& id) {
    const auto base=root/".recovery", nested=base/id, file=nested/"project.manduo";
    if (!validPoint(id) || fs::is_symlink(base) || fs::is_symlink(nested) || fs::is_symlink(file) ||
        !fs::is_regular_file(file) || fs::canonical(file).parent_path().parent_path().parent_path()!=fs::canonical(root))
        throw std::runtime_error("恢复点不可用");
    // Recovery databases are finalized with DELETE journaling. Never let the
    // SQLite reader for a damaged point create any WAL or shared-memory files.
    std::string uri="file:";
    for (auto ch:pathToUtf8(fs::absolute(file))) {
        if (ch=='%' || ch=='#' || ch=='?') {
            uri+=ch=='%'?"%25":ch=='#'?"%23":"%3F";
        } else uri+=ch=='\\'?'/':ch;
    }
    uri+="?immutable=1";
    sqlite3* raw=nullptr;
    auto rc=sqlite3_open_v2(uri.c_str(),&raw,SQLITE_OPEN_READONLY|SQLITE_OPEN_URI,nullptr);
    DbPtr db(raw);
    check(rc,raw,"read recovery");
    auto verify=prepare(raw,"PRAGMA quick_check");
    if (sqlite3_step(verify.get())!=SQLITE_ROW || columnText(verify.get(),0)!="ok")
        throw std::runtime_error("恢复点校验失败");
    auto identity=prepare(raw,"SELECT name,schema_version,(SELECT MAX(revision) FROM revision),project_id "
        "FROM project WHERE EXISTS (SELECT 1 FROM sequence) LIMIT 1");
    if (sqlite3_step(identity.get())!=SQLITE_ROW || columnText(identity.get(),3).empty())
        throw std::runtime_error("恢复点缺少工程信息");
    auto version=sqlite3_column_int(identity.get(),1);
    if (version<1 || version>kSchemaVersion) throw std::runtime_error("恢复点版本与软件不兼容");
    return {{"id",id},{"valid",true},{"name",columnText(identity.get(),0)},
            {"revision",sqlite3_column_int64(identity.get(),2)},{"version",version}};
}

void streamFile(const fs::path& from,const fs::path& to,const std::atomic_bool* cancel) {
    std::ifstream input(from,std::ios::binary);
    if (!input) throw std::runtime_error("无法读取原件，请检查磁盘连接");
    std::ofstream output;
    output.exceptions(std::ios::badbit|std::ios::failbit);
    output.open(to,std::ios::binary);
    std::vector<char> block(1024*1024);
    for (;;) {
        checkCopy(cancel);
        input.read(block.data(),std::streamsize(block.size()));
        if (input.gcount()) output.write(block.data(),input.gcount());
        if (input.bad() || (input.fail() && !input.eof())) throw std::runtime_error("原件读取中断");
        if (input.eof()) break;
    }
    output.close();
}

// Resolve against the original root, never against a recovery-point, temporary
// database, current directory, proxy or transformed preview.
Json transferObjects(sqlite3* db,const fs::path& original,const fs::path& stage,
                     bool recover,bool checkOnly,const std::atomic_bool* cancel) {
    std::unordered_map<std::string,std::string> paths;
    Json entries=Json::array(),issues=Json::array();
    auto rows=prepare(db,"SELECT media_object_id,relative_path,original_path,sha256 FROM media_object ORDER BY media_object_id");
    int rc;
    while ((rc=sqlite3_step(rows.get()))==SQLITE_ROW) {
        checkCopy(cancel);
        const auto id=columnText(rows.get(),0);
        const auto rel=pathFromUtf8(columnText(rows.get(),1)).lexically_normal();
        auto source=pathFromUtf8(columnText(rows.get(),2));
        const auto expected=columnText(rows.get(),3);
        if (recover && rel.empty() && source.empty()) continue; // unbound catalog placeholder
        if (!rel.empty() && !rel.has_root_path() && *rel.begin()!=".." && fs::is_regular_file(original/rel))
            source=original/rel;
        if (!source.is_absolute() || !fs::is_regular_file(source)) {
            issues.push_back({{"id",id},{"reason","missing"}});
            continue;
        }
        const auto hash=sha256File(source,cancel);
        checkCopy(cancel);
        if (hash.size()!=64 || (expected.size()==64 && hash!=expected)) {
            issues.push_back({{"id",id},{"reason","changed"}});
            continue;
        }
        const auto folder=!rel.empty() && *rel.begin()=="motion-cards"?"motion-cards/":"media/";
        auto [entry,added]=paths.emplace(hash,folder+hash+pathToUtf8(source.extension()));
        const auto& name=entry->second;
        const auto target=stage/pathFromUtf8(name);
        if (added && !checkOnly) {
            fs::create_directories(target.parent_path());
            streamFile(source,target,cancel);
            if (sha256File(target,cancel)!=hash) {
                checkCopy(cancel);
                throw std::runtime_error("Package changed media: "+id);
            }
        }
        entries.push_back({{"id",id},{"path",name},{"sha256",hash},{"bytes",fs::file_size(checkOnly?source:target)}});
    }
    check(rc,db,"read media");
    rows.reset();
    if (!checkOnly && issues.empty()) {
        auto update=prepare(db,"UPDATE media_object SET relative_path=?,original_path=NULL,sha256=?,byte_size=?,"
            "collected=1,available=1 WHERE media_object_id=?");
        for (const auto& row:entries) {
            sqlite3_reset(update.get());
            bindText(update.get(),1,row.at("path").get<std::string>());
            bindText(update.get(),2,row.at("sha256").get<std::string>());
            bindInt64(update.get(),3,row.at("bytes").get<int64_t>());
            bindText(update.get(),4,row.at("id").get<std::string>());
            check(sqlite3_step(update.get()),db,"copy media");
        }
    }
    Json report={{"ok",issues.empty()},{"uniqueFiles",paths.size()},{"media",entries},{"issues",issues}};
    if (!issues.empty()) {
        std::string names;
        for (const auto& i:issues) names+=(names.empty()?"":"、")+i.at("id").get<std::string>();
        report.update({{"code","media_offline"},{"message","请重连缺失或已变更的原件："+names}});
    }
    return report;
}

void resetMotion(sqlite3* db) {
    check(sqlite3_exec(db,"CREATE TABLE IF NOT EXISTS motion_instance(id INTEGER PRIMARY KEY, uid TEXT NOT NULL);"
        "INSERT OR REPLACE INTO motion_instance VALUES(1,lower(hex(randomblob(16))))",nullptr,nullptr,nullptr),
        db,"bind copied motion workspace");
}
}

nlohmann::json ProjectStore::inspectRecovery(const fs::path& original) {
    const auto base=original/".recovery";
    Json points=Json::array();
    if (original.empty() || !fs::is_directory(base) || fs::is_symlink(base)) return points;
    for (const auto& entry:fs::directory_iterator(base)) {
        const auto id=pathToUtf8(entry.path().filename());
        if (!validPoint(id) || entry.is_symlink() || !entry.is_directory()) continue;
        try {points.push_back(checkPoint(original,id));}
        catch (const std::exception&) {points.push_back({{"id",id},{"valid",false}});}
    }
    std::sort(points.begin(),points.end(),[](const auto& a,const auto& b){return a.at("id")>b.at("id");});
    return points;
}

void ProjectStore::recoverAt(const fs::path& original,const Id& point,const fs::path& destination,
                             const std::atomic_bool* cancel) {
    if (original.empty() || destination.empty() || !validPoint(point)) throw std::runtime_error("恢复点不可用");
    checkCopy(cancel);
    const auto root=fs::canonical(original);
    const auto rel=fs::weakly_canonical(fs::absolute(destination)).lexically_relative(root);
    if (!rel.empty() && *rel.begin()!="..") throw std::runtime_error("请在原工程外另选目录");
    checkPoint(root,point);
    CopyStage stage(destination,true);
    copySnapshot(root,root/".recovery"/point/"project.manduo",stage.path,false,cancel);
    {
        // Any schema upgrade, including its safety backup, only touches the copy.
        auto saved=ProjectStore::open(stage.path);
        for (const auto& id:saved.sequenceIds()) saved.loadSequence(id);
        auto* db=saved.raw();
        Transaction tx(db);
        resetMotion(db);
        auto report=transferObjects(db,root,stage.path,true,false,cancel);
        if (!report.at("ok").get<bool>()) throw std::runtime_error(report.at("message").get<std::string>());
        tx.commit();
        saved.checkpoint();
    }
    stage.publish(destination,cancel);
}

void ProjectStore::restoreRecovery(const fs::path& source,const fs::path& destination) {
    if (source.filename()!="project.manduo" || !fs::equivalent(source.parent_path().parent_path(),root_/".recovery") ||
        fs::is_symlink(source)) throw std::runtime_error("恢复点不可用");
    recoverAt(root_,pathToUtf8(source.parent_path().filename()),destination);
}

namespace {
void prunePackage(sqlite3* db,const std::set<Id>& keep,const std::set<Id>& versions) {
    auto run=[db](const char* sql) {check(sqlite3_exec(db,sql,nullptr,nullptr,nullptr),db,"prepare used media snapshot");};
    run("CREATE TEMP TABLE chosen_sequence(id TEXT PRIMARY KEY);"
        "CREATE TEMP TABLE chosen_asset(id TEXT PRIMARY KEY);");
    auto insert=[db](const char* sql,const auto& ids) {
        auto stmt=prepare(db,sql);
        for (const auto& id:ids) {
            sqlite3_reset(stmt.get());
            bindText(stmt.get(),1,id);
            check(sqlite3_step(stmt.get()),db,"record portable dependency");
        }
    };
    insert("INSERT INTO chosen_sequence VALUES(?)",keep);
    insert("INSERT INTO chosen_asset VALUES(?)",versions);
    // Prune the private snapshot only. History, replay receipts and queued jobs
    // can otherwise resurrect tracks, assets, or references that were omitted.
    run(R"SQL(
        DELETE FROM roughcut_subscription;
        DELETE FROM roughcut_audio_link;
        DELETE FROM roughcut_step;
        DELETE FROM roughcut_event;
        DELETE FROM roughcut_workspace;
        DELETE FROM roughcut_run;
        DELETE FROM history_stack;
        DELETE FROM edit_batch;
        DROP TABLE IF EXISTS edit_detail;
        DELETE FROM receipt;
        DELETE FROM job;
        DELETE FROM revision WHERE revision<>(SELECT MAX(revision) FROM revision);
        UPDATE revision SET request_id=NULL,summary='package_snapshot';
        DELETE FROM clip_intent_ref WHERE sequence_id NOT IN chosen_sequence;
        DELETE FROM clip WHERE track_id IN (SELECT track_id FROM track WHERE sequence_id NOT IN chosen_sequence);
        DELETE FROM track WHERE sequence_id NOT IN chosen_sequence;
        DELETE FROM sequence_notes WHERE sequence_id NOT IN chosen_sequence;
        DELETE FROM sequence WHERE sequence_id NOT IN chosen_sequence;
        DELETE FROM intent WHERE asset_version_id NOT IN chosen_asset;
        DELETE FROM generation WHERE asset_version_id NOT IN chosen_asset;
        DELETE FROM analysis WHERE asset_version_id NOT IN chosen_asset;
        DELETE FROM asset_fts WHERE asset_version_id NOT IN chosen_asset;
        DELETE FROM short_token WHERE asset_version_id NOT IN chosen_asset;
        DELETE FROM canvas_import_alias WHERE version_id NOT IN chosen_asset;
        DELETE FROM canvas_local_alias WHERE version_id NOT IN chosen_asset;
        DELETE FROM asset_version WHERE asset_version_id NOT IN chosen_asset;
        DELETE FROM media_object WHERE media_object_id NOT IN
            (SELECT media_object_id FROM asset_version WHERE media_object_id IS NOT NULL);
        DELETE FROM source_node WHERE source_node_id NOT IN
            (SELECT source_node_id FROM asset_version WHERE source_node_id IS NOT NULL);
        DELETE FROM canvas_title WHERE node_id NOT IN (SELECT source_node_id FROM source_node);
    )SQL");
}
}

nlohmann::json ProjectStore::packageSnapshot(const fs::path& destination,const Id& selected,
        bool checkOnly,const std::atomic_bool* cancel,
        const std::function<bool(const std::string&)>& fontInstalled,int64_t expectedRevision) {
    checkCopy(cancel);
    const bool used=!selected.empty();
    CopyStage stage(checkOnly?fs::temp_directory_path()/".manduo-check-only":destination);
    copySnapshot(root_,root_/"project.manduo",stage.path,false,cancel);
    fs::create_directory(stage.path/"media");
    fs::create_directory(stage.path/"exports");
    Json report;
    std::string selectedName;
    std::set<Id> sequences,versions,fonts,luts,visiting;
    {
        auto frozen=ProjectStore::open(stage.path);
        auto* db=frozen.raw();
        const auto revision=frozen.currentRevision();
        if (expectedRevision>=0 && expectedRevision!=revision)
            throw std::runtime_error("工程已变化，请重新检查打包内容");
        auto inspect=[&](const VisualEffects& effects) {
            if (!Cube{}.parse(effects)) throw std::runtime_error("调色文件已损坏，请重新导入 LUT");
            if (!effects.cubeSha.empty()) luts.insert(effects.cubeSha);
        };
        auto visit=[&](auto& self,const Id& id)->void {
            checkCopy(cancel);
            if (sequences.contains(id)) return;
            if (!visiting.insert(id).second) throw std::runtime_error("嵌套序列互相引用");
            const auto seq=frozen.loadSequence(id);
            if (id==selected) selectedName=seq.name;
            for (const auto& ref:seq.nested) self(self,ref.childId);
            for (const auto& cue:seq.captions) if (!cue.font.empty()) fonts.insert(cue.font);
            for (const auto& adj:seq.adjustments) inspect(adj.transform.effects);
            for (auto* tracks:{&seq.videoTracks,&seq.audioTracks}) for (const auto& track:*tracks)
                for (const auto& clip:track.clips) {
                    versions.insert(clip.assetVersionId); // Include disabled or hidden lanes.
                    inspect(clip.transform.effects);
                }
            visiting.erase(id);
            sequences.insert(id);
        };
        if (used) visit(visit,selected);
        else for (const auto& id:frozen.sequenceIds()) visit(visit,id);
        std::set<Id> missing;
        {
            // Processed clips retain their original source, including chained derivations.
            std::vector<Id> todo(versions.begin(),versions.end());
            auto trace=prepare(db,"SELECT payload FROM analysis WHERE asset_version_id=? AND kind='derived_clip'");
            auto has=prepare(db,"SELECT 1 FROM asset_version JOIN media_object USING(media_object_id) WHERE asset_version_id=?");
            while (!todo.empty()) {
                checkCopy(cancel);
                const auto id=todo.back();
                todo.pop_back();
                sqlite3_reset(has.get());
                bindText(has.get(),1,id);
                if (sqlite3_step(has.get())!=SQLITE_ROW) missing.insert(id);
                sqlite3_reset(trace.get());
                bindText(trace.get(),1,id);
                while (sqlite3_step(trace.get())==SQLITE_ROW) {
                    const auto data=Json::parse(columnText(trace.get(),0));
                    const auto original=data.at("originalAssetVersionId").get<Id>();
                    if (versions.insert(original).second) todo.push_back(original);
                }
            }
        }
        std::set<Id> absentFonts;
        for (const auto& font:fonts) if (fontInstalled && !fontInstalled(font)) absentFonts.insert(font);
        auto total=prepare(db,"SELECT COUNT(*) FROM asset_version");
        check(sqlite3_step(total.get()),db,"count package assets");
        auto omitted=used?sqlite3_column_int64(total.get(),0)-int64_t(versions.size()):0;
        total.reset();
        Transaction tx(db);
        if (used) prunePackage(db,sequences,versions);
        resetMotion(db);
        report=transferObjects(db,root_,stage.path,false,checkOnly,cancel);
        for (const auto& id:missing) report["issues"].push_back({{"id",id},{"reason","unbound"}});
        if (!missing.empty()) report.update({{"ok",false},{"code","media_offline"},{"message","未绑定原件："+*missing.begin()}});
        report.update({{"mode",used?"used":"all"},{"sequenceId",selected},{"sequenceName",selectedName},{"sequences",sequences},
            {"omittedAssets",std::max<int64_t>(0,omitted)},{"historyIncluded",!used},{"revision",revision},
            {"fonts",fonts},{"missingFonts",absentFonts},{"fontsChecked",bool(fontInstalled)},{"luts",luts},
            {"checkOnly",checkOnly}});
        if (!report.at("ok").get<bool>() || checkOnly) return report;
        auto foreign=prepare(db,"PRAGMA foreign_key_check");
        if (sqlite3_step(foreign.get())!=SQLITE_DONE) throw std::runtime_error("工程包仍有无效引用");
        foreign.reset();
        tx.commit();
        if (used) check(sqlite3_exec(db,"VACUUM",nullptr,nullptr,nullptr),db,"compact used media snapshot");
        frozen.checkpoint();
    }
    checkCopy(cancel);
    report["format"]="manduo-package-1";
    report["projectSha256"]=sha256File(stage.path/"project.manduo",cancel);
    std::ofstream out;
    out.exceptions(std::ios::badbit|std::ios::failbit);
    out.open(stage.path/"manifest.json",std::ios::binary);
    out<<report.dump(2);
    out.close();
    stage.publish(destination,cancel);
    return report;
}

int ProjectStore::package(const fs::path& destination) {
    const auto result=packageSnapshot(destination);
    if (!result.at("ok").get<bool>()) throw std::runtime_error(result.at("message").get<std::string>());
    return result.at("uniqueFiles").get<int>();
}
