static QString sequencePreference(const QString& dir) {
    return "sequences/"+QString::fromLatin1(QCryptographicHash::hash(QDir(dir).absolutePath().toUtf8(),QCryptographicHash::Sha256).toHex());
}

QVariantList Backend::sequences() const {
    if (!session_) return {};
    const auto rows=session_->store().manageSequence({{"action","list"}}).at("sequences");
    return QJsonDocument::fromJson(QByteArray::fromStdString(rows.dump())).array().toVariantList();
}

bool Backend::sequenceAction(const QString& action,const QVariantMap& params) {
    if (!session_ || agentMonitor_.active()) {refresh("请等待当前剪辑任务结束");return false;}
    auto& store=session_->store();
    try {
        auto req=nlohmann::json::parse(QJsonDocument::fromVariant(params).toJson().toStdString());
        const auto current=action=="switch" ? manduo::Id{} : store.resolveSequence();
        SequenceView restore{QString::fromStdString(current),playhead_,programIn_,programOut_,monitor_[1].loop};
        bool keep=false;
        auto target=current;
        if (action=="switch" || action=="enter" || action=="back") {
            if (action=="back" && sequenceParents_.isEmpty()) return false;
            const auto id=action=="back"?sequenceParents_.last().id:params.value("childId").toString();
            if (id.isEmpty()) {refresh("请选择序列");return false;}
            target=store.resolveSequence(id.toStdString());
            if (action=="enter") sequenceParents_.append(restore);
            else if (action=="back") {restore=sequenceParents_.takeLast();keep=true;}
            else sequenceParents_.clear();
        } else {
            req["requestId"]=newClipId("ui-sequence");
            req["action"]=action.toStdString();
            req["sequenceId"]=current;
            if (!req.contains("expectedRevision")) req["expectedRevision"]=revision();
            if (action=="compound") {
                req["clipIds"]=nlohmann::json::array();
                for (const auto& item:selectedClips_) req["clipIds"].push_back(item.toStdString());
            }
            const auto out=store.manageSequence(req);
            if (action=="copy" || action=="new") {target=out.at("sequenceId").get<manduo::Id>();sequenceParents_.clear();}
        }
        // Keep the parent's editing position on return, including its range.
        if (target==current && action!="configure") keep=true;
        focusSequence(target);
        if (keep) {
            if (restore.outPoint<=programLength_) {
                programIn_=restore.inPoint;programOut_=restore.outPoint;monitor_[1].loop=restore.loop;
                emit marksChanged();
            }
            setPlayhead(std::min(restore.frame,programLength_));
        }
        return true;
    } catch (const std::exception& e) {
        refresh(QString::fromUtf8(e.what()));
        return false;
    }
}

void Backend::focusSequence(const manduo::Id& id) {
    // D14: Same-sequence refocus with unchanged revision must NOT stop an active recognition task.
    const bool sameSeq = session_ && (QString::fromStdString(id) == currentSequenceIdQml());
    pause();endTimelineGesture();cancelRangeEdit();cancelGainMarquee();
    endThumbBatch();
    if (!sameSeq) {
        cancelRecognitionForLeave();
        clearCaptionRetry();
    }
    cancelMixerEdit();cancelDuck();
    session_->store().preferSequence(id);
    appSettings().setValue(sequencePreference(projectPath()),QString::fromStdString(id));
    stripRevision_=-1; stripClips_.clear();
    resetCaptionEditState();
    selectedClipId_.clear();selectedClips_.clear();invalidateNames();
    playhead_=0;programIn_=programOut_=monitor_[1].loop=0;
    agentMonitor_.setSession(session_);
    emit marksChanged();
    rebuildEngine();
    refresh("当前序列 · "+QString::fromStdString(viewSequence().name));
}
