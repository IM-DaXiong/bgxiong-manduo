                if (arguments.contains("--self-test-gain-keys")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-keys")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control}) ||
                        !backend.dropOnTimeline(backend.selectedAssetId(),0,"A2")) return 541;
                    const auto video=tracks("videoTracks");
                    const auto reference=tracks("audioTracks").at(1).toObject();
                    const auto original=clip();
                    auto keys=[&]{return clip()["transform"].toObject()["keys"].toArray();};
                    auto keyItem=[&](int i){return lookup(root,"timelineGainKey."+id+"."+QString::number(i));};
                    auto failed=[&](int code){
                        std::cerr<<"gain keys "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(keys()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("keys-failure-%1.png").arg(code));
                        return code;
                    };
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.setPlayhead(0);
                    backend.selectClip(id);
                    settle();
                    const int frames[]={24,48,168,192};
                    for (int i=0;i<4;++i) {
                        auto* item=lookup(root,"timelineClip."+id);
                        if (!item) return failed(542);
                        const auto p=item->mapToScene({frames[i]*2.,item->height()/2});
                        const auto before=backend.revision();
                        pointer(QEvent::MouseMove,p);
                        pointer(QEvent::MouseButtonPress,p);
                        pointer(QEvent::MouseButtonRelease,p);
                        // Qt delivers the second press to the grabber before the double click.
                        pointer(QEvent::MouseButtonPress,p);
                        pointer(QEvent::MouseButtonDblClick,p);
                        pointer(QEvent::MouseButtonRelease,p);
                        settle();
                        const auto list=keys();
                        std::cout<<"add at "<<frames[i]<<" keys "<<list.size()<<" revision "<<backend.revision()
                                 <<" marker "<<bool(keyItem(i))<<std::endl;
                        if (backend.revision()!=before+1 || list.size()!=i+1 || !keyItem(i) ||
                            list[i].toObject()["frame"].toInt()!=frames[i] ||
                            list[i].toObject()["gainDb"].toDouble(1)!=0) return failed(543);
                    }
                    const auto unity=clip();
                    auto center=[&](int index){
                        auto* item=keyItem(index);
                        return item?item->mapToScene({item->width()/2,item->height()/2}):QPointF{};
                    };
                    const auto del=center(1);
                    for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
                        QMouseEvent event(type,del,del,win->mapToGlobal(del),Qt::RightButton,
                            type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::RightButton,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                        app.processEvents();
                    }
                    settle();
                    if (keys().size()!=3 || keys()[1].toObject()["frame"].toInt()!=168 ||
                        !backend.undo() || clip()!=unity) return failed(544);
                    backend.selectClip(id);
                    settle();
                    auto* second=keyItem(1);
                    if (!second || !drag(second,second->width()/2,second->width()/2+16) ||
                        keys()[1].toObject()["frame"].toInt()!=56 || !backend.undo() || clip()!=unity)
                        return failed(545);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    settle();
                    const auto revision=backend.revision();
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("keys.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(546);
                    bool restarted=false;
                    QObject guard;
                    QObject::connect(&backend,&Backend::playingChanged,&guard,[&]{restarted=true;});
                    QJsonArray events;
                    auto record=[&](QString name,qint64 at,double db,qint64 until=0){
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",db}});
                        auto last=at;
                        const auto pos=backend.playhead();
                        bool continuous=true;
                        const bool done=waitUntil(backend,[&]{
                            const auto now=backend.deviceSamples();
                            if (now<last || restarted || !backend.playing()) continuous=false;
                            last=now;
                            return !continuous || now>=(until?until:at+21600);
                        },10000);
                        std::cout<<name.toStdString()<<" samples "<<at<<" -> "<<last<<" gain "<<db<<std::endl;
                        return done && continuous && backend.playhead()>pos;
                    };
                    if (!record("unity",backend.deviceSamples(),0,110400)) return failed(547);
                    double lower=0;
                    for (int step=0;step<3;++step) {
                        const auto before=clip();
                        const auto rev=backend.revision();
                        const int index=step==2?2:1;
                        const auto p=center(index), q=p+QPointF(0,8);
                        if (p.isNull()) return failed(548);
                        pointer(QEvent::MouseMove,p);
                        pointer(QEvent::MouseButtonPress,p);
                        const auto at=backend.deviceSamples();
                        pointer(QEvent::MouseMove,q);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return failed(549);
                        const auto db=label->property("text").toString().section(' ',0,0).toDouble();
                        if (db>-2 || (step==2 && db!=lower) ||
                            !record(step==0?"pull":step==1?"lower":"lowerPair",at,db) ||
                            backend.revision()!=rev || clip()!=before) return failed(550);
                        const auto release=backend.deviceSamples();
                        if (step==0) for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                        pointer(QEvent::MouseButtonRelease,q);
                        if (!step) {
                            if (!record("cancel",release,0) || backend.revision()!=rev || clip()!=unity)
                                return failed(551);
                            continue;
                        }
                        lower=db;
                        if (!record(step==1?"commit":"commitPair",release,db,step==2?441600:0) ||
                            backend.revision()!=rev+1 || keys().size()!=4) return failed(552);
                        for (int i=0;i<4;++i) {
                            const auto k=keys()[i].toObject();
                            if (k["frame"].toInt()!=frames[i] || k["gainDb"].toDouble(1)!=(i>0 && i<=index?db:0))
                                return failed(553);
                        }
                    }
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("key-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 554;
                    file.close();
                    if (backend.revision()!=revision+2 || tracks("videoTracks")!=video ||
                        tracks("audioTracks").at(1).toObject()!=reference || clip()["audio"]!=original["audio"] ||
                        !capture("keys.png")) return failed(555);
                    const auto output=QDir(layoutOut).filePath("keys.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(556);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("keys-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved)
                        return failed(557);
                    backend.selectClip(id);
                    backend.setPlayhead(96);
                    settle();
                    const auto four=clip();
                    if (!keyItem(3) || !click(lookup(root,"timelineAddGainKey")) || keys().size()!=5 ||
                        keys()[2].toObject()["frame"].toInt()!=96 || keys()[2].toObject()["gainDb"].toDouble()!=lower ||
                        !backend.undo() || clip()!=four) return failed(558);
                    backend.selectClip(id);
                    if (!backend.trimSelected(36,216,id)) return failed(559);
                    settle();
                    auto* trimmed=lookup(root,"timelineClip."+id);
                    if (!trimmed || !keyItem(0) || keyItem(3) || keys().size()!=4 ||
                        std::abs(trimmed->mapFromScene(center(0)).x()-trimmed->width()*12/180) > .6)
                        return failed(560);
                    const auto stale=backend.revision();
                    if (!backend.undo() || clip()!=four || !backend.timelineGainKeys(id,stale,"remove",48,0,0).isEmpty()
                        || !backend.setTrackLocked("A1",true)) return failed(561);
                    settle();
                    const auto locked=backend.revision();
                    if (!backend.timelineGainKeys(id,locked,"remove",48,0,0).isEmpty() ||
                        backend.revision()!=locked || clip()!=four) return failed(562);
                    std::cout<<"PASS playhead key, trimmed source alignment, stale and locked track protection"<<std::endl;
                    std::cout<<"PASS four gain keys, delete, retime, undo, live preview, cancel, export and reopen"<<std::endl;
                    return 0;
                }
