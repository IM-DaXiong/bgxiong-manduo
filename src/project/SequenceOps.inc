// ProjectStore.cpp owns the SQLite transaction and history stack for this operation.
Id ProjectStore::resolveSequence(const Id& requested) const {
    std::lock_guard lock(*mutex_);
    auto ids=sequenceIds();
    if (requested.empty() && preferredSequence_.empty() && ids.size()==1) return ids.front();
    const auto& id=requested.empty()?preferredSequence_:requested;
    if (id.empty()) throw std::runtime_error("请指定序列 sequenceId");
    if (std::find(ids.begin(),ids.end(),id)==ids.end()) throw std::runtime_error("指定的序列不存在");
    return id;
}

void ProjectStore::removeSequence(const Id& id) {
    if (sequenceIds().size()<2) throw std::runtime_error("请至少保留一个序列");
    for (const auto& other:sequenceIds())
        for (const auto& ref:readSequence(db_.get(),other).nested)
            if (ref.childId==id) throw std::runtime_error("该序列仍有引用，请先解散或移除引用");
    auto seq=readSequence(db_.get(),id);
    seq.videoTracks.clear();seq.audioTracks.clear();
    persistSequence(db_.get(),seq);
    auto stmt=prepare(db_.get(),"DELETE FROM sequence WHERE sequence_id=?");
    bindText(stmt.get(),1,id);
    check(sqlite3_step(stmt.get()),db_.get(),"delete sequence");
}

nlohmann::json ProjectStore::restoreRelated(const nlohmann::json& snap) {
    nlohmann::json inverse=nlohmann::json::object();
    for (const auto& [id,other]:snap.at("_extras").at("related").items()) {
        const auto list=sequenceIds();
        if (std::find(list.begin(),list.end(),id)!=list.end())
            inverse[id]=toJson(readSequence(db_.get(),id));
        else inverse[id]=nullptr;
        if (other.is_null()) removeSequence(id);
        else persistSequence(db_.get(),sequenceFromJson(other));
    }
    return inverse;
}

nlohmann::json ProjectStore::manageSequence(const nlohmann::json& req) {
    using namespace manduo::application;
    using J=nlohmann::json;
    std::lock_guard lock(*mutex_);
    const auto action=req.at("action").get<Id>();
    if (action=="list") {
        auto rows=J::array();
        for (const auto& id:sequenceIds()) {
            const auto seq=loadSequence(id);
            rows.push_back({{"sequenceId",id},{"name",seq.name},{"width",seq.width},{"height",seq.height},
                            {"fpsNum",seq.frameRate.num},{"fpsDen",seq.frameRate.den},{"end",sequenceEnd(seq)},
                            {"noteCount",seq.notes.size()}});
        }
        return {{"ok",true},{"sequences",rows},{"revision",currentRevision()}};
    }
    auto db=db_.get();
    Transaction tx(db);
    auto lease=tryTimelineLease();
    if (!lease) throw std::runtime_error("请先完成当前拖动");
    const auto rev=currentRevision();
    if (req.at("expectedRevision").get<int64_t>()!=rev) throw std::runtime_error("工程已更改，请刷新后重试");
    const auto request=req.at("requestId").get<Id>();
    if (request.empty()) throw std::runtime_error("缺少操作编号");
    const auto active=resolveSequence(req.value("sequenceId",""));
    if (RoughCutRun(*this).activeForSequence(active) ||
        (action=="delete" && RoughCutRun(*this).activeForSequence(req.at("childId").get<Id>())))
        throw std::runtime_error("请先完成当前剪辑任务");
    auto before=loadSequence(active);
    auto seq=before;
    auto key="seq-"+std::to_string(rev+2);
    const auto existing=sequenceIds();
    while (std::find(existing.begin(),existing.end(),key)!=existing.end()) key+="-new";
    Id resultId=active;
    J extras=J::object();
    auto label=[&]{
        auto s=req.at("name").get<std::string>();
        if (s.find_first_not_of(" \t\n\r")==std::string::npos || s.size()>256) throw std::runtime_error("请输入有效的序列名称");
        return s;
    };
    auto configure=[&](Sequence& target){
        target.width=req.value("width",target.width);
        target.height=req.value("height",target.height);
        if (target.width<2 || target.width>16384 || target.height<2 || target.height>16384)
            throw std::runtime_error("画幅超出范围");
        auto n=req.value("fpsNum",target.frameRate.num),d=req.value("fpsDen",target.frameRate.den);
        if (n<1 || n>1000000 || d<1 || d>100000 || n>240*d || n<d) throw std::runtime_error("帧率超出范围");
        convertRate(target,Rational::reduced(n,d));
        if (before.frameRate!=target.frameRate && validateEdits(before,target))
            throw std::runtime_error("源片与目标帧率无法对齐，请调整剪点或帧率");
    };
    auto create=[&](Sequence child){
        child.sequenceId=key; child.name=label();
        freshIds(child,key);
        extras["related"][key]=nullptr;
        persistSequence(db,child);
        resultId=key;
    };
    if (action=="new" || action=="copy") {
        auto child=before;
        if (action=="new") {
            child.masterGainDb=0;
            child.markers.clear();child.notes.clear();child.captions.clear();child.adjustments.clear();child.nested.clear();
            for (auto* lanes:{&child.videoTracks,&child.audioTracks}) for (auto& t:*lanes) {
                t.clips.clear(); t.locked=t.hidden=t.muted=t.solo=false;t.pan=t.gainDb=0;
            }
        }
        configure(child);
        create(std::move(child));
    } else if (action=="rename") seq.name=label();
    else if (action=="configure") configure(seq);
    else if (action=="delete") {
        const auto victim=req.at("childId").get<Id>();
        if (victim==active) throw std::runtime_error("请先切换到要保留的序列");
        const auto victimSeq=readSequence(db,victim);
        extras["related"][victim]=toJson(victimSeq);
        extras["deletedNoteCount"]=victimSeq.notes.size();
        removeSequence(victim);
    } else if (action=="compound") {
        auto child=extractSelection(seq,req.at("clipIds").get<std::vector<Id>>(),key);
        create(std::move(child));
        const auto stored=readSequence(db,key);
        auto remember=[&](const auto& from,const auto& to) {
            for (size_t i=0;i<from.size();++i)
                seq.nested.back().origins.emplace_back(from[i].trackId,to.at(i).trackId);
        };
        remember(stored.videoTracks,seq.videoTracks);
        remember(stored.audioTracks,seq.audioTracks);
    } else if (action=="insert") {
        const auto childId=req.at("childId").get<Id>();
        auto child=renderSequence(childId);
        convertRate(child,seq.frameRate);
        auto pos=req.at("begin").get<int64_t>(),length=sequenceEnd(child);
        if (pos<0 || !length || pos>INT32_MAX-length) throw std::runtime_error("请选择非空序列与有效插入位置");
        seq.nested.push_back({key+"-ref",childId,pos,pos+length});
    } else if (action=="dissolve" || action=="remove" || action=="move") {
        const auto id=req.at("refId").get<Id>();
        auto it=std::find_if(seq.nested.begin(),seq.nested.end(),[&](auto& item){return item.id==id;});
        if (it==seq.nested.end()) throw std::runtime_error("引用已失效，请重新选择");
        if (action=="move") {
            const auto length=it->end-it->begin;
            auto pos=req.at("begin").get<int64_t>();
            if (pos<0 || pos>INT32_MAX-length) throw std::runtime_error("请指定有效位置");
            it->begin=pos;it->end=pos+length;
        } else if (action=="remove") seq.nested.erase(it);
        else {
            auto one=seq;
            one.nested={*it};
            seq.nested.erase(it);
            auto expanded=expandSequence(one);
            expanded.nested=seq.nested;
            seq=std::move(expanded);
        }
    } else throw std::runtime_error("未知的序列操作");
    if (!seq.nested.empty()) (void)expandSequence(seq);
    persistSequence(db,seq);
    auto stmt=prepare(db,"INSERT INTO revision(revision,created_at,request_id,summary) VALUES(?,?,?,?)");
    bindInt64(stmt.get(),1,rev+1);bindText(stmt.get(),2,nowIso());bindText(stmt.get(),3,request);
    bindText(stmt.get(),4,"sequence "+action+" "+active+" "+resultId);
    check(sqlite3_step(stmt.get()),db,"sequence revision");
    HistoryStack history,discard;
    loadHistory(db,history,discard);
    stageUndo(history,rev,before,request,extras);
    persistHistory(db,history,{});
    tx.commit();
    undo_.swap(history);redo_.clear();
    return {{"ok",true},{"sequenceId",resultId},{"revision",rev+1},{"undoToken",historyToken(*this,"undo",rev+1,request)},
            {"deletedNoteCount",extras.value("deletedNoteCount",size_t{0})}};
}
