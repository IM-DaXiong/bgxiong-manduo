// A 4 s, 24 fps movie with two sounding regions and a long interior pause,
// its companion WAV, and silent.wav in the same directory.
if (arguments.contains("--self-test-silence-edit")) {
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    QTemporaryDir tmp;
    if (!win || !tmp.isValid()) return 860;
    backend.setSettingsFileForTest(tmp.filePath("test.ini"));
    const QFileInfo input(arguments.last());
    const auto wave=input.dir().filePath(input.completeBaseName()+".wav");
    auto importAt=[&](const QString& path,int at,QString track) {
        return backend.importFiles({path}) && backend.dropOnTimeline(backend.selectedAssetId(),at,track);
    };
    if (!backend.createProject(tmp.filePath("timeline"),"quiet","Quiet",640,360,24,1) ||
        !importAt(input.absoluteFilePath(),0,"V1")) return 861;
    auto clips=[&](QString key,int i=0) {
        auto rows=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()[key].toArray();
        return rows.size()>i?rows.at(i).toObject()["clips"].toArray():QJsonArray{};
    };
    const auto video=clips("videoTracks"),audio=clips("audioTracks");
    if (video.size()!=1 || audio.size()!=1) return 862;
    const auto id=audio.first().toObject()["clipId"].toString();
    const auto end=video.first().toObject()["timeline"].toObject()["end"].toInt();
    auto restored=[&]{return video==clips("videoTracks") && audio==clips("audioTracks");};
    QObject witness;
    int cuts=-1,frames=0;
    QString message;
    QObject::connect(&backend,&Backend::silenceAnalyzed,&witness,[&](int c,int f,QString why) {
        cuts=c;frames=f;message=why;
        std::cerr<<"silence: "<<cuts<<" cuts, "<<frames<<" frames "<<why.toStdString()<<std::endl;
    });
    auto analyze=[&](int track=1) {
        cuts=-1;
        backend.analyzeSilence(track,-40,3,5,12);
        return waitUntil(backend,[&]{return cuts>=0;});
    };
    auto settle=[&] { QElapsedTimer t;t.start();while (t.elapsed()<150) app.processEvents(QEventLoop::AllEvents,25); };
    auto find=[&](QString name)->QQuickItem* {
        QVector<QQuickItem*> items;
        collectNamed(win->contentItem(),name,items);
        for (auto* item:items) if (item->isVisible() && item->width()>0) return item;
        return nullptr;
    };
    auto click=[&](QString name) {
        auto* item=find(name);
        if (!item || !item->isEnabled()) {
            std::cerr<<"missing/disabled "<<name.toStdString()<<std::endl;
            return false;
        }
        const auto pt=item->mapToScene(item->boundingRect().center());
        for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent e(type,pt,pt,win->mapToGlobal(pt),Qt::LeftButton,
                type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&e);
        }
        settle();
        return true;
    };
    win->resize(1600,900);
    win->show();
    win->requestActivate();
    backend.selectClip(id);
    settle();
    if (backend.silenceSelectionCount()!=1 || !click("timelineRemoveSilence")) return 863;
    auto* dialog=win->findChild<QObject*>("silenceDialog");
    if (!dialog || !dialog->property("visible").toBool()) return 864;
    auto field=[&](QString name,int expected) {
        auto* item=find(name);
        return item && item->property("text").toString().toInt()==expected;
    };
    if (!field("silenceTrack",1) || !field("silenceThreshold",-40) || !field("silenceHead",3) ||
        !field("silenceTail",5) || !field("silenceMinimum",12)) return 865;
    auto preview=[&] {
        cuts=-1;
        return click("silenceAnalyze") && waitUntil(backend,[&]{
            return cuts>0 && !dialog->property("busy").toBool() && dialog->property("cuts").toInt()==cuts;
        }) && frames>0;
    };
    const auto initial=backend.revision();
    auto enter=[&](QString name,int value) {
        auto* item=find(name);
        if (!item) return false;
        item->setProperty("text",QString::number(value));
        return field(name,value);
    };
    if (!enter("silenceMinimum",120) || !click("silenceAnalyze") ||
        !waitUntil(backend,[&]{return cuts==0 && !dialog->property("busy").toBool();}) ||
        dialog->property("message").toString().isEmpty() || !restored()) return 881;
    if (!enter("silenceThreshold",-37) || !enter("silenceHead",2) || !enter("silenceTail",4) ||
        !enter("silenceMinimum",9)) return 882;
    if (!preview() || !restored() || !click("silenceCancel") || backend.revision()!=initial) return 866;
    if (!click("timelineRemoveSilence") || !field("silenceThreshold",-37) || !field("silenceHead",2) ||
        !field("silenceTail",4) || !field("silenceMinimum",9) || !preview()) return 867;
    if (selfTestLayout) {
        settle();
        if (!QDir().mkpath(layoutOut) ||
            !win->grabWindow().save(QDir(layoutOut).filePath("silence-dialog.png"))) return 883;
    }
    const int removed=frames;
    if (!click("silenceApply") || backend.revision()!=initial+1) return 868;
    auto synced=[&](int expectedEnd) {
        auto v=clips("videoTracks"),a=clips("audioTracks");
        if (v.size()<2 || a.size()!=v.size()) return false;
        int at=0;
        for (int i=0;i<v.size();++i) {
            const auto p=v.at(i).toObject(), s=a.at(i).toObject();
            if (p["timeline"]!=s["timeline"] || p["sourceStart"]!=s["sourceStart"] ||
                p["sourceEnd"]!=s["sourceEnd"] || p["timeline"].toObject()["begin"].toInt()!=at) return false;
            at=p["timeline"].toObject()["end"].toInt();
        }
        return at==expectedEnd;
    };
    if (!synced(end-removed) || !backend.undo() || !restored() || !backend.redo() ||
        !synced(end-removed) || !backend.undo() || !restored()) return 869;
    backend.selectClip(id);
    cuts=-1;
    backend.analyzeSilence(1,-40,3,5,12);
    backend.cancelSilence();
    settle();
    if (cuts!=-1 || !restored()) return 870;
    if (!analyze(2) || cuts || message.isEmpty()) return 871;
    if (!analyze() || !cuts) return 872;
    backend.selectClip({});
    backend.selectClip(id);
    if (backend.applySilence() || !restored()) return 873;
    if (!backend.setTrackLocked("V1",true) || !analyze() || cuts || message.isEmpty() ||
        !restored() || !backend.setTrackLocked("V1",false)) return 874;
    if (!backend.dropOnTimeline(video.first().toObject()["assetVersionId"].toString(),end,"V1") ||
        !backend.addAudioTrack() || !importAt(wave,end,"A2")) return 875;
    backend.selectClip(id);
    auto extra=clips("audioTracks",1);
    if (extra.size()!=1) return 876;
    backend.chooseClip(extra.first().toObject()["clipId"].toString(),true,false);
    settle();
    const auto multirev=backend.revision();
    if (backend.silenceSelectionCount()!=2 || !click("timelineRemoveSilence") || !preview()) return 877;
    const int multiple=frames;
    if (multiple<=removed || !click("silenceApply") || backend.revision()!=multirev+1 ||
        !synced(2*end-multiple) || clips("audioTracks",1).size()<2 || !backend.undo() ||
        clips("audioTracks",1)!=extra) return 878;
    if (!importAt(input.dir().filePath("silent.wav"),2*end,"A2")) return 879;
    backend.selectClip(clips("audioTracks",1).last().toObject()["clipId"].toString());
    const auto finalRevision=backend.revision();
    if (!analyze() || cuts || message.isEmpty() || backend.revision()!=finalRevision) return 880;
    std::cerr<<"silence-edit: single/multi, sync, cancellation, lock, selection, undo/redo passed\n";
    return 0;
}
