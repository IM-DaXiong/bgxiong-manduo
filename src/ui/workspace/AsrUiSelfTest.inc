    if (arguments.contains("--self-test-asr-ui")) {
        if (engine.rootObjects().isEmpty()) return 302;
        auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        QTemporaryDir tmp;
        if (!win || !tmp.isValid()) return 303;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("asr-ui"),"asr-ui","QA",640,360,25,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 304;
        auto settle=[&]{QElapsedTimer t;t.start();while(t.elapsed()<350)app.processEvents(QEventLoop::AllEvents,30);};
        win->resize(1366,768);
        win->show();
        settle();
        auto* recPage=win->findChild<QObject*>("captionRecognizePage");
        auto* capWinObj=win->findChild<QObject*>("captionManagerWindow");
        auto* agent=win->findChild<QObject*>("agentConnectDialog");
        if (!recPage || !capWinObj || !agent) return 305;
        if (!QMetaObject::invokeMethod(win,"openCaptionRecognize",Q_ARG(QVariant,false))) return 306;
        settle();
        QElapsedTimer catalogWait; catalogWait.start();
        while (recPage->property("catalogBusy").toBool() && catalogWait.elapsed()<8000) {
            app.processEvents(); QThread::msleep(20);
        }
        auto lookup=[&](const QString& name)->QQuickItem* {
            QVector<QQuickItem*> items;
            collectNamed(win->contentItem(), name, items);
            for (auto* it:items) if (it->isVisible()) return it;
            return items.isEmpty()?nullptr:items.front();
        };
        auto checkInside=[&](QQuickItem* it, QQuickItem* container, const char* tag)->bool {
            if (!it || !container) { std::cerr<<"missing item "<<tag<<std::endl; return false; }
            const QRectF r = it->mapRectToScene(QRectF(0, 0, it->width(), it->height()));
            const QRectF c = container->mapRectToScene(QRectF(0, 0, container->width(), container->height()));
            if (r.width() <= 0 || r.height() <= 0) { std::cerr<<"zero rect "<<tag<<std::endl; return false; }
            if (r.left() < c.left() - 2 || r.right() > c.right() + 2 || r.top() < c.top() - 2 || r.bottom() > c.bottom() + 2) {
                std::cerr<<"out of bounds "<<tag<<" item="<<r.left()<<","<<r.top()<<","<<r.right()<<","<<r.bottom()
                         <<" container="<<c.left()<<","<<c.top()<<","<<c.right()<<","<<c.bottom()<<std::endl;
                return false;
            }
            return true;
        };
        auto* recBtn = lookup("captionRecognize");
        auto* srcBb = lookup("captionSourceBigbear");
        auto* srcCu = lookup("captionSourceCustom");
        auto* refBtn = lookup("captionRefreshCatalog");
        auto* modelBtn = lookup("captionModelPicker");
        if (!srcBb || !srcCu || !refBtn || !recBtn || !modelBtn) return 307;
        if (!checkInside(recBtn, win->contentItem(), "captionRecognize")) return 316;

        // Verify detached captionManagerWindow switches cleanly and stays on screen.
        if (!QMetaObject::invokeMethod(win,"setCaptionDetached",Q_ARG(QVariant,true))) return 317;
        settle();
        auto* capWin = qobject_cast<QQuickWindow*>(capWinObj);
        if (!capWin || !capWin->isVisible()) return 318;
        if (capWin->title() != QStringLiteral("语音识别字幕")) return 319;
        if (!QMetaObject::invokeMethod(win,"setCaptionDetached",Q_ARG(QVariant,false))) return 320;
        settle();
        if (!QMetaObject::invokeMethod(win,"closeCaptionManager")) return 321;
        settle();

        // Verify shared MdDialog maximize/restore/clamp on keysDialog.
        auto* keysDlg = win->findChild<QObject*>("keysDialog");
        if (!keysDlg) return 322;
        QMetaObject::invokeMethod(keysDlg, "open");
        settle();
        const qreal origW = keysDlg->property("width").toReal();
        const qreal origH = keysDlg->property("height").toReal();
        if (!QMetaObject::invokeMethod(keysDlg, "toggleMaximize")) return 323;
        settle();
        if (keysDlg->property("width").toReal() <= origW && win->width() > 800) return 324;
        if (!QMetaObject::invokeMethod(keysDlg, "toggleMaximize")) return 325;
        settle();
        if (std::abs(keysDlg->property("width").toReal() - origW) > 4 ||
            std::abs(keysDlg->property("height").toReal() - origH) > 4) return 326;
        auto* closeBtn = lookup("dialogCloseButton");
        win->resize(640, 420);
        settle();
        if (!checkInside(closeBtn, win->contentItem(), "keysCloseShrunk")) return 327;
        win->resize(1366, 768);
        settle();
        QMetaObject::invokeMethod(keysDlg, "close");
        settle();

        auto hasText=[&](const QString& text) {
            QList<QQuickItem*> stack{win->contentItem()};
            while (!stack.isEmpty()) {
                auto* it=stack.takeLast();
                if (it->property("text").toString()==text) return true;
                for (auto* child:it->childItems()) stack.append(child);
            }
            return false;
        };
        if (hasText(QStringLiteral("复制 MCP JSON")) || hasText(QStringLiteral("复制 HTTP JSON")) ||
            hasText(QStringLiteral("复制引导词")) || hasText(QStringLiteral("复制 HTTP 命令"))) return 308;

        for (const char* dlgName : {"assetInfoDialog", "renderDialog"}) {
            auto* d = win->findChild<QObject*>(dlgName);
            if (!d) return 328;
            QMetaObject::invokeMethod(d, "open");
            settle();
            QMetaObject::invokeMethod(d, "close");
            settle();
        }
        if (!QMetaObject::invokeMethod(agent,"refreshAndOpen")) return 309;
        settle();
        auto* copy=lookup("copyAgentHandoff");
        if (!copy || copy->property("text").toString()!=QStringLiteral("复制给智能体")) return 310;
        if (hasText(QStringLiteral("复制 MCP JSON")) || hasText(QStringLiteral("复制 HTTP JSON")) ||
            hasText(QStringLiteral("复制引导词"))) return 311;
        auto copyHandoff=[&]{
            for (int i=0;i<8;++i) {
                if (backend.copyAgentHandoff(QStringLiteral("lite"), {}, QStringLiteral("connect"))) return true;
                app.processEvents(); QThread::msleep(40);
            }
            return false;
        };
        if (!copyHandoff()) return 312;
        const auto clip=QGuiApplication::clipboard()->text();
        if (!clip.contains(QStringLiteral("mcpServers")) || clip.contains(QStringLiteral("Bearer ")) ||
            clip.contains(QStringLiteral("bearerToken"))) return 313;
        backend.startAgentHttp(QStringLiteral("lite"), {});
        QElapsedTimer httpWait; httpWait.start();
        while (backend.agentConnectStatus(QStringLiteral("lite"), {}).value("endpoint").toString().isEmpty() &&
               httpWait.elapsed()<10000) {
            app.processEvents(); QThread::msleep(20);
        }
        if (!copyHandoff()) {
            const auto st=backend.agentConnectStatus(QStringLiteral("lite"), {});
            std::cerr<<"http-copy-failed status="<<backend.statusText().toStdString()
                     <<" endpoint="<<st.value("endpoint").toString().toStdString()
                     <<" error="<<st.value("error").toString().toStdString()
                     <<" httpActive="<<st.value("httpActive").toBool()<<std::endl;
            backend.stopAgentHttp();
            return 314;
        }
        const auto httpClip=QGuiApplication::clipboard()->text();
        const bool leaked=httpClip.contains(QStringLiteral("Bearer ")) || httpClip.contains(QStringLiteral("bearerToken"));
        const bool hasRef=httpClip.contains(QStringLiteral("mcp-http-session"));
        backend.stopAgentHttp();
        QElapsedTimer stopWait; stopWait.start();
        while (backend.agentConnectStatus().value("httpActive").toBool() && stopWait.elapsed()<5000) {
            app.processEvents(); QThread::msleep(20);
        }
        if (leaked || !hasRef) return 315;
        std::cout<<"PASS R3 captions subpage, detached window, MdDialog max/restore/clamp and single copy without token leak"<<std::endl;
        return 0;
    }
