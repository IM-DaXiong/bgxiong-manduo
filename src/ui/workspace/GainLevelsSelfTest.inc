                if (arguments.contains("--self-test-gain-levels")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-levels")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control})) return 1200;
                    const auto asset=backend.selectedAssetId();
                    if (!backend.dropOnTimeline(asset,0,"A2")) return 1201;
                    const auto video=tracks("videoTracks");
                    auto target=[&]{return tracks("audioTracks").at(1).toObject()["clips"].toArray().first().toObject();};
                    const auto emptyTarget=target();
                    const auto emptySource=clip();
                    const auto targetId=emptyTarget["clipId"].toString();
                    auto failed=[&](int code){
                        std::cerr<<"gain levels "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(tracks("audioTracks")).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("levels-failure-%1.png").arg(code));
                        return code;
                    };
                    constexpr double gain=-5.2,gain2=-1.;
                    // Overlap the plateaus for 5.75 s, with opposite curve
                    // shapes and six frames between the two entrances.
                    auto addGroup=[&](const QString& on,int a,double level,double bend){
                        const int b=a+12,c=a+156,d=a+180;
                        auto edit=[&](const QString& action,int frame,int at,double db){
                            return backend.timelineGainKeys(on,backend.revision(),action,frame,at,db)["ok"].toBool();
                        };
                        return edit("moveRange",a,d,level) && edit("move",a+6,b,level) &&
                            edit("move",d-6,c,level) && edit("moveShape",a,a+3,bend) &&
                            edit("moveShape",c,c+3,-bend);
                    };
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!addGroup(id,12,gain,1.) || !addGroup(targetId,18,gain2,-1.)) return failed(1202);
                    settle();
                    const auto initial=clip(),initialTarget=target();
                    const auto revision=backend.revision();
                    auto keys=[](const QJsonObject& c){return c["transform"].toObject()["keys"].toArray();};
                    // Compare all other properties, including the time and value
                    // handles of both fades and any non-volume properties.
                    auto checkedTrack=[&](const QJsonObject& before,QJsonObject after,double delta){
                        const auto original=keys(before);
                        auto edited=keys(after);
                        if (original.size()!=4 || edited.size()!=4) return false;
                        for (int i:{1,2}) {
                            const auto db=original.at(i).toObject()["gainDb"].toDouble();
                            auto k=edited.at(i).toObject();
                            if (std::abs(k["gainDb"].toDouble(100.)-(db+delta))>1e-7) return false;
                            k["gainDb"]=db;
                            edited.replace(i,k);
                        }
                        auto transform=after["transform"].toObject();
                        transform["keys"]=edited;
                        after["transform"]=transform;
                        return after==before;
                    };
                    auto matches=[&](double delta){
                        return tracks("videoTracks")==video && checkedTrack(initial,clip(),delta) &&
                               checkedTrack(initialTarget,target(),delta);
                    };
                    auto unchanged=[&]{return backend.revision()==revision && matches(0.);};
                    QJsonArray events;
                    auto record=[&](const QString& name,double delta){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"delta",delta}});
                        std::cout<<name.toStdString()<<" sample "<<at<<" delta "<<delta<<std::endl;
                    };
                    auto mouse=[&](QEvent::Type type,QPointF p,bool alt=false){
                        const auto button=type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton;
                        const auto held=type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton;
                        QMouseEvent event(type,p,p,win->mapToGlobal(p),button,held,alt?Qt::AltModifier:Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                        app.processEvents();
                    };
                    auto grip=[&](const QString& on,int i){
                        return lookup(root,"timelineGainKey."+on+"."+QString::number(i));
                    };
                    auto selectWave=[&](const QString& from,int first,const QString& to,int lastFrame){
                        auto* head=lookup(root,"timelineClip."+from);
                        auto* tail=lookup(root,"timelineClip."+to);
                        if (!head || !tail) return false;
                        const auto rev=backend.revision();
                        const auto a=head->mapToScene({first*2.,head->height()*.82});
                        const auto b=tail->mapToScene({lastFrame*2.,tail->height()*.82});
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        pointer(QEvent::MouseMove,(a+b)/2);
                        pointer(QEvent::MouseMove,b);
                        pointer(QEvent::MouseButtonRelease,b);
                        return rev==backend.revision();
                    };
                    auto highlighted=[&](int first){
                        for (const auto& on:{id,targetId}) for (int i=0;i<4;++i) {
                            auto* knot=grip(on,first+i);
                            if (!knot || !knot->property("highlighted").toBool()) return false;
                        }
                        return true;
                    };
                    QPointF start,destination;
                    auto press=[&](const QString& on,int index,bool alt=false){
                        auto* b=grip(on,4*index+1);
                        auto* c=grip(on,4*index+2);
                        if (!b || !c) return false;
                        start=(b->mapToScene({b->width()/2,b->height()/2})+
                               c->mapToScene({c->width()/2,c->height()/2}))/2;
                        mouse(QEvent::MouseMove,start,alt);
                        mouse(QEvent::MouseButtonPress,start,alt);
                        return true;
                    };
                    // Read the displayed knots, not the project. Both curves
                    // should move immediately while the project remains intact.
                    auto displayed=[&](double delta){
                        for (const auto& on:{id,targetId}) {
                            const bool first=on==id;
                            const double db=(first?gain:gain2)+delta;
                            const int frames[]={12,24,168,192};
                            if (grip(on,4)) return false;
                            for (int i=0;i<4;++i) {
                                auto* item=grip(on,i);
                                if (!item) return false;
                                auto value=item->property("knot");
                                if (value.metaType()==QMetaType::fromType<QJSValue>())
                                    value=value.value<QJSValue>().toVariant();
                                const auto knot=value.toMap();
                                if (knot.value("frame",-1).toDouble()!=frames[i]+(first?0:6) ||
                                    std::abs(knot.value("db",100.).toDouble()-(i==1||i==2?db:0.))>1e-7)
                                    return false;
                                if ((i==0 || i==2) && knot.value("bend").toDouble()!=((i==0)==first?1.:-1.))
                                    return false;
                            }
                        }
                        return true;
                    };
                    auto adjust=[&](int dy,double delta,const QString& name){
                        destination=start+QPointF(0,dy);
                        if (!name.isEmpty()) record(name,delta);
                        mouse(QEvent::MouseMove,destination);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"levels reading "<<text.toStdString()<<std::endl;
                        const auto expected=(delta>0?QStringLiteral("+"):QString{})+
                            QString::number(delta,'f',1)+QStringLiteral(" dB");
                        return text.contains(expected) && text.contains(QStringLiteral("2 组")) && displayed(delta);
                    };
                    auto cancel=[&]{
                        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                        pointer(QEvent::MouseButtonRelease,destination);
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("levels.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(1203);
                    QObject guard;
                    bool continuous=true;
                    QObject::connect(&backend,&Backend::playingChanged,&guard,[&]{continuous=false;});
                    auto last=backend.deviceSamples();
                    auto until=[&](int milliseconds){
                        const auto head=backend.playhead();
                        const auto done=waitUntil(backend,[&]{
                            const auto now=backend.deviceSamples();
                            if (now<last || !backend.playing()) continuous=false;
                            last=now;
                            return !continuous || now>=milliseconds*48;
                        },10000);
                        return done && continuous && backend.playhead()>head;
                    };
                    record("start",0.);
                    if (!selectWave(id,6,targetId,204) || !highlighted(0) || !displayed(0.) ||
                        !until(1600) || !press(id,0)) return failed(1204);
                    // Drag twice without releasing. Delta is relative to the
                    // initial press even when the pointer reverses direction.
                    if (!adjust(-4,4.2,"up") || !until(2250) || !unchanged()) return failed(1205);
                    if (!adjust(4,-6.8,"down") || !until(2900) || !unchanged()) return failed(1206);
                    record("cancel",0.);
                    cancel();
                    if (!unchanged() || !displayed(0.)) return failed(1207);
                    // Reverse the box and grab the other track. The same
                    // pixel distance now gives a different common dB delta.
                    if (!selectWave(targetId,204,id,6) || !highlighted(0) || !until(3550) ||
                        !press(targetId,0)) return failed(1208);
                    if (!adjust(-4,2.2,"raise") || !until(4200) || !unchanged()) return failed(1209);
                    if (!adjust(4,-4.2,"lower") || !until(4850) || !unchanged()) return failed(1210);
                    record("commit",-4.2);
                    mouse(QEvent::MouseButtonRelease,destination);
                    if (!until(9500) || backend.revision()!=revision+1 || !matches(-4.2) ||
                        !displayed(-4.2)) return failed(1211);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("levels-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 1212;
                    file.close();
                    const auto complete=clip(),completeTarget=target();
                    if (!backend.undo() || !matches(0.)) return failed(1213);
                    backend.selectClip(id);
                    backend.setPlayhead(72);
                    settle();
                    const auto paused=backend.revision();
                    if (!selectWave(id,6,targetId,204) || !highlighted(0) || !capture("levels-select.png") ||
                        !press(targetId,0) || !adjust(4,-4.2,{}) || !capture("levels-drag.png"))
                        return failed(1214);
                    cancel();
                    settle();
                    if (backend.revision()!=paused || !matches(0.) || !backend.redo() || !matches(-4.2) ||
                        clip()!=complete || target()!=completeTarget) return failed(1215);
                    const auto output=QDir(layoutOut).filePath("levels.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(1216);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("levels-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        target()!=completeTarget || clip()!=complete || backend.playing() || !matches(-4.2)) return failed(1217);
                    std::cout<<"PASS two-track level drags from both plateaus, direction reversal, Esc, undo, redo, export and reopen"<<std::endl;
#include "GainLevelsBoundarySelfTest.inc"
                    return 0;
                }
