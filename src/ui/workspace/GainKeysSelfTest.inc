                const bool segment=arguments.contains("--self-test-gain-segment");
                const bool gainRange=arguments.contains("--self-test-gain-range");
                if (gainRange || segment || arguments.contains("--self-test-gain-keys")) {
                    const auto prefix=QString(gainRange?"range":segment?"segment":"keys");
                    const auto control=arguments.value(arguments.indexOf("--self-test-gain-"+prefix)+1);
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
                    const int frames[]={24,gainRange?30:48,gainRange?186:168,192};
                    for (int i=0;!gainRange && i<4;++i) {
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
                    if (!gainRange) {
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
                    } else if (!keys().isEmpty()) return failed(569);
                    auto selectWave=[&](int first,int last){
                        auto* item=lookup(root,"timelineClip."+id);
                        if (!item) return false;
                        const auto before=clip();
                        const auto rev=backend.revision();
                        // Start the reverse selection within 4 px of unity on a quiet waveform.
                        const auto y=item->height()*(first>last ? .6 : .75);
                        const auto a=item->mapToScene({first*2.,y});
                        const auto b=item->mapToScene({last*2.,y});
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        if (first>last) pointer(QEvent::MouseMove,a+QPointF(-3,2));
                        pointer(QEvent::MouseMove,(a+b)/2);
                        pointer(QEvent::MouseMove,b);
                        pointer(QEvent::MouseButtonRelease,b);
                        return lookup(root,"timelineGainRange."+id) && backend.revision()==rev && clip()==before;
                    };
                    const auto revision=backend.revision();
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath(prefix+".raw").toLocal8Bit());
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
                    const int moves=(segment || gainRange)?1:2;
                    for (int step=0;step<=moves;++step) {
                        const auto before=clip();
                        const auto rev=backend.revision();
                        const int index=step==2?2:1;
                        QPointF p;
                        if (gainRange) {
                            if (!selectWave(step?24:192,step?192:24)) return failed(570);
                            auto* item=lookup(root,"timelineClip."+id);
                            if (!item) return failed(548);
                            p=item->mapToScene({108*2.,item->height()/2});
                        } else p=segment?(center(1)+center(2))/2:center(index);
                        const auto q=p+QPointF(0,8);
                        if (p.isNull()) return failed(548);
                        pointer(QEvent::MouseMove,p);
                        pointer(QEvent::MouseButtonPress,p);
                        const auto at=backend.deviceSamples();
                        pointer(QEvent::MouseMove,q);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return failed(549);
                        const auto db=label->property("text").toString().section(' ',0,0).toDouble();
                        if (db>-2 || (gainRange && db!=-9.4) || (step==2 && db!=lower) ||
                            !record(step==0?"pull":step==1?"lower":"lowerPair",at,db) ||
                            backend.revision()!=rev || clip()!=before) return failed(550);
                        if ((segment || gainRange) && step && !capture(prefix+"-drag.png")) return failed(563);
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
                        if (!record(step==1?"commit":"commitPair",release,db,step==moves?441600:0) ||
                            backend.revision()!=rev+1 || keys().size()!=4) return failed(552);
                        for (int i=0;i<4;++i) {
                            const auto k=keys()[i].toObject();
                            const bool lowered=i>0 && i<=((segment || gainRange)?2:index);
                            if (k["frame"].toInt()!=frames[i] || k["gainDb"].toDouble(1)!=(lowered?db:0))
                                return failed(553);
                        }
                    }
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath(segment || gainRange ? prefix+"-events.json" : QStringLiteral("key-events.json")));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 554;
                    file.close();
                    if (backend.revision()!=revision+moves || tracks("videoTracks")!=video ||
                        tracks("audioTracks").at(1).toObject()!=reference || clip()["audio"]!=original["audio"] ||
                        !capture(prefix+".png")) return failed(555);
                    if (segment || gainRange) {
                        const auto pair=clip();
                        if (!backend.undo() || clip()!=unity || !backend.redo() || clip()!=pair) return failed(564);
                    }
                    const auto output=QDir(layoutOut).filePath(prefix+".mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        QFileInfo(output).size()<=0) return failed(556);
                    const auto saved=backend.sequenceJson(), copy=tmp.filePath("keys-reopen");
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved)
                        return failed(557);
                    backend.selectClip(id);
                    backend.setPlayhead(96);
                    settle();
                    const auto four=clip();
                    if (gainRange) {
                        // Reselect the same interval on its existing curve. A vertical
                        // drag should adjust the inner pair without stacking new keys.
                        if (!keyItem(3) || !selectWave(24,192)) return failed(571);
                        const auto before=backend.revision();
                        const auto a=(center(1)+center(2))/2, b=a-QPointF(0,5);
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        pointer(QEvent::MouseMove,b);
                        pointer(QEvent::MouseButtonRelease,b);
                        settle();
                        const auto again=keys();
                        if (backend.revision()!=before+1 || again.size()!=4) return failed(572);
                        for (int i=0;i<4;++i) {
                            const auto k=again[i].toObject();
                            const auto db=k["gainDb"].toDouble();
                            if (k["frame"].toInt()!=frames[i] || ((i==0 || i==3)?db!=0:db<=lower)) return failed(573);
                        }
                        if (!backend.undo() || clip()!=four) return failed(574);
                        const auto rev=backend.revision();
                        const auto savedKeys=keys();
                        if (backend.timelineGainKeys(id,rev,"moveRange",200,202,-3)["ok"].toBool() ||
                            backend.revision()!=rev || clip()!=four ||
                            !backend.timelineGainKeys(id,rev,"moveRange",200,206,-3)["ok"].toBool()) return failed(575);
                        auto extended=keys();
                        if (extended.size()!=8) return failed(576);
                        for (int i=3;i>=0;--i) {
                            const auto k=extended.takeAt(4+i).toObject();
                            if (k["frame"].toInt()!=200+i*2 || k["gainDb"].toDouble(1)!=(i==1 || i==2?-3:0))
                                return failed(577);
                        }
                        if (extended!=savedKeys || !backend.undo() || clip()!=four) return failed(578);
                        // Cut through both smooth ramps. Inserting points must not
                        // change the shape of either curve outside the selection.
                        if (!backend.timelineGainKeys(id,backend.revision(),"moveRange",27,189,-3)["ok"].toBool())
                            return failed(579);
                        const auto samples=backend.timelineGainKeys(id,backend.revision(),"read",-1,0,0)["samples"].toList();
                        int checked=0;
                        for (const auto& sample:samples) {
                            const auto p=sample.toPointF();
                            const double x=std::min(p.x()-24.,192.-p.x());
                            if (x<=0 || x>=3) continue;
                            const auto u=x/6.;
                            if (std::abs(p.y()-lower*u*u*(3-2*u))>1e-5) return failed(580);
                            ++checked;
                        }
                        const auto overlap=keys();
                        if (checked<10 || overlap.size()!=8 || overlap[2].toObject()["gainDb"].toDouble()!=lower-1.5 ||
                            overlap[5].toObject()["gainDb"].toDouble()!=lower-1.5 ||
                            !backend.undo() || clip()!=four) return failed(581);
                        std::cout<<"PASS overlapping selections, retained keys and "<<checked<<" exterior curve samples"<<std::endl;
                        std::cout<<"PASS reverse and forward waveform selections, live range gain, cancel, undo, redo, export, reopen, reuse and short ranges"<<std::endl;
                        return 0;
                    }
                    if (segment) {
                        // Move a sloped segment up and stray past its right endpoint.
                        if (!backend.timelineGainKeys(id,backend.revision(),"move",168,168,lower+4)["ok"].toBool())
                            return failed(565);
                        settle();
                        const auto slope=clip();
                        const auto a=(center(1)+center(2))/2, b=a-QPointF(0,6), c=b+QPointF(145,0);
                        pointer(QEvent::MouseMove,a);
                        pointer(QEvent::MouseButtonPress,a);
                        pointer(QEvent::MouseMove,b);
                        pointer(QEvent::MouseMove,c);
                        pointer(QEvent::MouseButtonRelease,c);
                        settle();
                        auto samePair=[&](double left){
                            auto expected=slope;
                            auto transform=expected["transform"].toObject();
                            auto points=transform["keys"].toArray();
                            for (int i:{1,2}) {
                                auto k=points[i].toObject();
                                if (std::abs(keys()[i].toObject()["gainDb"].toDouble()-(left+(i-1)*4))>1e-7)
                                    return false;
                                k["gainDb"]=keys()[i].toObject()["gainDb"];
                                points[i]=k;
                            }
                            transform["keys"]=points;
                            expected["transform"]=transform;
                            return clip()==expected;
                        };
                        const double left=keys()[1].toObject()["gainDb"].toDouble();
                        if (left<=lower || !samePair(left) || !backend.undo() || clip()!=slope) return failed(566);
                        for (double delta:{-150.,150.}) {
                            if (!backend.timelineGainKeys(id,backend.revision(),"moveSegment",48,108,delta)["ok"].toBool()
                                || !samePair(delta<0?-96:20) || !backend.undo() || clip()!=slope) return failed(567);
                        }
                        if (!backend.timelineGainKeys(id,backend.revision(),"moveSegment",48,180,1).isEmpty() ||
                            !backend.undo() || clip()!=four) return failed(568);
                        backend.selectClip(id);
                        settle();
                        std::cout<<"PASS segment undo, redo, slope, pointer drift and common bounds"<<std::endl;
                    }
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
                        !backend.timelineGainKeys(id,locked,"moveSegment",48,108,-6).isEmpty() ||
                        backend.revision()!=locked || clip()!=four) return failed(562);
                    std::cout<<"PASS playhead key, trimmed source alignment, stale and locked track protection"<<std::endl;
                    std::cout<<"PASS four gain keys, delete, retime, undo, live preview, cancel, export and reopen"<<std::endl;
                    return 0;
                }
