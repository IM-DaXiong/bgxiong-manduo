                if (arguments.contains("--self-test-gain-shapes")) {
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-shapes")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control}) ||
                        !backend.dropOnTimeline(backend.selectedAssetId(),0,"A2")) return 604;
                    const auto video=tracks("videoTracks"), audio=tracks("audioTracks");
                    const auto original=clip();
                    constexpr double gain=-9.4;
                    auto keys=[&]{return clip()["transform"].toObject()["keys"].toArray();};
                    auto failed=[&](int code){
                        std::cerr<<"gain shapes "<<code<<" "<<backend.statusText().toStdString()<<" "
                                 <<QJsonDocument(keys()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                        capture(QString("shapes-failure-%1.png").arg(code));
                        return code;
                    };
                    auto matches=[&](int inner,double db,double inShape,double outShape){
                        const auto points=keys();
                        const int frames[]={24,inner,144,192};
                        if (points.size()!=4 || clip()["audio"]!=original["audio"]) return false;
                        for (int i=0;i<4;++i) {
                            const auto key=points[i].toObject();
                            if (key["frame"].toInt()!=frames[i] ||
                                std::abs(key["gainDb"].toDouble(100)-(i==1 || i==2?db:0.))>1e-7) return false;
                        }
                        auto volume=[&](int i){
                            return points[i].toObject()["propCurves"].toObject()["volume"].toObject();
                        };
                        auto shape=[&](int left,double strength){
                            const auto v=volume(left);
                            if (strength==0) return v["curve"].toString()=="easeInOut";
                            const auto out=v["outHandle"].toObject(), in=volume(left+1)["inHandle"].toObject();
                            const auto dx=(frames[left+1]-frames[left])/3.;
                            return v["curve"].toString()=="custom" &&
                                std::abs(out["du"].toDouble(100)-dx)<1e-7 &&
                                std::abs(in["du"].toDouble(100)+dx)<1e-7 &&
                                std::abs(out["dv"].toDouble(100)-std::max(0.,strength))<1e-7 &&
                                std::abs(in["dv"].toDouble(100)-std::min(0.,strength))<1e-7;
                        };
                        return shape(0,inShape) && shape(2,outShape);
                    };
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.selectClip(id);
                    backend.setPlayhead(0);
                    if (!backend.timelineGainKeys(id,backend.revision(),"moveRange",24,192,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",30,96,gain)["ok"].toBool() ||
                        !backend.timelineGainKeys(id,backend.revision(),"move",186,144,gain)["ok"].toBool() ||
                        !matches(96,gain,0,0)) return failed(605);
                    settle();
                    const auto initial=clip();
                    const auto revision=backend.revision();
                    QJsonArray events;
                    auto record=[&](QString name){
                        const auto at=backend.deviceSamples();
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",gain}});
                        std::cout<<name.toStdString()<<" sample "<<at<<std::endl;
                    };
                    // Start on the curve itself. A slight horizontal drift on the long
                    // transitions must not change any key time or gain.
                    QPointF destination;
                    auto pull=[&](int frame,int dy,QString event){
                        auto* item=lookup(root,"timelineClip."+id);
                        if (!item) return false;
                        const auto half=item->height()/2;
                        // At +100% the falling curve has already reached 7/8 of the
                        // attenuation halfway through the ramp. Match the dB scale.
                        const auto y=dy>0 ? 5. : std::log1p(-gain*.875/6.)/std::log(17.)*(half-3.);
                        const auto a=item->mapToScene({frame*2.,half+y});
                        destination=a+QPointF(dy>0?2.:0.,dy);
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        if (!event.isEmpty()) record(event);
                        pointer(QEvent::MouseMove,destination);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        const auto text=label->property("text").toString();
                        std::cout<<"shape reading "<<text.toStdString()<<std::endl;
                        return text.contains(frame==168 ? QStringLiteral("先慢后快") : QStringLiteral("先快后慢")) &&
                            text.contains(dy>0 ? "100%" : "50%");
                    };
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath("shapes.raw").toLocal8Bit());
                    backend.togglePlay();
                    if (!waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000)) return failed(606);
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
                    if (!until(1550) || !pull(60,16,"enter") || !until(2000) ||
                        backend.revision()!=revision || clip()!=initial) return failed(607);
                    record("cancel");
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(2450) || backend.revision()!=revision || clip()!=initial) return failed(608);
                    if (!pull(60,16,"again") || !until(2900) || backend.revision()!=revision ||
                        clip()!=initial) return failed(609);
                    record("commitIn");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(6900) || backend.revision()!=revision+1 || !matches(96,gain,1,0)) return failed(610);
                    const auto first=clip();
                    if (!pull(168,16,"exit") || !until(7350) || backend.revision()!=revision+1 ||
                        clip()!=first) return failed(611);
                    record("commitOut");
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (!until(9200) || backend.revision()!=revision+2 || !matches(96,gain,1,-1)) return failed(612);
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("shape-events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 613;
                    file.close();
                    const auto both=clip();
                    if (tracks("videoTracks")!=video || tracks("audioTracks").at(1)!=audio.at(1) ||
                        !backend.undo() || clip()!=first || !backend.undo() || clip()!=initial ||
                        !backend.redo() || clip()!=first || !backend.redo() || clip()!=both) return failed(614);
                    const auto output=QDir(layoutOut).filePath("shapes.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(615);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("shapes-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved ||
                        !backend.timelineGainKeys(id,backend.revision(),"moveRange",24,192,3)["ok"].toBool() ||
                        !matches(96,gain+3,1,-1) || !backend.undo() || clip()!=both) return failed(616);
                    backend.selectClip(id);
                    backend.setPlayhead(108);
                    settle();
                    const auto paused=backend.revision();
                    if (!pull(60,-8,{}) || !capture("shapes-drag.png") || backend.revision()!=paused ||
                        clip()!=both) return failed(617);
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (backend.revision()!=paused+1 || !matches(96,gain,.5,-1) || !backend.undo() ||
                        clip()!=both) return failed(618);
                    // Six frames are only twelve pixels. The two adjacent gain
                    // diamonds must leave the centre available for shaping.
                    if (!backend.timelineGainKeys(id,backend.revision(),"move",96,30,gain)["ok"].toBool() ||
                        !matches(30,gain,1,-1)) return failed(619);
                    backend.selectClip(id);
                    settle();
                    const auto shortened=clip();
                    const auto before=backend.revision();
                    if (!pull(27,-8,{}) || backend.revision()!=before || clip()!=shortened) return failed(620);
                    pointer(QEvent::MouseButtonRelease,destination);
                    if (backend.revision()!=before+1 || !matches(30,gain,.5,-1) ||
                        !backend.undo() || clip()!=shortened || !backend.undo() || clip()!=both ||
                        backend.playing()) return failed(621);
                    std::cout<<"PASS live curve shapes, cancel, undo, redo, export, reopen, range reuse and 12 px transitions"<<std::endl;
                    return 0;
                }
