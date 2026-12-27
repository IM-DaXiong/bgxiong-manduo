                if (arguments.contains("--self-test-gain-marquee")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-marquee")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control})) return 1100;
                    const auto asset=backend.selectedAssetId();
                    if (!backend.dropOnTimeline(asset,0,"A2")) return 1101;
                    const auto video=tracks("videoTracks");
                    const auto videoId=video.first().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
                    auto target=[&]{return tracks("audioTracks").at(1).toObject()["clips"].toArray().first().toObject();};
                    const auto emptyTarget=target();
                    const auto emptySource=clip();
                    const auto targetId=emptyTarget["clipId"].toString();
                    auto failed=[&](int code){
                        std::cerr<<"gain marquee "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(tracks("audioTracks")).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("marquee-failure-%1.png").arg(code));
                        return code;
                    };
                    constexpr double gain=-9.4,gain2=-5.2;
                    // Both groups have the same length but opposite bends and
                    // different gains. A second edit cannot silently reuse the first.
                    auto addGroup=[&](const QString& on,int a,int scale,double level,double bend){
                        const int b=a+6*scale,c=a+18*scale,d=a+30*scale;
                        auto edit=[&](const QString& action,int frame,int at,double db){
                            return backend.timelineGainKeys(on,backend.revision(),action,frame,at,db)["ok"].toBool();
                        };
                        return edit("moveRange",a,d,level) && (scale==1 || edit("move",a+6,b,level)) &&
                            edit("move",d-6,c,level) && edit("moveShape",a,a+3,bend) &&
                            edit("moveShape",c,c+3,-bend);
                    };
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!addGroup(id,12,2,gain,1.) || !addGroup(targetId,18,2,gain2,-1.)) return failed(1102);
                    settle();
                    const auto initial=clip(),initialTarget=target();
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
                    auto checkedTrack=[&](const QJsonObject& before,const QJsonObject& after,int count,
                                          int first,double level,double bend){
                        auto preserved=after;
                        auto transform=after["transform"].toObject();
                        transform["keys"]=keys(before);
                        preserved["transform"]=transform;
                        return preserved==before && keys(after).size()==4*count &&
                            checkGroup(after,0,first+72,2,level,bend) &&
                            (count==1 || checkGroup(after,1,first+144,2,level,bend));
                    };
                    auto matches=[&](int count){
                        if (tracks("videoTracks")!=video) return false;
                        if (count==0) return clip()==initial && target()==initialTarget;
                        return checkedTrack(emptySource,clip(),count,12,gain,1.) &&
                               checkedTrack(emptyTarget,target(),count,18,gain2,-1.);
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
                        if (to==videoId) return grip(id,3) && grip(targetId,3) && !grip(id,4) && !grip(targetId,4);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"marquee reading "<<text.toStdString()<<std::endl;
                        const auto expected=copying?QStringLiteral("复制 +3.00 秒"):QStringLiteral("移动 +3.00 秒");
                        return text.contains(expected) && text.contains(QStringLiteral("2 组")) &&
                            highlighted(copying?4:0) && !grip(id,copying?8:4) && !grip(targetId,copying?8:4);
                    };
                    auto cancel=[&]{
                        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                        pointer(QEvent::MouseButtonRelease,destination);
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("marquee.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(1103);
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
                    // Select diagonally from A1. Only the non-origin A2
                    // plateau is grabbed. Both dips must lift under the playhead.
                    if (!selectWave(id,6,targetId,84) || !highlighted(0) || !until(1150) ||
                        !press(targetId,0,false) || !pull(targetId,72,"move",false) ||
                        !until(1550) || !committed(0)) return failed(1104);
                    record("cancel");
                    cancel();
                    if (!selectWave(id,6,targetId,84) || !highlighted(0) || !until(1950) ||
                        !committed(0) || !press(targetId,0,false) || !pull(targetId,72,"again",false) ||
                        !until(2350) || !committed(0)) return failed(1105);
                    record("commitMove");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(3000) || !committed(1)) return failed(1106);
                    const auto moved=clip(),movedTarget=target();
                    // Reverse both axes and grab A1. Alt must remain latched
                    // until release even if the pointer leaves the audio tracks.
                    if (!selectWave(targetId,156,id,78) || !highlighted(0) || !until(7150) ||
                        !press(id,0,true) || !pull(id,72,"copy",true) ||
                        !until(7550) || !committed(1)) return failed(1107);
                    if (!pull(videoId,72,"leave",true) || !until(7950) || !committed(1)) return failed(1108);
                    if (!pull(id,72,"return",true) || !until(8350) || !committed(1)) return failed(1109);
                    record("commitCopy");
                    mouse(QEvent::MouseButtonRelease,destination,false);
                    if (!until(9500) || !committed(2)) return failed(1110);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("marquee-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 1111;
                    file.close();
                    const auto complete=clip(),completeTarget=target();
                    if (!backend.undo() || !matches(1) || clip()!=moved || target()!=movedTarget ||
                        !backend.undo() || !matches(0)) return failed(1112);
                    backend.selectClip(id);
                    backend.setPlayhead(72);
                    settle();
                    const auto paused=backend.revision();
                    if (!selectWave(id,6,targetId,84) || !highlighted(0) || !capture("marquee-select.png") ||
                        !press(targetId,0,false) || !pull(targetId,72,{},false) || !capture("marquee-drag.png"))
                        return failed(1113);
                    cancel();
                    settle();
                    if (backend.revision()!=paused || !matches(0) || !backend.redo() || !matches(1) ||
                        clip()!=moved || target()!=movedTarget || !backend.redo() || !matches(2) ||
                        clip()!=complete || target()!=completeTarget) return failed(1114);
                    const auto output=QDir(layoutOut).filePath("marquee.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(1115);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("marquee-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        target()!=completeTarget || clip()!=complete || backend.playing() || !matches(2)) return failed(1116);
                    std::cout<<"PASS diagonal selection across clips, two live tracks, move, Alt, exit, Esc, undo, redo, export and reopen"<<std::endl;
#include "GainMarqueeBoundarySelfTest.inc"
                    return 0;
                }
