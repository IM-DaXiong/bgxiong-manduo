// Exercise the actual clip MouseArea, drop feedback and deferred commit.
// The input needs one video stream and an associated audio stream.
if (arguments.contains("--self-test-alt-copy")) {
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    QTemporaryDir tmp;
    if (!win || !tmp.isValid() ||
        !backend.createProject(tmp.filePath("timeline"),"copy","Copy",640,360,24,1) ||
        !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1"))
        return 991;
    auto sequence=[&] {return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
    if (sequence()["videoTracks"].toArray().size()<2 && !backend.addVideoTrack()) return 992;
    auto clips=[](const QJsonObject& seq,QString track) {
        for (const auto& t:seq[track.startsWith("V")?"videoTracks":"audioTracks"].toArray())
            if (t.toObject()["trackId"].toString()==track) return t.toObject()["clips"].toArray();
        return QJsonArray{};
    };
    const auto initial=sequence();
    if (clips(initial,"V1").size()!=1 || clips(initial,"A1").size()!=1) return 993;
    const auto id=clips(initial,"V1").first().toObject()["clipId"].toString();
    const auto sound=clips(initial,"A1").first().toObject()["clipId"].toString();
    backend.selectClip(id);
    if (!backend.setSelectionColor("red") || !backend.setTimelineGain(sound,-6,backend.revision())) return 994;
    const auto original=sequence();
    const auto video=clips(original,"V1").first().toObject(), audio=clips(original,"A1").first().toObject();
    const int length=video["timeline"].toObject()["end"].toInt();
    if (length<24 || video["linkGroupId"].toString().isEmpty()) return 995;
    const int target=length+17;
    auto sameTracks=[](const QJsonObject& a,const QJsonObject& b) {
        return a["videoTracks"]==b["videoTracks"] && a["audioTracks"]==b["audioTracks"];
    };
    auto item=[&](const QString& name)->QQuickItem* {
        QVector<QQuickItem*> all;
        collectNamed(win->contentItem(),name,all);
        for (auto* i:all) if (i->isVisible()) return i;
        return nullptr;
    };
    auto settle=[&] {
        QElapsedTimer timer; timer.start();
        while (timer.elapsed()<100) app.processEvents(QEventLoop::AllEvents,15);
    };
    win->resize(1480,900);
    win->show();
    win->requestActivate();
    if (!waitUntil(backend,[&]{return win->isActive();},3000)) return 1005;
    backend.activateMonitor("program");
    settle();
    auto* timeline=item("timeline");
    if (!timeline) return 996;
    const double scale=180./length;
    timeline->setProperty("pixelsPerFrame",scale);
    timeline->setProperty("scrollX",0.);
    timeline->setProperty("snapEnabled",false);
    enum class Drag { Copy, Reject, Cancel, Move };
    auto drag=[&](QString dest,int frame,Drag kind,bool fromAudio=false) {
        backend.selectClip({});
        settle();
        const auto grabbed=fromAudio?sound:id;
        auto* source=item("timelineClip."+grabbed);
        auto* row=item("timelineTrack."+dest);
        if (!source || !row) {qWarning()<<"missing drag items"<<id<<dest;return false;}
        const auto before=sequence();
        const auto rev=backend.revision();
        const auto origin=source->mapToScene({0,0});
        const auto from=source->mapToScene({source->width()*.35,source->height()*(fromAudio ? .75 : .5)});
        const QPointF to(from.x()+frame*scale,row->mapToScene({0,row->height()/2}).y());
        auto mouse=[&](QEvent::Type type,QPointF p) {
            QMouseEvent event(type,p,p,win->mapToGlobal(p),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,
                kind==Drag::Move || type==QEvent::MouseButtonRelease ? Qt::NoModifier : Qt::AltModifier);
            QCoreApplication::sendEvent(win,&event);
        };
        mouse(QEvent::MouseButtonPress,from);
        mouse(QEvent::MouseMove,(from+to)/2.);
        mouse(QEvent::MouseMove,to);
        settle();
        auto* ghost=item("timelineDragGhost");
        auto* held=item("timelineClip."+grabbed);
        const bool allowed=kind!=Drag::Reject;
        const bool preview=timeline->property("showingDrop").toBool() && ghost && ghost->opacity()>0 &&
            ghost->opacity()<1 && ghost->property("allowed").toBool()==allowed &&
            std::abs(ghost->mapToScene({0,0}).x()-origin.x()-frame*scale)<1 &&
            std::abs(ghost->width()-length*scale)<1 && held && held->mapToScene({0,0})==origin &&
            (!allowed || item("pairedAudioDrop")) && backend.revision()==rev && sameTracks(before,sequence());
        if (!preview) qWarning()<<"bad drag preview"<<dest<<from<<to<<origin<<ghost
                                <<(ghost && ghost->property("allowed").toBool())<<held
                                <<(held ? held->mapToScene({0,0}) : QPointF{})<<item("pairedAudioDrop");
        if (kind==Drag::Cancel) {
            for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                QKeyEvent key(type,Qt::Key_Escape,fromAudio ? Qt::AltModifier : Qt::NoModifier);
                QCoreApplication::sendEvent(win,&key);
            }
        }
        mouse(QEvent::MouseButtonRelease,to);
        const bool commit=kind==Drag::Copy || kind==Drag::Move;
        if (!waitUntil(backend,[&]{return !timeline->property("showingDrop").toBool() &&
                                   !timeline->property("clipCaptured").toBool();},3000)) return false;
        settle();
        if (!preview || backend.revision()!=rev+(commit?1:0)) {
            qWarning()<<"drag result"<<dest<<frame<<rev<<backend.revision()<<backend.statusText();
            return false;
        }
        return commit || sameTracks(before,sequence());
    };
    auto copyMatches=[&](QString dest) {
        const auto after=sequence();
        const auto v=clips(after,dest), a=clips(after,"A1");
        if (clips(after,"V1").size()!=(dest=="V1"?2:1) || clips(after,"V2").size()!=(dest=="V2"?1:0) ||
            a.size()!=2 || clips(after,"V1").first().toObject()!=video || a.first().toObject()!=audio) return false;
        const auto picture=v.last().toObject(), partner=a.last().toObject();
        const auto range=picture["timeline"].toObject();
        const auto group=picture["linkGroupId"].toString();
        return range["begin"].toInt()==target && range["end"].toInt()==target+length &&
            picture["timeline"]==partner["timeline"] && !group.isEmpty() &&
            group!=video["linkGroupId"].toString() && group==partner["linkGroupId"].toString() &&
            picture["clipId"].toString()!=id && partner["clipId"].toString()!=sound &&
            picture["assetVersionId"]==video["assetVersionId"] && picture["sourceStart"]==video["sourceStart"] &&
            picture["sourceEnd"]==video["sourceEnd"] && picture["labelColor"]==video["labelColor"] &&
            picture["transform"]==video["transform"] && partner["audio"]==audio["audio"];
    };
    if (!drag("V1",length/2,Drag::Reject) || !drag("A1",target,Drag::Reject) ||
        !drag("V1",target,Drag::Cancel)) return 997;
    if (!backend.setTrackLocked("V2",true) || !drag("V2",target,Drag::Reject) ||
        !backend.setTrackLocked("V2",false)) return 998;
    if (!drag("V1",target,Drag::Copy) || !copyMatches("V1")) return 999;
    const auto copied=sequence();
    if (!backend.undo() || !sameTracks(original,sequence()) || !backend.redo() ||
        !sameTracks(copied,sequence()) || !backend.undo()) return 1000;
    if (!drag("V2",target,Drag::Copy) || !copyMatches("V2") || !backend.undo()) return 1001;
    if (!drag("A1",target,Drag::Cancel,true) || !drag("A1",target,Drag::Copy,true) || !copyMatches("V1") || !backend.undo()) return 1004;
    if (!drag("V1",target,Drag::Move)) return 1002;
    const auto moved=sequence();
    for (const auto& track:QStringList{"V1","A1"}) {
        const auto lane=clips(moved,track);
        if (lane.size()!=1 || lane.first().toObject()["clipId"].toString()!=(track=="V1"?id:sound) ||
            lane.first().toObject()["timeline"].toObject()["begin"].toInt()!=target) return 1003;
    }
    std::cerr<<"Alt drag: ghost, A/V copy, cross-track, overlap, type, lock, Esc, history and move passed\n";
    return 0;
}
