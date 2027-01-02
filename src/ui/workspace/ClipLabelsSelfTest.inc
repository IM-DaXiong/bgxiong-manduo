// Test a fresh clip or an isolated copy of a saved timeline, never the supplied original.
if (arguments.contains("--self-test-clip-labels")) {
    auto& tmp=*clipLabelFixture;
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    if (!win || !tmp.isValid()) return 901;
    const auto input=arguments.last();
    const bool full=QFileInfo(input).isDir();
    backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
    if (full) {
        if (!QFile::copy(QDir(input).filePath("project.manduo"),tmp.filePath("project.manduo")) ||
            !backend.openProject(tmp.path())) return 902;
    } else if (!backend.createProject(tmp.filePath("timeline"),"labels","Labels",640,360,24,1) ||
               !backend.importFiles({input}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1"))
        return 903;
    auto settle=[&](int ms=100) {QElapsedTimer t;t.start();while(t.elapsed()<ms) app.processEvents(QEventLoop::AllEvents,15);};
    win->resize(1480,900);
    win->show();
    win->requestActivate();
    backend.activateMonitor("program");
    backend.setPlayhead(1);
    settle(350);
    auto initial=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    auto first=[&](const QString& key) {
        return initial[key].toArray().at(0).toObject()["clips"].toArray().at(0).toObject()["clipId"].toString();
    };
    auto video=first("videoTracks"),audio=first("audioTracks");
    if (audio.isEmpty() || video.isEmpty()) return 904;
    auto press=[&](int k,Qt::KeyboardModifiers mods=Qt::NoModifier) {
        for(auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
            QKeyEvent e(type,k,mods);
            QCoreApplication::sendEvent(win,&e);
        }
    };
    if(!full) {
        QVector<QQuickItem*> items;
        collectNamed(win->contentItem(),"timelineClip."+video,items);
        if(items.empty()) return 905;
        auto* clip=items.first();
        auto local=clip->mapToScene({std::min(48.,clip->width()/2),clip->height()/2});
        for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent event(type,local,win->mapToGlobal(local.toPoint()),Qt::RightButton,
                type==QEvent::MouseButtonPress?Qt::RightButton:Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&event);
        }
        settle();
        auto* menu=win->findChild<QObject*>("clipDeleteMenu");
        auto* colors=win->findChild<QObject*>("clipColorMenu");
        if (!menu || !colors || !menu->property("visible").toBool() ||
            !colors->property("enabled").toBool() || colors->property("count").toInt()!=9) return 906;
        menu->setProperty("currentIndex",2);
        press(Qt::Key_Right);settle();
        if(!colors->property("visible").toBool()) return 907;
        colors->setProperty("currentIndex",1);
        press(Qt::Key_Return);settle();
        if(backend.timelineColors().value(video).toString()!="orange" ||
           clip->property("labelSwatch").toString().isEmpty()) return 908;
        if(!backend.undo() || !backend.timelineColors().isEmpty() || !backend.redo()) return 909;
        settle();
    }
    auto item=[&](QString name)->QQuickItem* {
        QVector<QQuickItem*> all;
        collectNamed(win->contentItem(),name,all);
        for(auto* i:all) if(i->isVisible()) return i;
        return nullptr;
    };
    auto firstChild=[&](QQuickItem* parent,QString name)->QQuickItem* {
        QVector<QQuickItem*> all;
        if(parent) collectNamed(parent,name,all);
        return all.isEmpty()?nullptr:all.first();
    };
    auto borderColorOf=[](QQuickItem* rect)->QColor {
        auto* pen=rect?rect->property("border").value<QObject*>():nullptr;
        return pen?pen->property("color").value<QColor>():QColor{};
    };
    auto waitForWave=[&](QQuickItem* wave,const QUrl& avoid,int timeoutMs)->QUrl {
        QElapsedTimer t;t.start();
        while(t.elapsed()<timeoutMs) {
            const auto src=wave->property("source").toUrl();
            if(!src.isEmpty() && src!=avoid && QFileInfo::exists(src.toLocalFile())) return src;
            settle(30);
        }
        return {};
    };
    auto countWavePixels=[](const QUrl& url,int& greenDom,int& redDom)->bool {
        greenDom=0; redDom=0;
        QImage img(url.toLocalFile());
        if(img.isNull()) return false;
        const auto argb=img.convertToFormat(QImage::Format_ARGB32);
        for(int y=0;y<argb.height();++y) {
            const auto* row=reinterpret_cast<const QRgb*>(argb.constScanLine(y));
            for(int x=0;x<argb.width();++x) {
                if(qAlpha(row[x])<32) continue;
                const int r=qRed(row[x]), g=qGreen(row[x]);
                if(g>r+20) ++greenDom;
                if(r>g+60) ++redDom;
            }
        }
        return true;
    };
    if(!full) {
        auto* videoItem=item("timelineClip."+video);
        if(!videoItem || videoItem->property("color").value<QColor>()!=QColor("#ff9945") ||
           borderColorOf(videoItem)!=QColor("#ff9945") ||
           videoItem->property("labelText").toString().isEmpty()) return 946;
    }
    auto* audioItem=item("timelineClip."+audio);
    auto* audioWave=firstChild(audioItem,"clipPreview");
    if(!audioItem || !audioWave) return 947;
    const QColor defaultAudioFill=backend.displaySkin().value("clipAudio").value<QColor>();
    const QUrl defaultWaveUrl=waitForWave(audioWave,{},5000);
    int defGreen=0, defRed=0;
    if(defaultWaveUrl.isEmpty() || !countWavePixels(defaultWaveUrl,defGreen,defRed) || defGreen<=0 ||
       audioItem->property("color").value<QColor>()!=defaultAudioFill) {
        qWarning()<<"default-wave-check"<<defaultWaveUrl<<defGreen<<defRed<<audioItem->property("color");
        return 948;
    }
    backend.selectClip(audio);
    if(!backend.setSelectionColor("red") || backend.timelineColors().value(audio).toString()!="red") return 910;
    settle(60);
    auto* audioTint=firstChild(audioItem,"clipLabelTint");
    if(audioItem->property("color").value<QColor>()!=QColor("#f56461") ||
       borderColorOf(audioItem)!=QColor("#f56461") ||
       !audioTint || audioTint->z()!=0) {
        qWarning()<<"red-audio-style"<<audioItem->property("color")<<borderColorOf(audioItem)<<(audioTint?audioTint->z():-1);
        return 949;
    }
    const QUrl redWaveUrl=waitForWave(audioWave,defaultWaveUrl,5000);
    int redGreen=0, redStrong=0;
    if(redWaveUrl.isEmpty() || !countWavePixels(redWaveUrl,redGreen,redStrong) || redStrong<=0 || redGreen!=0) {
        qWarning()<<"red-wave-check"<<redWaveUrl<<redGreen<<redStrong;
        return 950;
    }
    if(!full) {
        const auto output=qEnvironmentVariable("MANDUO_LABEL_TEST_IMAGE");
        if(!output.isEmpty()) {
            settle(220);
            const auto img=win->grabWindow();
            const auto dpr=img.devicePixelRatio();
            if(auto* tl=item("timeline")) {
                const auto top=std::max(0,qRound(tl->mapToScene({0,0}).y()*dpr));
                const auto h=std::min(img.height()-top,qRound(tl->height()*dpr));
                if(!img.copy(0,top,img.width(),h).save(QFileInfo(output).dir().filePath("clip-colors.png"))) return 951;
            }
        }
    }
    backend.selectClip("");
    settle(120);
    if(audioItem->property("color").value<QColor>()!=QColor("#f56461") ||
       borderColorOf(audioItem)!=QColor("#f56461")) {
        qWarning()<<"unselected-red-audio-style"<<audioItem->property("color")<<borderColorOf(audioItem);
        return 953;
    }
    if(!full) {
        const auto output=qEnvironmentVariable("MANDUO_LABEL_TEST_IMAGE");
        if(!output.isEmpty()) {
            settle(120);
            const auto img=win->grabWindow();
            const auto dpr=img.devicePixelRatio();
            if(auto* tl=item("timeline")) {
                const auto top=std::max(0,qRound(tl->mapToScene({0,0}).y()*dpr));
                const auto h=std::min(img.height()-top,qRound(tl->height()*dpr));
                if(!img.copy(0,top,img.width(),h).save(QFileInfo(output).dir().filePath("clip-colors-unselected.png"))) return 954;
            }
        }
    }
    backend.selectClip(audio);
    settle(40);
    if(!backend.setSelectionColor("") || backend.timelineColors().contains(audio)) return 911;
    settle(60);
    const QColor expectedResetFill=audioItem->property("selected").toBool()
        ? QColor(backend.displaySkin().value("clipSelected").toString())
        : defaultAudioFill;
    const QColor expectedResetBorder(backend.displaySkin().value("clipBorder").toString());
    const QUrl resetWaveUrl=waitForWave(audioWave,redWaveUrl,5000);
    int resetGreen=0, resetRed=0;
    const bool resetRead=countWavePixels(resetWaveUrl,resetGreen,resetRed);
    if(audioItem->property("color").value<QColor>()!=expectedResetFill ||
       borderColorOf(audioItem)!=expectedResetBorder ||
       resetWaveUrl.isEmpty() || !resetRead || resetGreen<=0 || resetRed!=0) {
        qWarning()<<"reset-wave-check"
                  <<"color"<<audioItem->property("color")<<"expected"<<expectedResetFill
                  <<"border"<<borderColorOf(audioItem)<<"expectedBorder"<<expectedResetBorder
                  <<"defaultWave"<<defaultWaveUrl<<"redWave"<<redWaveUrl<<"resetWave"<<resetWaveUrl
                  <<"requested"<<audioWave->property("requestedUrl")<<"source"<<audioWave->property("source")
                  <<"read"<<resetRead<<"green"<<resetGreen<<"red"<<resetRed;
        return 952;
    }
    settle();
    auto* timeline=item("timeline");
    if (!timeline) return 916;
    if (!full) {
        win->resize(2048,1220);settle(250);
        auto* follow=item("timelineSelectionFollow");
        if (!follow) return 917;
        const auto center=follow->mapToScene({0,follow->height()/2}).y();
        for (const QString& name:QStringList{"timelineClipMix","timelineRemoveSilence","resetProps","timelineRippleButton","timelineSnapButton"}) {
            auto* b=item(name);
            if (!b || b->height()!=28 || std::abs(b->mapToScene({0,b->height()/2}).y()-center)>0.51) {
                qWarning()<<"misaligned"<<name<<b<<center;
                return 918;
            }
        }
        auto output=qEnvironmentVariable("MANDUO_LABEL_TEST_IMAGE");
        if(!output.isEmpty()) {
            const auto img=win->grabWindow();
            const auto dpr=img.devicePixelRatio();
            if(!img.copy(0,qRound((center-24)*dpr),img.width(),qRound(48*dpr)).save(output))return 919;
        }
    }
    if (full) {
        const double prior=timeline->property("pixelsPerFrame").toDouble();
        backend.setPlayhead(4137);settle();
        auto* body=item("timelineBody");
        if(!body) return 920;
        for(bool pointer:{false,true}) {
            press(Qt::Key_Z,Qt::ShiftModifier);settle();
            const double fit=timeline->property("pixelsPerFrame").toDouble();
            if(fit>=prior || timeline->property("fitRestoreScale").toDouble()!=prior)return 921;
            auto where=pointer?body->mapToScene({body->width()*.6,50}):QPointF(5,5);
            QMouseEvent move(QEvent::MouseMove,where,win->mapToGlobal(where.toPoint()),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&move);settle();
            const auto px=timeline->property("fitPointerX").toDouble();
            if ((px>=0)!=pointer)return 922;
            const double x=pointer?px-timeline->property("nameWidth").toDouble():backend.playhead()*fit;
            const double anchor=(timeline->property("scrollX").toDouble()+x)/fit;
            press(Qt::Key_Z,Qt::ShiftModifier);settle();
            const double restored=timeline->property("pixelsPerFrame").toDouble();
            const double drift=std::abs((timeline->property("scrollX").toDouble()+x)/restored-anchor);
            qWarning()<<"fit-scale"<<fit<<restored<<"pointer"<<pointer<<"drift"<<drift;
            if (std::abs(restored-prior)>1e-6 || drift>1.0)return 923;
        }
    }
    for (bool keypad:{false,true}) {
        const auto ctrl=Qt::ControlModifier|(keypad?Qt::KeypadModifier:Qt::NoModifier);
        auto scale=[&]{return timeline->property("pixelsPerFrame").toDouble();};
        const double start=scale();
        press(keypad?Qt::Key_Plus:Qt::Key_Equal,ctrl);settle();
        qWarning()<<"zoom in"<<keypad<<start<<scale();
        if(scale()<=start) return 924;
        press(Qt::Key_Minus,ctrl);settle();
        if(std::abs(scale()-start)>1.e-6) return 925;
        if (!keypad) {
            press(Qt::Key_Plus,Qt::ControlModifier|Qt::ShiftModifier);settle();
            if (scale()<=start) return 926;
            press(Qt::Key_Minus,ctrl);settle();
        }
    }
    auto mouse=[&](QEvent::Type type,QPointF pos) {
        QMouseEvent event(type,pos,win->mapToGlobal(pos.toPoint()),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
            type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
        QCoreApplication::sendEvent(win,&event);
    };
    auto centerOf=[](QQuickItem* i){return i->mapToScene({i->width()/2,i->height()/2});};
    if (!full) {
        if(initial["audioTracks"].toArray().size()<2 && !backend.addAudioTrack())return 927;
        if(initial["videoTracks"].toArray().size()<2 && !backend.addVideoTrack())return 928;
        settle(250);
        for(const QString& field:QStringList{"trackMute.A","trackSolo.A","trackVideo.V","trackActive.V"}) {
            auto* a=item(field+"1");
            auto* b=item(field+"2");
            if(!a || !b)return 929;
            auto rev=backend.revision();
            const bool was=a->property("primary").toBool();
            const auto p=centerOf(a),q=centerOf(b);
            mouse(QEvent::MouseButtonPress,p);
            mouse(QEvent::MouseMove,q);
            mouse(QEvent::MouseMove,p);
            const bool staged=a->property("primary").toBool()!=was && b->property("primary").toBool()!=was;
            mouse(QEvent::MouseButtonRelease,p);settle();
            const bool active=field.startsWith("trackActive");
            qWarning()<<"track brush"<<field<<p<<q<<staged<<backend.revision()-rev;
            if(!staged || backend.revision()!=rev+(active?0:1) || !item(field+"2") ||
               item(field+"2")->property("primary").toBool()==was)return 930;
            if(!active && !backend.undo())return 931;
            settle();
        }
    }
    int fullRefresh=0;
    auto watch=QObject::connect(&backend,&Backend::projectChanged,[&]{++fullRefresh;});
    for (int frame:{5,11,17,23,29,35}) {
        backend.setPlayhead(frame);
        settle(20);
        auto rev=backend.revision();
        QElapsedTimer clock;clock.start();
        press(Qt::Key_M);
        const auto elapsed=clock.elapsed();
        if(backend.revision()!=rev+1) return 912;
        press(Qt::Key_M);
        if(backend.revision()!=rev+1) return 913;
        std::cerr<<"marker-frame="<<frame<<" dispatch-ms="<<elapsed<<" full-refresh="<<fullRefresh<<std::endl;
    }
    auto* solo=item("trackSolo.A1");
    if(!solo)return 932;
    const auto spot=centerOf(solo);
    auto rev=backend.revision();
    QElapsedTimer burst;burst.start();
    for(int n=0;n<10;++n) {
        mouse(QEvent::MouseButtonPress,spot);
        mouse(QEvent::MouseButtonRelease,spot);
    }
    qWarning()<<"10 solo clicks ms"<<burst.elapsed()<<"commits"<<backend.revision()-rev;
    if(backend.revision()!=rev+10)return 933;
    QObject::disconnect(watch);
    if (fullRefresh || backend.timelineMarkers().size()!=initial["markers"].toArray().size()+6) return 914;
    if (!backend.undo() || !backend.redo()) return 915;
    if (!full) {
        auto child=[&](QQuickItem* parent,QString name)->QQuickItem* {
            QVector<QQuickItem*> all;
            if(parent)collectNamed(parent,name,all);
            return all.isEmpty()?nullptr:all.first();
        };
        for(bool ripple:{false,true})for(bool left:{false,true}) {
            timeline->setProperty("rippleTrim",ripple);
            backend.selectClip(video);settle(200);
            auto* picture=item("timelineClip."+video);
            auto* sound=item("timelineClip."+audio);
            if(!picture || !sound)return 938;
            auto* source=left?picture:sound;
            const auto p=source->mapToScene({left?2.:source->width()-2,source->height()/2});
            const auto q=p+QPointF(left?26:-26,0);
            const double initialWidth=picture->width();
            auto old=backend.revision();
            mouse(QEvent::MouseButtonPress,p);
            QElapsedTimer drag;drag.start();
            for(int i=1;i<=26;++i)mouse(QEvent::MouseMove,p+(q-p)*(i/26.));
            const auto dispatch=drag.elapsed();
            settle(100);
            qWarning()<<"trim dispatch ms"<<dispatch<<"ripple"<<ripple<<"left"<<left<<initialWidth<<picture->width()<<sound->width();
            if(picture->width()>=initialWidth-5)return 939;
            for(auto* clip:{picture,sound}) {
                auto* viewport=child(clip,"previewViewport");
                auto* strip=child(clip,"clipPreview");
                if(!viewport || !strip || !viewport->clip() ||
                  std::abs(strip->width()-(initialWidth-2))>1.1 ||
                  std::abs(viewport->property("originX").toDouble()-(left?clip->width()-initialWidth:0))>1.1)
                    return 940;
            }
            mouse(QEvent::MouseButtonRelease,q);settle(300);
            if(backend.revision()!=old+1)return 941;
            source=item("timelineClip."+(left?video:audio));
            if(!source)return 942;
            {
                const auto edge=source->mapToScene({left?2.:source->width()-2,source->height()/2});
                const auto end=edge+QPointF(left?-14:14,0);
                mouse(QEvent::MouseButtonPress,edge);
                mouse(QEvent::MouseMove,end);
                settle(180);
                auto* ext=child(source,"trimPreviewExtension");
                if(!ext || ext->property("source").toUrl().isEmpty() || ((ext->property("offset").toInt()<0)!=left))return 943;
                mouse(QEvent::MouseButtonRelease,end);settle(300);
                if(backend.revision()!=old+2 || !backend.undo())return 944;
            }
            if(!backend.undo())return 945;
            settle(200);
        }
    }
    if (!full) {
        auto* openMgr=win->findChild<QObject*>("openCaptionManager");
        win->resize(1480,900);settle();
        auto shot=[&](QString name){
            settle(260);
            const auto output=qEnvironmentVariable("MANDUO_LABEL_TEST_IMAGE");
            return output.isEmpty() || win->grabWindow().save(QFileInfo(output).dir().filePath(name+".png"));
        };
        if(!openMgr || !QMetaObject::invokeMethod(win,"openCaptionManager",Q_ARG(QVariant,QVariant("")),Q_ARG(QVariant,QVariant(false))) ||
           !shot("caption-empty"))return 934;
        auto* create=item("captionMgrAddSub");
        if(!create)return 935;
        const auto p=centerOf(create);
        mouse(QEvent::MouseButtonPress,p);
        mouse(QEvent::MouseButtonRelease,p);
        settle(150);
        if(!shot("caption-edit") || backend.activeCaptionId().isEmpty())return 936;
        win->resize(1100,550);
        if(!shot("caption-small"))return 937;
    }
    std::cerr<<"PASS clip colors, keyboard markers, zoom, track brush and history"<<std::endl;
    return 0;
}
