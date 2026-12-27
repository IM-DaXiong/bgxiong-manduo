                if (arguments.contains("--self-test-gain-slide")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-slide")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control}) ||
                        !backend.dropOnTimeline(backend.selectedAssetId(),0,"A2")) return 624;
                    const auto video=tracks("videoTracks"), audio=tracks("audioTracks");
                    const auto original=clip();
                    constexpr double gain=-9.4;
                    auto keys=[&]{return clip()["transform"].toObject()["keys"].toArray();};
                    auto failed=[&](int code){
                        std::cerr<<"gain slide "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(keys()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("slide-failure-%1.png").arg(code));
                        return code;
                    };

                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!backend.timelineGainKeys(id,backend.revision(),"moveRange",24,192,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",30,96,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",186,144,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveShape",24,60,1)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveShape",144,168,-1)["ok"].toBool())
                        return failed(625);
                    settle();
                    const auto initial=clip();
                    const auto baseline=keys();
                    if (baseline.size()!=4 || initial["audio"]!=original["audio"]) return failed(642);
                    auto matches=[&](int offset,double db){
                        // Compare the complete clip. Only frame positions and range
                        // references may move, including for a clipped request.
                        auto expected=initial;
                        auto transform=expected["transform"].toObject();
                        auto moved=baseline;
                        const int frames[]={24,96,144,192};
                        for (int i=0;i<4;++i) {
                            auto k=moved[i].toObject();
                            k["frame"]=frames[i]+offset;
                            k["gainDb"]=(i==1 || i==2)?db:0.;
                            if (i==1 || i==2) {
                                auto properties=k["propCurves"].toObject();
                                auto volume=properties["volume"].toObject();
                                volume["gainRangeBegin"]=24+offset;
                                volume["gainRangeEnd"]=192+offset;
                                properties["volume"]=volume;
                                k["propCurves"]=properties;
                            }
                            moved[i]=k;
                        }
                        transform["keys"]=moved;
                        expected["transform"]=transform;
                        return clip()==expected && tracks("videoTracks")==video && tracks("audioTracks").at(1)==audio.at(1);
                    };
                    if (!matches(0,gain)) return failed(643);
                    const auto revision=backend.revision();
                    QJsonArray events;
                    auto record=[&](QString name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };

                    QPointF startPoint,destination;
                    auto pull=[&](int frames,QString event,QString labelText){
                        auto* b=lookup(root,"timelineGainKey."+id+".1");
                        auto* c=lookup(root,"timelineGainKey."+id+".2");
                        if (!b || !c) return false;
                        startPoint=(b->mapToScene({b->width()/2,b->height()/2})+
                                    c->mapToScene({c->width()/2,c->height()/2}))/2;
                        pointer(QEvent::MouseMove,startPoint);
                        pointer(QEvent::MouseButtonPress,startPoint);
                        if (!event.isEmpty()) record(event);
                        destination=startPoint+QPointF(frames*2.,0.);
                        pointer(QEvent::MouseMove,destination);
                        // Stay on the time axis after an accidental vertical move.
                        destination+=QPointF(0.,7.);
                        pointer(QEvent::MouseMove,destination);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"slide reading "<<text.toStdString()<<std::endl;
                        return text.contains(labelText);
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("slide.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(626);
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
                    // No screenshots or layout waits inside the timed listening window.
                    record("start");
                    if (!until(1550) || !pull(24,"enter",QStringLiteral("+1.00 秒")) || !until(2000) ||
                        backend.revision()!=revision || clip()!=initial) return failed(627);
                    record("cancel");
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(2450) || backend.revision()!=revision || clip()!=initial) return failed(628);
                    if (!pull(24,"again",QStringLiteral("+1.00 秒")) || !until(2900) || backend.revision()!=revision ||
                        clip()!=initial) return failed(629);
                    record("commitIn");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(6900) || backend.revision()!=revision+1 || !matches(24,gain)) return failed(630);
                    const auto first=clip();
                    if (!pull(-36,"exit",QStringLiteral("-1.50 秒")) || !until(7350) || backend.revision()!=revision+1 ||
                        clip()!=first) return failed(631);
                    record("commitOut");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(9200) || backend.revision()!=revision+2 || !matches(-12,gain)) return failed(632);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("slide-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 633;
                    file.close();
                    const auto both=clip();
                    if (tracks("videoTracks")!=video || tracks("audioTracks").at(1)!=audio.at(1) ||
                        !backend.undo() || clip()!=first || !backend.undo() || clip()!=initial ||
                        !backend.redo() || clip()!=first || !backend.redo() || clip()!=both) return failed(634);
                    const auto output=QDir(layoutOut).filePath("slide.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(635);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("slide-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveRange",12,180,3)["ok"].toBool() ||
                        !matches(-12,gain+3) || !backend.undo() || clip()!=both) return failed(636);
                    backend.selectClip(id);
                    backend.setPlayhead(108);
                    settle();
                    const auto paused=backend.revision();
                    if (!pull(24,{},QStringLiteral("+1.00 秒")) || !capture("slide-drag.png") ||
                        backend.revision()!=paused || clip()!=both) return failed(637);
                    // Returning to the press time with a vertical offset must not
                    // change the gain or commit a zero-distance edit.
                    destination=startPoint+QPointF(0.,9.);
                    pointer(QEvent::MouseMove,destination);
                    pointer(QEvent::MouseButtonRelease,destination);
                    settle();
                    if (backend.revision()!=paused || clip()!=both) return failed(638);
                    // Offset -12 leaves 12 frames to the left and 59 to the right.
                    for (const int request:{-90,90}) {
                        backend.selectClip(id);
                        settle();
                        const auto before=backend.revision();
                        if (!pull(request,{},request<0?QStringLiteral("-0.50 秒"):QStringLiteral("+2.46 秒")) ||
                            backend.revision()!=before || clip()!=both) return failed(639);
                        pointer(QEvent::MouseButtonRelease,destination);
                        if (backend.revision()!=before+1 || !matches(request<0?-24:47,gain) ||
                            !backend.undo() || clip()!=both || backend.playing()) return failed(640);
                    }
                    std::cout<<"PASS live four-key slide, reversal, cancel, undo, redo, export, reopen, zero and limits"<<std::endl;
#include "GainSlideBoundarySelfTest.inc"
                    return 0;
                }
