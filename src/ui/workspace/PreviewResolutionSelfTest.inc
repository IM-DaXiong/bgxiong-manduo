if (arguments.contains("--self-test-preview-resolution")) {
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    QTemporaryDir tmp;
    if (!win || !tmp.isValid() ||
        !backend.createProject(tmp.filePath("timeline"),"preview","Preview",3840,2160,24,1) ||
        !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1"))
        return 974;
    auto wait=[&](auto ok,int ms=5000) {
        QElapsedTimer timer; timer.start();
        while (!ok() && timer.elapsed()<ms) app.processEvents(QEventLoop::AllEvents,15);
        return ok();
    };
    win->resize(1600,900);
    win->show();
    win->requestActivate();
    backend.activateMonitor("program");
    const auto seq=backend.sequenceJson();
    const auto revision=backend.revision();
    auto hit=[&](QString name) -> QQuickItem* {
        QVector<QQuickItem*> items;
        collectNamed(win->contentItem(),name,items);
        for (auto* i:items) if (i->isVisible() && i->width()>0 && i->isEnabled()) return i;
        return nullptr;
    };
    auto click=[&](QString name) {
        if (!wait([&]{return hit(name)!=nullptr;},1500)) {qWarning()<<"missing"<<name;return false;}
        auto* i=hit(name);
        const auto pt=i->mapToScene(i->boundingRect().center());
        for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent e(type,pt,pt,win->mapToGlobal(pt),Qt::LeftButton,
                type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&e);
        }
        wait([]{return false;},125);
        return true;
    };
    auto sized=[&](int width) {
        const bool ok=wait([&]{return backend.programFrame().size()==QSize(width,width*9/16);});
        qWarning()<<"preview limit"<<backend.previewLimit()<<"output"<<backend.programFrame().size();
        return ok && backend.sequenceJson()==seq && backend.revision()==revision;
    };
    if (!sized(3840)) return 975;
    for (int cap:{2560,1920,1280,0}) {
        if (!click("programPreviewResolution") || !click("programPreviewResolution."+QString::number(cap)) ||
            backend.previewLimit()!=cap || !sized(cap?cap:3840)) return 976;
    }
    backend.setPreviewLimit(1280);
    backend.setPreviewLimit(2560);
    backend.setPreviewLimit(-1);
    if (backend.previewLimit()!=2560 || !sized(2560)) return 977;
    backend.monitorOptions(true,0,0,true);
    backend.togglePlay();
    if (!wait([&]{return backend.playing() && backend.playhead()>=3;})) return 978;
    backend.setPreviewLimit(1280);
    if (!wait([&]{return backend.playing() && backend.programFrame().width()<=1280 && !backend.programFrame().isNull();})) return 979;
    backend.pause();
    if (!sized(1280)) return 980;
    backend.setPreviewLimit(0);
    if (!sized(3840)) return 981;
    std::cerr<<"preview: menu, rapid switching, transport, original and unchanged project passed\n";
    return 0;
}
