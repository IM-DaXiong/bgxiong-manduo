if (arguments.contains("--self-test-image-drop")) {
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    QTemporaryDir tmp;
    const QSize size=arguments.contains("--uhd") ? QSize(3840,2160) : QSize(1920,1080);
    if (!win || !tmp.isValid() ||
        !backend.createProject(tmp.filePath("timeline"),"drop","Drop",size.width(),size.height(),24,1)) return 1001;
    win->resize(1600,900);
    win->show();
    win->requestActivate();
    auto wait=[&](auto ok,int ms=5000) {
        QElapsedTimer timer; timer.start();
        while (!ok() && timer.elapsed()<ms) app.processEvents(QEventLoop::AllEvents,4);
        return ok();
    };
    auto settle=[&]{wait([]{return false;},180);};
    if (arguments.contains("--dense") && (!backend.importFiles({arguments.last()}) ||
        !backend.seedDragFixture(300))) return 1002;
    auto item=[&](QString name,QString id={}) -> QQuickItem* {
        QVector<QQuickItem*> items;
        collectNamed(win->contentItem(),name,items);
        for (auto* i:items) if (i->isVisible() && i->width()>0 &&
            (id.isEmpty() || i->property("assetId")==id)) return i;
        return nullptr;
    };
    auto* timeline=item("timeline");
    if (!timeline) return 1003;
    auto clips=[&] {
        return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()
            ["videoTracks"].toArray().first().toObject()["clips"].toArray();
    };
    auto pointer=[&](QEvent::Type type,QPointF pos) {
        QMouseEvent e(type,pos,pos,win->mapToGlobal(pos),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                      type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QCoreApplication::sendEvent(win,&e);
    };
    for (int i=0;i<2;++i) {
        const auto path=tmp.filePath(QString("image%1.png").arg(i));
        QImage image(i?QSize(6000,4000):QSize(480,270),QImage::Format_RGB32);
        image.fill(i?Qt::green:Qt::red);
        if (!image.save(path) || !backend.importFiles({path})) return 1004;
        const auto id=backend.selectedAssetId();
        backend.selectAsset({});
        timeline->setProperty("pixelsPerFrame",1.5);
        timeline->setProperty("snapEnabled",false);
        timeline->setProperty("scrollX",0.);
        settle();
        auto* tile=item("binAsset",id);
        auto* row=item("timelineTrack.V1");
        if (!tile || !row) return 1005;
        const int frame=24+240*i;
        const auto from=tile->mapToScene(tile->boundingRect().center());
        const auto to=row->mapToScene({timeline->property("nameWidth").toDouble()+frame*1.5,row->height()*.5});
        const auto revision=backend.revision();
        for (bool cancel:{true,false}) {
            QElapsedTimer elapsed; elapsed.start();
            pointer(QEvent::MouseButtonPress,from);
            pointer(QEvent::MouseMove,from+QPointF(15,0));
            const auto start=elapsed.restart();
            for(int j=1;j<=10;++j) pointer(QEvent::MouseMove,from+(to-from)*j/10.);
            const auto motion=elapsed.restart();
            if (!wait([&]{return timeline->property("showingDrop").toBool();},1500)) return 1006;
            const auto ghost=elapsed.restart();
            if (cancel) {
                pointer(QEvent::MouseButtonRelease,from);
                settle();
                if (backend.revision()!=revision || timeline->property("showingDrop").toBool()) return 1007;
                continue;
            }
            pointer(QEvent::MouseButtonRelease,to);
            const auto release=elapsed.elapsed();
            if (!wait([&]{return backend.revision()!=revision;},10000)) return 1008;
            const auto commit=elapsed.elapsed();
            const auto result=clips();
            const auto last=result.last().toObject();
            if (result.size()!=i+1 || backend.revision()!=revision+1 || last["assetVersionId"].toString()!=id ||
                last["timeline"].toObject()["begin"].toInt()!=frame ||
                !wait([&]{return item("timelineClip."+last["clipId"].toString())!=nullptr;})) return 1009;
            const auto visible=elapsed.elapsed();
            const bool picture=wait([&]{
                const auto img=backend.programFrame();
                if (img.isNull()) return false;
                const auto c=img.pixelColor(img.width()/2,img.height()/2);
                return i ? c.green()>180 && c.red()<60 : c.red()>180 && c.green()<60;
            },10000);
            qWarning()<<"image-drop-ms"<<image.size()<<"start/motion/ghost"<<start<<motion<<ghost
                <<"release/commit/item/picture"<<release<<commit<<visible<<elapsed.elapsed()<<picture;
            if (!picture || backend.programFrame().size()!=size || backend.playhead()!=frame ||
                backend.selectedAssetId()!=id || !wait([&]{return backend.sourceFrame().size()==image.size();}) ||
                last["timeline"].toObject()["end"].toInt()!=frame+72 ||
                !backend.undo() || clips().size()!=i || !backend.redo() || clips()!=result) return 1010;
            settle();
        }
    }
    const auto expected=clips();
    if (!backend.openProject(tmp.filePath("timeline")) || clips()!=expected) return 1011;
    return 0;
}
