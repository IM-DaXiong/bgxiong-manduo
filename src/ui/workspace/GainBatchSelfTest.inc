                if (arguments.contains("--self-test-gain-batch")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-batch")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control})) return 960;
                    const auto asset=backend.selectedAssetId();
                    if (!backend.dropOnTimeline(asset,0,"A2")) return 961;
                    const auto video=tracks("videoTracks");
                    const auto videoId=video.first().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
                    auto target=[&]{return tracks("audioTracks").at(1).toObject()["clips"].toArray().first().toObject();};
                    const auto emptyTarget=target();
                    const auto emptySource=clip();
                    const auto targetId=emptyTarget["clipId"].toString();
                    auto failed=[&](int code){
                        std::cerr<<"gain batch "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(tracks("audioTracks")).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("batch-failure-%1.png").arg(code));
                        return code;
                    };
                    constexpr double gain=-9.4,gain2=-5.2;
                    // Both groups have the same length but opposite bends and
                    // different gains. A second edit cannot silently reuse the first.
                    auto addGroup=[&](int a,int scale,double level,double bend){
                        const int b=a+6*scale,c=a+18*scale,d=a+30*scale;
                        auto edit=[&](const QString& action,int frame,int at,double db){
                            return backend.timelineGainKeys(id,backend.revision(),action,frame,at,db)["ok"].toBool();
                        };
                        return edit("moveRange",a,d,level) && (scale==1 || edit("move",a+6,b,level)) &&
                            edit("move",d-6,c,level) && edit("moveShape",a,a+3,bend) &&
                            edit("moveShape",c,c+3,-bend);
                    };
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!addGroup(12,2,gain,1.) || !addGroup(84,2,gain2,-1.)) return failed(962);
                    settle();
                    const auto initial=clip();
                    const auto revision=backend.revision();
                    // Check every knot, not just the group that received the press.
                    auto checkGroup=[&](const QJsonObject& after,int index,int a,int scale,double level,double bend){
                        const auto keys=after["transform"].toObject()["keys"].toArray();
                        const auto view=backend.timelineGainKeys(after["clipId"].toString(),backend.revision(),"read",-1,0,0);
                        const auto points=view["points"].toList();
                        if (points.size()!=keys.size() || points.size()<4*index+4) return false;
                        const int frames[]={a,a+6*scale,a+18*scale,a+30*scale};
                        for (int j=0;j<4;++j) {
                            const auto p=points[4*index+j].toMap();
                            const auto k=keys.at(4*index+j).toObject();
                            if (p.value("frame",-1).toDouble()!=frames[j] || k["frame"].toInt(-1)!=frames[j] ||
                                std::abs(k["gainDb"].toDouble(100.)-(j==1 || j==2?level:0.))>1e-7 ||
                                p.value("group").toBool()!=(j==1)) return false;
                            if ((j==0 || j==2) && (p.value("bend").toDouble()!=(j==0?bend:-bend) ||
                                p.value("entering").toBool()!=(j==0))) return false;
                            if ((j==1 || j==2) && p.value("rampEdge",-1).toDouble()!=frames[j==1?0:3]) return false;
                        }
                        return true;
                    };
                    auto keys=[](const QJsonObject& c){return c["transform"].toObject()["keys"].toArray();};
                    auto checkedPair=[&](const QJsonObject& before,const QJsonObject& after,int first){
                        auto preserved=after;
                        auto transform=after["transform"].toObject();
                        transform["keys"]=keys(before);
                        preserved["transform"]=transform;
                        return preserved==before && keys(after).size()==8 &&
                            checkGroup(after,0,first,2,gain,1.) && checkGroup(after,1,first+72,2,gain2,-1.);
                    };
                    auto matches=[&](int count){
                        if (tracks("videoTracks")!=video) return false;
                        if (count==0) return clip()==initial && target()==emptyTarget;
                        return checkedPair(emptyTarget,target(),12) &&
                            (count==1?clip()==emptySource:checkedPair(emptySource,clip(),84));
                    };
                    auto committed=[&](int count){return backend.revision()==revision+count && matches(count);};
                    QJsonArray events;
                    auto record=[&](const QString& name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain},{"db2",gain2}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };
                    auto mouse=[&](QEvent::Type type,QPointF p,bool alt=true){
                        const auto button=type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton;
                        const auto held=type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton;
                        QMouseEvent event(type,p,p,win->mapToGlobal(p),button,held,alt?Qt::AltModifier:Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                        app.processEvents();
                    };
                    auto grip=[&](const QString& on,int i){
                        return lookup(root,"timelineGainKey."+on+"."+QString::number(i));
                    };
                    auto selectWave=[&](const QString& on,int first,int last){
                        auto* item=lookup(root,"timelineClip."+on);
                        if (!item) return false;
                        const auto rev=backend.revision();
                        const auto a=item->mapToScene({first*2.,item->height()*.82});
                        const auto b=item->mapToScene({last*2.,item->height()*.82});
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        pointer(QEvent::MouseMove,(a+b)/2);
                        pointer(QEvent::MouseMove,b);
                        pointer(QEvent::MouseButtonRelease,b);
                        if (rev!=backend.revision() || !lookup(root,"timelineGainRange."+on)) return false;
                        for (int i=0;i<8;++i) {
                            auto* knot=grip(on,i);
                            if (!knot || !knot->property("highlighted").toBool()) return false;
                        }
                        return true;
                    };
                    QPointF start,destination;
                    auto press=[&](const QString& on,int index,bool alt){
                        auto* b=grip(on,4*index+1);
                        auto* c=grip(on,4*index+2);
                        if (!b || !c) return false;
                        start=(b->mapToScene({b->width()/2,b->height()/2})+
                               c->mapToScene({c->width()/2,c->height()/2}))/2;
                        mouse(QEvent::MouseMove,start,alt);
                        mouse(QEvent::MouseButtonPress,start,alt);
                        return true;
                    };
                    auto pull=[&](const QString& to,int frames,const QString& name,bool copying){
                        auto* item=lookup(root,"timelineClip."+to);
                        if (!item) return false;
                        destination=QPointF(start.x()+2.*frames,item->mapToScene({0,item->height()/2}).y());
                        if (!name.isEmpty()) record(name);
                        mouse(QEvent::MouseMove,destination,copying);
                        if (to==videoId) return !grip(id,0) && grip(targetId,7);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"batch reading "<<text.toStdString()<<std::endl;
                        const auto expected=copying?QStringLiteral("复制 +3.00 秒"):QStringLiteral("移动 0.00 秒");
                        return text.contains(expected) && text.contains(QStringLiteral("2 组")) &&
                            grip(to,7) && (copying?grip(targetId,7)!=nullptr:!grip(id,0));
                    };
                    auto cancel=[&]{
                        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                        pointer(QEvent::MouseButtonRelease,destination);
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("batch.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(963);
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
                    record("start");
                    // Grab the second plateau. The first group is under the
                    // playhead, so a single-group implementation is audible.
                    if (!selectWave(id,6,150) || !until(900) || !press(id,1,false) ||
                        !pull(targetId,0,"move",false) || !until(1350) || !committed(0)) return failed(964);
                    record("cancel");
                    cancel();
                    if (!selectWave(id,150,6) || !until(1800) || !committed(0) || !press(id,1,false) ||
                        !pull(targetId,0,"again",false) || !until(2250) || !committed(0)) return failed(965);
                    record("commitMove");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(3000) || !committed(1) || lookup(root,"timelineGainRange."+id)) return failed(966);
                    const auto moved=target();
                    // Reverse direction and select on the receiving row. This
                    // time Alt-drag the first plateau and keep both originals.
                    if (!selectWave(targetId,150,6) || !until(4000) || !press(targetId,0,true) ||
                        !pull(id,72,"copy",true) || !until(4400) || !committed(1)) return failed(967);
                    if (!pull(videoId,72,"leave",true) || !until(4800) || !committed(1)) return failed(968);
                    if (!pull(id,72,"return",true) || !until(5200) || !committed(1)) return failed(969);
                    record("commitCopy");
                    mouse(QEvent::MouseButtonRelease,destination,false);
                    if (!until(9500) || !committed(2) || target()!=moved || lookup(root,"timelineGainRange."+targetId))
                        return failed(970);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("batch-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 971;
                    file.close();
                    const auto complete=clip();
                    if (!backend.undo() || !matches(1) || target()!=moved ||
                        !backend.undo() || !matches(0)) return failed(972);
                    backend.selectClip(id);
                    backend.setPlayhead(72);
                    settle();
                    const auto paused=backend.revision();
                    if (!selectWave(id,6,150) || !capture("batch-select.png") || !press(id,1,false) ||
                        !pull(targetId,0,{},false) || !capture("batch-drag.png")) return failed(973);
                    cancel();
                    settle();
                    if (backend.revision()!=paused || !matches(0) || !backend.redo() || !matches(1) ||
                        target()!=moved || !backend.redo() || !matches(2) || clip()!=complete ||
                        target()!=moved) return failed(974);
                    const auto output=QDir(layoutOut).filePath("batch.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(975);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("batch-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        target()!=moved || clip()!=complete || backend.playing() || !matches(2)) return failed(976);
                    std::cout<<"PASS live two-group box selection, move, Alt copy, leave, Esc, undo, redo, export and reopen"<<std::endl;

                    // Shorter groups leave room for a same-clip copy. The third
                    // group is partly inside the rubber band but must stay put.
                    {
                        if (!backend.undo() || !backend.undo() || !matches(0)) return failed(977);
                        backend.selectClip(id);
                        backend.setPlayhead(72);
                        auto load=[&](const QJsonObject& c){
                            return backend.setVisual(QJsonDocument(c["transform"].toObject()).toJson(),false);
                        };
                        if (!load(emptySource) || !addGroup(12,1,gain,1.) || !addGroup(48,1,gain2,-1.) ||
                            !addGroup(204,1,-3.,1.)) return failed(978);
                        settle();
                        auto same=[&](int groupIndex,int frames,bool alt){
                            if (!selectWave(id,6,216)) return false;
                            for (int i=8;i<12;++i) {
                                auto* knot=grip(id,i);
                                if (!knot || knot->property("highlighted").toBool()) return false;
                            }
                            if (!press(id,groupIndex,alt)) return false;
                            destination=start+QPointF(2.*frames,0.);
                            mouse(QEvent::MouseMove,destination,alt);
                            mouse(QEvent::MouseButtonRelease,destination,alt);
                            settle();
                            return true;
                        };
                        const auto original=clip();
                        auto tailPreserved=[&]{
                            const auto after=keys(clip()),before=keys(original);
                            if (after.size()<12 || before.size()!=12) return false;
                            for (int i=0;i<4;++i)
                                if (after.at(after.size()-4+i)!=before.at(8+i)) return false;
                            return tracks("videoTracks")==video && target()==emptyTarget;
                        };
                        const auto rev=backend.revision();
                        if (!same(0,24,false) || backend.revision()!=rev+1 || keys(clip()).size()!=12 ||
                            !checkGroup(clip(),0,36,1,gain,1.) || !checkGroup(clip(),1,72,1,gain2,-1.) ||
                            !tailPreserved() || !backend.undo() || clip()!=original) return failed(979);
                        settle();
                        const auto rev2=backend.revision();
                        if (!same(1,120,true) || backend.revision()!=rev2+1 || keys(clip()).size()!=20 ||
                            !checkGroup(clip(),0,12,1,gain,1.) || !checkGroup(clip(),1,48,1,gain2,-1.) ||
                            !checkGroup(clip(),2,132,1,gain,1.) || !checkGroup(clip(),3,168,1,gain2,-1.) ||
                            !tailPreserved() || !backend.undo() || clip()!=original) return failed(980);
                        settle();
                        // Only the second destination overlaps the third group.
                        // Invalid release must not insert the first one alone.
                        const auto rev3=backend.revision();
                        if (!same(0,144,true) || backend.revision()!=rev3 || clip()!=original ||
                            !load(initial) || !matches(0)) return failed(981);
                        settle();
                        std::cout<<"PASS same-clip batch slide, copy, partial third group and atomic conflict"<<std::endl;
                    }
#include "GainBatchBoundarySelfTest.inc"
                    return 0;
                }
