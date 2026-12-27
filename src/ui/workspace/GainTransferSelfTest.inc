                if (arguments.contains("--self-test-gain-transfer")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-transfer")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control})) return 760;
                    const auto asset=backend.selectedAssetId();
                    if (!backend.dropOnTimeline(asset,0,"A2")) return 761;
                    const auto video=tracks("videoTracks");
                    const auto videoId=video.first().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
                    auto target=[&]{return tracks("audioTracks").at(1).toObject()["clips"].toArray().first().toObject();};
                    const auto emptyTarget=target();
                    const auto targetId=emptyTarget["clipId"].toString();
                    auto failed=[&](int code){
                        std::cerr<<"gain transfer "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(tracks("audioTracks")).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("transfer-failure-%1.png").arg(code));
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
                        return failed(762);
                    settle();
                    const auto initial=clip();
                    const auto revision=backend.revision();
                    // The two clips have unrelated media. Check the target's own
                    // identity and settings, then the four projected volume points.
                    auto checkCopy=[&](const QJsonObject& before,const QJsonObject& after,int first,int count){
                        auto preserved=after;
                        auto transform=after["transform"].toObject();
                        const auto keys=transform["keys"].toArray();
                        transform["keys"]=before["transform"].toObject()["keys"];
                        preserved["transform"]=transform;
                        if (before!=preserved || keys.size()!=4*count) return false;
                        const auto view=backend.timelineGainKeys(after["clipId"].toString(),backend.revision(),"read",-1,0,0);
                        const auto points=view["points"].toList();
                        if (points.size()!=keys.size()) return false;
                        for (int i=0;i<count;++i) {
                            const int begin=first+72*i;
                            const int frames[]={begin,begin+12,begin+36,begin+60};
                            for (int j=0;j<4;++j) {
                                const auto p=points[4*i+j].toMap();
                                const auto k=keys.at(4*i+j).toObject();
                                if (p.value("frame",-1).toDouble()!=frames[j] || k["frame"].toInt(-1)!=frames[j] ||
                                    std::abs(k["gainDb"].toDouble(100.)-(j==1 || j==2?gain:0.))>1e-7 ||
                                    p.value("group").toBool()!=(j==1)) return false;
                                if ((j==0 || j==2) && (p.value("bend").toDouble()!=(j==0?1.:-1.) ||
                                    p.value("entering").toBool()!=(j==0))) return false;
                                if ((j==1 || j==2) && p.value("rampEdge",-1).toDouble()!=frames[j==1?0:3]) return false;
                            }
                        }
                        return true;
                    };
                    auto matches=[&](int count){
                        return backend.revision()==revision+count && clip()==initial && tracks("videoTracks")==video &&
                               (count?checkCopy(emptyTarget,target(),12,count):target()==emptyTarget);
                    };
                    QJsonArray events;
                    auto record=[&](const QString& name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };
                    auto mouse=[&](QEvent::Type type,QPointF p,bool alt=true){
                        const auto button=type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton;
                        const auto held=type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton;
                        QMouseEvent event(type,p,p,win->mapToGlobal(p),button,held,alt?Qt::AltModifier:Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                        app.processEvents();
                    };
                    QPointF start,destination;
                    auto press=[&]{
                        auto* b=lookup(root,"timelineGainKey."+id+".1");
                        auto* c=lookup(root,"timelineGainKey."+id+".2");
                        if (!b || !c) return false;
                        start=(b->mapToScene({b->width()/2,b->height()/2})+
                               c->mapToScene({c->width()/2,c->height()/2}))/2;
                        mouse(QEvent::MouseMove,start);
                        mouse(QEvent::MouseButtonPress,start);
                        return true;
                    };
                    auto pull=[&](const QString& clipId,int offset,const QString& name,bool alt=true){
                        auto* item=lookup(root,"timelineClip."+clipId);
                        if (!item) return false;
                        destination=QPointF(start.x()+2.*offset,item->mapToScene({0,item->height()/2}).y());
                        if (!name.isEmpty()) record(name);
                        mouse(QEvent::MouseMove,destination,alt);
                        if (clipId==videoId) return !lookup(root,"timelineGainKey."+targetId+".0");
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"transfer reading "<<text.toStdString()<<std::endl;
                        if (offset==-60) return text.contains(QStringLiteral("重叠"));
                        const auto seconds=(offset>0?QString("+"):QString())+QString::number(offset/24.,'f',2);
                        return text.contains(QStringLiteral("复制")) && text.contains(seconds+QStringLiteral(" 秒")) &&
                            lookup(root,"timelineGainKey."+clipId+".0");
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("transfer.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(763);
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
                    // A1 stays audible. Only the 980 Hz target should respond to
                    // leaving, cancelling, and re-entering the drop destination.
                    record("start");
                    if (!until(900) || !press() || !pull(targetId,-72,"enter") ||
                        !until(1350) || !matches(0)) return failed(764);
                    if (!pull(videoId,-72,"leave") || !until(1800) || !matches(0)) return failed(765);
                    if (!pull(targetId,-72,"again",false) || !until(2250) || !matches(0)) return failed(766);
                    record("commitIn");
                    mouse(QEvent::MouseButtonRelease,destination,false);
                    if (!until(4000) || !matches(1)) return failed(767);
                    const auto left=target();
                    // Zero horizontal displacement must copy at the same time on
                    // A2 instead of lowering the selected section of A1.
                    if (!press() || !pull(targetId,0,"vertical") || !until(4400) ||
                        !matches(1) || target()!=left) return failed(768);
                    record("cancel");
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    mouse(QEvent::MouseButtonRelease,destination,false);
                    if (!until(4800) || !matches(1) || target()!=left) return failed(769);
                    if (!press() || !pull(targetId,0,"center") || !until(5200) ||
                        !matches(1) || target()!=left) return failed(770);
                    record("commitCenter");
                    mouse(QEvent::MouseButtonRelease,destination);
                    if (!until(6920) || !matches(2)) return failed(771);
                    const auto middle=target();
                    if (!press() || !pull(targetId,72,"right") || !until(7370) ||
                        !matches(2) || target()!=middle) return failed(772);
                    record("commitOut");
                    mouse(QEvent::MouseButtonRelease,destination);
                    if (!until(9500) || !matches(3)) return failed(773);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("transfer-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 774;
                    file.close();
                    const auto complete=target();
                    if (!backend.undo() || target()!=middle || !backend.undo() || target()!=left ||
                        !backend.undo() || target()!=emptyTarget || clip()!=initial ||
                        !backend.redo() || target()!=left || !backend.redo() || target()!=middle) return failed(775);
                    backend.selectClip(id);
                    backend.setPlayhead(108);
                    settle();
                    const auto paused=backend.revision();
                    if (!press() || !pull(targetId,72,{}) || !capture("transfer-drag.png") ||
                        backend.revision()!=paused || target()!=middle || clip()!=initial) return failed(776);
                    if (!pull(targetId,-60,{})) return failed(777);
                    mouse(QEvent::MouseButtonRelease,destination);
                    settle();
                    if (backend.revision()!=paused || target()!=middle || clip()!=initial ||
                        !backend.redo() || target()!=complete || tracks("videoTracks")!=video) return failed(778);
                    const auto output=QDir(layoutOut).filePath("transfer.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(779);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("transfer-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        target()!=complete || clip()!=initial || backend.playing()) return failed(780);
                    std::cout<<"PASS live Alt transfers across tracks, exit, Esc, overlap, undo, redo, export and reopen"<<std::endl;

                    // Another clip on the same row has a different timeline origin.
                    // A +10s gesture should put the points at their original local times.
                    {
                        if (!backend.dropOnTimeline(asset,240,"A1")) return failed(781);
                        auto sameTrack=[&]{return tracks("audioTracks").first().toObject()["clips"].toArray();};
                        if (sameTrack().size()!=2) return failed(782);
                        const auto other=sameTrack().last().toObject();
                        const auto otherId=other["clipId"].toString();
                        backend.selectClip(id);
                        backend.setPlayhead(108);
                        timeline->setProperty("scrollX",0.);
                        settle();
                        const auto before=backend.revision();
                        if (!press() || !pull(otherId,240,{}) || backend.revision()!=before ||
                            sameTrack().last().toObject()!=other || clip()!=initial) return failed(783);
                        // Scroll by one second while held and keep the pointer
                        // over the same timeline frame on the receiving clip.
                        timeline->setProperty("scrollX",48.);
                        destination-=QPointF(48.,0.);
                        mouse(QEvent::MouseMove,destination);
                        auto* reading=lookup(root,"timelineGainReading");
                        if (!reading || !reading->property("text").toString().contains("+10.00")) return failed(786);
                        mouse(QEvent::MouseButtonRelease,destination);
                        settle();
                        if (backend.revision()!=before+1 || sameTrack().size()!=2 || clip()!=initial ||
                            target()!=complete || !checkCopy(other,sameTrack().last().toObject(),84,1) ||
                            tracks("videoTracks")!=video) return failed(784);
                        if (!backend.undo() || sameTrack().last().toObject()!=other ||
                            !backend.undo() || sameTrack().size()!=1 || clip()!=initial || target()!=complete)
                            return failed(785);
                        backend.selectClip(id);
                        settle();
                        std::cout<<"PASS same-track Alt transfer into a second clip without moving either clip"<<std::endl;
                    }
#include "GainTransferBoundarySelfTest.inc"
                    return 0;
                }
