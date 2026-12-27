                if (arguments.contains("--self-test-gain-relocate")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-relocate")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control})) return 860;
                    const auto asset=backend.selectedAssetId();
                    if (!backend.dropOnTimeline(asset,0,"A2")) return 861;
                    const auto video=tracks("videoTracks");
                    const auto videoId=video.first().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
                    auto target=[&]{return tracks("audioTracks").at(1).toObject()["clips"].toArray().first().toObject();};
                    const auto emptyTarget=target();
                    const auto emptySource=clip();
                    const auto targetId=emptyTarget["clipId"].toString();
                    auto failed=[&](int code){
                        std::cerr<<"gain relocate "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(tracks("audioTracks")).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("relocate-failure-%1.png").arg(code));
                        return code;
                    };
                    constexpr double gain=-9.4;
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!backend.timelineGainKeys(id,backend.revision(),"moveRange",84,144,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",90,96,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",138,120,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveShape",84,90,1)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveShape",120,132,-1)["ok"].toBool())
                        return failed(862);
                    settle();
                    const auto initial=clip();
                    const auto revision=backend.revision();
                    auto group=[&](const QJsonObject& before,const QJsonObject& after,int begin){
                        auto preserved=after;
                        auto transform=after["transform"].toObject();
                        const auto keys=transform["keys"].toArray();
                        transform["keys"]=before["transform"].toObject()["keys"];
                        preserved["transform"]=transform;
                        if (before!=preserved || keys.size()!=4) return false;
                        const auto view=backend.timelineGainKeys(after["clipId"].toString(),backend.revision(),"read",-1,0,0);
                        const auto points=view["points"].toList();
                        if (points.size()!=4) return false;
                        const int frames[]={begin,begin+12,begin+36,begin+60};
                        for (int j=0;j<4;++j) {
                            const auto p=points[j].toMap();
                            const auto k=keys.at(j).toObject();
                            if (p.value("frame",-1).toDouble()!=frames[j] || k["frame"].toInt(-1)!=frames[j] ||
                                std::abs(k["gainDb"].toDouble(100.)-(j==1 || j==2?gain:0.))>1e-7 ||
                                p.value("group").toBool()!=(j==1)) return false;
                            if ((j==0 || j==2) && (p.value("bend").toDouble()!=(j==0?1.:-1.) ||
                                p.value("entering").toBool()!=(j==0))) return false;
                            if ((j==1 || j==2) && p.value("rampEdge",-1).toDouble()!=frames[j==1?0:3]) return false;
                        }
                        return true;
                    };
                    // Each release edits two clips in one revision. During a drag
                    // neither clip in the saved sequence may change.
                    auto matches=[&](int count){
                        if (tracks("videoTracks")!=video) return false;
                        switch(count) {
                            case 0: return clip()==initial && target()==emptyTarget;
                            case 1: return clip()==emptySource && group(emptyTarget,target(),84);
                            case 2: return group(emptySource,clip(),156) && target()==emptyTarget;
                            case 3: return clip()==emptySource && group(emptyTarget,target(),156);
                        }
                        return false;
                    };
                    auto committed=[&](int count){return backend.revision()==revision+count && matches(count);};
                    QJsonArray events;
                    auto record=[&](const QString& name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };
                    QPointF start,destination;
                    QString sourceId;
                    auto press=[&](const QString& from){
                        auto* b=lookup(root,"timelineGainKey."+from+".1");
                        auto* c=lookup(root,"timelineGainKey."+from+".2");
                        if (!b || !c) return false;
                        sourceId=from;
                        start=(b->mapToScene({b->width()/2,b->height()/2})+
                               c->mapToScene({c->width()/2,c->height()/2}))/2;
                        pointer(QEvent::MouseMove,start);
                        pointer(QEvent::MouseButtonPress,start);
                        return true;
                    };
                    auto pull=[&](const QString& to,int offset,const QString& name){
                        auto* item=lookup(root,"timelineClip."+to);
                        if (!item) return false;
                        destination=QPointF(start.x()+2.*offset,item->mapToScene({0,item->height()/2}).y());
                        if (!name.isEmpty()) record(name);
                        // Cross the direction threshold inside the original row
                        // before entering another row. Gain adjustment must yield
                        // to the cross-track gesture without changing the group.
                        if (name=="vertical") pointer(QEvent::MouseMove,start+QPointF(0.,5.));
                        pointer(QEvent::MouseMove,destination);
                        const auto visible=[&](const QString& on){
                            return lookup(root,"timelineGainKey."+on+".0")!=nullptr;
                        };
                        if (to==videoId) return visible(id) && !visible(targetId);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"relocate reading "<<text.toStdString()<<std::endl;
                        const auto seconds=(offset>0?QString("+"):QString())+QString::number(offset/24.,'f',2);
                        return text.contains(QStringLiteral("移动")) && text.contains(seconds+QStringLiteral(" 秒")) &&
                            visible(to) && !visible(sourceId) &&
                            !lookup(root,"timelineGainRampIn."+sourceId+".1") &&
                            !lookup(root,"timelineGainRampOut."+sourceId+".2");
                    };
                    auto cancel=[&]{
                        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                        pointer(QEvent::MouseButtonRelease,destination);
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("relocate.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(863);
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
                    if (!until(900) || !press(id) || !pull(targetId,-72,"enter") ||
                        !until(1350) || !committed(0)) return failed(864);
                    if (!pull(videoId,-72,"leave") || !until(1800) || !committed(0)) return failed(865);
                    if (!pull(targetId,-72,"return") || !until(2250) || !committed(0)) return failed(866);
                    if (!pull(videoId,-72,"abort")) return failed(867);
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(4000) || !committed(0)) return failed(868);
                    // Same time, different track. The source recovers while the
                    // target drops. Esc must restore both before the next press.
                    if (!press(id) || !pull(targetId,0,"vertical") || !until(4400) || !committed(0))
                        return failed(869);
                    record("cancel");
                    cancel();
                    if (!until(4800) || !committed(0)) return failed(870);
                    if (!press(id) || !pull(targetId,0,"center") || !until(5200) || !committed(0))
                        return failed(871);
                    record("commitCenter");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(6920) || !committed(1)) return failed(872);
                    const auto middle=target();
                    // Move the just-committed group in the opposite direction
                    // and then back across the tracks without a transport reset.
                    if (!press(targetId) || !pull(id,72,"right") || !until(7370) ||
                        !committed(1) || target()!=middle) return failed(873);
                    record("commitRight");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(7820) || !committed(2)) return failed(874);
                    const auto right=clip();
                    if (!press(id) || !pull(targetId,0,"down") || !until(8270) ||
                        !committed(2) || clip()!=right) return failed(875);
                    record("commitDown");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(9500) || !committed(3)) return failed(876);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("relocate-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 877;
                    file.close();
                    const auto complete=target();
                    if (!backend.undo() || !matches(2) || clip()!=right ||
                        !backend.undo() || !matches(1) || target()!=middle ||
                        !backend.undo() || !matches(0)) return failed(878);
                    backend.selectClip(id);
                    backend.setPlayhead(108);
                    settle();
                    const auto paused=backend.revision();
                    if (!press(id) || !pull(targetId,72,{}) || !capture("relocate-drag.png") ||
                        backend.revision()!=paused || !matches(0)) return failed(879);
                    // Returning to a different time on the origin removes the
                    // receiving preview. Cancellation must not discard redo.
                    destination=start+QPointF(-144.,0.);
                    pointer(QEvent::MouseMove,destination);
                    auto* knot=lookup(root,"timelineGainKey."+id+".0");
                    if (!knot || lookup(root,"timelineGainKey."+targetId+".0") ||
                        std::abs(knot->mapToScene({knot->width()/2,0}).x()-(start.x()-192.))>1.)
                        return failed(880);
                    cancel();
                    settle();
                    if (backend.revision()!=paused || !matches(0) ||
                        !backend.redo() || !matches(1) || target()!=middle ||
                        !backend.redo() || !matches(2) || clip()!=right ||
                        !backend.redo() || !matches(3) || target()!=complete) return failed(881);
                    const auto output=QDir(layoutOut).filePath("relocate.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(882);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("relocate-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        target()!=complete || clip()!=emptySource || backend.playing()) return failed(883);
                    std::cout<<"PASS live track moves, invalid exit, Esc, return to source, undo, redo, export and reopen"<<std::endl;

                    // The same row can contain another clip. Start by sliding
                    // inside the source, then cross the edit and release.
                    {
                        if (!backend.undo() || !backend.undo() || !backend.undo() || !matches(0) ||
                            !backend.dropOnTimeline(asset,240,"A1")) return failed(884);
                        auto sameTrack=[&]{return tracks("audioTracks").first().toObject()["clips"].toArray();};
                        if (sameTrack().size()!=2) return failed(885);
                        const auto other=sameTrack().last().toObject();
                        const auto otherId=other["clipId"].toString();
                        backend.selectClip(id);
                        backend.setPlayhead(108);
                        timeline->setProperty("scrollX",0.);
                        settle();
                        const auto before=backend.revision();
                        if (!press(id)) return failed(886);
                        pointer(QEvent::MouseMove,start+QPointF(24.,0.));
                        if (!pull(otherId,240,{}) || backend.revision()!=before ||
                            sameTrack().last().toObject()!=other || !matches(0)) return failed(887);
                        pointer(QEvent::MouseButtonRelease,destination);
                        settle();
                        if (backend.revision()!=before+1 || sameTrack().size()!=2 || clip()!=emptySource ||
                            target()!=emptyTarget || !group(other,sameTrack().last().toObject(),84) ||
                            tracks("videoTracks")!=video) return failed(888);
                        if (!backend.undo() || sameTrack().last().toObject()!=other || !matches(0) ||
                            !backend.undo() || sameTrack().size()!=1 || !matches(0)) return failed(889);
                        backend.selectClip(id);
                        settle();
                        std::cout<<"PASS same-track move from one clip to the next and single-step undo"<<std::endl;
                    }
#include "GainRelocateBoundarySelfTest.inc"
                    return 0;
                }
