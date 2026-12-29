if (arguments.contains("--self-test-cut4-ab-review")) {
    if (!backend.openProject(QDir(layoutOut).filePath("pair"))) return 901;
    auto read=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
    auto clips=[&](QString kind){return read()[kind].toArray().first().toObject()["clips"].toArray();};
    auto selectPair=[&]{backend.selectRange({"V1","A1"},0,100,false);};
    auto fx=[](const QJsonObject& clip){return clip["transform"].toObject()["transition"].toObject();};
    backend.activateMonitor("program");
    backend.scrubMonitor(true,44,true);
    if (!waitUntil(backend,[&]{
        auto frame=backend.programFrame();
        if (frame.isNull()) return false;
        auto pixel=frame.pixelColor(frame.width()/2,frame.height()/2);
        return pixel.red()>65 && pixel.blue()>65 && pixel.green()<55;
    },5500)) return 902;
    if (!backend.programFrame().save(QDir(layoutOut).filePath("scrub44.png"))) return 903;
    backend.scrubMonitor(true,44,false);
    selectPair();
    const auto initial=read();
    const int rev=backend.revision();
    if (!backend.invokeAction("edit.duplicate") || backend.revision()!=rev+1) return 904;
    auto video=clips("videoTracks"),audio=clips("audioTracks");
    if (video.size()!=4 || audio.size()!=4) return 905;
    const auto copied=video.at(2).toObject();
    const auto copyId=copied["clipId"].toString();
    if (copyId=="a" || fx(copied)["incoming"]!=video.at(3).toObject()["clipId"] ||
        fx(copied)["id"]==fx(video.first().toObject())["id"] ||
        fx(copied)["id"]!=fx(audio.at(2).toObject())["id"] ||
        copied["linkGroupId"]!=audio.at(2).toObject()["linkGroupId"] ||
        copied["linkGroupId"]==video.first().toObject()["linkGroupId"]) return 906;
    auto marks=read()["markers"].toArray(),cues=read()["captions"].toArray();
    if (marks.size()!=2 || cues.size()!=2 || marks.last().toObject()["frame"].toInt()!=112 ||
        marks.last().toObject()["clipId"].toString()!=copyId ||
        cues.last().toObject()["clipId"].toString()!=copyId || cues.last().toObject()["begin"].toInt()!=110 ||
        cues.last().toObject()["id"]==cues.first().toObject()["id"]) return 907;
    if (!backend.undo() || read()["captions"]!=initial["captions"] || read()["markers"]!=initial["markers"]) return 908;
    if (!backend.setMarker(112,"fixed","fixed")) return 909;
    selectPair();
    const auto fixed=backend.sequenceJson();
    if (backend.invokeAction("edit.duplicate") || fixed!=backend.sequenceJson() || !backend.undo()) return 910;
    backend.selectClip("a");
    if (!backend.invokeAction("edit.copy")) return 911;
    backend.setPlayhead(20);
    if (!backend.pasteToTrack("V1",true)) return 912;
    auto pushed=read()["captions"].toArray();
    if (pushed.size()!=3 || read()["markers"].toArray().size()!=2) return 913;
    QMap<int,int> intervals;
    for (const auto& item:pushed) {
        auto c=item.toObject();
        intervals[c["begin"].toInt()]=c["end"].toInt();
    }
    if (intervals[10]!=20 || intervals[30]!=50 || intervals[70]!=80 || !backend.undo()) return 914;
    selectPair();
    if (!backend.invokeAction("edit.cut") || !read()["captions"].toArray().isEmpty() ||
        !read()["markers"].toArray().isEmpty()) return 915;
    backend.setPlayhead(0);
    if (!backend.invokeAction("edit.paste")) return 916;
    video=clips("videoTracks");
    if (video.size()!=2 || fx(video.first().toObject())["incoming"]!=video.last().toObject()["clipId"] ||
        read()["captions"].toArray().size()!=1 || read()["markers"].toArray().size()!=1 ||
        !backend.undo() || !backend.undo()) return 917;
    backend.selectClip("b");
    if (!backend.setSoundOffset("start",12,backend.revision(),false)) return 925;
    if (!backend.trimSelected(50,90,"b",backend.revision(),backend.projectPath())) return 929;
    auto trimmed=clipRanges(backend.sequenceJson());
    if (trimmed["b"].first!=50 || trimmed["b-source-audio"].first!=62 || trimmed["b"].second!=90 ||
        trimmed["b-source-audio"].second!=90 || !backend.undo()) return 930;
    if (!backend.setTrackLocked("A1",true)) return 931;
    backend.selectClip("b");
    backend.setPlayhead(55);
    const auto locked=backend.sequenceJson();
    if (backend.splitAtPlayhead() || backend.sequenceJson()!=locked || !backend.undo()) return 926;
    backend.selectClip("b");
    backend.setPlayhead(75);
    if (!backend.splitAtPlayhead()) return 927;
    auto ranges=clipRanges(backend.sequenceJson());
    if (ranges["b"].first!=50 || ranges["b-source-audio"].first!=62 || ranges["b"].second!=75 ||
        ranges["b-source-audio"].second!=75 || !backend.undo() || !backend.undo()) return 928;
    backend.selectAsset("multi");
    if (!backend.chooseAudioRoute(true,"multi",backend.revision(),1,"right")) return 918;
    backend.setSourcePlayhead(0);
    if (!backend.setMarkIn()) return 919;
    backend.setSourcePlayhead(74);
    if (!backend.setMarkOut()) return 920;
    for (const auto& mode:QStringList{"video","av","audio"}) {
        backend.selectClip("a");
        if (!backend.replaceSelected(mode)) return 921;
        auto sound=clips("audioTracks").first().toObject();
        auto params=sound["audio"].toObject();
        if (mode=="video") {
            if (sound!=initial["audioTracks"].toArray().first().toObject()["clips"].toArray().first().toObject())
                return 922;
        } else if (params["audioStreamIndex"].toInt()!=1 || params["channel"].toString()!="right" ||
                   params["gainDb"].toDouble()!=-2 || sound["assetVersionId"].toString()!="multi") return 923;
        if (mode!="audio" && !backend.undo()) return 924;
    }
    return 0;
}
