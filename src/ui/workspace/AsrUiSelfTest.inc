    if (arguments.contains("--self-test-asr-ui")) {
        if (engine.rootObjects().isEmpty()) return 302;
        auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        QTemporaryDir tmp;
        if (!win || !tmp.isValid()) return 303;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("asr-ui"),"asr-ui","QA",640,360,24,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 304;
        auto settle=[&]{QElapsedTimer t;t.start();while(t.elapsed()<350)app.processEvents(QEventLoop::AllEvents,30);};
        win->resize(1366,768);
        win->show();
        settle();
        auto* captions=win->findChild<QObject*>("captionsDialog");
        auto* agent=win->findChild<QObject*>("agentConnectDialog");
        if (!captions || !agent) return 305;
        if (!QMetaObject::invokeMethod(captions,"editCue",Q_ARG(QVariant,QVariant(-1)))) return 306;
        settle();
        QElapsedTimer catalogWait; catalogWait.start();
        while (captions->property("catalogBusy").toBool() && catalogWait.elapsed()<8000) {
            app.processEvents(); QThread::msleep(20);
        }
        auto lookup=[&](const QString& name)->QQuickItem* {
            QVector<QQuickItem*> items;
            collectNamed(win->contentItem(), name, items);
            for (auto* it:items) if (it->isVisible()) return it;
            return items.isEmpty()?nullptr:items.front();
        };
        if (!lookup("captionSourceBigbear") || !lookup("captionSourceCustom") ||
            !lookup("captionRefreshCatalog") || !lookup("captionRecognize") ||
            !lookup("captionModelPicker")) return 307;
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
        QMetaObject::invokeMethod(captions,"close");
        settle();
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
        std::cout<<"PASS captions source/model controls and single copy without token leak"<<std::endl;
        return 0;
    }
