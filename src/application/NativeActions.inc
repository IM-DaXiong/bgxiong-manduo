// Native operations use the currently authorized session and return business data.
// Media travels in a separate channel and never becomes executable syntax.
struct NativeActions {
    ServerState& state;
    const std::string& name;
    Json& arguments;
    Json& attachments;
    bool readOnly;
#ifdef MANDUO_CAPTIONS
    manduo::workspace::Activity& activity;
#endif
    static Json okCall(Json data) {return data;}
    std::string targetId() const {
        auto session=requireSession(state);
        const auto requested=arguments.value("sequenceId",session->boundSequenceId().value_or(""));
        if(session->boundSequenceId() && requested!=*session->boundSequenceId())
            throw std::runtime_error("当前任务已绑定其他序列");
        return session->store().resolveSequence(requested);
    }

    Json apply_sequence() {
        Json result;
        auto session=requireSession(state);
        if(session->boundRunId() && arguments.value("action","")!="list") result=managedBlock(*session,"","",false);
        else result=okCall(session->store().manageSequence(arguments));
        return result;
    }

    Json apply_edit_history() {
        Json result;
        auto session=requireSession(state);
        if(name=="manduo_edit_history") {
            auto directed=arguments;
            directed["sequenceId"]=targetId();
            result=okCall(manduo::application::editHistory(session->store(),directed));
        }
        else if(session->boundRunId()) result=managedBlock(*session,"","",false);
        else result=okCall(manduo::application::revertEdit(session->store(),arguments));
        return result;
    }

    Json apply_package() {
        Json result;
        auto session=requireSession(state);
        if (auto blocked=managedBlock(*session,"","",false);blocked.is_object()) return blocked;
        if (name=="manduo_collect") {
            if(!arguments.empty()) return {{"ok",false},{"code","invalid_arguments"},{"message","Expected empty arguments"}};
            result=okCall({{"ok",true},{"collected",session->store().collectMedia()}});
        } else if (name=="manduo_package") {
            for (const auto& [key,value]:arguments.items())
                if (key!="path" && key!="mode" && key!="sequenceId" && key!="checkOnly" && key!="expectedRevision")
                    return {{"ok",false},{"code","invalid_arguments"},{"message","Unknown package argument"}};
            const auto mode=arguments.value("mode","all");
            const auto selected=arguments.value("sequenceId","");
            if (arguments.value("path","").empty() || (mode!="all" && mode!="used") ||
                (mode=="used")!=!selected.empty() || (arguments.contains("expectedRevision") &&
                (!arguments["expectedRevision"].is_number_integer() || arguments["expectedRevision"]<0)))
                return {{"ok",false},{"code","invalid_arguments"},{"message","Expected path, mode all or used, and sequenceId for used only"}};
            std::function<bool(const std::string&)> fontCheck;
#ifdef MANDUO_CAPTIONS
            ensureGui();
            fontCheck=[names=QFontDatabase::families()](const std::string& font) {
                return names.contains(QString::fromStdString(font),Qt::CaseInsensitive);
            };
#endif
            auto report=session->store().packageSnapshot(manduo::pathFromUtf8(arguments.at("path").get<std::string>()),
                selected,arguments.value("checkOnly",false),&state.cancelled,fontCheck,
                arguments.value("expectedRevision",int64_t{-1}));
            report.erase("media");
            result=okCall(report);
        } else {
            if(arguments.size()!=1 || !arguments.contains("path") || !arguments["path"].is_string() || arguments["path"]=="")
                return {{"ok",false},{"code","invalid_arguments"},{"message","Expected a path"}};
            const auto path=manduo::pathFromUtf8(arguments.at("path").get<std::string>());
            result=okCall({{"ok",true},{"relinked",session->store().relinkByHash(path)}});
        }
        return result;
    }

#ifdef MANDUO_HAS_MEDIA
    Json apply_timeline_exchange() {
        Json result;
        auto session=requireSession(state);
        if(session->boundRunId()) result=managedBlock(*session,"","",false);
        else {
            if (arguments.value("preRender",false) && !arguments.value("preview",false))
                ensureGuiForCaptions(session->store().renderSequence(targetId()));
            result=okCall(manduo::application::timelineExchange(session->store(),arguments,&state.cancelled));
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_multicam() {
        Json result;
        auto session=requireSession(state);
        auto action=arguments.value("action","");
        auto directed=arguments;
        directed["sequenceId"]=targetId();
        auto blocked=managedBlock(*session,arguments.value("runId",""),directed.at("sequenceId").get<std::string>(),true);
        if ((action=="commit" || action=="switch") && blocked.is_object()) result=blocked;
        else result=okCall(manduo::application::multicam(session->store(),directed,&state.cancelled));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_export_snapshot() {
        Json result;
        if(state.session && state.session->boundRunId()) result=managedBlock(*state.session,"","",false);
        else if(arguments.size()!=2 || !arguments.contains("snapshot") || !arguments.contains("outputPath"))
            return {{"ok",false},{"code","invalid_arguments"},{"message","Expected snapshot and outputPath"}};
        else result=okCall(exportSnapshot(arguments.at("snapshot"),arguments.at("outputPath").get<std::string>()));
        return result;
    }
#endif

    Json apply_connection_status() {
        Json result;
        if (!arguments.empty()) return {{"ok",false},{"code","invalid_arguments"},{"message","Unknown tool or unsupported arguments"}};
        Json status = {{"ok",true},{"serverId", serverId}, {"transport", state.transport}, {"scope", "connection-discovery"},
                       {"projectTools", true}, {"guideUri", guideUri}, {"motionTemplates", motionCapabilities()},
                       {"profile", manduo::application::toolProfileName(state.profile)}};
        if (state.session) {
            status["binding"] = {{"kind","project"},{"id",state.session->projectId()}};
            status["projectId"] = state.session->projectId();
            status["path"] = manduo::pathToUtf8(state.session->root());
            status["revision"] = state.session->store().currentRevision();
            if (state.session->boundRunId()) status["runId"] = *state.session->boundRunId();
            status["nextStep"] = "Read the timeline with manduo_dump_sequence.";
        } else {
            status["binding"] = {{"kind","host"}};
            status["nextStep"] = "Call manduo_list_workspaces or manduo_open_project.";
        }
        result = okCall(status);
        return result;
    }

#ifdef MANDUO_CAPTIONS
    Json apply_list_workspaces() {
        Json result;
        if (!arguments.empty()) return {{"ok",false},{"code","invalid_arguments"},{"message","Expected empty arguments"}};
        ensureGui();
        result=okCall(manduo::workspace::list());
        return result;
    }
#endif

#ifdef MANDUO_CAPTIONS
    Json apply_begin_editing() {
        Json result;
        const bool cancel=arguments.value("cancel",false);
        if (arguments.size()!=arguments.count("workspaceId")+arguments.count("cancel")+arguments.count("importId") ||
            (arguments.contains("workspaceId") && (!arguments.at("workspaceId").is_string() || arguments.at("workspaceId")=="")) ||
            (cancel && (!arguments.contains("workspaceId") || !arguments.contains("importId") ||
                        !arguments.at("importId").is_string() || arguments.at("importId")=="")) ||
            (!cancel && arguments.contains("importId")))
            return {{"ok",false},{"code","invalid_arguments"},{"message","Pass workspaceId or, to cancel, workspaceId and importId"}};
        ensureGui();
        auto target=QString::fromStdString(arguments.value("workspaceId",""));
        if (target.isEmpty()) {
            const auto ids=manduo::workspace::windows();
            if (ids.size()==1) target=ids.front();
        }
        if (target.isEmpty()) {
            auto choices=manduo::workspace::list();
            choices["ok"]=false;
            choices["code"]="workspace_selection_required";
            result=okCall(choices);
        } else {
            auto peer=cancel || state.shortLived ? nullptr : std::make_unique<QLocalSocket>();
            auto reply=manduo::workspace::call(target,{{"action","prepareEditing"},{"cancel",cancel},
                {"importId",arguments.value("importId","")},{"detached",state.shortLived}},2000,peer.get());
            if (reply.value("ok",false) && !cancel) {
                state.preparation=std::move(peer);
                reply["nextAction"]="Use workspaceId and importId for directory import, or start a visual run on the existing project. Cancel preparation with both IDs if abandoning.";
            }
            result=okCall(reply);
        }
        return result;
    }
#endif

#ifdef MANDUO_CAPTIONS
    Json apply_import_status() {
        Json result;
        if (arguments.size()!=2 || !arguments.contains("workspaceId") || !arguments.at("workspaceId").is_string() ||
            !arguments.contains("importId") || !arguments.at("importId").is_string() || arguments.at("importId")=="")
            return {{"ok",false},{"code","invalid_arguments"},{"message","Pass workspaceId and importId"}};
        ensureGui();
        result=okCall(manduo::workspace::call(QString::fromStdString(arguments.at("workspaceId").get<std::string>()),
                {{"action","importStatus"},{"importId",arguments.at("importId")}},2000));
        return result;
    }
#endif

#ifdef MANDUO_CAPTIONS
    Json apply_import_directory() {
        Json result;
        if (arguments.size()!=2+arguments.count("importId") ||
            (arguments.contains("importId") && (!arguments.at("importId").is_string() || arguments.at("importId")=="")) || !arguments.contains("workspaceId") || !arguments.at("workspaceId").is_string()
            || !arguments.contains("directory") || !arguments.at("directory").is_string())
            return {{"ok",false},{"code","invalid_arguments"},{"message","Pass workspaceId and directory strings"}};
        if (state.session && state.session->boundRunId()) {
            result=managedBlock(*state.session,"","",false);
        } else {
            ensureGui();
            auto reply=manduo::workspace::call(QString::fromStdString(arguments.at("workspaceId").get<std::string>()),
                          {{"action","directory"},{"directory",arguments.at("directory")},{"importId",arguments.value("importId","")}},600000);
            if (reply.value("ok",false)) {
                auto next=SessionRegistry::instance().openExisting(manduo::pathFromUtf8(reply.at("path").get<std::string>()));
                if (next->projectId()!=reply.at("projectId").get<std::string>()) throw std::runtime_error("workspace project changed");
                state.previews.clear(); state.receipts.clear(); state.plans.clear();
            state.clearProgramCache();
                state.leaveWorkspace();
                state.session=std::move(next);
                state.workspaceId=reply.at("workspaceId").get<std::string>();
                state.importId=reply.at("importId").get<std::string>();
                const auto ref=directoryIdentity(false);
                reply["runStart"]={{"sequenceId",reply.at("sequenceId")},{"workspaceId",state.workspaceId},
                    {"importId",state.importId},{"skillId",ref.skillId},{"skillVersion",ref.version},{"skillDigest",ref.digest}};
                reply["nextAction"]="Call manduo_run_start with runStart, then observe, preview and commit one independent shot at a time. Keep linked media together.";
                state.session->clearRunBinding();
                reply["sequences"]=state.session->store().sequenceIds();
            }
            result=okCall(reply);
        }
        return result;
    }
#endif

    Json apply_create_project() {
        Json result;
        manduo::Rational rate{25, 1};
        if (arguments.contains("frameRate") && arguments["frameRate"].is_object()) {
            const auto& fr = arguments["frameRate"];
            const int64_t n = fr.value("num", int64_t{25});
            const int64_t d = fr.value("den", int64_t{1});
            if (n > 0 && d > 0) rate = {n, d};
        } else if (arguments.contains("fpsNum") && arguments["fpsNum"].is_number_integer()) {
            const int64_t n = arguments["fpsNum"].get<int64_t>();
            const int64_t d = arguments.value("fpsDen", int64_t{1});
            if (n > 0 && d > 0) rate = {n, d};
        } else if (arguments.contains("fps") && arguments["fps"].is_number()) {
            const double f = arguments["fps"].get<double>();
            if (std::abs(f - 23.976) < 0.01) rate = {24000, 1001};
            else if (std::abs(f - 29.97) < 0.01) rate = {30000, 1001};
            else if (std::abs(f - 59.94) < 0.01) rate = {60000, 1001};
            else if (f > 0.0) rate = {std::max<int64_t>(1, static_cast<int64_t>(std::llround(f))), 1};
        }
        const int width = arguments.value("width", 1920);
        const int height = arguments.value("height", 1080);
        state.previews.clear(); state.receipts.clear(); state.plans.clear();
            state.clearProgramCache();
        state.leaveWorkspace();
        state.session = SessionRegistry::instance().create(
            manduo::pathFromUtf8(arguments.at("path").get<std::string>()), arguments.at("projectId").get<std::string>(),
            arguments.value("name", "Untitled"), rate, width, height);
        state.session->clearRunBinding();
        result = okCall({{"ok", true},
                         {"projectId", state.session->projectId()},
                         {"path", manduo::pathToUtf8(state.session->root())},
                         {"revision", state.session->store().currentRevision()},
                         {"frameRate", {{"num", rate.num}, {"den", rate.den}}},
                         {"width", width},
                         {"height", height},
                         {"sequences", state.session->store().sequenceIds()}});
        return result;
    }

    Json apply_run_start() {
        Json result;
        auto& session = requireSession(state);
        manduo::application::RoughCutSkillRef skill;
        skill.skillId = arguments.at("skillId").get<std::string>();
        skill.version = arguments.at("skillVersion").get<std::string>();
        skill.digest = arguments.at("skillDigest").get<std::string>();
        std::optional<std::string> host;
        if (arguments.contains("hostTaskId")) host = arguments.at("hostTaskId").get<std::string>();
        result=okCall(startSessionRun(state,arguments,skill,host,false));
        return result;
    }

    Json apply_run_status() {
        Json result;
        auto& session = requireSession(state);
        manduo::application::RoughCutRun run(session->store());
        const auto rid=arguments.at("runId").get<std::string>();
        const int offset=arguments.value("changeOffset",0),limit=arguments.value("changeLimit",128);
        if (offset<0 || limit<1 || limit>256) return {{"ok",false},{"code","invalid_arguments"},{"message","Invalid change page"}};
        auto status = run.status(rid, arguments.value("afterEventSeq", int64_t{}),offset,limit);
        if (status.value("ok",false) && !run.workspaceId(rid).empty()) {
            status["workspaceId"]=run.workspaceId(rid);
            if (arguments.value("bind",false)) confirmRun(state,rid,false);
        }
        if (arguments.value("bind", false) && status.value("ok", false)) {
            const auto& snap = status.at("run");
            if (snap.value("projectId", "") == session->projectId())
                session->bindRun(snap.value("sequenceId", ""), snap.value("runId", ""));
        }
        if(status.value("ok",false)) {
            auto page=run.audioPage(rid,std::max(0,arguments.value("audioOffset",0)),std::clamp(arguments.value("audioLimit",10),1,50));
            if(!page["items"].empty() || arguments.contains("audioOffset"))status["audioLinks"]=std::move(page);
        }
        result = okCall(status);
        return result;
    }

    Json apply_run_observe() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto before = store.currentRevision();
        manduo::application::RoughCutRun run(store);
        const auto observedId=arguments.at("runId").get<std::string>();
        if (!run.workspaceId(observedId).empty()) confirmRun(state,observedId,true);
        auto observed = run.observe(arguments.at("runId").get<std::string>(), arguments.at("observation"));
        observed["revisionUnchanged"] = store.currentRevision() == before;
        result = okCall(observed);
        return result;
    }

    Json apply_run_stop() {
        Json result;
        auto& session = requireSession(state);
        auto& store = session->store();
        const auto runId = arguments.at("runId").get<std::string>();
        manduo::application::RoughCutRun run(store);
        auto res = run.stop(runId);
#ifdef MANDUO_MOTION_CARDS
        if(res.value("ok",false) && !res.value("idempotent",false)) {
            auto requested=manduo::application::audio::cancelRun(store,runId);
            if(!requested.empty())res["audioCancellation"]=std::move(requested);
        }
#endif
        if (res.value("ok", false) && session->boundRunId() && *session->boundRunId() == runId) {
            session->clearRunBinding();
        }
        result = okCall(res);
        return result;
    }

    Json apply_run_finish() {
        Json result;
        auto& session = requireSession(state);
        auto& store = session->store();
        const auto runId = arguments.at("runId").get<std::string>();
        manduo::application::RoughCutRun run(store);
        if (!arguments.value("failed",false) && run.isWritable(runId) && !run.workspaceId(runId).empty())
            confirmRun(state,runId,true);
        auto res = run.finish(runId, arguments.value("failed", false),
                              arguments.value("error", ""));
        if (res.value("ok", false) && session->boundRunId() && *session->boundRunId() == runId) {
            session->clearRunBinding();
        }
        result = okCall(res);
        return result;
    }

    Json apply_undo() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else if (arguments.value("undoToken", std::string{}).empty()) {
            result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "undoToken is required"}});
        } else {
            const auto token = arguments.at("undoToken").get<std::string>();
            const auto requestId = arguments.at("requestId").get<std::string>();
            result = okCall(commitOut((name == "manduo_undo") ? session->store().undo(token, requestId)
                                                               : session->store().redo(token, requestId)));
        }
        return result;
    }

    Json apply_motion_changes() {
        Json result;
        auto& store = requireSession(state)->store();
        result = okCall(manduo::application::readMotionChanges(store, arguments));
        return result;
    }

    Json apply_motion_changes_ack() {
        Json result;
        auto& store = requireSession(state)->store();
        if (!arguments.contains("cursor") || !arguments.at("cursor").is_number_integer())
            return {{"ok",false},{"code","invalid_arguments"},{"message","cursor is required"}};
        result = okCall(manduo::application::ackMotionChanges(store, arguments.at("cursor").get<int64_t>(),
                                                              arguments.value("consumer", "host")));
        return result;
    }

    Json apply_search() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::project::SearchQuery q;
        q.text = arguments.at("text").get<std::string>();
        if (arguments.contains("scope")) q.scope = arguments["scope"].get<std::string>();
        if (arguments.contains("limit")) q.limit = arguments["limit"].get<int>();
        const bool includeSnippets = arguments.value("includeSnippets", false);
        Json hits = Json::array();
        for (const auto& hit : store.search(q)) {
            Json row = {{"assetVersionId", hit.assetVersionId}, {"alias", hit.alias}, {"fields", hit.fields},{"shotIndex",hit.shotIndex}};
            if (includeSnippets) {
                if (const auto rec = store.getAsset(hit.assetVersionId)) {
                    if (!rec->promptPreview.empty()) row["snippet"] = rec->promptPreview;
                    else if (rec->editorNotes && !rec->editorNotes->empty())
                        row["snippet"] = manduo::project::utf8PreviewCodePoints(*rec->editorNotes, 80);
                    else if (rec->intent && !rec->intent->empty())
                        row["snippet"] = manduo::project::utf8PreviewCodePoints(*rec->intent, 80);
                }
            }
            hits.push_back(std::move(row));
        }
        result = okCall({{"ok", true}, {"hits", hits}});
        return result;
    }

    Json apply_import_asset() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else {
            manduo::project::AssetVersionRecord rec;
            rec.assetVersionId = arguments.at("assetVersionId").get<std::string>();
            rec.isCurrent = true;
            rec.alias = arguments.at("alias").get<std::string>();
            rec.originalPath = manduo::pathToUtf8(std::filesystem::absolute(manduo::pathFromUtf8(arguments.at("mediaPath").get<std::string>())));
            rec.mediaObjectId = "media-" + rec.assetVersionId;
            if(arguments.contains("mood")) rec.mood=arguments.at("mood").get<std::string>();
            if(arguments.contains("characters")) rec.characters=arguments.at("characters").get<std::string>();
            if(arguments.contains("prompt")) rec.prompt=arguments.at("prompt").get<std::string>();
            if(arguments.contains("sourceNodeId")) rec.sourceNodeId=arguments.at("sourceNodeId").get<std::string>();
            if(arguments.contains("isCurrent")) rec.isCurrent=arguments.at("isCurrent").get<bool>();
            const auto inputPath=manduo::pathFromUtf8(*rec.originalPath);
            if(std::filesystem::is_regular_file(inputPath)) rec.byteSize=static_cast<int64_t>(std::filesystem::file_size(inputPath));
            if (arguments.contains("keywords")) rec.keywords = arguments["keywords"].get<std::string>();
            if (arguments.contains("intent")) rec.intent = arguments["intent"].get<std::string>();
#ifdef MANDUO_HAS_MEDIA
            {
                const auto p = std::filesystem::u8path(*rec.originalPath);
                const auto info = manduo::media::probeLocal(p, session->store().loadSequence(targetId()).frameRate);
                if (info.video || info.audio || info.still) {
                    rec.sourceIdentity=manduo::project::sourceIdentity(info,p);
                    rec.timeBase = info.timeBase;
                    rec.durationTicks = info.duration > 0 ? info.duration : info.frames;
                    if (info.width > 0) rec.width = info.width;
                    if (info.height > 0) rec.height = info.height;
                    rec.hasAudio = info.audio;
                    if (info.sampleRate > 0) rec.sampleRate = info.sampleRate;
                    if (info.channels > 0) rec.channels = info.channels;
                    rec.kind = info.still ? manduo::project::MediaKind::Image
                                          : (info.video ? manduo::project::MediaKind::Video : manduo::project::MediaKind::Audio);
                }
            }
#endif
            session->store().upsertAsset(rec);
#ifdef MANDUO_CAPTIONS
            activity.imported(rec.assetVersionId);
#endif
            result = okCall({{"ok", true}, {"assetVersionId", rec.assetVersionId},
                             {"online", std::filesystem::is_regular_file(std::filesystem::u8path(*rec.originalPath))}});
        }
        return result;
    }

    Json apply_import_assets() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else if (!arguments.contains("items") || !arguments["items"].is_array()) {
            result = okCall(withNext({{"ok", false}, {"code", "invalid_argument"}, {"message", "items must be an array"}}));
        } else {
            const auto& itemsJson = arguments["items"];
            const size_t n = itemsJson.size();
            struct ImportTaskResult {
                bool ok{false};
                bool online{false};
                std::string assetVersionId;
                std::string code;
                std::string error;
                manduo::project::AssetVersionRecord rec;
            };
            std::vector<ImportTaskResult> results(n);
            const manduo::Rational projRate=session->store().loadSequence(targetId()).frameRate;
            const int defaultThreads = std::clamp<int>(static_cast<int>(std::thread::hardware_concurrency()), 2, 8);
            const int maxConc = std::clamp(arguments.value("maxConcurrency", defaultThreads), 1, 8);
            const size_t workerCount = std::min<size_t>(n, static_cast<size_t>(maxConc));
            std::atomic<size_t> nextIdx{0};
            auto workerFn = [&]() {
                while (true) {
                    const size_t i = nextIdx.fetch_add(1);
                    if (i >= n) break;
                    auto& r = results[i];
                    const auto& item = itemsJson[i];
                    if (!item.is_object() || !item.contains("assetVersionId") || !item.contains("alias") || !item.contains("mediaPath")) {
                        r.code = "invalid_item";
                        r.error = "each item requires assetVersionId, alias, and mediaPath";
                        continue;
                    }
                    try {
                        r.assetVersionId = item.at("assetVersionId").get<std::string>();
                        r.rec.assetVersionId = r.assetVersionId;
                        r.rec.isCurrent = true;
                        r.rec.alias = item.at("alias").get<std::string>();
                        const auto rawPath = std::filesystem::u8path(item.at("mediaPath").get<std::string>());
                        const auto absPath = std::filesystem::absolute(rawPath);
                        r.rec.originalPath = manduo::pathToUtf8(absPath);
                        r.rec.mediaObjectId = "media-" + r.rec.assetVersionId;
                        if (item.contains("keywords") && item["keywords"].is_string()) r.rec.keywords = item["keywords"].get<std::string>();
                        if (item.contains("intent") && item["intent"].is_string()) r.rec.intent = item["intent"].get<std::string>();
                        std::error_code ec;
                        r.online = std::filesystem::is_regular_file(absPath, ec);
                        if (!r.online) {
                            r.code = "media_not_found";
                            r.error = "mediaPath does not exist: " + *r.rec.originalPath;
                            continue;
                        }
#ifdef MANDUO_HAS_MEDIA
                        const auto info = manduo::media::probeLocal(absPath, projRate);
                        if (info.video || info.audio || info.still) {
                            r.rec.sourceIdentity=manduo::project::sourceIdentity(info,absPath);
                            r.rec.timeBase = info.timeBase;
                            r.rec.durationTicks = info.duration > 0 ? info.duration : info.frames;
                            if (info.width > 0) r.rec.width = info.width;
                            if (info.height > 0) r.rec.height = info.height;
                            r.rec.hasAudio = info.audio;
                            if (info.sampleRate > 0) r.rec.sampleRate = info.sampleRate;
                            if (info.channels > 0) r.rec.channels = info.channels;
                            r.rec.kind = info.still ? manduo::project::MediaKind::Image
                                                    : (info.video ? manduo::project::MediaKind::Video : manduo::project::MediaKind::Audio);
                        }
#endif
                        r.ok = true;
                    } catch (const std::exception& ex) {
                        r.ok = false;
                        r.code = "import_error";
                        r.error = ex.what();
                    }
                }
            };
            std::vector<std::thread> threads;
            threads.reserve(workerCount);
            for (size_t w = 0; w < workerCount; ++w) threads.emplace_back(workerFn);
            for (auto& t : threads) t.join();
            std::vector<manduo::project::AssetVersionRecord> validRecords;
            validRecords.reserve(n);
            for (const auto& r : results) {
                if (r.ok) validRecords.push_back(r.rec);
            }
            if (!validRecords.empty()) {
                session->store().upsertAssets(validRecords);
#ifdef MANDUO_CAPTIONS
                for (const auto& rec : validRecords) activity.imported(rec.assetVersionId);
#endif
            }
            Json outItems = Json::array();
            size_t importedCount = 0, failedCount = 0;
            for (const auto& r : results) {
                if (r.ok) {
                    ++importedCount;
                    outItems.push_back({{"assetVersionId", r.assetVersionId},
                                        {"ok", true},
                                        {"online", r.online},
                                        {"kind", r.rec.kindName()},
                                        {"width", r.rec.width},
                                        {"height", r.rec.height},
                                        {"durationTicks", r.rec.durationTicks}});
                } else {
                    ++failedCount;
                    outItems.push_back({{"assetVersionId", r.assetVersionId},
                                        {"ok", false},
                                        {"online", false},
                                        {"code", r.code},
                                        {"error", r.error}});
                }
            }
            result = okCall({{"ok", failedCount == 0},
                             {"totalCount", n},
                             {"importedCount", importedCount},
                             {"failedCount", failedCount},
                             {"items", std::move(outItems)}});
        }
        return result;
    }

    Json apply_import_canvas() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else {
            auto snapshot = arguments.at("snapshot");
            const bool refresh = arguments.value("refreshCurrent", false);
            const bool bindProjectMedia = arguments.value("bindProjectMedia", false);
            const bool partial = snapshot.value("partial", false) ||
                                 (snapshot.contains("nextPageToken") && snapshot["nextPageToken"].is_string() &&
                                  !snapshot["nextPageToken"].get<std::string>().empty()) ||
                                 (snapshot.contains("page") && snapshot["page"].is_number_integer() && snapshot["page"].get<int>() > 0);
            if (arguments.contains("contextSchemaVersion") &&
                (!arguments["contextSchemaVersion"].is_number_integer() || arguments["contextSchemaVersion"].get<int>() != 1)) {
                result = okCall(withNext({{"ok", false}, {"code", "unsupported_context_schema_version"}, {"message", "Only contextSchemaVersion=1 is supported"}}));
            } else if (refresh && partial) {
                result = okCall(withNext({{"ok", false},
                                          {"code", "partial_snapshot_cannot_refresh"},
                                          {"message", "a partial story page cannot refresh the whole current set"}}));
            } else if (bindProjectMedia) {
                if (refresh) {
                    result = okCall(withNext({{"ok", false},
                                              {"code", "bind_project_media_cannot_refresh"},
                                              {"message", "bindProjectMedia only supports partial isolated project imports"}}));
                } else {
                    // Validate every relativeMediaPath resolves strictly inside <projectRoot>/media/.
                    std::error_code ec;
                    const auto projectRoot = std::filesystem::weakly_canonical(session->store().root(), ec);
                    const auto mediaRoot = std::filesystem::weakly_canonical(projectRoot / "media", ec);
                    bool valid = !ec && mediaRoot == projectRoot / "media" &&
                                 snapshot.contains("versions") && snapshot["versions"].is_array();
                    std::unordered_map<std::string, manduo::project::LiveMediaBinding> bindings;
                    if (valid) {
                        for (auto& v : snapshot["versions"]) {
                            const std::string vid = v.value("assetVersionId", v.value("id", std::string{}));
                            const std::string rel = v.value("relativeMediaPath", std::string{});
                            const auto path = manduo::pathFromUtf8(rel);
                            if (vid.empty() || rel.empty() || path.has_root_path() ||
                                rel.find("..") != std::string::npos || rel.find(':') != std::string::npos ||
                                rel.find('\0') != std::string::npos) {
                                valid = false;
                                break;
                            }
                            const auto resolved = std::filesystem::weakly_canonical(projectRoot / path, ec);
                            const auto under = resolved.lexically_relative(mediaRoot);
                            if (ec || under.empty() || *under.begin() == ".." ||
                                !std::filesystem::is_regular_file(resolved, ec)) {
                                valid = false;
                                break;
                            }
                            manduo::project::LiveMediaBinding b;
                            b.relativePath = rel;
                            b.originalPath = manduo::pathToUtf8(resolved);
                            // Only read the checked local file, never an external mediaPath hint.
                            v["mediaPath"] = b.originalPath;
                            b.byteSize = static_cast<int64_t>(std::filesystem::file_size(resolved, ec));
                            if (ec) { valid = false; break; }
                            b.sha256 = manduo::project::sha256File(resolved);
                            b.available = true;
                            if (!bindings.emplace(vid, std::move(b)).second) { valid = false; break; }
                        }
                    }
                    if (!valid) {
                        result = okCall(withNext({{"ok", false},
                                                  {"code", "invalid_project_media_binding"},
                                                  {"message", "expected unique assets and regular files under project media/"}}));
                    } else {
                        auto report = session->store().importCanvasReport(snapshot, false, &bindings, true);
#ifdef MANDUO_CAPTIONS
                        if (report.value("ok",false)) activity.canvas(snapshot);
#endif
                        report["boundProjectMedia"] = true;
                        result = okCall(report);
                    }
                }
            } else {
                auto report=session->store().importCanvasReport(snapshot, refresh);
#ifdef MANDUO_CAPTIONS
                if (report.value("ok",false)) activity.canvas(snapshot);
#endif
                result = okCall(report);
            }
        }
        return result;
    }

    Json apply_save_as() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else {
            const auto dest = arguments.at("path").get<std::string>();
            const auto original = manduo::pathToUtf8(session->store().root());
            const auto rev = session->store().currentRevision();
            session->store().saveAs(manduo::pathFromUtf8(dest));
            result = okCall({{"ok", true},
                             {"originalPath", original},
                             {"originalRevision", rev},
                             {"originalRevisionAfter",session->store().currentRevision()},
                             {"originalUnchanged",session->store().currentRevision()==rev},
                             {"destination", manduo::pathToUtf8(std::filesystem::absolute(manduo::pathFromUtf8(dest)))}});
        }
        return result;
    }

    Json apply_capabilities() {
        Json result;
#ifdef MANDUO_HAS_MEDIA
        const bool compiledMedia = true;
        std::string runtimeMedia = "error";
        std::string runtimeDetail;
        std::string mltPrefixStr;
        try {
            manduo::media::Engine probeEngine;
            mltPrefixStr = manduo::pathToUtf8(manduo::media::defaultMltPrefix());
            if (probeEngine.ok()) {
                runtimeMedia = "ready";
            } else {
                runtimeDetail = probeEngine.error();
            }
        } catch (const std::exception& ex) {
            runtimeDetail = ex.what();
        }
#else
        const bool compiledMedia = false;
        std::string runtimeMedia = "absent";
        std::string runtimeDetail = "built without MANDUO_HAS_MEDIA";
        std::string mltPrefixStr;
#endif
        Json runtimeObj = {{"media", runtimeMedia}, {"decoder", compiledMedia ? "avformat" : "none"}};
        if (!mltPrefixStr.empty()) runtimeObj["mltPrefix"] = mltPrefixStr;
        if (!runtimeDetail.empty()) runtimeObj["detail"] = runtimeDetail;
        const auto catalog=buildCatalog(state);
        Json ids=Json::array();
        for(const auto& [op,entry]:catalog.operations) ids.push_back(op);
        result = okCall({{"ok", true},
                         {"toolIds",ids},
                         {"serverId", serverId},
                         {"sameStoreAsCli", true},
                         {"motionTemplates", motionCapabilities()},
                         {"compile", {{"media", compiledMedia}, {"speedRamp", true}, {"batchImport", true}, {"hwAccelExport", compiledMedia}, {"asyncExport", compiledMedia}, {"asyncShotAnalysis", compiledMedia && asyncShotAnalysis}, {"programEngineCache", compiledMedia}}},
                         {"runtime", runtimeObj},
                         {"mediaEngine", compiledMedia ? "mlt-ffmpeg" : "absent"},
                         {"editCommands", Json::array({"split", "ripple_delete", "overwrite", "insert", "move", "trim", "slip", "slide", "disable", "lock_track"})},
                         {"inventory", Json::array({"list_assets", "asset_detail", "list_folder"})},
                         {"mediaRead", compiledMedia ? Json::array({"read_source_frames", "read_source_audio", "analyze_source_audio"}) : Json::array()},
                         {"review", compiledMedia ? Json::array({"inspect_cut", "review_program_frames", "review_program_range"}) : Json::array({"inspect_cut"})},
                         {"jobs", Json::array({"job_status", "job_list", "job_cancel"})},
            {"delivery", compiledMedia ? Json::array({"export_job", "verify_delivery", "quality_check", "timeline_exchange"}) : Json::array()},
            {"captions", compiledMedia ? Json::array({"setCaptions", "patch_captions", "export_captions"}) : Json::array({"setCaptions", "patch_captions"})},
            {"planning", Json::array({"plan_decisions"})},
            {"analysis", compiledMedia ? Json::array({"transcribe_source", "revise_transcript", "index_events", "search_events"}) : Json::array()},
            {"finishing", compiledMedia ? Json::array({"precision_edit", "process_clip", "music_budget", "duck_audio", "inspect_visual"}) : Json::array()},
                         {"observations", compiledMedia
                             ? Json::array({"dump_sequence", "search", "status", "detect_cuts", "list_analysis", "run_status", "update_status"})
                             : Json::array({"dump_sequence", "search", "status", "run_status", "update_status"})},
#ifdef MANDUO_MOTION_CARDS
                         {"audio",Json::array({"music","speech"})},
#endif
                         {"roughCut", Json::array({"run_start", "run_status", "run_observe", "run_stop", "run_finish", "attach_music", "attach_sfx"})},
                         {"cutWriteback", compiledMedia ? Json::array({"detect_cuts", "apply_cuts_preview", "apply_cuts_commit"})
                                                        : Json::array()}});
        return result;
    }

#ifdef MANDUO_MOTION_CARDS
    Json apply_speech() {
        Json result;
        auto session=requireSession(state);
        auto body=name=="manduo_music"?manduo::application::musicCreator(*session,arguments,state.cancelled)
                                        :manduo::application::speechAttach(*session,arguments,state.cancelled);
        Json resource;
        if(body.contains("_resource")) {
            resource=std::move(body["_resource"]);
            body.erase("_resource");
        }
        result=okCall(body);

        if(resource.is_object())attachments.push_back({{"type","resource"},{"resource",std::move(resource)}});
        return result;
    }
#endif

#ifdef MANDUO_MOTION_CARDS
    Json apply_motion_project() {
        Json result;
        auto& session = requireSession(state);
        const auto action = arguments.value("action", "");
        const bool edit = action=="local.place" || action=="local.autoPlan" || action=="local.autoPlace" || (manduo::MotionProjectClient::isAllowedHostAction(action)
                          && !manduo::MotionProjectClient::readOnlyAction(action));
        if (auto blocked = managedBlock(*session, "", "", false); edit && blocked.is_object())
            result = blocked;
        else {
            auto directed=arguments;
            if (session->boundSequenceId() && (action=="local.media" || action=="local.references" || action=="capabilities"))
                directed["sequenceId"]=targetId();
            result=okCall(manduo::MotionProjectClient::request(session->store(),directed));
        }
        return result;
    }
#endif

#ifdef MANDUO_MOTION_CARDS
    Json apply_import_motion_card() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else {
            try {
                result = okCall(manduo::application::importMotionCard(session->store(), arguments));
            } catch (const std::exception& ex) {
                const std::string message(ex.what());
                const std::string code = message.starts_with("motion_") ? message : "motion_invalid_bundle";
                result = okCall({{"ok",false},{"code",code},{"timelineChanged",false},
                    {"nextAction","Check project, revision, target track and exported PNG sequence. Read manduo://docs/connect."}});
            }
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_detect_cuts() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else {
            const double threshold = arguments.value("threshold", 0.35);
            result = okCall(manduo::media::detectCutsForAsset(session->store(), arguments.at("assetVersionId").get<std::string>(), threshold));
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_apply_cuts() {
        Json result;
        auto& session = requireSession(state);
        const auto mode = arguments.at("mode").get<std::string>();
        auto runApply = [&]() {
            manduo::media::ApplyCutsOptions opts;
            opts.analysisId = arguments.at("analysisId").get<std::string>();
            opts.mode = mode;
            opts.sequenceId = targetId();
            opts.requestId = arguments.value("requestId", "");
            opts.targetClipId = arguments.value("targetClipId", "");
            opts.targetTrackId = arguments.value("targetTrackId", "");
            opts.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
            opts.previewDigest = arguments.value("previewDigest", "");
            if (arguments.contains("candidateIds") && arguments["candidateIds"].is_array()) {
                opts.hasExplicitCandidateIds = true;
                for (const auto& item : arguments["candidateIds"]) opts.candidateIds.push_back(item.get<std::string>());
            }
            return okCall(manduo::media::applyPersistedCuts(session->store(), opts));
        };
        if (mode != "preview") {
            if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
                result = blocked;
            } else {
                result = runApply();
            }
        } else {
            result = runApply();
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_list_analysis() {
        Json result;
        auto& store = requireSession(state)->store();
        Json arr = Json::array();
        for (const auto& row : store.listAnalysis(arguments.value("assetVersionId", ""), arguments.value("kind", "")))
            arr.push_back(manduo::media::analysisToJson(row));
        result = okCall({{"ok", true}, {"rows", arr}});
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_shot_analysis_start() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::ShotAnalysisStartRequest sreq;
#ifdef MANDUO_CAPTIONS
        sreq.onProgress=[this](size_t done){activity.report({{"done",done}});};
#endif
        sreq.requestId = arguments.value("requestId", "");
        if (arguments.contains("items") && arguments["items"].is_array()) {
            for (const auto& it : arguments["items"]) {
                manduo::application::ShotAnalysisItemInput item;
                item.itemId = it.value("itemId", "");
                item.assetVersionId = it.at("assetVersionId").get<std::string>();
                item.sourceInFrame = it.value("sourceInFrame", int64_t{-1});
                item.sourceOutFrame = it.value("sourceOutFrame", int64_t{-1});
                item.threshold = it.value("threshold", 0.35);
                item.audioTrack = it.value("audioTrack", 0);
                item.includeAudio = it.value("includeAudio", true);
                item.includeEvents = it.value("includeEvents", false);
                sreq.items.push_back(std::move(item));
            }
        }
#ifdef MANDUO_CAPTIONS
        result=okCall(startShotJob(state,store,std::move(sreq),arguments.value("async",false)));
#else
        if (arguments.value("async",false)) {
            result=okCall({{"ok",false},{"code","async_not_supported"}});
        } else result = okCall(manduo::application::startShotAnalysis(store, sreq));
#endif
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_shot_analysis_read() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::ShotAnalysisReadRequest rreq;
        rreq.analysisRef = arguments.at("analysisRef").get<std::string>();
        rreq.revision = arguments.value("revision", int64_t{0});
        rreq.view = arguments.value("view", "summary");
        rreq.cursor = arguments.value("cursor", "");
        rreq.limit = arguments.value("limit", 50);
        result = okCall(manduo::application::readShotAnalysis(store, rreq));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_shot_analysis_revise() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::ShotAnalysisReviseRequest vreq;
        vreq.analysisRef = arguments.at("analysisRef").get<std::string>();
        vreq.baseRevision = arguments.at("baseRevision").get<int64_t>();
        vreq.requestId = arguments.value("requestId", "");
        if (arguments.contains("actions")) vreq.actions = arguments["actions"];
        result = okCall(manduo::application::reviseShotAnalysis(store, vreq));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_shot_frames_export() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::ShotAnalysisExportFramesRequest ereq;
        ereq.analysisRef = arguments.at("analysisRef").get<std::string>();
        ereq.revision = arguments.value("revision", int64_t{0});
        ereq.itemId = arguments.value("itemId", "");
        ereq.format = arguments.value("format", "png");
        ereq.maxWidth = arguments.value("maxWidth", 1280);
        if (arguments.contains("shotIds") && arguments["shotIds"].is_array()) {
            for (const auto& s : arguments["shotIds"]) ereq.shotIds.push_back(s.get<std::string>());
        }
        if (arguments.contains("roles") && arguments["roles"].is_array()) {
            for (const auto& r : arguments["roles"]) ereq.roles.push_back(r.get<std::string>());
        }
        if (arguments.contains("explicitFrames") && arguments["explicitFrames"].is_array()) {
            for (const auto& f : arguments["explicitFrames"]) ereq.explicitFrames.push_back(f.get<int64_t>());
        }
        if (arguments.contains("explicitTimesMs") && arguments["explicitTimesMs"].is_array()) {
            for (const auto& ms : arguments["explicitTimesMs"]) ereq.explicitTimesMs.push_back(ms.get<double>());
        }
        result = okCall(manduo::application::exportShotAnalysisFrames(store, ereq));
        return result;
    }
#endif

    Json apply_attach_sfx() {
        Json result;
        auto& session=requireSession(state);
        result=okCall(withNext(manduo::application::attachSfx(*session,arguments)));
        return result;
    }

#ifdef MANDUO_HAS_MEDIA
    Json apply_attach_music() {
        Json result;
        auto& session = requireSession(state);
        const auto runId = arguments.value("runId", "");
        const auto sequenceId = arguments.value("sequenceId", "");
        const bool boundMismatch = (!runId.empty() && session->boundRunId().value_or("") != runId) ||
                                   (runId.empty() && session->boundRunId().has_value()) ||
                                   (session->boundSequenceId() && sequenceId != *session->boundSequenceId());
        if (boundMismatch) {
            result = okCall(withNext({{"ok", false},
                                      {"attached", false},
                                      {"code", "managed_write_refused"},
                                      {"message", "music attach does not match the bound run"}}));
        } else {
            for(auto& [key,value]:arguments.items()) if(key.starts_with("_") || key=="hostTaskId")
                return {{"ok",false},{"code","invalid_arguments"},{"message","Internal audio fields cannot be supplied"}};
            auto enriched = arguments;
#ifdef MANDUO_HAS_MEDIA
            const auto mpath = arguments.value("mediaPath", "");
            if (!mpath.empty()) {
                const auto p = manduo::pathFromUtf8(mpath);
                std::error_code ec;
                if (std::filesystem::is_regular_file(p, ec) && !ec) {
                    const auto info = manduo::media::probeLocal(
                        p, session->store().loadSequence(targetId()).frameRate);
                    if (info.audio) {
                        if (info.sampleRate > 0) enriched["_probedSampleRate"] = info.sampleRate;
                        if (info.channels > 0) enriched["_probedChannels"] = info.channels;
                        const int64_t ticks = info.duration > 0 ? info.duration : info.frames;
                        if (ticks > 0 && info.timeBase.num > 0 && info.timeBase.den > 0) {
                            enriched["_probedDurationTicks"] = ticks;
                            enriched["_probedTimeBaseNum"] = info.timeBase.num;
                            enriched["_probedTimeBaseDen"] = info.timeBase.den;
                            if (!enriched.contains("durationSec") && !enriched.contains("durationFrames")) {
                                const double durSec = static_cast<double>(ticks) * static_cast<double>(info.timeBase.num) /
                                                      static_cast<double>(info.timeBase.den);
                                if (durSec > 0.0) enriched["durationSec"] = durSec;
                            }
                        }
                    }
                }
            }
#endif
            manduo::application::MusicEnvelopePlanner envelope;
            const auto dialogue = arguments.value("duckDialogueTrackId", "");
            if (runId.empty() && !dialogue.empty()) {
                envelope = [&](const auto& seq, const auto& track, const auto& clip, auto& operations) {
                    manduo::application::AudioDuckRequest req;
                    req.sequenceId = sequenceId;
                    req.dialogueTrackId = dialogue;
                    req.musicTrackId = track;
                    req.musicClipId = clip;
                    req.duckGainDb = arguments.value("duckGainDb", -12.0);
                    req.fadeFrames = arguments.value("duckFadeFrames", int64_t{8});
                    return manduo::application::planDucking(session->store(), seq, req, operations);
                };
            }
            auto attached = manduo::application::attachMusic(session->store(), enriched, envelope);
            result = okCall(attached);
        }
        return result;
    }
#endif

    Json apply_list_assets() {
        Json result;
        auto& store = requireSession(state)->store();
        const std::string scope = arguments.value("scope", "all");
        const std::string queryText = arguments.value("query", "");
        const int limit = std::clamp(arguments.value("limit", 50), 1, 200);
        const std::string snapDigest = computeAssetSnapshotDigest(store);
        const std::string filterKey = manduo::project::sha256Bytes(scope + "|" + queryText).substr(0, 12);
        int offset = 0;
        if (arguments.contains("cursor") && arguments["cursor"].is_string() && !arguments["cursor"].get<std::string>().empty()) {
            const std::string cur = arguments["cursor"].get<std::string>();
            std::vector<std::string> parts;
            size_t start = 0;
            while (true) {
                auto pos = cur.find(':', start);
                if (pos == std::string::npos) { parts.push_back(cur.substr(start)); break; }
                parts.push_back(cur.substr(start, pos - start));
                start = pos + 1;
            }
            if (parts.size() != 4 || parts[0] != "v1" || parts[1] != snapDigest || parts[2] != filterKey) {
                result = okCall(withNext({{"ok", false}, {"code", "stale_cursor"},
                                          {"message", "asset inventory or filter changed since cursor was issued; re-read from start"},
                                          {"snapshotDigest", snapDigest}}));
            } else {
                offset = std::max(0, std::stoi(parts[3]));
            }
        }
        if (result.is_null()) {
            manduo::project::SearchQuery q;
            q.text = queryText;
            q.scope = scope;
            q.limit = 10000;
            auto allItems = store.binPage(q, Json::object());
            std::sort(allItems.begin(), allItems.end(), [](const auto& a, const auto& b) {
                if (a.asset.alias != b.asset.alias) return a.asset.alias < b.asset.alias;
                return a.asset.assetVersionId < b.asset.assetVersionId;
            });
            const int total = static_cast<int>(allItems.size());
            int offlineCount = 0;
            Json items = Json::array();
            const int endIdx = std::min(total, offset + limit);
            for (int i = 0; i < total; ++i) {
                const auto p = resolveAssetPath(store, allItems[i].asset);
                const bool online = !p.empty() && std::filesystem::is_regular_file(p);
                if (!online) ++offlineCount;
                if (i < offset || i >= endIdx) continue;
                const auto& a = allItems[i].asset;
                Json item = {
                    {"assetVersionId", a.assetVersionId},
                    {"alias", a.alias},
                    {"isCurrent", a.isCurrent},
                    {"kind", a.kindName()},
                    {"online", online},
                    {"status", online ? "online" : "offline"},
                    {"hasAudio", a.hasAudio},
                    {"durationTicks", a.durationTicks},
                    {"timeBase", manduo::toJson(a.timeBase)},
                    {"refs", allItems[i].refs}
                };
                if (a.width) item["width"] = *a.width;
                if (a.height) item["height"] = *a.height;
                if (a.intent) item["intent"] = *a.intent;
                if (a.keywords) item["keywords"] = *a.keywords;
                if (a.contextId) item["contextId"] = *a.contextId;
                if (a.playOrder) item["playOrder"] = *a.playOrder;
                if (a.stage) item["stage"] = *a.stage;
                if (!a.sceneSummary.empty()) item["sceneSummary"] = a.sceneSummary;
                if (!a.roleSummary.empty()) item["roleSummary"] = a.roleSummary;
                if (!a.moodSummary.empty()) item["moodSummary"] = a.moodSummary;
                item["hasPrompt"] = a.hasPrompt;
                item["hasDialogue"] = a.hasDialogue;
                if (!a.promptPreview.empty()) item["promptPreview"] = a.promptPreview;
                if (!p.empty()) item["resolvedPath"] = manduo::pathToUtf8(p);
                items.push_back(std::move(item));
            }
            Json out = {{"ok", true}, {"items", items}, {"total", total}, {"offset", offset},
                        {"offlineCount", offlineCount}, {"snapshotDigest", snapDigest}};
            if (endIdx < total) {
                out["nextCursor"] = "v1:" + snapDigest + ":" + filterKey + ":" + std::to_string(endIdx);
            } else {
                out["nextCursor"] = nullptr;
            }
            result = okCall(out);
        }
        return result;
    }

    Json apply_asset_detail() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto id = arguments.at("assetVersionId").get<std::string>();
        const bool includeAnalysis = arguments.value("includeAnalysis", false);
        const auto rec = store.getAsset(id);
        // Probe timing follows the requested sequence, else the preferred or only sequence.
        if (!arguments.contains("sequenceId") && store.sequenceIds().size() > 1 && !requireSession(state)->boundSequenceId())
            store.preferSequence(store.sequenceIds().front());
        if (!rec) {
            result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
        } else {
            const auto p = resolveAssetPath(store, *rec);
            const bool online = !p.empty() && std::filesystem::is_regular_file(p);
            Json out = store.getAssetDetail(id, includeAnalysis);
            out["online"] = online;
            out["status"] = online ? "online" : "offline";
            out["resolvedPath"] = p.empty() ? "" : manduo::pathToUtf8(p);
            out["durationTicks"] = rec->durationTicks;
            out["timeBase"] = manduo::toJson(rec->timeBase);
            if (rec->intent) out["intent"] = *rec->intent;
            if (rec->keywords) out["keywords"] = *rec->keywords;
#ifdef MANDUO_HAS_MEDIA
            if (online) {
                const auto info = manduo::media::probeLocal(p, store.loadSequence(targetId()).frameRate);
                out["probe"] = {
                    {"video", info.video}, {"audio", info.audio}, {"still", info.still},
                    {"variable", info.variable}, {"width", info.width}, {"height", info.height},
                    {"rotation", info.rotation}, {"frames", info.frames},
                    {"fps", manduo::toJson(info.fps)}, {"timeBase", manduo::toJson(info.timeBase)},
                    {"streamStart", info.start}, {"durationTicks", info.duration},
                    {"sampleRate", info.sampleRate}, {"channels", info.channels},
                    {"codec", info.codecName}, {"pixFmt", info.pixFmt},
                    {"colorSpace", info.colorSpace}, {"colorTransfer", info.colorTransfer},
                    {"colorPrimaries", info.colorPrimaries}, {"logSuspected", info.logSuspected},
                    {"creationTime", info.creationTime}, {"startTimecode", info.timecode},
                    {"reel", info.reel}
                };
                out["fps"] = manduo::toJson(info.fps);
                if (!info.timecode.empty()) out["startTimecode"] = info.timecode;
                if (!info.reel.empty()) out["reel"] = info.reel;
                if (!info.creationTime.empty()) out["creationTime"] = info.creationTime;
                out["pixFmt"] = info.pixFmt;
                out["colorTransfer"] = info.colorTransfer;
                out["logSuspected"] = info.logSuspected;
                out["recommendedLut"] = info.recommendedLut;
                if (info.logHistogramChecked) {
                    out["lumaP05"] = info.lumaP05;
                    out["lumaP95"] = info.lumaP95;
                }
                Json streams = Json::array();
                for (const auto& s : manduo::media::probeAudioStreams(p)) {
                    streams.push_back({{"ordinal", s.ordinal}, {"streamIndex", s.streamIndex},
                                       {"sampleRate", s.sampleRate}, {"channels", s.channels},
                                       {"codec", s.codec}, {"language", s.language}});
                }
                out["audioStreams"] = streams;
            }
#endif
            result = okCall(out);
        }
        return result;
    }

    Json apply_get_episode_context() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto contextId = arguments.at("contextId").get<std::string>();
        const auto section = arguments.at("section").get<std::string>();
        const auto cursor = arguments.value("cursor", std::string{});
        const int limit = arguments.value("limit", 0);
        result = okCall(store.readEpisodeContextSection(contextId, section, cursor, limit));
        return result;
    }

    Json apply_set_asset_intent() {
        Json result;
        auto& session = requireSession(state);
        if (Json blocked = managedBlock(*session, "", "", false); blocked.is_object()) {
            result = blocked;
        } else {
            const auto id = arguments.at("assetVersionId").get<std::string>();
            const int expectedRev = arguments.at("expectedRevision").get<int>();
            const auto editorNotes = arguments.at("editorNotes").get<std::string>();
            const auto r = session->store().updateAssetEditorNotes(id, expectedRev, editorNotes, arguments.value("author","agent"));
            Json out = {{"ok", r.ok}, {"conflict", r.conflict}, {"changed", r.changed},
                        {"revision", r.revision}, {"editorNotes", r.editorNotes}};
            if (!r.errorCode.empty()) out["errorCode"] = r.errorCode;
            if (!r.message.empty()) out["message"] = r.message;
            result = okCall(out);
        }
        return result;
    }

    Json apply_list_folder() {
        Json result;
        const auto folder = std::filesystem::u8path(arguments.at("folderPath").get<std::string>());
        const bool recursive = arguments.value("recursive", false);
        const int limit = std::clamp(arguments.value("limit", 100), 1, 1000);
        const int offset = std::max(0, arguments.value("offset", 0));
        const bool mediaOnly = arguments.value("mediaOnly", true);
        std::unordered_set<std::string> customExts;
        if (arguments.contains("extensions") && arguments["extensions"].is_array()) {
            for (const auto& e : arguments["extensions"]) {
                if (!e.is_string()) continue;
                std::string s = e.get<std::string>();
                std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (!s.empty() && s[0] != '.') s = "." + s;
                if (!s.empty()) customExts.insert(std::move(s));
            }
        }
        if (!isPathWithinAllowedDirs(folder, state.allowedDirs)) {
            result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "folderPath is outside authorized directories"}});
        } else if (!std::filesystem::is_directory(folder)) {
            result = okCall(withNext({{"ok", false}, {"code", "folder_not_found"}, {"message", "folderPath is not a directory"}}));
        } else {
            auto matchesExt = [&](std::string ext) {
                std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (!customExts.empty()) return customExts.count(ext) > 0;
                if (!mediaOnly) return true;
                return ext == ".mp4" || ext == ".mov" || ext == ".mkv" || ext == ".mxf" || ext == ".avi" ||
                       ext == ".m4v" || ext == ".mts" || ext == ".m2ts" || ext == ".mpg" || ext == ".mpeg" || ext == ".webm" ||
                       ext == ".wav" || ext == ".mp3" || ext == ".aac" || ext == ".flac" || ext == ".m4a" || ext == ".ogg" ||
                       ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" || ext == ".gif" || ext == ".heif" || ext == ".heic";
            };
            std::vector<std::filesystem::path> found;
            std::error_code ec;
            if (recursive) {
                for (const auto& entry : std::filesystem::recursive_directory_iterator(folder, ec)) {
                    if (entry.is_regular_file(ec) && matchesExt(entry.path().extension().string()))
                        found.push_back(entry.path());
                }
            } else {
                for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
                    if (entry.is_regular_file(ec) && matchesExt(entry.path().extension().string()))
                        found.push_back(entry.path());
                }
            }
            std::sort(found.begin(), found.end());
            const size_t totalCount = found.size();
            const size_t startIdx = std::min<size_t>(static_cast<size_t>(offset), totalCount);
            const size_t endIdx = std::min<size_t>(startIdx + static_cast<size_t>(limit), totalCount);
            const bool truncated = endIdx < totalCount;
            Json files = Json::array();
            for (size_t i = startIdx; i < endIdx; ++i) {
                const auto& f = found[i];
                files.push_back({{"path", manduo::pathToUtf8(f)},
                                 {"name", manduo::pathToUtf8(f.filename())},
                                 {"bytes", std::filesystem::file_size(f, ec)}});
            }
            result = okCall({{"ok", true},
                             {"folderPath", manduo::pathToUtf8(folder)},
                             {"totalCount", totalCount},
                             {"offset", offset},
                             {"limit", limit},
                             {"count", files.size()},
                             {"truncated", truncated},
                             {"files", std::move(files)}});
        }
        return result;
    }

    Json apply_inspect_cut() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto seqId = targetId();
        const auto seq = store.loadSequence(seqId);
        const std::string targetClipId = arguments.value("clipId", "");
        const int64_t targetFrame = arguments.value("frame", -1);
        Json matches = Json::array();
        auto scanTracks = [&](const std::vector<manduo::Track>& tracks) {
            for (const auto& tr : tracks) {
                for (size_t i = 0; i < tr.clips.size(); ++i) {
                    const auto& c = tr.clips[i];
                    const bool hit = (!targetClipId.empty() && c.clipId == targetClipId) ||
                                     (targetFrame >= 0 && targetFrame >= c.timeline.begin && targetFrame <= c.timeline.end);
                    if (!hit) continue;
                    Json info = {
                        {"clipId", c.clipId}, {"trackId", tr.trackId},
                        {"trackKind", tr.kind == manduo::TrackKind::Video ? "video" : "audio"},
                        {"trackLocked", tr.locked}, {"trackMuted", tr.muted},
                        {"timeline", manduo::toJson(c.timeline)},
                        {"sourceStart", manduo::toJson(c.sourceStart)},
                        {"sourceEnd", manduo::toJson(c.sourceEnd)},
                        {"headHandlePts", c.sourceStart.pts},
                        {"pictureOnly", c.pictureOnly},
                        {"enabled", c.enabled}
                    };
                    if (c.linkGroupId) info["linkGroupId"] = *c.linkGroupId;
                    if (const auto rec = store.getAsset(c.assetVersionId); rec && rec->durationTicks > 0) {
                        info["tailHandlePts"] = std::max<int64_t>(0, rec->durationTicks - c.sourceEnd.pts);
                    }
                    if (i > 0) info["prevClipId"] = tr.clips[i - 1].clipId;
                    if (i + 1 < tr.clips.size()) info["nextClipId"] = tr.clips[i + 1].clipId;
                    matches.push_back(std::move(info));
                }
            }
        };
        scanTracks(seq.videoTracks);
        scanTracks(seq.audioTracks);
        result = okCall({{"ok", true}, {"sequenceId", seq.sequenceId}, {"revision", seq.revision}, {"matches", matches}});
        return result;
    }

#ifdef MANDUO_HAS_MEDIA
    Json apply_triage_folder() {
        Json result;
        const auto folder = manduo::pathFromUtf8(arguments.at("folderPath").get<std::string>());
        if (!isPathWithinAllowedDirs(folder, state.allowedDirs)) {
            result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "folderPath is outside authorized directories"}});
        } else {
            manduo::application::FolderTriageRequest treq;
            treq.folderPath = folder;
            treq.recursive = arguments.value("recursive", true);
            treq.targetDurationSec = arguments.value("targetDurationSec", 30.0);
            treq.includeDelivered = arguments.value("includeDelivered", false);
            treq.longClipThresholdSec = arguments.value("longClipThresholdSec", 300.0);
            treq.longClipThresholdGB = arguments.value("longClipThresholdGB", 4.0);
            treq.limit = arguments.value("limit", 500);
            treq.offset = arguments.value("offset", 0);
            treq.maxProbeCount = arguments.value("maxProbeCount", 64);
            treq.skillId = arguments.value("skillId", std::string{});
            treq.packageDir = executableDirectory();
            result = okCall(manduo::application::triageFolder(treq));
        }
        return result;
    }
#endif

    Json apply_list_skills() {
        Json result;
        const auto skills = manduo::application::listEditingSkills(executableDirectory());
        Json arr = Json::array();
        for (const auto& s : skills) {
            arr.push_back({{"id", s.id}, {"version", s.version}, {"displayName", s.displayName},
                           {"description", s.description}, {"hasSqlRules", s.hasSqlRules}, {"updateRequired", !s.programCompatible},
                           {"categories", s.profile.value("categories", Json::array())}});
        }
        result = okCall({{"ok", true}, {"neutralDefaultAvailable", true}, {"neutralId", "freeform-edit"}, {"skills", std::move(arr)}});
        return result;
    }

    Json apply_get_skill() {
        Json result;
        result = okCall(manduo::application::resolveEditingSkillJson(
            arguments.value("skillId", std::string{}),
            arguments.value("targetDurationSec", 0.0),
            executableDirectory()));
        return result;
    }

#ifdef MANDUO_HAS_MEDIA
    Json apply_suggest_reframe() {
        Json result;
        std::filesystem::path p;
        if (arguments.contains("path") && arguments["path"].is_string()) {
            p = manduo::pathFromUtf8(arguments["path"].get<std::string>());
            if (!isPathWithinAllowedDirs(p, state.allowedDirs)) {
                result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "path is outside authorized directories"}});
            }
        } else if (arguments.contains("assetVersionId") && arguments["assetVersionId"].is_string()) {
            auto& store = requireSession(state)->store();
            const auto rec = store.getAsset(arguments["assetVersionId"].get<std::string>());
            if (rec) p = resolveAssetPath(store, *rec);
        }
        if (result.is_null()) {
            if (p.empty() || !std::filesystem::is_regular_file(p)) {
                result = okCall({{"ok", false}, {"code", "media_missing"}, {"message", "valid path or assetVersionId required"}});
            } else {
                manduo::media::Engine eng;
                const auto info = manduo::media::probeLocal(p);
                const int64_t f = std::clamp<int64_t>(arguments.value("frame", int64_t{info.frames / 2}), 0, std::max<int64_t>(0, info.frames - 1));
                int w = 0, h = 0;
                std::vector<uint8_t> rgb;
                if (!eng.ok() || !eng.getMediaFrameRgb(p, f, w, h, rgb, 320, 320, info.fps, true)) {
                    result = okCall({{"ok", false}, {"code", "decode_failed"}, {"message", "cannot decode frame for reframe suggestion"}});
                } else {
                    const double cx = manduo::media::estimateHorizontalSaliencyCenter(rgb, w, h);
                    const int targetW = std::max(1, arguments.value("targetWidth", 1080));
                    const int targetH = std::max(1, arguments.value("targetHeight", 1920));
                    double recScale = 1.0, recX = 0.0, recY = 0.0;
                    if (info.width > 0 && info.height > 0) {
                        const double seqAsp = double(targetW) / double(targetH);
                        const double srcAsp = double(info.width) / double(info.height);
                        if (srcAsp > seqAsp * 1.02) {
                            recScale = srcAsp / seqAsp;
                            const double maxShift = (recScale - 1.0) * double(targetW) * 0.5;
                            recX = std::clamp((0.5 - cx) * recScale * double(targetW), -maxShift, maxShift);
                        } else if (seqAsp > srcAsp * 1.02) {
                            recScale = seqAsp / srcAsp;
                        }
                    }
                    result = okCall({{"ok", true}, {"frame", f}, {"sourceWidth", info.width}, {"sourceHeight", info.height},
                                     {"targetWidth", targetW}, {"targetHeight", targetH},
                                     {"centerXNormalized", std::round(cx * 1000.0) / 1000.0},
                                     {"recommendedTransform", {
                                         {"scale", std::round(recScale * 10000.0) / 10000.0},
                                         {"rotationDeg", 0.0},
                                         {"x", std::round(recX * 100.0) / 100.0},
                                         {"y", std::round(recY * 100.0) / 100.0},
                                         {"fill", false}
                                     }},
                                     {"method", "edge_gradient_saliency"}});
                }
            }
        }
        return result;
    }
#endif

    Json apply_open_in_editor() {
        Json result;
        std::string projPath = arguments.value("projectPath", std::string{});
        if (projPath.empty() && state.session) projPath = manduo::pathToUtf8(state.session->store().root());
        const bool launchIfClosed = arguments.value("launchIfClosed", true);
        if (projPath.empty()) {
            result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "projectPath is required when no project is open"}});
        } else {
#ifdef MANDUO_CAPTIONS
            const auto dir = QFileInfo(QString::fromStdString(projPath)).canonicalFilePath();
            const auto sequence = arguments.value("sequenceId", std::string{});
            const auto handoff = [&](const QString& id, bool launched) {
                const auto reply = manduo::workspace::call(id, {{"action", "openProject"},
                    {"path", dir.toStdString()}, {"sequenceId", sequence}}, 15000);
                if (!reply.value("ok", false)) return okCall(reply);
                return okCall({{"ok", true}, {"launched", launched}, {"workspaceId", id.toStdString()},
                    {"projectPath", reply.at("path")}, {"sequenceId", reply.at("sequenceId")},
                    {"revision", reply.at("revision")}, {"pid", reply.at("pid")}});
            };
            if (dir.isEmpty() || !QFileInfo(QDir(dir).filePath("project.manduo")).isFile()) {
                result = okCall({{"ok", false}, {"code", "project_not_found"}});
            } else {
                // Prefer the same project. Never replace an unrelated open workspace.
                QString selected, empty;
                const auto rows = manduo::workspace::list().at("workspaces");
                for (const auto& row : rows) {
                    const auto id = QString::fromStdString(row.at("workspaceId").get<std::string>());
                    const auto path = QString::fromStdString(row.at("path").get<std::string>());
                    if (path.isEmpty() && !row.value("busy", false) && !row.value("preparing", false))
                        empty = id;
                    else if (!path.isEmpty() && QFileInfo(path) == QFileInfo(dir)) {
                        selected = id;
                        break;
                    }
                }
                if (selected.isEmpty()) selected = empty;
                if (!selected.isEmpty()) {
                    result = handoff(selected, false);
                } else if (!launchIfClosed) {
                    result = okCall({{"ok", false}, {"code", "no_running_workspace"}});
                } else {
                    const auto exe = executableDirectory() / "manduo-app.exe";
                    QProcess editor;
                    editor.setProgram(QString::fromStdWString(exe.wstring()));
                    editor.setWorkingDirectory(QString::fromStdWString(executableDirectory().wstring()));
                    editor.setArguments({"--open", dir});
                    auto env = QProcessEnvironment::systemEnvironment();
                    // The MCP's headless platform must not leak into the interactive editor.
                    if (env.value("QT_QPA_PLATFORM") == "offscreen" || env.value("QT_QPA_PLATFORM") == "minimal")
                        env.remove("QT_QPA_PLATFORM");
                    editor.setProcessEnvironment(env);
                    editor.setStandardOutputFile(QProcess::nullDevice());
                    editor.setStandardErrorFile(QProcess::nullDevice());
                    editor.setStandardInputFile(QProcess::nullDevice());
                    qint64 pid = 0;
                    if (!std::filesystem::is_regular_file(exe)) {
                        result = okCall({{"ok", false}, {"code", "editor_binary_missing"}});
                    } else if (!editor.startDetached(&pid)) {
                        result = okCall({{"ok", false}, {"code", "launch_failed"}});
                    } else {
                        QDeadlineTimer limit(15000);
                        while (!limit.hasExpired() && selected.isEmpty()) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                            const auto live = manduo::workspace::list().at("workspaces");
                            for (const auto& row : live) {
                                if (row.value("pid", qint64{}) == pid &&
                                    QFileInfo(QString::fromStdString(row.at("path").get<std::string>())) == QFileInfo(dir)) {
                                    selected = QString::fromStdString(row.at("workspaceId").get<std::string>());
                                    break;
                                }
                            }
                        }
                        result = selected.isEmpty()
                            ? okCall({{"ok", false}, {"code", "editor_not_ready"}, {"pid", pid}})
                            : handoff(selected, true);
                    }
                }
            }
#else
            result = okCall({{"ok", false}, {"code", "editor_unavailable"}, {"message", "Desktop handoff requires Qt build"}});
#endif
        }
        return result;
    }

    Json apply_job_status() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto jobId = arguments.at("jobId").get<std::string>();
        auto ait = state.asyncExports.find(jobKey(store,jobId));
        if (ait != state.asyncExports.end() && ait->second) {
            auto& task = ait->second;
            if(task->done.load() && task->worker.joinable()) task->worker.join();
            std::string liveState;
            Json liveOutcome;
            {
                std::lock_guard<std::mutex> lk(task->mu);
                liveState = task->state;
                liveOutcome = task->outcome;
            }
            Json out = {
                {"ok", true},
                {"jobId", task->jobId},
                {"kind", "export"},
                {"status", liveState},
                {"async", true},
                {"frozenRevision", task->frozenRevision},
                {"currentFrame", task->currentFrame.load()},
                {"totalFrames", task->totalFrames.load()},
                {"progress", task->done.load() && liveState == "completed" ? 100.0 : task->progressPct.load()},
                {"done", task->done.load()},
                {"outputPath", task->outputPath}
            };
            if (task->done.load()) out["result"] = liveOutcome;
            result = okCall(out);
        } else {
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(store.raw(),
                    "SELECT job_id,kind,status,frozen_revision,request,result,created_at,updated_at FROM job WHERE job_id=?",
                    -1, &stmt, nullptr) == SQLITE_OK) {
                sqlite3_bind_text(stmt, 1, jobId.c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(stmt) == SQLITE_ROW) {
                    auto col = [&](int c) {
                        const auto* t = sqlite3_column_text(stmt, c);
                        return t ? std::string(reinterpret_cast<const char*>(t)) : std::string{};
                    };
                    Json out = {
                        {"ok", true},
                        {"jobId", col(0)}, {"kind", col(1)}, {"status", col(2)},
                        {"frozenRevision", sqlite3_column_int64(stmt, 3)},
                        {"request", Json::parse(col(4), nullptr, false)},
                        {"result", Json::parse(col(5), nullptr, false)},
                        {"createdAt", col(6)}, {"updatedAt", col(7)}
                    };
                    if (out.at("kind")=="shot_analysis") {
                        sqlite3_finalize(stmt);
                        stmt=nullptr;
#ifdef MANDUO_CAPTIONS
                        result=okCall(shotJobStatus(store,jobId,out.at("result"),readOnly));
#else
                        result=okCall(out.at("result"));
#endif
                    } else result = okCall(out);
                } else {
                    result = okCall(withNext({{"ok", false}, {"code", "job_not_found"}, {"message", "jobId not found"}}));
                }
                sqlite3_finalize(stmt);
            }
        }
        return result;
    }

    Json apply_job_list() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto kind = arguments.value("kind", "");
        const int limit = std::clamp(arguments.value("limit", 50), 1, 200);
        sqlite3_stmt* stmt = nullptr;
        const char* sql = kind.empty()
            ? "SELECT job_id,kind,status,frozen_revision,created_at,updated_at FROM job ORDER BY updated_at DESC LIMIT ?"
            : "SELECT job_id,kind,status,frozen_revision,created_at,updated_at FROM job WHERE kind=? ORDER BY updated_at DESC LIMIT ?";
        Json jobs = Json::array();
        if (sqlite3_prepare_v2(store.raw(), sql, -1, &stmt, nullptr) == SQLITE_OK) {
            if (kind.empty()) {
                sqlite3_bind_int(stmt, 1, limit);
            } else {
                sqlite3_bind_text(stmt, 1, kind.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_int(stmt, 2, limit);
            }
            while (sqlite3_step(stmt) == SQLITE_ROW) {
                auto col = [&](int c) {
                    const auto* t = sqlite3_column_text(stmt, c);
                    return t ? std::string(reinterpret_cast<const char*>(t)) : std::string{};
                };
                jobs.push_back({{"jobId", col(0)}, {"kind", col(1)}, {"status", col(2)},
                                {"frozenRevision", sqlite3_column_int64(stmt, 3)},
                                {"createdAt", col(4)}, {"updatedAt", col(5)}});
            }
            sqlite3_finalize(stmt);
        }
        result = okCall({{"ok", true}, {"jobs", jobs}});
        return result;
    }

    Json apply_patch_captions() {
        Json result;
        auto sess = requireSession(state);
        auto& store = sess->store();
        const auto seqId = targetId();
        const auto expRev = arguments.at("expectedRevision").get<int64_t>();
        const auto reqId = arguments.at("requestId").get<std::string>();
        auto seq = store.loadSequence(seqId);
        if (seq.revision != expRev) {
            result = okCall({{"ok", false}, {"conflictCode", "revision_conflict"},
                             {"error", {{"code", "revision_conflict"}, {"expected", expRev}, {"actual", seq.revision}}}});
        } else {
            auto cues = seq.captions;
            const auto& patches = arguments.at("patches");
            if (!patches.is_array() || patches.empty()) throw std::invalid_argument("caption patches required");
            int updated = 0, inserted = 0, deleted = 0;
            std::vector<size_t> toDelete;
            for (const auto& patch : patches) {
                const auto action = patch.value("action", "update");
                if (action == "insert") {
                    if (!patch.contains("begin") || !patch.contains("end") || !patch.contains("text"))
                        throw std::invalid_argument("insert needs begin, end and text");
                    cues.push_back(patch.get<manduo::Cue>());
                    inserted++;
                    continue;
                }
                auto idx=patch.value("index", -1);
                if (patch.contains("id")) {
                    const auto cueId=patch.at("id").get<std::string>();
                    auto it=std::find_if(cues.begin(),cues.end(),[&](const auto& c){return c.id==cueId;});
                    if (cueId.empty() || it==cues.end() || (patch.contains("index") && idx!=it-cues.begin()))
                        throw std::invalid_argument("caption id not found or stale index");
                    idx=int(it-cues.begin());
                }
                if (idx<0 || size_t(idx)>=cues.size()) throw std::invalid_argument("caption index not found");
                if (action=="delete") {toDelete.push_back(size_t(idx));continue;}
                if (action!="update") throw std::invalid_argument("unknown caption edit");
                Json changed=cues[idx];
                changed.update(patch);
                cues[idx]=changed.get<manduo::Cue>();
                updated++;
            }
            std::sort(toDelete.rbegin(), toDelete.rend());
            toDelete.erase(std::unique(toDelete.begin(), toDelete.end()), toDelete.end());
            for (auto idx : toDelete) { cues.erase(cues.begin() + idx); deleted++; }
            Json cuesJson = cues;
            Json batchJson = {
                {"requestId", reqId},
                {"projectId", store.projectId()},
                {"sequenceId", seqId},
                {"expectedRevision", expRev},
                {"summary", "patch captions"},
                {"operations", Json::array({{{"op", "setCaptions"}, {"cues", cuesJson}}})}
            };
            auto batch = manduo::batchFromJson(batchJson);
            auto cr = store.commit(batch);
            if (cr.ok) {
                result = okCall({{"ok", true}, {"revision", cr.newRevision}, {"receiptId", cr.receiptId},
                                 {"undoToken", cr.undoToken}, {"updated", updated}, {"inserted", inserted},
                                 {"deleted", deleted}, {"captionCount", cues.size()}});
            } else {
                result = okCall({{"ok", false}, {"conflictCode", cr.conflictCode},
                                 {"error", {{"code", cr.error ? cr.error->code : "commit_failed"},
                                            {"message", cr.error ? cr.error->message : "commit failed"}}}});
            }
        }
        return result;
    }

    Json apply_plan_decisions() {
        Json result;
        auto sess = requireSession(state);
        auto& store = sess->store();
        const auto seqId = targetId();
        auto seq = store.loadSequence(seqId);
        const auto trackId = arguments.value("trackId", "V1");
        const auto reqId = arguments.at("requestId").get<std::string>();
        const auto expRev = arguments.value("expectedRevision", seq.revision);
        std::vector<std::pair<int64_t, int64_t>> forb;
        if (arguments.contains("forbiddenRanges") && arguments["forbiddenRanges"].is_array()) {
            for (const auto& fr : arguments["forbiddenRanges"]) {
                if (fr.is_object()) forb.push_back({fr.value("begin", int64_t{0}), fr.value("end", int64_t{0})});
            }
        }
        const bool strict = arguments.value("strict", false);
        manduo::application::PlanDecisionsContext planCtx;
        planCtx.sequenceWidth = seq.width > 0 ? seq.width : 1920;
        planCtx.sequenceHeight = seq.height > 0 ? seq.height : 1080;
        planCtx.packageDir = executableDirectory();
#ifdef MANDUO_HAS_MEDIA
        const auto& decDoc = arguments.at("decisionsDoc");
        if (decDoc.is_object() && decDoc.contains("decisions") && decDoc["decisions"].is_array()) {
            for (const auto& di : decDoc["decisions"]) {
                if (!di.is_object()) continue;
                const std::string aid = di.value("assetVersionId", std::string{});
                if (aid.empty() || planCtx.assets.count(aid)) continue;
                const auto rec = store.getAsset(aid);
                if (!rec) continue;
                const auto fp = resolveAssetPath(store, *rec);
                manduo::application::PlanAssetMeta meta;
                meta.filePath = fp;
                if (rec->width) meta.width = *rec->width;
                if (rec->height) meta.height = *rec->height;
                std::error_code ec;
                if (std::filesystem::is_regular_file(fp, ec)) {
                    const auto info = manduo::media::probeLocal(fp, seq.frameRate);
                    if (info.width > 0) meta.width = info.width;
                    if (info.height > 0) meta.height = info.height;
                    if (info.fps.num > 0 && info.fps.den > 0) meta.fps = info.fps.toDouble();
                    meta.logSuspected = info.logSuspected;
                    meta.recommendedLut = info.recommendedLut;
                }
                planCtx.assets.emplace(aid, std::move(meta));
            }
        }
        planCtx.saliencyCenterFn = [](const manduo::application::PlanAssetMeta& m, int64_t inPts, manduo::Rational tb) -> double {
            if (m.filePath.empty() || !std::filesystem::is_regular_file(m.filePath)) return 0.5;
            manduo::media::Engine eng;
            if (!eng.ok()) return 0.5;
            const auto info = manduo::media::probeLocal(m.filePath);
            const double fps = (info.fps.num > 0 && info.fps.den > 0) ? info.fps.toDouble() : 25.0;
            const double tSec = (tb.num > 0 && tb.den > 0) ? (double(inPts) * double(tb.num) / double(tb.den)) : 0.0;
            const int64_t f = std::clamp<int64_t>(int64_t(std::llround(tSec * fps)), 0, std::max<int64_t>(0, info.frames - 1));
            int w = 0, h = 0;
            std::vector<uint8_t> rgb;
            if (!eng.getMediaFrameRgb(m.filePath, f, w, h, rgb, 320, 320, info.fps, true)) return 0.5;
            return manduo::media::estimateHorizontalSaliencyCenter(rgb, w, h);
        };
#endif
        auto planned = manduo::application::RoughCutPlanner::planDecisions(
            arguments.at("decisionsDoc"), store.projectId(), seqId, expRev, reqId, trackId, seq.frameRate, forb, strict, &planCtx);
        if (planned.value("ok", false)) {
            const std::string instanceKey = manduo::pathToUtf8(store.root()) + "|" + sess->projectId();
            const std::string planRef = "pln_" + manduo::project::sha256Bytes(instanceKey + "|" + reqId + "|" + planned["batch"].dump()).substr(0, 16);
            state.plans[planRef] = {instanceKey, seqId, expRev, planned["batch"]};
            planned["planRef"] = planRef;
        }
        if (planned.value("ok", false) && planned.contains("decisionBindings") && !planned["decisionBindings"].empty()) {
            manduo::project::AnalysisRecord trace;
            trace.analysisId = "decision-trace-" + reqId;
            trace.assetVersionId = planned["decisionBindings"][0].value("assetVersionId", "");
            trace.kind = "decision_trace";
            trace.algorithmVersion = "decisions-v1";
            trace.confidence = 1.0;
            trace.payload = Json{{"requestId", reqId}, {"sequenceId", seqId},
                                 {"decisionBindings", planned.value("decisionBindings", Json::array())},
                                 {"skipped", planned.value("skipped", Json::array())}}.dump();
            store.upsertAnalysis(trace);
            planned["traceAnalysisId"] = trace.analysisId;
        }
        result = okCall(planned);
        return result;
    }

    Json apply_receipt_detail() {
        Json result;
        auto sess = requireSession(state);
        const std::string instanceKey = manduo::pathToUtf8(sess->store().root()) + "|" + sess->projectId();
        const std::string ref = arguments.value("receiptRef", std::string{});
        const std::string section = arguments.value("section", std::string{});
        const size_t offset = static_cast<size_t>(std::max<int64_t>(0, arguments.value("offset", int64_t{0})));
        const size_t limit = static_cast<size_t>(std::max<int64_t>(1, arguments.value("limit", int64_t{50})));
        auto rit = state.receipts.find(ref);
        if (rit == state.receipts.end() || rit->second.instanceKey != instanceKey || rit->second.revision!=sess->store().currentRevision()) {
            result = okCall({{"ok", false}, {"code", "receipt_ref_invalid_or_expired"},
                             {"message", "receiptRef not found for current project instance"}});
        } else {
            if(section=="full") result=okCall(rit->second.full);
            else result = okCall(manduo::application::paginateReceiptSection(rit->second.full, section, offset, std::min<size_t>(200,limit)));
        }
        return result;
    }

    Json apply_job_cancel() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto jid = arguments.at("jobId").get<std::string>();
        auto ait = state.asyncExports.find(jobKey(store,jid));
#ifdef MANDUO_CAPTIONS
        auto shot=state.asyncShots.find(jobKey(store,jid));
        if (shot!=state.asyncShots.end() && !shot->second->finished.load()) {
            shot->second->stop.store(true);
            result=okCall({{"ok",true},{"jobId",jid},{"status","cancelling"},{"cancelRequested",true}});
        } else
#endif
        if (ait != state.asyncExports.end() && ait->second) {
            auto& task = ait->second;
            if (task->done.load()) {
                std::string st;
                { std::lock_guard<std::mutex> lk(task->mu); st = task->state; }
                if (st == "completed" || st == "failed") {
                    result = okCall({{"ok", false}, {"jobId", jid}, {"status", st}, {"reason", "job already terminal"}});
                } else {
                    result = okCall({{"ok", true}, {"jobId", jid}, {"status", st}});
                }
            } else {
                task->cancelFlag.store(true);
                // Wait briefly for quick cancellation so callers see terminal state when possible.
                for (int w = 0; w < 25 && !task->done.load(); ++w) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
                std::string st = "cancelling";
                if (task->done.load()) {
                    if (task->worker.joinable()) task->worker.join();
                    std::lock_guard<std::mutex> lk(task->mu);
                    st = task->state;
                }
                result = okCall({{"ok", true}, {"jobId", jid}, {"status", st}, {"cancelRequested", true}});
            }
        } else {
        sqlite3_stmt* stmt = nullptr;
        std::string curStatus;
        if (sqlite3_prepare_v2(store.raw(), "SELECT status FROM job WHERE job_id=?", -1, &stmt, nullptr) == SQLITE_OK) {
            sqlite3_bind_text(stmt, 1, jid.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(stmt) == SQLITE_ROW) {
                const auto* t = sqlite3_column_text(stmt, 0);
                curStatus = t ? reinterpret_cast<const char*>(t) : "";
            }
            sqlite3_finalize(stmt);
        }
        if (curStatus.empty()) {
            result = okCall({{"ok", false}, {"error", {{"code", "not_found"}, {"message", "job not found: " + jid}}}});
        } else {
            result=okCall({{"ok",false},{"jobId",jid},{"status",curStatus},
                {"code",curStatus=="running"?"job_owned_elsewhere":"job_terminal"}});
        }
        }
        return result;
    }

#ifdef MANDUO_HAS_MEDIA
    Json apply_export_job() {
        Json result;
        auto sess = requireSession(state);
        auto& store = sess->store();
        manduo::application::ExportJobRequest req;
        req.jobId = arguments.value("jobId", "");
        req.projectDir = store.root();
        req.sequenceId = targetId();
        req.outputPath = manduo::pathFromUtf8(arguments.at("outputPath").get<std::string>());
        req.rangeStart = arguments.value("rangeStart", int64_t{0});
        req.rangeEnd = arguments.value("rangeEnd", int64_t{0});
        req.sampleRate = arguments.value("sampleRate", 0);
        req.channels = arguments.value("channels", 0);
        req.width=arguments.value("width",0);
        req.height=arguments.value("height",0);
        req.fps=arguments.value("fps",0);
        req.fpsDen=arguments.value("fpsDen",1);
        req.codec=arguments.value("codec","h264");
        req.kbps = arguments.value("kbps", 0);
        req.captions = arguments.value("captions", true);
        req.overwrite = arguments.value("overwrite", false);
        req.hwAccel = arguments.value("hwAccel", std::string{"auto"});
        const bool isAsync = arguments.value("async", false);
        if(state.cancelled.load()) return {{"ok",false},{"code","cancelled"}};
        if(!req.jobId.empty()) {
            auto existing=manduo::project::prepare(store.raw(),"SELECT status FROM job WHERE job_id=?");
            manduo::project::bindText(existing.get(),1,req.jobId);
            if(sqlite3_step(existing.get())==SQLITE_ROW)
                return {{"ok",false},{"code","job_id_in_use"},
                    {"jobId",req.jobId},{"status",manduo::project::columnText(existing.get(),0)}};
        }
        auto snap = manduo::application::freezeExportSnapshot(store, req);
        ensureGuiForCaptions(snap.sequence);
        auto owner=isAsync ? std::make_shared<manduo::project::ProjectStore>(
            manduo::project::ProjectStore::open(store.root())) : nullptr;
        recordJob(store, "export", "running", snap.revision,
                  {{"outputPath", arguments.at("outputPath")}, {"rangeStart", snap.startFrame}, {"rangeEnd", snap.endFrame}, {"hwAccel", req.hwAccel}, {"async", isAsync}},
                  Json::object(), snap.jobId);
        auto& cancelFlag=state.cancelled;
        if (const char* fault = std::getenv("MANDUO_TEST_EXPORT_FAULT"); fault && !isAsync) {
            const std::string f(fault);
            if (f == "cancel_before_render") {
                req.beforeRenderHook = [&]() { cancelFlag.store(true); };
            } else if (f == "cancel_before_promote") {
                req.beforePromoteHook = [&]() { cancelFlag.store(true); };
            } else if (f == "crash_before_promote") {
                req.beforePromoteHook = [&]() {
#ifdef _WIN32
                    ::_exit(98);
#else
                    _exit(98);
#endif
                };
            } else if (f == "target_appear_after_enqueue") {
                req.beforePromoteHook = [&]() {
                    std::ofstream ofs(snap.finalPath, std::ios::binary);
                    ofs << "existing-deliverable-appeared-after-enqueue";
                };
            } else if (f == "swap_source_after_freeze") {
                req.beforeRenderHook = [&]() {
                    for (const auto& [id, inp] : snap.mediaInputs) {
                        if (!inp.path.empty() && std::filesystem::exists(inp.path)) {
                            std::ofstream ofs(inp.path, std::ios::binary | std::ios::app);
                            ofs << "mutated-after-freeze";
                            break;
                        }
                    }
                };
            } else if (f == "disk_full") {
                req.beforeRenderHook = [&]() {
                    std::error_code ec;
                    std::filesystem::create_directories(snap.tempPath, ec);
                };
            }
        }
        if (isAsync) {
            auto task = std::make_shared<AsyncExportTask>();
            task->jobId = snap.jobId;
            task->outputPath = arguments.at("outputPath").get<std::string>();
            task->frozenRevision = snap.revision;
            task->startFrame = snap.startFrame;
            task->endFrame = snap.endFrame;
            task->totalFrames.store(std::max<int64_t>(0, snap.endFrame - snap.startFrame));
            state.asyncExports[jobKey(store,snap.jobId)] = task;
            auto snapCopy = std::move(snap);
            auto reqCopy = req;
            reqCopy.progressCallback = [task](int64_t cur, int64_t tot, double pct) {
                task->currentFrame.store(cur);
                task->totalFrames.store(tot);
                task->progressPct.store(pct);
            };
            task->worker = std::thread([task, owner, snapCopy = std::move(snapCopy), reqCopy = std::move(reqCopy)]() mutable {
                std::string status="failed";
                Json body;
                try {
                    auto outcome=manduo::application::runFrozenExportJob(snapCopy,reqCopy,&task->cancelFlag);
                    body=manduo::application::toJson(outcome);
                    status=outcome.state;
                } catch(const std::exception& e) {
                    body={{"ok",false},{"code","export_failed"},{"message",e.what()}};
                }
                try {
                    recordJob(*owner,"export",status,task->frozenRevision,Json::object(),body,task->jobId);
                } catch(const std::exception& e) {
                    status="failed";
                    body={{"ok",false},{"code","job_persistence_failed"},{"message",e.what()}};
                }
                owner.reset();
                {
                    std::lock_guard<std::mutex> lk(task->mu);
                    task->state=status;
                    task->outcome=std::move(body);
                }
                if(status=="completed") {
                    task->currentFrame.store(task->totalFrames.load());
                    task->progressPct.store(100.0);
                }
                task->done.store(true);
            });
            result = okCall({{"ok", true},
                             {"async", true},
                             {"jobId", task->jobId},
                             {"state", "running"},
                             {"frozenRevision", task->frozenRevision},
                             {"startFrame", task->startFrame},
                             {"endFrame", task->endFrame},
                             {"totalFrames", task->totalFrames.load()},
                             {"hwAccelRequested", req.hwAccel},
                             {"outputPath", task->outputPath}});
        } else {
            manduo::application::ExportJobOutcome outcome;
            try {
                auto render = [&]{return manduo::application::runFrozenExportJob(snap, req, &cancelFlag);};
                if (state.exportStatusPump) {
                    // Only the frozen renderer leaves the owner thread. Never re-enter
                    // project mutations or switch the current session during this wait.
                    auto pending = std::async(std::launch::async, render);
                    while (pending.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready)
                        state.exportStatusPump();
                    outcome = pending.get();
                } else outcome=render();
            } catch(const std::exception& e) {
                outcome.jobId=snap.jobId;
                outcome.state="failed";
                outcome.frozenRevision=snap.revision;
                outcome.errorCode="export_failed";
                outcome.errorMessage=e.what();
            }
            const auto jOut = manduo::application::toJson(outcome);
            recordJob(store, "export", outcome.state, snap.revision,
                      {{"outputPath", arguments.at("outputPath")}, {"rangeStart", snap.startFrame}, {"rangeEnd", snap.endFrame}, {"hwAccel", req.hwAccel}},
                      jOut, snap.jobId);
            if (std::getenv("MANDUO_TEST_EXPORT_FAULT")) cancelFlag.store(false);
            result = okCall(jOut);
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_verify_delivery() {
        Json result;
        if (!arguments.contains("filePath") || !arguments["filePath"].is_string() ||
            arguments["filePath"].get<std::string>().empty()) {
            result = okCall(withNext({{"ok", false}, {"code", "invalid_arguments"},
                                      {"message", "missing or invalid required field: filePath"},
                                      {"nextAction", "Pass filePath pointing to the delivered MP4 or MOV file."}}));
        } else {
        auto sess = requireSession(state);
        auto& store = sess->store();
        manduo::application::DeliveryExpectation exp;
        exp.expectedWidth = arguments.value("expectedWidth", 0);
        exp.expectedHeight = arguments.value("expectedHeight", 0);
        exp.expectedFrames = arguments.value("expectedFrames", int64_t{0});
        exp.expectAudio = arguments.value("expectAudio", true);
        exp.expectedSampleRate = arguments.value("expectedSampleRate", 48000);
        const auto fpath = manduo::pathFromUtf8(arguments.at("filePath").get<std::string>());
        const auto seqId = targetId();
        auto seq = store.renderSequence(seqId);
        exp.requireFps=arguments.contains("expectedFps");
        exp.expectedFps = exp.requireFps?
            manduo::Rational::reduced(arguments.value("expectedFps",0),arguments.value("expectedFpsDen",1)):seq.frameRate;
        exp.expectedChannels=arguments.value("expectedChannels",0);
        exp.videoCodec=arguments.value("videoCodec","");
        exp.audioCodec=arguments.value("audioCodec","");
        auto check = manduo::application::verifyDeliveredFile(fpath, exp);
        manduo::project::SearchQuery aq; aq.limit = 100000;
        std::vector<manduo::project::AssetVersionRecord> assets;
        for (const auto& item : store.binPage(aq, Json::object())) assets.push_back(item.asset);
        auto manifest = manduo::application::buildDeliveryManifest(store.root(), seq, assets, check);
        auto j = manduo::application::toJson(check);
        j["manifest"] = manifest;
        result = okCall(j);
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_quality_check() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto seqId = targetId();
        auto seq = store.renderSequence(seqId);
        manduo::project::SearchQuery aq; aq.limit = 100000;
        std::vector<manduo::project::AssetVersionRecord> assets;
        for (const auto& item : store.binPage(aq, Json::object())) assets.push_back(item.asset);
        manduo::media::QualityCheckOptions opts;
        opts.projectDir = store.root();
        opts.rangeStart = arguments.value("rangeStart", int64_t{0});
        opts.rangeEnd = arguments.value("rangeEnd", int64_t{0});
        opts.sampleStepFrames = std::max(1, arguments.value("sampleStepFrames", 4));
        const auto rpath = arguments.value("renderedMediaPath", "");
        if (!rpath.empty()) opts.renderedMediaPath = manduo::pathFromUtf8(rpath);
        if (arguments.contains("intentionalIds") && arguments["intentionalIds"].is_array()) {
            for (const auto& item : arguments["intentionalIds"]) {
                if (item.is_string()) opts.intentionalIds.insert(item.get<std::string>());
            }
        }
        if (arguments.contains("intentionalStills") && arguments["intentionalStills"].is_array()) {
            for (const auto& item : arguments["intentionalStills"]) {
                if (!item.is_object()) continue;
                manduo::media::QualityCheckOptions::IntentionalStillRange sr;
                sr.begin = item.value("begin", item.value("startFrame", int64_t{0}));
                sr.end = item.value("end", item.value("endFrame", int64_t{0}));
                sr.reason = item.value("reason", "");
                if (sr.end > sr.begin) opts.intentionalStills.push_back(std::move(sr));
            }
        }
        auto report = manduo::media::runQualityCheck(seq, assets, opts);
        result = okCall(manduo::media::toJson(report));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_read_source_frames() {
        Json result;
        const std::string reqFmt = arguments.value("format", std::string{"jpeg"});
        const bool labelTiles = arguments.value("labelTiles", arguments.value("view", std::string{"frames"}) == "board");
        const bool returnInline = arguments.value("returnInline", false);
        std::string previewLut = arguments.value("previewLut", std::string{"none"});
        if (!arguments.contains("previewLut") && arguments.contains("skillId") && arguments["skillId"].is_string()) {
            const auto sk = manduo::application::resolveEditingSkillJson(arguments["skillId"].get<std::string>(), 0.0, executableDirectory());
            if (sk.value("ok", false) && sk.contains("profile") && sk["profile"].contains("camera")) {
                const std::string l = sk["profile"]["camera"].value("logPreviewLut", std::string{"none"});
                if (l != "suggest_only") previewLut = l;
            }
        }
        auto attachInlineImage = [&](Json& callResp, const std::filesystem::path& imgPath, const std::string& mime) {
            if (!returnInline || imgPath.empty() || !std::filesystem::is_regular_file(imgPath)) return;
            std::ifstream in(imgPath, std::ios::binary);
            if (!in) return;
            std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (bytes.empty() || bytes.size() > 4 * 1024 * 1024) return;
            attachments.push_back({{"type", "image"}, {"mimeType", mime}, {"data", base64Encode(bytes)}});
        };
        if (arguments.value("view", std::string{"frames"}) == "board" &&
            arguments.contains("paths") && arguments["paths"].is_array()) {
            const std::string normFmt = manduo::media::normalizeImageFormat(reqFmt);
            if (normFmt.empty()) {
                result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "use format 'jpeg' or 'png'"}});
            } else if (!manduo::media::isNoopLutPreset(previewLut) &&
                       !manduo::media::isAutoLutPreset(previewLut) &&
                       !manduo::media::findBuiltinLut(previewLut)) {
                result = okCall({{"ok", false}, {"code", "invalid_arguments"}, {"message", "unknown previewLut preset: " + previewLut}});
            } else {
                const int maxDim = std::clamp(arguments.value("maxDimension", 480), 64, 1920);
                const int perClip = std::clamp(arguments.value("samplesPerClip", 1), 1, 6);
                const int maxTiles = std::clamp(arguments.value("maxTiles", 16), 1, 32);
                const std::string samplingStrategy = arguments.value("samplingStrategy", std::string{"stratified_chronological"});
                static const std::unordered_set<std::string> strategies{"stratified_chronological","sequential","uniform","timeline_spread","speech_anchor","motion_sharpness","audio_peak"};
                if (!strategies.count(samplingStrategy)) return okCall({{"ok",false},{"code","invalid_arguments"},{"message","Unknown samplingStrategy"}});
                // Collect valid authorized paths first so we can sample evenly across the full list.
                std::vector<std::filesystem::path> rawPaths;
                bool denied = false;
                for (const auto& pv : arguments["paths"]) {
                    if (!pv.is_string()) continue;
                    const auto fp = manduo::pathFromUtf8(pv.get<std::string>());
                    if (!isPathWithinAllowedDirs(fp, state.allowedDirs)) { denied = true; break; }
                    if (std::filesystem::is_regular_file(fp)) rawPaths.push_back(fp);
                }
                if (!denied && samplingStrategy != "uniform" && samplingStrategy != "sequential") {
                    std::sort(rawPaths.begin(), rawPaths.end());
                }
                const size_t clipBudget = static_cast<size_t>(std::max(1, (maxTiles + perClip - 1) / perClip));
                std::vector<std::filesystem::path> pickedPaths;
                if (rawPaths.size() <= clipBudget || samplingStrategy == "sequential") {
                    pickedPaths.assign(rawPaths.begin(), rawPaths.begin() + std::min(rawPaths.size(), clipBudget));
                } else {
                    // Stratified chronological selection across early/mid/late buckets.
                    for (size_t i = 0; i < clipBudget; ++i) {
                        const size_t pick = (i * (rawPaths.size() - 1)) / std::max<size_t>(1, clipBudget - 1);
                        pickedPaths.push_back(rawPaths[pick]);
                    }
                }
                manduo::media::Engine eng;
                std::vector<manduo::media::BoardTile> tiles;
                Json tileMeta = Json::array();
                int idxNum = 0;
                for (const auto& fp : pickedPaths) {
                    if (static_cast<int>(tiles.size()) >= maxTiles) break;
                    const auto info = manduo::media::probeLocal(fp);
                    if (!info.video && !info.still) continue;
                    const double fpsVal = (info.fps.num > 0 && info.fps.den > 0) ? info.fps.toDouble() : 25.0;
                    const int64_t totalF = std::max<int64_t>(1, info.frames);
                    const manduo::media::BuiltinLutSpec* tileLut = nullptr;
                    if (!manduo::media::isNoopLutPreset(previewLut)) {
                        if (manduo::media::isAutoLutPreset(previewLut)) {
                            if (info.logSuspected) {
                                const std::string rec = !info.recommendedLut.empty() ? info.recommendedLut : std::string("auto_rec709");
                                tileLut = manduo::media::findBuiltinLut(rec);
                            }
                        } else {
                            tileLut = manduo::media::findBuiltinLut(previewLut);
                        }
                    }
                    for (int s = 0; s < perClip && static_cast<int>(tiles.size()) < maxTiles; ++s) {
                        const double frac = (perClip == 1) ? 0.35 : (0.15 + 0.70 * s / (perClip - 1));
                        int64_t f = std::clamp<int64_t>(static_cast<int64_t>(totalF * frac), 0, totalF - 1);
                        // Bound work per time stratum. Score low-res frames or local audio only.
                        const bool visual = samplingStrategy == "motion_sharpness";
                        const bool speech = samplingStrategy == "speech_anchor";
                        if ((visual || ((speech || samplingStrategy == "audio_peak") && info.audio)) && totalF > 1) {
                            double best = -1e9;
                            std::vector<uint8_t> prev;
                            for (int k = 0; k < 3; ++k) {
                                const auto candidate = std::min<int64_t>(totalF-1, static_cast<int64_t>(totalF * (s + (k+0.5)/3.0) / perClip));
                                double score = 0;
                                if (visual) {
                                    int tw=0, th=0;
                                    std::vector<uint8_t> pixels;
                                    if (!eng.getMediaFrameRgb(fp,candidate,tw,th,pixels,160,90,info.fps,true) || pixels.empty()) continue;
                                    double edges=0, motion=0;
                                    for (size_t j=3; j<pixels.size(); j+=3) {
                                        if ((j/3)%tw) edges += std::abs(int(pixels[j])-pixels[j-3]);
                                        if (prev.size()==pixels.size()) motion += std::abs(int(pixels[j])-prev[j]);
                                    }
                                    score = (edges + 0.08 * motion) / pixels.size();
                                    prev = std::move(pixels);
                                } else {
                                    double rms=-96, band=0;
                                    if (!manduo::media::probeAudioWindowSpeech(fp,candidate/fpsVal,0.45,rms,band)) continue;
                                    score = rms + (speech ? 36.0 * band : 0.0);
                                }
                                if (score > best) { best=score; f=candidate; }
                            }
                        }
                        int w = 0, h = 0;
                        std::vector<uint8_t> rgb;
                        if (!eng.ok() || !eng.getMediaFrameRgb(fp, f, w, h, rgb, maxDim, maxDim, info.fps, true, tileLut != nullptr)) continue;
                        if (tileLut) manduo::media::applyCubeLutRgb24(tileLut->parsed, rgb, 1.0);
                        ++idxNum;
                        std::string tag = "#" + (idxNum < 10 ? std::string("0") : std::string("")) + std::to_string(idxNum);
                        const double tSec = static_cast<double>(f) / fpsVal;
                        double localRmsDb = -96.0;
                        double localSpeechRatio = 0.0;
                        bool hasActiveSpeech = false;
                        if (info.audio && info.video) {
                            if (manduo::media::probeAudioWindowSpeech(fp, tSec, 0.4, localRmsDb, localSpeechRatio)) {
                                hasActiveSpeech = (localRmsDb > -38.0 && localSpeechRatio >= 0.35);
                            }
                        }
                        char tb[32]{};
                        std::snprintf(tb, sizeof(tb), " %04.1fS", tSec);
                        std::string lbl = tag + tb;
                        const int fpsRound = static_cast<int>(std::llround(fpsVal));
                        if (info.width >= 3840) lbl += " 4K";
                        else if (info.height >= 1080) lbl += " HD";
                        if (fpsRound >= 45) lbl += std::to_string(fpsRound) + "P";
                        if (info.logSuspected) lbl += " LOG";
                        if (hasActiveSpeech) lbl += " SPK";
                        tiles.push_back({w, h, std::move(rgb), lbl});
                        tileMeta.push_back({{"tileId", tag}, {"path", manduo::pathToUtf8(fp)}, {"name", manduo::pathToUtf8(fp.filename())},
                                            {"frame", f}, {"timeSec", std::round(tSec * 100.0) / 100.0},
                                            {"durationSec", std::round((totalF / fpsVal) * 100.0) / 100.0},
                                            {"width", info.width}, {"height", info.height},
                                            {"fps", fpsRound},
                                            {"logSuspected", info.logSuspected},
                                            {"recommendedLut", info.recommendedLut},
                                            {"lutApplied", tileLut ? tileLut->id : std::string{}},
                                            {"hasAudio", info.audio},
                                            {"activeSpeech", hasActiveSpeech},
                                            {"audioRmsDb", std::round(localRmsDb * 10.0) / 10.0}});
                    }
                }
                if (denied) {
                    result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "path is outside authorized directories"}});
                } else if (tiles.empty()) {
                    result = okCall({{"ok", false}, {"code", "no_readable_frames"}, {"message", "could not decode any frames from paths"}});
                } else {
                    std::filesystem::path cacheBase;
                    if (state.session) cacheBase = state.session->store().root() / "cache" / "board";
                    else cacheBase = std::filesystem::temp_directory_path() / "manduo-board";
                    std::error_code ec;
                    std::filesystem::create_directories(cacheBase, ec);
                    const std::string key = manduo::project::sha256Bytes(arguments.dump()).substr(0, 14);
                    const auto outPath = cacheBase / ("board-" + key + manduo::media::imageExtension(normFmt));
                    int sw = 0, sh = 0;
                    const bool wrote = manduo::media::writeContactBoard(outPath, tiles, 4, labelTiles, normFmt, 80, &sw, &sh);
                    const std::string mime = manduo::media::imageMimeType(normFmt);
                    Json out = {{"ok", wrote}, {"kind", "source_frames_board"}, {"format", normFmt},
                                {"previewLut", previewLut}, {"samplingStrategy", samplingStrategy},
                                {"outputPath", manduo::pathToUtf8(outPath)}, {"contactSheetPath", manduo::pathToUtf8(outPath)},
                                {"mimeType", mime}, {"width", sw}, {"height", sh},
                                {"tileCount", tileMeta.size()}, {"tiles", std::move(tileMeta)},
                                {"artifacts", Json::array({{{"path", manduo::pathToUtf8(outPath)}, {"mimeType", mime}, {"width", sw}, {"height", sh}}})}};
                    result = okCall(out);
                    if (wrote) attachInlineImage(result, outPath, mime);
                }
            }
        } else {
        auto& store = requireSession(state)->store();
        if (arguments.contains("items") && arguments["items"].is_array()) {
            const int defaultMaxDim = arguments.value("maxDimension", 640);
            const bool defaultSheet = arguments.value("contactSheet", false);
            manduo::media::Engine sharedEngine;
            manduo::media::Engine* engPtr = sharedEngine.ok() ? &sharedEngine : nullptr;
            Json outItems = Json::array();
            size_t succeeded = 0, failed = 0;
            for (const auto& item : arguments["items"]) {
#ifdef MANDUO_CAPTIONS
                activity.readItem(item,outItems.size(),arguments["items"].size());
#endif
                if (!item.is_object() || !item.contains("assetVersionId") || !item.contains("frames")) {
                    ++failed;
                    outItems.push_back({{"ok", false}, {"code", "invalid_item"}, {"message", "item requires assetVersionId and frames"}});
                    continue;
                }
                const auto assetId = item.at("assetVersionId").get<std::string>();
                const auto rec = store.getAsset(assetId);
                if (!rec) {
                    ++failed;
                    outItems.push_back({{"ok", false}, {"assetVersionId", assetId}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}});
                    continue;
                }
                std::vector<int64_t> frames;
                for (const auto& f : item.at("frames")) frames.push_back(f.get<int64_t>());
                const int maxDim = item.value("maxDimension", defaultMaxDim);
                const bool sheet = item.value("contactSheet", defaultSheet);
                auto itemRes = manduo::media::readSourceFrames(resolveAssetPath(store, *rec),
                                                                 store.root() / "cache" / "review",
                                                                 assetId, frames, maxDim, sheet, engPtr,
                                                                 reqFmt, labelTiles, "", previewLut);
                if (itemRes.value("ok", false)) ++succeeded; else ++failed;
                outItems.push_back(std::move(itemRes));
            }
            Json batchRes = {{"ok", failed == 0},
                             {"kind", "source_frames_batch"},
                             {"format", manduo::media::normalizeImageFormat(reqFmt)},
                             {"totalCount", outItems.size()},
                             {"succeededCount", succeeded},
                             {"failedCount", failed},
                             {"items", std::move(outItems)}};
            if(!readOnly) {
                const auto jid = recordJob(store, "source_frames_batch", failed == 0 ? "succeeded" : "failed",
                                           store.currentRevision(), arguments, batchRes);
                batchRes["jobId"] = jid;
            }
            result = okCall(batchRes);
        } else {
            const auto assetId = arguments.at("assetVersionId").get<std::string>();
            const auto rec = store.getAsset(assetId);
            if (!rec) {
                result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
            } else {
                std::vector<int64_t> frames;
                for (const auto& f : arguments.at("frames")) frames.push_back(f.get<int64_t>());
                const int maxDim = arguments.value("maxDimension", 640);
                const bool sheet = arguments.value("contactSheet", false);
                auto res = manduo::media::readSourceFrames(resolveAssetPath(store, *rec),
                                                             store.root() / "cache" / "review",
                                                             assetId, frames, maxDim, sheet, nullptr,
                                                             reqFmt, labelTiles, "", previewLut);
                if(!readOnly) {
                    const auto jid = recordJob(store, "source_frames", res.value("ok", false) ? "succeeded" : "failed",
                                               store.currentRevision(), arguments, res);
                    res["jobId"] = jid;
                }
                result = okCall(res);
                if (res.value("ok", false) && res.contains("outputPath")) {
                    attachInlineImage(result, manduo::pathFromUtf8(res["outputPath"].get<std::string>()),
                                      manduo::media::imageMimeType(manduo::media::normalizeImageFormat(reqFmt)));
                }
            }
        }
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_read_source_audio() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto assetId = arguments.at("assetVersionId").get<std::string>();
        const auto rec = store.getAsset(assetId);
        if (!rec) {
            result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
        } else {
            const double startSec = arguments.value("startSec", 0.0);
            const double durSec = arguments.value("durationSec", 5.0);
            const int streamIdx = arguments.value("audioStreamIndex", -1);
            const auto channel=arguments.value("channel",std::string{"stereo"});
            const auto key = manduo::project::sha256Bytes(assetId + "|" + std::to_string(startSec) + "|" +
                                                          std::to_string(durSec) + "|" + std::to_string(streamIdx)+"|"+channel).substr(0, 12);
            const auto wavPath = store.root() / "cache" / "review" / ("src-audio-" + key + ".wav");
            auto res = manduo::media::readSourceAudioWav(resolveAssetPath(store, *rec), wavPath,
                                                           assetId, startSec, durSec, streamIdx,channel);
            if(!readOnly) {
                const auto jid = recordJob(store, "source_audio", res.value("ok", false) ? "succeeded" : "failed",
                                           store.currentRevision(), arguments, res);
                res["jobId"] = jid;
            }
            result = okCall(res);
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_analyze_source_audio() {
        Json result;
        const bool includeBeats = arguments.value("includeBeats", false);
        const int topWindows = std::clamp(arguments.value("topWindows", 0), 0, 20);
        const double windowSec = std::clamp(arguments.value("windowSec", 20.0), 5.0, 120.0);
        std::filesystem::path targetFile;
        std::string assetId = arguments.value("assetVersionId", std::string{});
        if (arguments.contains("filePath") && arguments["filePath"].is_string()) {
            targetFile = manduo::pathFromUtf8(arguments["filePath"].get<std::string>());
            if (!isPathWithinAllowedDirs(targetFile, state.allowedDirs)) {
                result = okCall({{"ok", false}, {"code", "directory_not_authorized"}, {"message", "filePath is outside authorized directories"}});
            } else if (assetId.empty()) {
                assetId = manduo::pathToUtf8(targetFile.filename());
            }
        } else {
            auto& store = requireSession(state)->store();
            const auto rec = store.getAsset(assetId);
            if (!rec) {
                result = okCall(withNext({{"ok", false}, {"code", "asset_not_found"}, {"message", "assetVersionId not found"}}));
            } else {
                targetFile = resolveAssetPath(store, *rec);
            }
        }
        if (result.is_null()) {
            const std::string scanMode = arguments.value("scanMode", std::string{"auto"});
            auto res = manduo::media::analyzeSourceAudio(targetFile, assetId,
                                                           arguments.value("startSec", 0.0),
                                                           arguments.value("durationSec", 0.0),
                                                           arguments.value("buckets", includeBeats ? 256 : 64),
                                                           arguments.value("audioStreamIndex", -1),
                                                           arguments.value("channel", std::string{"stereo"}),
                                                           includeBeats,
                                                           scanMode,
                                                           topWindows,
                                                           windowSec);
            if (res.value("ok", false) && topWindows > 0 && !res.contains("topWindows") &&
                res.contains("waveform") && res["waveform"].is_array()) {
                struct WinScore { double start; double dur; double rmsDb; double speechRatio; double score; };
                std::vector<WinScore> wins;
                const auto& wf = res["waveform"];
                const auto& sp = res.value("speechActivityIntervals", Json::array());
                double totalDur = 0.0;
                if (!wf.empty()) totalDur = wf.back().value("endSec", 0.0) - wf.front().value("startSec", 0.0);
                for (double ws = 0.0; ws + 1.0 < totalDur; ws += windowSec) {
                    const double we = std::min(totalDur, ws + windowSec);
                    double sumLin = 0.0; int cnt = 0;
                    for (const auto& b : wf) {
                        const double bs = b.value("startSec", 0.0), be = b.value("endSec", 0.0);
                        if (be <= ws || bs >= we) continue;
                        sumLin += std::pow(10.0, b.value("rmsDb", -96.0) / 20.0);
                        ++cnt;
                    }
                    if (cnt == 0) continue;
                    double spOverlap = 0.0;
                    for (const auto& iv : sp) {
                        const double ov = std::min(we, iv.value("endSec", 0.0)) - std::max(ws, iv.value("startSec", 0.0));
                        if (ov > 0.0) spOverlap += ov;
                    }
                    const double spRatio = std::clamp(spOverlap / std::max(1.0, we - ws), 0.0, 1.0);
                    const double avgDb = 20.0 * std::log10(std::max(1e-9, sumLin / cnt));
                    const double normEnergy = std::clamp((avgDb + 45.0) / 35.0, 0.0, 1.0);
                    wins.push_back({ws, we - ws, avgDb, spRatio, spRatio * 0.65 + normEnergy * 0.35});
                }
                std::sort(wins.begin(), wins.end(), [](const WinScore& a, const WinScore& b) { return a.score > b.score; });
                Json topArr = Json::array();
                double covered = 0.0;
                for (size_t i = 0; i < std::min<size_t>(static_cast<size_t>(topWindows), wins.size()); ++i) {
                    covered += wins[i].dur;
                    topArr.push_back({{"startSec", std::round(wins[i].start * 100.0) / 100.0},
                                      {"durationSec", std::round(wins[i].dur * 100.0) / 100.0},
                                      {"rmsDb", std::round(wins[i].rmsDb * 10.0) / 10.0},
                                      {"speechRatio", std::round(wins[i].speechRatio * 100.0) / 100.0},
                                      {"score", std::round(wins[i].score * 1000.0) / 1000.0},
                                      {"peakKind", wins[i].speechRatio >= 0.35 ? "speech" : (wins[i].rmsDb >= -18.0 ? "energy_peak" : "ambient")}});
                }
                res["topWindows"] = std::move(topArr);
                res["coverageRatio"] = totalDur > 0.0 ? std::round(std::min(1.0, covered / totalDur) * 1000.0) / 1000.0 : 0.0;
                res["skippedRatio"] = totalDur > 0.0 ? std::round(std::max(0.0, 1.0 - covered / totalDur) * 1000.0) / 1000.0 : 0.0;
            }
            if (state.session && !arguments.contains("filePath")) {
                if(!readOnly) {
                    const auto jid = recordJob(state.session->store(), "source_audio_analysis", res.value("ok", false) ? "succeeded" : "failed",
                                               state.session->store().currentRevision(), arguments, res);
                    res["jobId"] = jid;
                }
            }
            result = okCall(res);
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_review_program_frames() {
        Json result;
        if (!arguments.contains("frames") || !arguments.at("frames").is_array() || arguments.at("frames").empty())
            return {{"ok",false},{"code","invalid_arguments"},{"message","frames must contain at least one program frame number."}};
        auto& store = requireSession(state)->store();
        const auto seqId = targetId();
        const auto seq = store.renderSequence(seqId);
        std::vector<int64_t> frames;
        for (const auto& f : arguments.at("frames")) frames.push_back(f.get<int64_t>());
        ensureGuiForCaptions(seq);
        const auto inputs = collectMediaInputs(store);
        const auto digest = manduo::media::mediaInputsDigest(inputs);
        const auto projRoot = manduo::pathToUtf8(store.root());
        bool wasHit = (state.programCache.engine && state.programCache.engine->ok() &&
                       state.programCache.projectRoot == projRoot &&
                       state.programCache.sequenceId == seqId &&
                       state.programCache.revision == seq.revision &&
                       state.programCache.inputsDigest == digest);
        if (!wasHit) {
            state.clearProgramCache();
            auto eng = std::make_unique<manduo::media::Engine>();
            if (eng->ok()) {
                eng->setMediaInputs(inputs);
                if (eng->buildGraph(seq)) {
                    state.programCache.projectRoot = projRoot;
                    state.programCache.sequenceId = seqId;
                    state.programCache.revision = seq.revision;
                    state.programCache.inputsDigest = digest;
                    state.programCache.engine = std::move(eng);
                }
            }
        }
        const std::string reqFmt = arguments.value("format", std::string{"jpeg"});
        const bool labelTiles = arguments.value("labelTiles", false);
        const std::string previewLut = arguments.value("previewLut", std::string{"none"});
        auto res = manduo::media::reviewProgramFrames(seq, inputs,
                                                        store.root() / "cache" / "review", frames,
                                                        arguments.value("maxDimension", 640),
                                                        arguments.value("contactSheet", false),
                                                        state.programCache.engine.get(),
                                                        reqFmt, labelTiles, previewLut);
        res["engineCacheHit"] = wasHit;
        if(!readOnly) {
            const auto jid = recordJob(store, "program_frames", res.value("ok", false) ? "succeeded" : "failed",
                                       seq.revision, arguments, res);
            res["jobId"] = jid;
        }
        result = okCall(res);
        if (arguments.value("returnInline", false) && res.value("ok", false) && res.contains("outputPath")) {
            const auto imgPath = manduo::pathFromUtf8(res["outputPath"].get<std::string>());
            std::ifstream in(imgPath, std::ios::binary);
            if (in) {
                std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (!bytes.empty() && bytes.size() <= 4 * 1024 * 1024) {
                    attachments.push_back({{"type", "image"},
                                                 {"mimeType", manduo::media::imageMimeType(manduo::media::normalizeImageFormat(reqFmt))},
                                                 {"data", base64Encode(bytes)}});
                }
            }
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_review_program_range() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto seqId = targetId();
        const auto seq = store.renderSequence(seqId);
        const int64_t beginFrame = arguments.at("beginFrame").get<int64_t>();
        const int64_t endFrame = arguments.at("endFrame").get<int64_t>();
        const auto outMp4 = store.root() / "cache" / "review" /
                            ("prog-" + seqId + "-r" + std::to_string(seq.revision) + "-" +
                             std::to_string(beginFrame) + "_" + std::to_string(endFrame) + ".mp4");
        ensureGuiForCaptions(seq);
        const auto inputs = collectMediaInputs(store);
        const auto digest = manduo::media::mediaInputsDigest(inputs);
        const auto projRoot = manduo::pathToUtf8(store.root());
        bool wasHit = (state.programCache.engine && state.programCache.engine->ok() &&
                       state.programCache.projectRoot == projRoot &&
                       state.programCache.sequenceId == seqId &&
                       state.programCache.revision == seq.revision &&
                       state.programCache.inputsDigest == digest);
        if (!wasHit) {
            state.clearProgramCache();
            auto eng = std::make_unique<manduo::media::Engine>();
            if (eng->ok()) {
                eng->setMediaInputs(inputs);
                if (eng->buildGraph(seq)) {
                    state.programCache.projectRoot = projRoot;
                    state.programCache.sequenceId = seqId;
                    state.programCache.revision = seq.revision;
                    state.programCache.inputsDigest = digest;
                    state.programCache.engine = std::move(eng);
                }
            }
        }
        auto res = manduo::media::reviewProgramRange(seq, inputs, outMp4, beginFrame, endFrame,
                                                       state.programCache.engine.get());
        res["engineCacheHit"] = wasHit;
        if(!readOnly) {
            const auto jid = recordJob(store, "program_range", res.value("ok", false) ? "succeeded" : "failed",
                                       seq.revision, arguments, res);
            res["jobId"] = jid;
        }
        result = okCall(res);
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_asr_models() {
        Json result;
        result = okCall(manduo::application::listSpeechModels());
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_transcribe_source() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::SpeechAnalysisOptions opts;
        opts.assetVersionId = arguments.value("assetVersionId","");
        opts.audioStreamIndex = arguments.value("audioStreamIndex", 0);
        opts.channel = arguments.value("channel","stereo");
        opts.startSec = arguments.value("startSec", 0.0);
        opts.durationSec = arguments.value("durationSec", 0.0);
        opts.language = arguments.value("language", "zh");
        opts.modelId = arguments.value("modelId", "");
        opts.asrCommand = arguments.value("asrCommand", "");
        if (arguments.contains("asrArgs") && arguments["asrArgs"].is_array()) {
            for (const auto& a : arguments["asrArgs"]) opts.asrArgs.push_back(a.get<std::string>());
        }
        opts.saveToAnalysis = arguments.value("saveToAnalysis", true);
        opts.cancelBeforeWrite = arguments.value("cancelBeforeWrite", false);
        if (arguments.contains("scope")) {
            if (arguments.contains("assetVersionId") || arguments.contains("channel") ||
                arguments.contains("audioStreamIndex") || arguments.contains("startSec") ||
                arguments.contains("durationSec") || (arguments.contains("retryClipIds") && arguments.at("retryClipIds").empty()))
                throw std::invalid_argument("timeline transcription uses the clip route, frame range and nonempty retry IDs");
            result=okCall(manduo::application::timelineSpeech(store,arguments,opts,&state.cancelled));
        } else if (arguments.contains("windows") && arguments["windows"].is_array() && !arguments["windows"].empty()) {
            Json winResults = Json::array();
            int succeeded = 0;
            for (const auto& w : arguments["windows"]) {
                auto wopts = opts;
                wopts.startSec = w.at("startSec").get<double>();
                wopts.durationSec = w.at("durationSec").get<double>();
                auto wr = manduo::application::runSpeechAnalysis(store, wopts, &state.cancelled);
                if (wr.value("ok", false)) ++succeeded;
                winResults.push_back(std::move(wr));
                if (state.cancelled.load()) break;
            }
            result = okCall({{"ok", succeeded > 0},
                             {"windowed", true},
                             {"totalWindows", arguments["windows"].size()},
                             {"succeededCount", succeeded},
                             {"windows", std::move(winResults)}});
        } else result = okCall(manduo::application::runSpeechAnalysis(store, opts, &state.cancelled));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_revise_transcript() {
        Json result;
        auto& store = requireSession(state)->store();
        result = okCall(manduo::application::reviseSpeechSegment(
            store,
            arguments.at("analysisId").get<std::string>(),
            arguments.at("segmentIndex").get<int>(),
            arguments.value("revisedText", ""),
            arguments.value("speaker", ""),
            arguments.value("note", "")));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_index_events() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::EventIndexOptions opts;
        opts.assetVersionId = arguments.at("assetVersionId").get<std::string>();
        opts.startSec = arguments.value("startSec", 0.0);
        opts.endSec = arguments.value("endSec", 0.0);
        opts.sampleFps = arguments.value("sampleFps", 2.0);
        opts.motionThreshold = arguments.value("motionThreshold", 12.0);
        opts.analyzerVersion = arguments.value("analyzerVersion", "manduo-event-v1");
        opts.forceRecompute = arguments.value("forceRecompute", false);
        if (arguments.contains("annotations")) opts.annotations = arguments["annotations"];
        result = okCall(manduo::application::indexAssetEvents(store, opts));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_search_events() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::EventSearchQuery q;
        q.query = arguments.value("query", "");
        q.assetVersionId = arguments.value("assetVersionId", "");
        q.kind = arguments.value("kind", "");
        q.similarityGroup = arguments.value("similarityGroup", "");
        q.minConfidence = arguments.value("minConfidence", 0.0);
        q.limit = arguments.value("limit", 50);
        result = okCall(manduo::application::searchIndexedEvents(store, q));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_precision_edit() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::PrecisionEditRequest req;
        req.sequenceId = targetId();
        req.clipId = arguments.at("clipId").get<std::string>();
        req.mode = arguments.at("mode").get<std::string>();
        req.deltaFrames = arguments.at("deltaFrames").get<int64_t>();
        req.edge = arguments.value("edge", req.mode=="ripple"?"end":"start");
        req.tracks=arguments.value("tracks",std::vector<manduo::Id>{});
        req.previewOnly = arguments.value("previewOnly", false);
        req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
        req.requestId = arguments.value("requestId", "");
        result = okCall(manduo::application::applyPrecisionEdit(store, req));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_process_clip() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::ClipProcessRequest req;
        req.sequenceId = targetId();
        req.clipId = arguments.at("clipId").get<std::string>();
        req.action = arguments.at("action").get<std::string>();
        req.parameter = arguments.value("parameter", 1.0);
        req.preservePitch = arguments.value("preservePitch", true);
        req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
        req.requestId = arguments.value("requestId", "");
        result = okCall(manduo::application::processClipHeadless(store, req));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_add_transition() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::TransitionRequest req;
        req.sequenceId = targetId();
        req.outgoingClipId = arguments.at("outgoingClipId").get<std::string>();
        req.type=arguments.value("type","dissolve");
        req.durationFrames = arguments.at("durationFrames").get<int64_t>();
        req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
        req.requestId = arguments.value("requestId", "");
        result = okCall(manduo::application::addTransitionHeadless(store, req));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_music_budget() {
        Json result;
        auto& store = requireSession(state)->store();
        const auto act = arguments.at("action").get<std::string>();
        if (act == "status" || act == "reconcile") {
            result = okCall(manduo::application::MusicBudgetLedger::status(store.raw()));
        } else if (act == "set_budget") {
            result = okCall(manduo::application::MusicBudgetLedger::setBudget(
                store.raw(), arguments.value("currency", "CNY"), arguments.value("limitCents", int64_t{0})));
        } else if (act == "reserve") {
            result = okCall(manduo::application::MusicBudgetLedger::reserve(
                store.raw(),
                arguments.value("reservationId", ""),
                arguments.value("provider", "local"),
                arguments.value("currency", ""),
                arguments.value("quoteCents", int64_t{0}),
                arguments.value("runId", "")));
        } else if (act == "settle") {
            result = okCall(manduo::application::MusicBudgetLedger::transition(
                store.raw(), arguments.at("reservationId").get<std::string>(), "settled",
                arguments.value("settledCents", int64_t{0}), arguments.value("note", "")));
        } else if (act == "release") {
            result = okCall(manduo::application::MusicBudgetLedger::transition(
                store.raw(), arguments.at("reservationId").get<std::string>(), "released",
                0, arguments.value("note", "")));
        } else if (act == "mark_unknown") {
            result = okCall(manduo::application::MusicBudgetLedger::transition(
                store.raw(), arguments.at("reservationId").get<std::string>(), "unknown",
                0, arguments.value("note", "")));
        } else {
            result = okCall({{"ok", false}, {"code", "invalid_action"}, {"message", "unknown music_budget action"}});
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_duck_audio() {
        Json result;
        auto session=requireSession(state);
        auto& store=session->store();
        manduo::application::AudioDuckRequest req;
        req.runId = arguments.value("runId", "");
        req.previewRef = arguments.value("previewRef", "");
        req.sequenceId = targetId();
        // Copied/new sequences receive fresh physical IDs. Preserve
        // legacy A1/A2 when present, otherwise use their lane order.
        if (!arguments.contains("dialogueTrackId") || !arguments.contains("musicTrackId")) {
            const auto seq=store.loadSequence(req.sequenceId);
            if (!manduo::findTrack(seq,"A1") && !manduo::findTrack(seq,"A2") && seq.audioTracks.size()>=2) {
                req.dialogueTrackId=seq.audioTracks[0].trackId;
                req.musicTrackId=seq.audioTracks[1].trackId;
            }
        }
        req.dialogueTrackId = arguments.value("dialogueTrackId", req.dialogueTrackId);
        req.musicTrackId = arguments.value("musicTrackId", req.musicTrackId);
        req.duckGainDb = arguments.value("duckGainDb", -12.0);
        req.musicClipId = arguments.value("musicClipId", "");
        req.bypass = arguments.value("bypass",false);
        req.fadeFrames = arguments.value("fadeFrames", int64_t{6});
        req.previewOnly = arguments.value("previewOnly", false);
        req.expectedRevision = arguments.value("expectedRevision", int64_t{-1});
        req.requestId = arguments.value("requestId", "");
        if(session->boundRunId().value_or("")!=req.runId ||
           session->boundSequenceId().value_or(req.sequenceId)!=req.sequenceId ||
           (!req.runId.empty() && !req.previewOnly && (req.previewRef.empty() || session->duckPreview!=req.previewRef))) {
            result=okCall({{"ok",false},{"code","managed_write_refused"}});
        } else {
            auto out=manduo::application::duckMusicUnderDialogue(store,req);
            session->duckPreview=req.previewOnly?out.value("previewRef",""):"";
            result=okCall(out);
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_export_captions() {
        Json result;
        auto& store = requireSession(state)->store();
        manduo::application::CaptionExportRequest req;
        req.sequenceId = targetId();
        req.format = arguments.at("format").get<std::string>();
        req.outputPath = arguments.at("outputPath").get<std::string>();
        req.rangeBeginFrame = arguments.value("rangeBeginFrame", int64_t{0});
        req.rangeEndFrame = arguments.value("rangeEndFrame", int64_t{0});
        req.languageFilter = arguments.value("languageFilter", "");
        result = okCall(manduo::application::exportCaptionsSidecar(store, req));
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_set_speed_curve() {
        Json result;
        auto& store = requireSession(state)->store();
        const std::string seqId = targetId();
        const auto seq = store.loadSequence(seqId);
        const std::string clipId = arguments.at("clipId").get<std::string>();
        const auto* clip = manduo::findClip(seq, clipId);
        if (!clip) {
            result = okCall({{"ok", false}, {"code", "clip_not_found"}, {"message", "clip not found: " + clipId}});
        } else {
            const int64_t beforeDur = clip->timeline.duration();
            const std::string mode = arguments.value("durationMode", clip->speed ? clip->speed->durationMode : std::string{"ripple"});
            const bool defaultPitch = clip->speed ? clip->speed->preservePitch : true;
            const bool preservePitch = arguments.value("preservePitch", defaultPitch);
            std::optional<manduo::SpeedCurve> curve;
            if (!arguments.value("clear", false)) {
                if (arguments.contains("template") && arguments["template"].is_string()) {
                    const double u0 = manduo::ticksToProjectFrameDouble(clip->sourceStart.pts, clip->sourceStart.timeBase, seq.frameRate);
                    const double u1 = manduo::ticksToProjectFrameDouble(clip->sourceEnd.pts, clip->sourceEnd.timeBase, seq.frameRate);
                    const double slowSpd = arguments.value("slowSpeed", 0.25);
                    curve = manduo::makeSlowMoTemplate(u0, u1, slowSpd, arguments["template"].get<std::string>(), mode, preservePitch);
                } else if (arguments.contains("keys") && arguments["keys"].is_array()) {
                    manduo::SpeedCurve sc;
                    sc.durationMode = mode;
                    sc.preservePitch = preservePitch;
                    sc.keys = arguments["keys"].get<std::vector<manduo::SpeedKey>>();
                    for (size_t i = 0; i + 1 < sc.keys.size(); ++i) {
                        if (sc.keys[i].preset != "custom") {
                            manduo::applySegmentPreset(sc, i, sc.keys[i].preset);
                        }
                    }
                    curve = std::move(sc);
                } else if (clip->speed) {
                    manduo::SpeedCurve sc = *clip->speed;
                    sc.durationMode = mode;
                    sc.preservePitch = preservePitch;
                    curve = std::move(sc);
                }
            }
            manduo::EditBatch batch;
            batch.projectId = store.projectId();
            batch.sequenceId = seqId;
            batch.expectedRevision = seq.revision;
            batch.requestId = arguments.value("requestId", "mcp-speed-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
            batch.operations.emplace_back(manduo::SetSpeedCurve{clipId, curve, mode});
            const auto committed = store.commit(batch);
            if (!committed.ok) {
                result = okCall({{"ok", false},
                                 {"code", committed.error ? committed.error->code : "commit_failed"},
                                 {"message", committed.error ? committed.error->message : "failed to set speed curve"}});
            } else {
                const auto afterSeq = store.loadSequence(seqId);
                const auto* afterClip = manduo::findClip(afterSeq, clipId);
                Json changesJson = Json::array();
                for (const auto& ch : committed.changes) changesJson.push_back(manduo::changeToJson(ch));
                result = okCall({{"ok", true},
                                 {"clipId", clipId},
                                 {"revision", committed.newRevision},
                                 {"beforeDurationFrames", beforeDur},
                                 {"afterDurationFrames", afterClip ? afterClip->timeline.duration() : int64_t{0}},
                                 {"durationMode", mode},
                                 {"preservePitch", afterClip && afterClip->speed ? afterClip->speed->preservePitch : preservePitch},
                                 {"changes", changesJson}});
            }
        }
        return result;
    }
#endif

#ifdef MANDUO_HAS_MEDIA
    Json apply_inspect_visual() {
        Json result;
        auto& store = requireSession(state)->store();
        result = okCall(manduo::application::inspectVisualPackaging(
            store, targetId()));
        return result;
    }
#endif

    Json apply_update_status() {
        Json result;
        auto query = arguments;
        if (!query.contains("currentVersion") || query.value("currentVersion", "").empty()) {
            const auto receiptPath = executableDirectory() / "manduo.build.json";
            if (std::filesystem::exists(receiptPath)) {
                std::ifstream in(receiptPath);
                Json receipt = Json::parse(in, nullptr, false);
                if (!receipt.is_discarded()) {
                    if (!query.contains("batch")) query["batch"] = receipt.value("sourceCommit", "");
                    query["buildReceipt"] = receiptPath.string();
                }
            }
        }
        auto status = manduo::application::ProgramUpdate::queryStatus(query);
        result = okCall(status);
        return result;
    }
};
