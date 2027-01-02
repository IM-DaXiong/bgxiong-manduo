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
    if (!wait([&]{return hit("programNavigation") && win->isActive();})) return 982;
    auto* view=hit("programViewport");
    auto* canvas=hit("programCanvas");
    if (!view || !canvas) return 983;
    auto wheel=[&](int steps) {
        const auto pos=view->mapToScene({view->width()*.65,view->height()*.4});
        QWheelEvent event(pos,win->mapToGlobal(pos),{},QPoint(0,120*steps),
                          Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
        QCoreApplication::sendEvent(win,&event);
    };
    auto pan=[&] {
        auto p=view->mapToScene(view->boundingRect().center());
        const auto before=view->property("panX").toReal();
        for (auto type:{QEvent::MouseButtonPress,QEvent::MouseMove,QEvent::MouseButtonRelease}) {
            if (type==QEvent::MouseMove) p+=QPointF(48,25);
            QMouseEvent event(type,p,p,win->mapToGlobal(p),type==QEvent::MouseMove?Qt::NoButton:Qt::MiddleButton,
                type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::MiddleButton,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&event);
        }
        return std::abs(view->property("panX").toReal()-before-48)<.01;
    };
    auto keyZ=[&](Qt::KeyboardModifiers mods=Qt::NoModifier) {
        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
            QKeyEvent key(type,Qt::Key_Z,mods);
            QCoreApplication::sendEvent(win,&key);
        }
    };
    auto fits=[&] {
        keyZ();
        return view->property("zoom").toReal()==1 && !view->property("panX").toReal() &&
            !view->property("panY").toReal() && !hit("resetProgramView") &&
            std::abs(canvas->x()*2+canvas->width()-view->width())<.01 &&
            std::abs(canvas->y()*2+canvas->height()-view->height())<.01 &&
            std::abs(canvas->width()-std::min(view->width(),view->height()*16/9))<.01 &&
            backend.sequenceJson()==seq && backend.revision()==revision;
    };
    const auto head=backend.playhead();
    wheel(3);
    const auto zoom=view->property("zoom").toReal();
    if (zoom<=1 || !hit("resetProgramView")) return 984;
    for (auto mod:{Qt::ShiftModifier,Qt::AltModifier}) {
        keyZ(mod);
        if (view->property("zoom").toReal()!=zoom) return 985;
    }
    QVector<QQuickItem*> clocks;
    collectNamed(hit("programMonitor"),"monitorClock",clocks);
    auto* clock=clocks.value(0);
    if (!clock) return 986;
    clock->forceActiveFocus();
    keyZ();
    if (win->property("shortcutOk").toBool() || view->property("zoom").toReal()!=zoom) return 987;
    view->forceActiveFocus();
    if (!fits()) return 988;
    wheel(-3);
    if (view->property("zoom").toReal()>=1 || !fits()) return 989;
    if (!pan() || !fits()) return 990;
    wheel(2);
    if (!pan() || !fits() || backend.playhead()!=head || backend.previewLimit()!=0) return 991;
    qInfo()<<"program fit: zoom in/out, pan, combined, modified Z and text focus passed";
    for (int cap:{2560,1920,1280,0}) {
        if (cap==2560) wheel(2);
        if (!click("programPreviewResolution")) return 976;
        if (cap==2560) {
            keyZ();
            if (view->property("zoom").toReal()<=1) return 992;
        }
        if (!click("programPreviewResolution."+QString::number(cap)) ||
            backend.previewLimit()!=cap || !sized(cap?cap:3840)) return 976;
        if (cap==2560 && (!fits() || backend.previewLimit()!=cap)) return 993;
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
