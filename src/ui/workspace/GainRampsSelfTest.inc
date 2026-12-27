                if (arguments.contains("--self-test-gain-ramps")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-ramps")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control}) ||
                        !backend.dropOnTimeline(backend.selectedAssetId(),0,"A2")) return 582;
                    const auto video=tracks("videoTracks"), audio=tracks("audioTracks");
                    const auto original=clip();
                    constexpr double gain=-9.4;
                    auto keys=[&]{return clip()["transform"].toObject()["keys"].toArray();};
                    auto failed=[&](int code){
                        std::cerr<<"gain ramps "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(keys()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("ramps-failure-%1.png").arg(code));
                        return code;
                    };
                    auto matches=[&](int in,int out,double db){
                        const auto points=keys();
                        const int frames[]={24,in,out,192};
                        if (points.size()!=4 || clip()["audio"]!=original["audio"]) return false;
                        for (int i=0;i<4;++i) {
                            const auto key=points[i].toObject();
                            if (key["frame"].toInt()!=frames[i] ||
                                std::abs(key["gainDb"].toDouble(100)-(i==1 || i==2?db:0.))>1e-7) return false;
                        }
                        return true;
                    };
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!backend.timelineGainKeys(id,backend.revision(),"moveRange",24,192,gain)["ok"].toBool()
                        || !matches(30,186,gain)) return failed(583);
                    settle();
                    const auto initial=clip();
                    const auto revision=backend.revision();
                    QJsonArray events;
                    auto record=[&](QString name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };
                    // Press at the handle centre, then move in scene coordinates even
                    // as the preview moves the handle. Vertical drift must not change dB.
                    QPointF destination;
                    auto pull=[&](bool entering,int frames,QString event){
                        const QString object=entering ? "timelineGainRampIn."+id+".1" : "timelineGainRampOut."+id+".2";
                        auto* handle=lookup(root,object);
                        if (!handle || !handle->isEnabled()) return false;
                        const auto a=handle->mapToScene({handle->width()/2,handle->height()/2});
                        destination=a+QPointF(frames*2.,entering?7.:-7.);
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        if (!event.isEmpty()) record(event);
                        pointer(QEvent::MouseMove,destination);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"ramp reading "<<text.toStdString()<<std::endl;
                        const auto expected=event=="exit" || event.isEmpty() ? "2.00" : "3.00";
                        return text.contains(QStringLiteral("秒")) &&
                            (event.isEmpty() || text.contains(expected)) &&
                            text.contains(entering ? QStringLiteral("前过渡") : QStringLiteral("后过渡"));
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("ramps.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(584);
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
                    if (!until(1550) || !pull(true,66,"enter") || !until(2000) ||
                        backend.revision()!=revision || clip()!=initial) return failed(585);
                    record("cancel");
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(2450) || backend.revision()!=revision || clip()!=initial) return failed(586);
                    if (!pull(true,66,"again") || !until(2900) || backend.revision()!=revision ||
                        clip()!=initial) return failed(587);
                    record("commitIn");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(6900) || backend.revision()!=revision+1 || !matches(96,186,gain)) return failed(588);
                    const auto first=clip();
                    if (!pull(false,-42,"exit") || !until(7350) || backend.revision()!=revision+1 ||
                        clip()!=first) return failed(589);
                    record("commitOut");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(9200) || backend.revision()!=revision+2 || !matches(96,144,gain)) return failed(590);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("ramp-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 591;
                    file.close();
                    const auto both=clip();
                    if (tracks("videoTracks")!=video || tracks("audioTracks").at(1)!=audio.at(1) ||
                        !backend.undo() || clip()!=first || !backend.undo() || clip()!=initial ||
                        !backend.redo() || clip()!=first || !backend.redo() || clip()!=both) return failed(592);
                    const auto output=QDir(layoutOut).filePath("ramps.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(593);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("ramps-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveRange",24,192,3)["ok"].toBool() ||
                        !matches(96,144,gain+3) || !backend.undo() || clip()!=both) return failed(594);
                    backend.selectClip(id);
                    backend.setPlayhead(108);
                    settle();
                    const auto paused=backend.revision();
                    if (!pull(true,-24,{}) || !capture("ramps-drag.png") || backend.revision()!=paused ||
                        clip()!=both) return failed(595);
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (backend.revision()!=paused+1 || !matches(72,144,gain) || !backend.undo() ||
                        clip()!=both) return failed(596);
                    backend.selectClip(id);
                    settle();
                    if (!pull(false,-72,{})) return failed(597);
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!matches(96,97,gain) || !backend.undo() || clip()!=both || backend.playing()) return failed(598);
                    // Two adjacent old-format dips: never pair the first exit
                    // with the next entry. A user-picked preset is not an auto range.
                    backend.selectClip(id);
                    auto legacy=both["transform"].toObject();
                    QJsonArray old;
                    for (int f:{12,18,90,96,108,114,186,192}) {
                        const int i=old.size()%4;
                        QJsonObject k{{"frame",f},{"gainDb",i==1 || i==2?gain:0.}};
                        if (i==0 || i==2)
                            k["propCurves"]=QJsonObject{{"volume",QJsonObject{{"curve","easeInOut"}}}};
                        old.append(k);
                    }
                    legacy["keys"]=old;
                    if (!backend.setVisual(QJsonDocument(legacy).toJson(),false)) return failed(599);
                    const auto readEdges=[&]{
                        return backend.timelineGainKeys(id,backend.revision(),"read",-1,0,0)["points"].toList();
                    };
                    const auto projected=readEdges();
                    const int edges[]={-1,12,96,-1,-1,108,192,-1};
                    if (projected.size()!=8) return failed(600);
                    for (int i=0;i<8;++i)
                        if (projected[i].toMap().value("rampEdge",-1).toInt()!=edges[i]) return failed(601);
                    auto custom=old.first().toObject();
                    custom["propCurves"]=QJsonObject{{"volume",QJsonObject{{"curve","easeInOut"},{"lastPreset","easeInOut"}}}};
                    legacy["keys"]=QJsonArray{custom,old.at(1),old.at(2),old.at(3)};
                    if (!backend.setVisual(QJsonDocument(legacy).toJson(),false)) return failed(602);
                    const auto manual=readEdges();
                    if (manual.size()!=4 || manual[1].toMap().contains("rampEdge")) return failed(603);
                    std::cout<<"PASS legacy adjacent ranges and manual easing isolation"<<std::endl;
                    std::cout<<"PASS ramp lengths, live preview, cancel, undo, redo, export, reopen, range reuse, shortening and clamping"<<std::endl;
                    return 0;
                }
