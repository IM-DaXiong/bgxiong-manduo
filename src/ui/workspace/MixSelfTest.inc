if (arguments.contains("--self-test-cut4-mix")) {
    if (!backend.openProject(QDir(layoutOut).filePath("gui-mix"))) return 761;
    backend.selectClip("music");
    const int rev=backend.revision();
    const auto preview=backend.duckMusic("music","A1",12,3,rev,false);
    if (preview.isEmpty() || preview.first().toMap()["db"].toDouble()!=-12 || backend.revision()!=rev ||
        backend.duckMusic("music","A1",12,3,rev,true)!=preview || backend.revision()!=rev+1 ||
        !backend.duckMusic("music","A1",12,3,rev,true).isEmpty() || !backend.undo() ||
        backend.sequenceJson().contains("\"duck\"")) return 762;
    bool ready=false;
    QVariantList asyncPoints;
    auto connection=QObject::connect(&backend,&Backend::duckPreviewReady,&backend,
        [&](QVariantList p,QString){ready=true;asyncPoints=p;});
    backend.selectClip("music");
    backend.previewDuck("music","A1",9,5,backend.revision());
    if (!waitUntil(backend,[&]{return ready;},5000)) return 763;
    QObject::disconnect(connection);
    if (asyncPoints.isEmpty() || !backend.applyDuck("music",backend.revision(),false)) return 764;
    auto* panel=win->findChild<QObject*>("mixerDialog");
    if (!panel || !QMetaObject::invokeMethod(panel,"open")) return 765;
    settle();
    backend.activateMonitor("program");
    backend.monitorOptions(true,0,100,false);
    backend.setPlayhead(8);
    backend.togglePlay();
    auto level=[&](const QString& id,int side){
        return backend.mixLevels().value(id).toList().value(side).toDouble();
    };
    if (!waitUntil(backend,[&]{return level("A1",0)>.01 && level("A2",0)>.003 && level("A3",1)>.01;},3500)
        || level("A1",1)>.001 || level("A3",0)>.001) return 766;
    auto* fader=lookup(root,"mixGain-master");
    auto before=backend.revision();
    if (!fader) return 767;
    auto p=fader->mapToScene({7.+(fader->width()-14)*.80,fader->height()/2});
    auto q=fader->mapToScene({7.+(fader->width()-14)*.75,fader->height()/2});
    pointer(QEvent::MouseButtonPress,p);
    pointer(QEvent::MouseMove,q);
    settle();
    if (backend.revision()!=before || !backend.playing()) return 768;
    pointer(QEvent::MouseButtonRelease,q);
    settle();
    if (backend.revision()!=before+1 || !backend.playing() || !capture("mixer.png")) return 769;
    const auto master=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["masterGainDb"].toDouble();
    if (std::abs(master+6.)>.5) return 770;
    for (const auto& track:QStringList{"A1","A2","A3"}) {
        auto change=[&](const QString& field,int value) {
            return backend.mixerEdit(track,field,value,backend.revision(),true) && backend.playing();
        };
        if (!change("solo",1)) return 771;
        if (!waitUntil(backend,[&] {
            for (const auto& id:QStringList{"A1","A2","A3"}) {
                auto peak=std::max(level(id,0),level(id,1));
                if ((id==track && peak<.003) || (id!=track && peak>.001)) return false;
            }
            return true;
        },1500)) return 772;
        if (!change("mute",1) || !waitUntil(backend,[&]{
            return std::max(level(track,0),level(track,1))<.001;
        },1500) || !change("mute",0) || !change("solo",0)) return 773;
    }
    const auto reference=QDir(layoutOut).filePath("full-monitor.wav");
    const auto silenced=QDir(layoutOut).filePath("silent-monitor.wav");
    if (!backend.exportMediaFile(reference)) return 776;
    backend.monitorOptions(true,0,100,true);
    if (!waitUntil(backend,[&]{return level("A3",1)>.01 && backend.rightPeak()<.001;},1700)) return 774;
    if (!backend.exportMediaFile(silenced)) return 777;
    backend.pause();
    if (!backend.mixLevels().isEmpty()) return 775;
    if (!waitUntil(backend,[&]{return !backend.exporting();},60000) ||
        QFileInfo(reference).size()<48000 || QFileInfo(reference).size()!=QFileInfo(silenced).size()) return 778;
    return 0;
}
