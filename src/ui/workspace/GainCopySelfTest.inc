                if (arguments.contains("--self-test-gain-copy")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-copy")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control}) ||
                        !backend.dropOnTimeline(backend.selectedAssetId(),0,"A2")) return 700;
                    const auto video=tracks("videoTracks"), audio=tracks("audioTracks");
                    const auto original=clip();
                    constexpr double gain=-9.4;
                    auto keys=[&]{return clip()["transform"].toObject()["keys"].toArray();};
                    auto failed=[&](int code){
                        std::cerr<<"gain copy "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(keys()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("copy-failure-%1.png").arg(code));
                        return code;
                    };

                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!backend.timelineGainKeys(id,backend.revision(),"moveRange",84,144,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",90,96,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",138,120,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveShape",84,90,1)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveShape",120,132,-1)["ok"].toBool())
                        return failed(701);
                    settle();
                    const auto initial=clip();
                    const auto baseline=keys();
                    if (baseline.size()!=4 || initial["audio"]!=original["audio"]) return failed(702);
                    auto matches=[&](int copies){
                        auto expected=initial;
                        auto transform=expected["transform"].toObject();
                        QJsonArray list;
                        const int frames[]={84,96,120,144};
                        // A copy has its own source-frame anchors, but all other
                        // values (including both custom curves) must be identical.
                        for (const int offset:{-72,0,72}) {
                            if ((offset<0 && copies<1) || (offset>0 && copies<2)) continue;
                            for (int i=0;i<4;++i) {
                                auto k=baseline.at(i).toObject();
                                k["frame"]=frames[i]+offset;
                                k["gainDb"]=(i==1 || i==2)?gain:0.;
                                if (i==1 || i==2) {
                                    auto properties=k["propCurves"].toObject();
                                    auto volume=properties["volume"].toObject();
                                    volume["gainRangeBegin"]=84+offset;
                                    volume["gainRangeEnd"]=144+offset;
                                    properties["volume"]=volume;
                                    k["propCurves"]=properties;
                                }
                                list.append(k);
                            }
                        }
                        transform["keys"]=list;
                        expected["transform"]=transform;
                        return clip()==expected && tracks("videoTracks")==video && tracks("audioTracks").at(1)==audio.at(1);
                    };
                    if (!matches(0)) return failed(703);
                    const auto revision=backend.revision();
                    QJsonArray events;
                    auto record=[&](QString name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };

                    auto mouse=[&](QEvent::Type type,QPointF p,bool alt) {
                        const auto button=type==QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
                        const auto held=type==QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton;
                        QMouseEvent event(type,p,p,win->mapToGlobal(p),button,held,alt?Qt::AltModifier:Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                        app.processEvents();
                    };
                    QPointF startPoint,destination;
                    auto press=[&](int index){
                        auto* b=lookup(root,"timelineGainKey."+id+"."+QString::number(index));
                        auto* c=lookup(root,"timelineGainKey."+id+"."+QString::number(index+1));
                        if (!b || !c) return false;
                        startPoint=(b->mapToScene({b->width()/2,b->height()/2})+
                                    c->mapToScene({c->width()/2,c->height()/2}))/2;
                        mouse(QEvent::MouseMove,startPoint,true);
                        mouse(QEvent::MouseButtonPress,startPoint,true);
                        return true;
                    };
                    auto pull=[&](int frames,QString name,bool alt){
                        destination=startPoint+QPointF(frames*2.,1.);
                        if (!name.isEmpty()) record(name);
                        mouse(QEvent::MouseMove,destination,alt);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"copy reading "<<text.toStdString()<<std::endl;
                        if (frames==-12) return text.contains(QStringLiteral("重叠"));
                        return text.contains(QStringLiteral("复制")) &&
                            text.contains(frames>0?QStringLiteral("+3.00 秒"):QStringLiteral("-3.00 秒"));
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("copy.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(704);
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
                    // Re-enter a valid destination in the same drag after a conflict.
                    // Alt is released before the last move as well as before the click ends.
                    if (!until(900) || !press(1) || !pull(-72,"enter",true) || !until(1350) ||
                        backend.revision()!=revision || clip()!=initial) return failed(705);
                    if (!pull(-12,"overlap",true) || !until(1800) ||
                        backend.revision()!=revision || clip()!=initial) return failed(706);
                    if (!pull(-72,"again",false) || !until(2250) ||
                        backend.revision()!=revision || clip()!=initial) return failed(707);
                    record("commitIn");
                    mouse(QEvent::MouseButtonRelease,destination,false);
                    if (!until(6920) || backend.revision()!=revision+1 || !matches(1)) return failed(708);
                    const auto first=clip();
                    // The original now starts at index 4. Preview a right copy,
                    // cancel it during playback, then repeat and commit.
                    if (!press(5) || !pull(72,"exit",false) || !until(7370) ||
                        backend.revision()!=revision+1 || clip()!=first) return failed(709);
                    record("cancel");
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    mouse(QEvent::MouseButtonRelease,destination,false);
                    if (!until(7820) || backend.revision()!=revision+1 || clip()!=first) return failed(710);
                    if (!press(5) || !pull(72,"right",true) || !until(8270) ||
                        backend.revision()!=revision+1 || clip()!=first) return failed(711);
                    record("commitOut");
                    mouse(QEvent::MouseButtonRelease,destination,true);
                    if (!until(9500) || backend.revision()!=revision+2 || !matches(2)) return failed(712);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("copy-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 713;
                    file.close();
                    const auto both=clip();
                    if (!backend.undo() || clip()!=first || !backend.undo() || clip()!=initial ||
                        !backend.redo() || clip()!=first || !backend.redo() || clip()!=both) return failed(714);
                    if (!backend.undo() || clip()!=first) return failed(715);
                    backend.selectClip(id);
                    backend.setPlayhead(108);
                    settle();
                    const auto paused=backend.revision();
                    if (!press(5) || !pull(72,{},true) || !capture("copy-drag.png") ||
                        backend.revision()!=paused || clip()!=first) return failed(716);
                    if (!pull(-12,{},true)) return failed(717);
                    mouse(QEvent::MouseButtonRelease,destination,true);
                    settle();
                    if (backend.revision()!=paused || clip()!=first || !backend.redo() || !matches(2)) return failed(718);
                    const auto output=QDir(layoutOut).filePath("copy.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(719);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("copy-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        !matches(2)) return failed(720);
                    backend.selectClip(id);
                    settle();
                    // Alt without a drag still inserts a key on the original plateau.
                    const auto before=backend.revision();
                    if (!press(5)) return failed(721);
                    mouse(QEvent::MouseButtonRelease,startPoint,true);
                    settle();
                    const auto added=keys();
                    if (backend.revision()!=before+1 || added.size()!=13 ||
                        added.at(6).toObject()["frame"].toInt()!=108 ||
                        added.at(6).toObject()["gainDb"].toDouble()!=gain ||
                        !backend.undo() || !matches(2) || backend.playing()) return failed(722);
                    std::cout<<"PASS live Alt-drag copies, overlap, cancel, undo, redo, export, reopen and Alt-click"<<std::endl;
#include "GainCopyBoundarySelfTest.inc"
                    return 0;
                }
