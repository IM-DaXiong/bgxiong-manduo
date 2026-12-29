// Real-media desktop run. Sources are supplied by the caller, never generated here.
if (arguments.contains("--self-test-real-cut")) {
    const QDir home(layoutOut);
    const auto project=home.filePath("工程");
    QFile log(home.filePath("steps.log"));
    if (!log.open(QIODevice::NewOnly|QIODevice::WriteOnly)) return 940;
    QElapsedTimer clock;clock.start();
    auto doc=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
    auto clips=[&](int lane){return doc()[lane?"audioTracks":"videoTracks"].toArray().at(lane?lane-1:0)
        .toObject()["clips"].toArray();};
    auto key=[&](int lane,int pos){return clips(lane).at(pos).toObject()["clipId"].toString();};
    auto note=[&](QString label,bool ok=true) {
        const auto row=QString("%1 ms  %2  r%3  %4  %5\n").arg(clock.elapsed()).arg(ok?"OK":"FAIL")
            .arg(backend.revision()).arg(label,backend.statusText());
        log.write(row.toUtf8());log.flush();
        if (!ok) capture("failed.png");
        return ok;
    };
    if (QFileInfo::exists(project) || !note("新建",backend.createProject(project,"morning","杯中清晨",1080,1920,25,1))) return 941;
    auto source=[&](QString file)->QString {
        const auto path=home.filePath("原件/"+file);
        const QVariantList urls{QUrl::fromLocalFile(path)};
        return note(file,backend.importUrls(urls))?backend.selectedAssetId():QString{};
    };
    const auto movie=source("咖啡原片.mp4"),first=source("旁白甲.wav"),second=source("旁白乙.wav"),bed=source("清晨吉他.wav");
    if (movie.isEmpty() || first.isEmpty() || second.isEmpty() || bed.isEmpty()) return 942;
    backend.selectAsset(movie);
    if (!capture("01-import.png")) return 943;
    int head=0;
    for (auto [start,end]:{std::pair{0,85},{230,395},{415,565}}) {
        // The second and third edits start with the playhead still over
        // existing material. Append must leave the first cut undisturbed.
        backend.setPlayhead(0);
        backend.activateMonitor("source");
        backend.setSourcePlayhead(start);
        if (!note("标入",backend.invokeAction("source.markIn"))) return 944;
        backend.setSourcePlayhead(end-1);
        if (!note("标出",backend.invokeAction("source.markOut"))) return 945;
        if (head==85 && !capture("02-source.png")) return 946;
        if (!head) {
            if (!note("插入",backend.invokeAction("edit.insert"))) return 947;
        } else {
            const auto rev=backend.revision();
            if (head==85 && !note("重叠拒绝",!backend.invokeAction("edit.insert") && backend.revision()==rev)) return 972;
            if (!note("追加",click(lookup(root,"appendSource")) && backend.revision()==rev+1 &&
                        backend.playhead()==head)) return 973;
        }
        head+=end-start;
        if (!note("剪点 "+QString::number(head),clips(0).last().toObject()["timeline"].toObject()["end"].toInt()==head)) return 948;
    }
    if (!note("原声",clips(0).size()==3 && clips(1).size()==3 && backend.setMix(true,"A1",-32,0,true,0,0))) return 949;
    if (!note("旁白",backend.dropOnTimeline(first,12,"A2") && backend.dropOnTimeline(second,177,"A2"))) return 950;
    if (!note("旁白平衡",backend.setMix(false,key(2,0),8,0,false,0,0) &&
        backend.setMix(false,key(2,1),-2,0,false,0,0))) return 974;
    backend.activateMonitor("program");
    backend.setPlayhead(38);
    if (!capture("03-edit.png")) return 951;
    if (!QMetaObject::invokeMethod(dlg,"editCue",Q_ARG(QVariant,QVariant(-1)))) return 952;
    settle();
    auto cue=[&](int at,QString line){
        auto edit=[&](const char* name,QVariant value){
            return QMetaObject::invokeMethod(dlg,"update",Q_ARG(QVariant,QVariant(name)),Q_ARG(QVariant,value));
        };
        return QMetaObject::invokeMethod(dlg,"append",Q_ARG(QVariant,QVariant("subtitle"))) &&
            edit("begin",at) && edit("end",at+62) && edit("text",line) && edit("size",56);
    };
    if (!note("字幕",cue(12,"把清晨，留给一杯咖啡") && cue(177,"慢一点，让香气再停留一会儿")) ||
        !capture("04-captions.png")) return 953;
    if (!note("确认字幕",click(lookup(root,"confirmRealCaptions")) &&
        QJsonDocument::fromJson(backend.captionData().toUtf8()).array().size()==2)) return 954;
    if (!note("配乐入轨",backend.dropOnTimeline(bed,0,"A3"))) return 955;
    auto music=key(3,0);
    backend.selectClip(music);
    if (!note("配乐裁尾",backend.trimSelected(0,head,music,backend.revision(),project)) ||
        !note("配乐淡变",backend.setMix(false,music,-3,0,false,8,27))) return 956;
    const auto rev=backend.revision();
    const auto activity=backend.duckMusic(music,"A2",8,6,rev,false);
    if (!note("对白避让",!activity.isEmpty() && backend.duckMusic(music,"A2",8,6,rev,true)==activity)) return 957;
    if (!capture("05-audio.png")) return 958;
    auto* lane=lookup(root,"timelineTrack.A3");
    auto* pane=lane?qobject_cast<QQuickItem*>(lane->property("trackPane").value<QObject*>()):nullptr;
    if (pane) note(QString("A3 y=%1 h=%2 view=%3 scroll=%4 max=%5")
        .arg(lane->mapToItem(pane,{0,0}).y()).arg(lane->height()).arg(pane->height())
        .arg(pane->property("contentY").toDouble()).arg(pane->property("maxY").toDouble()));
    if (!note("配乐所在轨道可见",pane && lane->mapToItem(pane,{0,0}).y()>=-1 &&
        lane->mapToItem(pane,{0,lane->height()}).y()<=pane->height()+1)) return 975;
    auto* transition=win->findChild<QObject*>("transitionEditor");
    for (int i=0;i<2;++i) {
        backend.selectClip(key(0,i));
        backend.setPlayhead(i?245:80);
        if (!transition || !QMetaObject::invokeMethod(transition,"open")) return 959;
        settle();
        auto* count=lookup(root,"transitionFrameCount");
        if (!count || !count->setProperty("text",QString::number(i?12:10)) ||
            (i==0 && !capture("06-transition.png"))) return 960;
        const auto old=backend.revision();
        if (!note("叠化",click(lookup(root,"transitionApply")) && backend.revision()==old+1)) return 961;
    }
    if (!note("撤销重做",backend.undo() && backend.redo())) return 962;
    backend.setPlayhead(80);
    backend.activateMonitor("program");
    backend.togglePlay();
    settle();settle();
    if (!note("播放至 "+QString::number(backend.playhead()),backend.playhead()>80)) return 976;
    backend.pause();
    auto before=backend.sequenceJson();
    if (!note("重开",backend.openProject(project) && doc()==QJsonDocument::fromJson(before.toUtf8()).object())) return 963;
    backend.setPlayhead(189);
    if (!capture("07-reopened.png") || !note("字幕侧车",backend.exportCaptions(backend.captionData(),"srt",home.filePath("杯中清晨.srt")))) return 964;
    auto* render=win->findChild<QObject*>("renderDialog");
    if (!render || !QMetaObject::invokeMethod(render,"open")) return 965;
    settle();
    if (!waitUntil(backend,[&]{return !render->property("probing").toBool();},20000) || !capture("08-delivery.png")) return 966;
    QVariant options;
    if (!QMetaObject::invokeMethod(render,"settings",Q_RETURN_ARG(QVariant,options))) return 967;
    const auto settings=options.canConvert<QJSValue>()?options.value<QJSValue>().toVariant().toMap():options.toMap();
    QMetaObject::invokeMethod(render,"close");
    if (!note("导出入队",backend.exportMediaFile(home.filePath("杯中清晨.mp4"),false,settings))) return 968;
    if (!capture("09-queued.png") || !waitUntil(backend,[&]{return !backend.exporting();},180000)) return 969;
    const auto jobs=backend.exportJobs();
    if (!note("交片",!jobs.isEmpty() && jobs.first().toMap()["state"]=="done")) return 970;
    return capture("10-done.png")?0:971;
}
