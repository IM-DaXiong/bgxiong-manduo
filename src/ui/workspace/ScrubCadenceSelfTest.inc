        // Exercise the real QML ruler. Only available with an isolated MANDUO_TEST_ROOT.
        if (arguments.contains("--self-test-scrub-cadence")) {
            const int width = arguments.value(arguments.size()-2).toInt();
            if ((width != 1920 && width != 3840) ||
                !backend.createProject(QDir(testRoot).filePath("scrub"),"scrub","QA",width,width*9/16,24,1) ||
                !backend.importFiles({arguments.last()}) || backend.sourceDurationFrames()!=120 ||
                !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 551;
            backend.activateMonitor("program");
            QMetaObject::invokeMethod(flow,"skip");
            win->grabWindow();
            auto findItem=[&](const QString& name) -> QQuickItem* {
                QVector<QQuickItem*> items;
                collectNamed(win->contentItem(),name,items);
                for(auto* i:items) if(i->isVisible() && i->width()>0) return i;
                return nullptr;
            };
            auto* timeline=findItem("timeline");
            auto* ruler=findItem("timelineRuler");
            if(!timeline || !ruler) return 552;
            const auto margin=timeline->property("nameWidth").toReal();
            const int scale=std::min(5,int((ruler->width()-margin-18)/120));
            if(scale<2) return 553;
            timeline->setProperty("pixelsPerFrame",scale);
            timeline->setProperty("scrollX",0);
            auto decode=[](const QImage& im) {
                if(im.isNull()) return -1;
                int id=0;
                for(int bit=0;bit<8;++bit)
                    if(im.pixelColor((2*bit+1)*im.width()/16,im.height()/2).red()>128) id|=1<<bit;
                return id;
            };
            auto settle=[&](int duration) {
                QElapsedTimer wait;
                wait.start();
                while(wait.elapsed()<duration) {
                    QCoreApplication::processEvents(QEventLoop::AllEvents,2);
                    QThread::msleep(1);
                }
            };
            settle(450);
            win->grabWindow();
            const auto revision=backend.revision();
            QElapsedTimer timer;
            timer.start();
            auto ms=[&]{return timer.nsecsElapsed()/1.e6;};
            std::vector<double> callback,gaps,lag,release,dispatch;
            int count=0,wrong=0,late=0,backward=0,forward=0,prev=-1,direction=1;
            bool dragging=false;
            double lastFrame=0;
            QObject recording;
            auto submitted=std::make_shared<std::atomic<int>>(0);
            auto lastSync=std::make_shared<std::atomic<int>>(-1);
            auto published=std::make_shared<std::atomic<int>>(-1);
            QObject::connect(win,&QQuickWindow::afterSynchronizing,&recording,[=] {
                const auto n=published->load();
                if(n>=0 && lastSync->exchange(n)!=n) ++*submitted;
            },Qt::DirectConnection);
            QObject::connect(&backend,&Backend::framesChanged,&recording,[&] {
                const auto image=backend.programFrame();
                const int id=decode(image);
                if(id==prev || !dragging) return;
                if(id<0 || id>=120) {++wrong;return;}
                published->store(id);
                ++count;
                if(direction>0) ++forward; else ++backward;
                if(prev>=0 && (id-prev)*direction<0) ++wrong;
                prev=id;
                lag.push_back(std::abs(id-backend.playhead()));
                const auto now=ms();
                gaps.push_back(now-lastFrame);
                lastFrame=now;
            });
            double lastCallback=0;
            bool interruptingPlayback=false;
            auto mouse=[&](QEvent::Type type,int target) {
                auto pos=ruler->mapToScene({margin+target*scale,5.});
                const auto start=ms();
                QMouseEvent event(type,pos,pos,win->mapToGlobal(pos),
                                  type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                                  type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&event);
                lastCallback=ms()-start;
                if(!interruptingPlayback) callback.push_back(lastCallback);
                if(backend.playhead()!=target) {
                    std::cerr<<"ruler event missed target "<<target<<" got "<<backend.playhead()<<std::endl;
                    return false;
                }
                return true;
            };
            auto releaseAt=[&](int target, double& latency) {
                const auto released=ms();
                if(!mouse(QEvent::MouseButtonRelease,target)) return 556;
                const auto correct=[&]{
                    const auto image=backend.programFrame();
                    return !backend.playing() && backend.playhead()==target && image.width()==width &&
                        image.height()==width*9/16 && decode(image)==target;
                };
                while(!correct() && ms()-released<5000) {
                    QCoreApplication::processEvents(QEventLoop::AllEvents,2);
                    QThread::msleep(1);
                }
                if(!correct()) {
                    std::cerr<<"release "<<target<<" decoded "<<decode(backend.programFrame())
                        <<" width "<<backend.programFrame().width()<<std::endl;
                    return 557;
                }
                latency=ms()-released;
                const auto guard=QObject::connect(&backend,&Backend::framesChanged,&recording,[&]{
                    if(!correct()) ++late;
                });
                settle(250);
                QObject::disconnect(guard);
                return correct()?0:558;
            };
            for(int sweep=0;sweep<3;++sweep) {
                int start=4+sweep;
                direction=1;
                dragging=true;
                prev=-1;
                lastFrame=ms();
                if(!mouse(QEvent::MouseButtonPress,start)) return 554;
                double lastEvent=ms();
                int target=start;
                for(int i=1;i<=84;++i) {
                    while(ms()-lastEvent<16) {
                        QCoreApplication::processEvents(QEventLoop::AllEvents,2);
                        QThread::msleep(1);
                    }
                    const auto now=ms();
                    dispatch.push_back(now-lastEvent);
                    lastEvent=now;
                    if(i==52) {direction=-1;prev=-1;}
                    target+=direction*2;
                    if(!mouse(QEvent::MouseMove,target)) return 555;
                }
                dragging=false;
                double latency=0;
                if(int rc=releaseAt(target,latency)) return rc;
                release.push_back(latency);
            }
            // Keep the three stopped sweeps comparable. Time the playback interruption separately.
            const auto elapsed=timer.elapsed();
            const auto submittedDuringDrag=submitted->load();
            const auto from=backend.playhead();
            interruptingPlayback=true;
            backend.togglePlay();
            if(!waitUntil(backend,[&]{return backend.playing() && backend.playhead()>=from+6;},5000)) return 560;
            const int advanced=backend.playhead()-from;
            if(!mouse(QEvent::MouseButtonPress,84) || backend.playing()) return 561;
            const auto playingPress=lastCallback;
            settle(16);
            if(!mouse(QEvent::MouseMove,80)) return 562;
            double playingRelease=0;
            if(int rc=releaseAt(80,playingRelease)) return rc;
            auto pct=[](std::vector<double> v,int p) {
                if(v.empty()) return -1.;
                std::sort(v.begin(),v.end());
                return v[(v.size()-1)*p/100];
            };
            std::cerr<<"scrub width="<<width<<" events="<<callback.size()<<" updates="<<count
                <<" forward="<<forward<<" backward="<<backward<<" submitted="<<submittedDuringDrag
                <<" inputP95="<<pct(callback,95)<<" inputMax="<<pct(callback,100)
                <<" dispatchP95="<<pct(dispatch,95)<<" gapP95="<<pct(gaps,95)<<" gapMax="<<pct(gaps,100)
                <<" lagFramesP95="<<pct(lag,95)<<" releaseP50="<<pct(release,50)
                <<" releaseMax="<<pct(release,100)<<" wrong="<<wrong<<" late="<<late
                <<" elapsed="<<elapsed<<" advanced="<<advanced<<" playingPress="<<playingPress
                <<" playingRelease="<<playingRelease<<std::endl;
            return backend.revision()==revision && !wrong && !late && forward>0 && backward>0 ? 0 : 559;
        }
