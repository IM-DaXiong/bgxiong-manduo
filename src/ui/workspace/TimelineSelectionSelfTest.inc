// Real shortcuts and pointer events on an isolated 24 fps A/V timeline.
// Input: a clip with at least three seconds of picture and audio.
if (arguments.contains("--self-test-timeline-selection")) {
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    QTemporaryDir tmp;
    if (!win || !tmp.isValid() ||
        !backend.createProject(tmp.filePath("timeline"),"selection","Selection",640,360,24,1) ||
        !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1"))
        return 961;
    auto settle=[&] {
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed()<90) app.processEvents(QEventLoop::AllEvents,15);
    };
    win->resize(1480,900);
    win->show();
    win->requestActivate();
    backend.activateMonitor("program");
    for (const int frame:{24,48}) {
        backend.setPlayhead(frame);
        backend.selectRange({},0,INT_MAX,false);
        if (!backend.splitAtPlayhead()) return 962;
    }
    backend.selectClip({});
    settle();
    const auto seq=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    auto ids=[&](const QString& kind) {
        QStringList result;
        const auto tracks=seq[kind].toArray();
        if (!tracks.isEmpty())
            for (const auto& c:tracks.first().toObject()["clips"].toArray())
                result<<c.toObject()["clipId"].toString();
        return result;
    };
    const auto v=ids("videoTracks"), a=ids("audioTracks");
    if (v.size()!=3 || a.size()!=3) return 963;
    auto matches=[&](QStringList expected) {
        auto actual=backend.selectedClips();
        actual.sort();
        expected.sort();
        if (actual==expected && (actual.isEmpty() ? backend.selectedClipId().isEmpty()
                                                   : actual.contains(backend.selectedClipId()))) return true;
        qWarning()<<"timeline selection expected"<<expected<<"actual"<<actual<<"focus"<<backend.selectedClipId();
        return false;
    };
    auto selectFrom=[&](int at,bool left,QStringList expected) {
        const auto revision=backend.revision();
        backend.setPlayhead(at);
        settle();
        Qt::KeyboardModifiers mods=Qt::AltModifier;
        if (left) mods|=Qt::ShiftModifier;
        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
            QKeyEvent key(type,Qt::Key_Y,mods);
            QCoreApplication::sendEvent(win,&key);
        }
        settle();
        return backend.revision()==revision && backend.playhead()==at && matches(expected);
    };
    if (!selectFrom(24,false,{v[1],v[2],a[1],a[2]}) || !selectFrom(24,true,{v[0],a[0]})) return 964;
    if (!selectFrom(36,false,{v[1],v[2],a[1],a[2]}) || !selectFrom(36,true,{v[0],v[1],a[0],a[1]})) return 965;
    if (!selectFrom(0,true,{}) || !selectFrom(0,false,v+a)) return 966;
    if (!backend.setTrackLocked("A1",true) || !selectFrom(24,false,{v[1],v[2]}) ||
        !backend.setTrackLocked("V1",true) || !selectFrom(24,true,{}) ||
        !backend.setTrackLocked("V1",false) || !backend.setTrackLocked("A1",false)) return 967;

    auto item=[&](const QString& name)->QQuickItem* {
        QVector<QQuickItem*> all;
        collectNamed(win->contentItem(),name,all);
        for (auto* i:all) if (i->isVisible()) return i;
        return nullptr;
    };
    auto* timeline=item("timeline");
    if (!timeline) return 968;
    timeline->setProperty("pixelsPerFrame",5.);
    timeline->setProperty("scrollX",0.);
    backend.setPlayhead(0);
    backend.selectClip({});
    settle();
    auto clip=[&](const QString& id){return item("timelineClip."+id);};
    auto drag=[&](QPointF from,QPointF to,Qt::KeyboardModifiers mods,const QString& previewId,QStringList expected,bool cancel=false) {
        const auto revision=backend.revision();
        const auto prior=backend.selectedClips();
        auto mouse=[&](QEvent::Type type,QPointF pos) {
            QMouseEvent event(type,pos,pos,win->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,mods);
            QCoreApplication::sendEvent(win,&event);
        };
        const auto capturedBefore=timeline->property("clipCaptured").toBool();
        mouse(QEvent::MouseButtonPress,from);
        mouse(QEvent::MouseMove,(from+to)/2.);
        mouse(QEvent::MouseMove,to);
        settle();
        auto* hit=clip(previewId);
        const bool visible=item("timelineMarquee")!=nullptr;
        const bool highlighted=hit && hit->property("selected").toBool();
        const bool preview=visible && highlighted && backend.selectedClips()==prior;
        if (cancel) {
            for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                QKeyEvent key(type,Qt::Key_Escape,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&key);
            }
            settle();
        }
        mouse(QEvent::MouseButtonRelease,to);
        settle();
        if (!preview || item("timelineMarquee") || backend.revision()!=revision) {
            qWarning()<<"marquee failed"<<from<<to<<"captured before"<<capturedBefore
                      <<"visible"<<visible<<"highlighted"<<highlighted<<"playhead"<<backend.playhead()
                      <<"selection"<<backend.selectedClips();
            return false;
        }
        return matches(expected);
    };
    auto at=[&](const QString& id,bool top) {
        auto* c=clip(id);
        return c ? c->mapToScene({c->width()/2,top ? 3. : c->height()/2}) : QPointF{};
    };
    if (!drag(at(v[0],true),at(a[1],false),Qt::NoModifier,a[1],{v[0],v[1],a[0],a[1]})) return 969;
    auto* tail=clip(v[2]);
    if (!tail) return 970;
    const auto blank=tail->mapToScene({tail->width()+28,tail->height()/2});
    if (!drag(blank,at(v[1],false),Qt::NoModifier,v[2],{v[1],v[2]})) return 971;
    if (!drag(at(a[0],true),at(a[1],true),Qt::ControlModifier,a[1],{v[1],v[2],a[0],a[1]})) return 972;
    if (!drag(at(v[2],true),at(a[2],false),Qt::NoModifier,a[2],backend.selectedClips(),true)) return 973;
    std::cerr<<"timeline selection: both shortcuts, cut, overlap, empty, locked, upper edge, blank, reverse, Ctrl, Esc passed\n";
    return 0;
}
