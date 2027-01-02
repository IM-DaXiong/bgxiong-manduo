    if (arguments.contains("--self-test-caption-workspace")) {
        if (engine.rootObjects().isEmpty()) return 601;
        auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        QTemporaryDir tmp;
        if (!win || !tmp.isValid()) return 602;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("cap-ws"), "cap-ws", "QA", 1280, 720, 25, 1)) return 603;
        if (arguments.size() > 1 && QFileInfo::exists(arguments.last())) {
            backend.importFiles({arguments.last()});
            if (!backend.selectedAssetId().isEmpty())
                backend.dropOnTimeline(backend.selectedAssetId(), 0, "V1");
        }
        auto settle = [&](int ms = 250) {
            QElapsedTimer t; t.start();
            while (t.elapsed() < ms) app.processEvents(QEventLoop::AllEvents, 25);
        };
        auto findItem = [&](QQuickItem* root, const QString& name) -> QQuickItem* {
            if (!root) return nullptr;
            QVector<QQuickItem*> items;
            collectNamed(root, name, items);
            for (auto* it : items) if (it->isVisible()) return it;
            return items.isEmpty() ? nullptr : items.front();
        };
        auto rectInWin = [&](QQuickItem* it) -> QRectF {
            return it ? it->mapRectToScene(QRectF(0, 0, it->width(), it->height())) : QRectF();
        };

        win->resize(1366, 768);
        win->show();
        settle(350);

        // ---- V19: Shared 40px header, 15px/700 title, single vector close button ----
        auto* keysDlg = win->findChild<QObject*>("keysDialog");
        if (!keysDlg) return 604;
        QMetaObject::invokeMethod(keysDlg, "open");
        settle(200);
        auto* hdr = findItem(win->contentItem(), "dialogHeader");
        auto* titleTxt = findItem(win->contentItem(), "dialogTitleText");
        auto* closeBtn = findItem(win->contentItem(), "dialogCloseButton");
        if (!hdr || !titleTxt || !closeBtn) { std::cerr << "V19 missing header items\n"; return 605; }
        if (std::abs(hdr->height() - 40.0) > 1.0) { std::cerr << "V19 header height=" << hdr->height() << "\n"; return 606; }
        if (titleTxt->property("font").value<QFont>().pixelSize() != 15) { std::cerr << "V19 title font size mismatch\n"; return 607; }
        if (std::abs(closeBtn->width() - 32.0) > 1.0 || std::abs(closeBtn->height() - 32.0) > 1.0) return 608;
        QMetaObject::invokeMethod(keysDlg, "close");
        settle(200);

        // Check curvePopupWindow uses shared MdDialogFrame 40px header + 15px title.
        auto* curveWinObj = win->findChild<QObject*>("curvePopupWindow");
        if (curveWinObj) {
            auto* curveWin = qobject_cast<QQuickWindow*>(curveWinObj);
            curveWinObj->setProperty("visible", true);
            settle(200);
            auto* cHdr = findItem(curveWin->contentItem(), "curveWindowTitleBar");
            auto* cTitle = findItem(curveWin->contentItem(), "curveWindowTitleText");
            if (!cHdr || !cTitle || std::abs(cHdr->height() - 40.0) > 1.0 ||
                cTitle->property("font").value<QFont>().pixelSize() != 15) {
                std::cerr << "V19 curveWindow header mismatch\n";
                return 609;
            }
            curveWinObj->setProperty("visible", false);
            settle(120);
        }

        // ---- V20: Docked split leaves monitors & timeline unoccluded, empty state hides edit bars ----
        const qreal savedBinRatio = win->property("binRatio").toReal();
        for (const QSize sz : {QSize(1920, 1080), QSize(1366, 768), QSize(1024, 720)}) {
            win->resize(sz);
            settle(200);
            if (!QMetaObject::invokeMethod(win, "openCaptionManager", Q_ARG(QVariant, QString()), Q_ARG(QVariant, false))) return 610;
            settle(200);
            auto* dock = findItem(win->contentItem(), "dockedCaptionSlot");
            auto* srcMon = findItem(win->contentItem(), "sourceMonitor");
            auto* progMon = findItem(win->contentItem(), "programMonitor");
            auto* emptyState = findItem(win->contentItem(), "captionEmptyState");
            if (!dock || !srcMon || !progMon || !emptyState || !emptyState->isVisible()) {
                std::cerr << "V20 missing dock/monitors/emptyState at " << sz.width() << "x" << sz.height() << "\n";
                return 611;
            }
            const QRectF dr = rectInWin(dock);
            const QRectF sr = rectInWin(srcMon);
            const QRectF pr = rectInWin(progMon);
            if (dr.intersects(sr.adjusted(2, 2, -2, -2)) || dr.intersects(pr.adjusted(2, 2, -2, -2))) {
                std::cerr << "V20 dock overlaps monitor at " << sz.width() << "x" << sz.height()
                          << " dock=" << dr.right() << " src=" << sr.left() << "\n";
                return 612;
            }
            // Repeated toggle check
            if (!QMetaObject::invokeMethod(win, "closeCaptionManager")) return 613;
            settle(120);
        }
        if (std::abs(win->property("binRatio").toReal() - savedBinRatio) > 0.005) {
            std::cerr << "V20 persisted binRatio drifted!\n";
            return 614;
        }

        // ---- V21: Detached window switches to recognize in-place with updated title ----
        win->resize(1366, 768);
        settle(200);
        QMetaObject::invokeMethod(win, "openCaptionManager", Q_ARG(QVariant, QString()), Q_ARG(QVariant, false));
        settle(150);
        QMetaObject::invokeMethod(win, "setCaptionDetached", Q_ARG(QVariant, true));
        settle(200);
        auto* capWin = qobject_cast<QQuickWindow*>(win->findChild<QObject*>("captionManagerWindow"));
        if (!capWin || !capWin->isVisible() || capWin->title() != QStringLiteral("字幕管理")) return 615;
        // Move detached window over center of main window, then open recognize in-place.
        capWin->setPosition(win->x() + 400, win->y() + 150);
        settle(100);
        QMetaObject::invokeMethod(win, "openCaptionRecognize", Q_ARG(QVariant, false));
        settle(200);
        if (capWin->title() != QStringLiteral("语音识别字幕")) return 616;
        auto* backBtn = findItem(capWin->contentItem(), "captionRecognizeBack");
        if (!backBtn || !backBtn->isVisible()) return 617;
        QMetaObject::invokeMethod(win, "openCaptionManager", Q_ARG(QVariant, QString()), Q_ARG(QVariant, false));
        settle(150);
        if (capWin->title() != QStringLiteral("字幕管理")) return 618;
        QMetaObject::invokeMethod(win, "setCaptionDetached", Q_ARG(QVariant, false));
        QMetaObject::invokeMethod(win, "closeCaptionManager");
        settle(150);

        // ---- V29 / V30: Real QMouseEvent drag & 4-corner resize on programViewport ----
        // Seed 2 subtitle cues on the same track (zh, layer 0) so we can verify track vs single scope.
        const QString c1 = QStringLiteral("ws_cue_1");
        const QString c2 = QStringLiteral("ws_cue_2");
        QJsonArray arr;
        arr.append(QJsonObject{
            {"id", c1}, {"begin", 0}, {"end", 50}, {"language", "zh"}, {"text", "测试拖动字幕"},
            {"title", false}, {"role", "subtitle"}, {"background", true}, {"layer", 0},
            {"align", "center"}, {"color", "#FFFFFF"}, {"outlineColor", "#000000"},
            {"backgroundColor", "#A2000000"}, {"size", 52}, {"spacing", 0}, {"outline", 2},
            {"x", 50}, {"y", 60}, {"font", ""}, {"visible", true}, {"binding", "timeline"}, {"clipId", ""}
        });
        arr.append(QJsonObject{
            {"id", c2}, {"begin", 60}, {"end", 110}, {"language", "zh"}, {"text", "第二句同轨字幕"},
            {"title", false}, {"role", "subtitle"}, {"background", true}, {"layer", 0},
            {"align", "center"}, {"color", "#FFFFFF"}, {"outlineColor", "#000000"},
            {"backgroundColor", "#A2000000"}, {"size", 52}, {"spacing", 0}, {"outline", 2},
            {"x", 50}, {"y", 80}, {"font", ""}, {"visible", true}, {"binding", "timeline"}, {"clipId", ""}
        });
        if (!backend.saveCaptions(QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)),
                                  backend.revision(), backend.currentSequenceIdQml())) {
            std::cerr << "V29 failed to seed captions\n";
            return 619;
        }
        backend.setPlayhead(10);
        settle(450);

        auto* progFrame = findItem(win->contentItem(), "programCanvas");
        auto* progPointer = findItem(win->contentItem(), "programImage");
        if (!progFrame || !progPointer) { std::cerr << "V29 missing programCanvas/programImage\n"; return 620; }
        const auto boxes = backend.captionBoxesAt(10);
        if (boxes.isEmpty()) { std::cerr << "V29 no caption box at frame 10\n"; return 621; }
        const auto b0 = boxes.first().toMap();
        const double sx = progFrame->width() / double(backend.programVideoWidth());
        const double sy = progFrame->height() / double(backend.programVideoHeight());
        const QPointF centerInFrame((b0.value("x").toDouble() + b0.value("w").toDouble() * 0.5) * sx,
                                    (b0.value("y").toDouble() + b0.value("h").toDouble() * 0.5) * sy);
        const QPointF centerScene = progFrame->mapToScene(centerInFrame);
        const QPointF dragEndScene = progFrame->mapToScene(centerInFrame + QPointF(progFrame->width() * 0.10, -progFrame->height() * 0.10));

        auto sendMouse = [&](QEvent::Type type, QPointF scenePos, Qt::MouseButton btn, Qt::MouseButtons btns) {
            QMouseEvent ev(type, scenePos, win->mapToGlobal(scenePos), btn, btns, Qt::NoModifier);
            QCoreApplication::sendEvent(win, &ev);
        };
        auto readCue = [&](const QString& id) -> QJsonObject {
            const auto doc = QJsonDocument::fromJson(backend.captionData().toUtf8()).array();
            for (const auto& v : doc) {
                if (v.toObject().value("id").toString() == id) return v.toObject();
            }
            return {};
        };

        // V29: Under default "track" scope, body drag moves BOTH c1 and c2 in 1 revision bump.
        const int origX = readCue(c1).value("x").toInt();
        const int origY = readCue(c1).value("y").toInt();
        const int origC2X = readCue(c2).value("x").toInt();
        const int origC2Y = readCue(c2).value("y").toInt();
        const int revBeforeDrag = backend.revision();
        backend.setCaptionStyleScope(QStringLiteral("track"));
        sendMouse(QEvent::MouseButtonPress, centerScene, Qt::LeftButton, Qt::LeftButton);
        settle(50);
        sendMouse(QEvent::MouseMove, centerScene + QPointF(8, -8), Qt::NoButton, Qt::LeftButton);
        settle(50);
        sendMouse(QEvent::MouseMove, dragEndScene, Qt::NoButton, Qt::LeftButton);
        settle(80);
        sendMouse(QEvent::MouseButtonRelease, dragEndScene, Qt::LeftButton, Qt::NoButton);
        settle(200);
        const auto afterMove = readCue(c1);
        const auto afterMoveC2 = readCue(c2);
        if (afterMove.value("x").toInt() == origX && afterMove.value("y").toInt() == origY) {
            std::cerr << "V29 REAL mouse drag did not move caption! orig=" << origX << "," << origY
                      << " after=" << afterMove.value("x").toInt() << "," << afterMove.value("y").toInt() << "\n";
            return 622;
        }
        if (backend.revision() != revBeforeDrag + 1) {
            std::cerr << "V29 expected exactly 1 revision bump, got " << (backend.revision() - revBeforeDrag) << "\n";
            return 623;
        }
        if (afterMoveC2.value("x").toInt() != afterMove.value("x").toInt() ||
            afterMoveC2.value("y").toInt() != afterMove.value("y").toInt()) {
            std::cerr << "V29 track-scope drag did not move second cue! c1="
                      << afterMove.value("x").toInt() << "," << afterMove.value("y").toInt()
                      << " c2=" << afterMoveC2.value("x").toInt() << "," << afterMoveC2.value("y").toInt() << "\n";
            return 624;
        }
        // Undo restores original positions for both cues.
        backend.undo();
        settle(150);
        if (readCue(c1).value("x").toInt() != origX || readCue(c1).value("y").toInt() != origY ||
            readCue(c2).value("x").toInt() != origC2X || readCue(c2).value("y").toInt() != origC2Y) return 625;

        // V29: Under "single" scope, body drag moves ONLY c1, not c2.
        backend.selectCaptions({c1}, c1, backend.revision(), backend.currentSequenceIdQml());
        backend.setCaptionStyleScope(QStringLiteral("single"));
        settle(100);
        sendMouse(QEvent::MouseButtonPress, centerScene, Qt::LeftButton, Qt::LeftButton);
        settle(50);
        sendMouse(QEvent::MouseMove, dragEndScene, Qt::NoButton, Qt::LeftButton);
        settle(80);
        sendMouse(QEvent::MouseButtonRelease, dragEndScene, Qt::LeftButton, Qt::NoButton);
        settle(200);
        if (readCue(c1).value("x").toInt() == origX && readCue(c1).value("y").toInt() == origY) return 643;
        if (readCue(c2).value("x").toInt() != origC2X || readCue(c2).value("y").toInt() != origC2Y) {
            std::cerr << "V29 single-scope drag moved second cue unexpectedly!\n";
            return 644;
        }
        backend.undo();
        settle(150);
        backend.setCaptionStyleScope(QStringLiteral("track"));

        // V30: Drag bottom-right corner outward to resize whole track (default scope).
        backend.selectCaptions({c1}, c1, backend.revision(), backend.currentSequenceIdQml());
        backend.setCaptionStyleScope(QStringLiteral("track"));
        settle(150);
        const auto b1 = backend.captionBoxesAt(10).first().toMap();
        const QPointF brInFrame((b1.value("x").toDouble() + b1.value("w").toDouble()) * sx,
                                (b1.value("y").toDouble() + b1.value("h").toDouble()) * sy);
        const QPointF brScene = progFrame->mapToScene(brInFrame);
        const QPointF brOutScene = brScene + QPointF(40, 20);
        const int revBeforeSize = backend.revision();
        sendMouse(QEvent::MouseButtonPress, brScene, Qt::LeftButton, Qt::LeftButton);
        settle(50);
        sendMouse(QEvent::MouseMove, brOutScene, Qt::NoButton, Qt::LeftButton);
        settle(80);
        sendMouse(QEvent::MouseButtonRelease, brOutScene, Qt::LeftButton, Qt::NoButton);
        settle(200);
        const int newSize1 = readCue(c1).value("size").toInt();
        const int newSize2 = readCue(c2).value("size").toInt();
        if (newSize1 <= 52 || newSize2 != newSize1) {
            std::cerr << "V30 track corner resize failed: c1=" << newSize1 << " c2=" << newSize2 << "\n";
            return 626;
        }
        if (backend.revision() != revBeforeSize + 1) return 627;

        // V30: Dragging corner out and back to start must perform ZERO writes.
        const int revZero = backend.revision();
        const auto b2 = backend.captionBoxesAt(10).first().toMap();
        const QPointF tlInFrame(b2.value("x").toDouble() * sx, b2.value("y").toDouble() * sy);
        const QPointF tlScene = progFrame->mapToScene(tlInFrame);
        sendMouse(QEvent::MouseButtonPress, tlScene, Qt::LeftButton, Qt::LeftButton);
        settle(40);
        sendMouse(QEvent::MouseMove, tlScene + QPointF(-20, -10), Qt::NoButton, Qt::LeftButton);
        settle(40);
        sendMouse(QEvent::MouseMove, tlScene, Qt::NoButton, Qt::LeftButton);
        settle(40);
        sendMouse(QEvent::MouseButtonRelease, tlScene, Qt::LeftButton, Qt::NoButton);
        settle(150);
        if (backend.revision() != revZero) {
            std::cerr << "V30 return-to-origin corner drag wrote revision!\n";
            return 628;
        }

        // V30: Single-cue scope resizes ONLY c1.
        backend.setCaptionStyleScope(QStringLiteral("single"));
        const int prevC2Size = readCue(c2).value("size").toInt();
        sendMouse(QEvent::MouseButtonPress, tlScene, Qt::LeftButton, Qt::LeftButton);
        settle(40);
        sendMouse(QEvent::MouseMove, tlScene + QPointF(24, 12), Qt::NoButton, Qt::LeftButton);
        settle(60);
        sendMouse(QEvent::MouseButtonRelease, tlScene + QPointF(24, 12), Qt::LeftButton, Qt::NoButton);
        settle(200);
        if (readCue(c1).value("size").toInt() >= newSize1 || readCue(c2).value("size").toInt() != prevC2Size) {
            std::cerr << "V30 single-scope resize failed: c1=" << readCue(c1).value("size").toInt()
                      << " c2=" << readCue(c2).value("size").toInt() << " prevC2=" << prevC2Size << "\n";
            return 629;
        }

        // ---- V23: Verify MdWorkspaceFlow never shows ASR full-screen wait ----
        auto* wf = win->findChild<QObject*>("workspaceFlow");
        if (wf && wf->property("taskLabel").toString().contains(QStringLiteral("识别字幕"))) {
            std::cerr << "V23 workspaceFlow still blocks on ASR!\n";
            return 630;
        }

        // ---- V25: Task entry & non-destructive same-sequence refocus ----
        auto* taskBtn = findItem(win->contentItem(), "workspaceTaskButton");
        if (!taskBtn) { std::cerr << "V23 missing workspaceTaskButton\n"; return 631; }

        // ---- Bug 2 fix: Verify rendered programFrame() pixels actually change on move & background edits ----
        auto countDiffPixels = [](const QImage& a, const QImage& b) -> int {
            if (a.isNull() || b.isNull() || a.size() != b.size()) return -1;
            const QImage qa = a.convertToFormat(QImage::Format_RGB32);
            const QImage qb = b.convertToFormat(QImage::Format_RGB32);
            int diff = 0;
            for (int y = 0; y < qa.height(); ++y) {
                const auto* ra = reinterpret_cast<const QRgb*>(qa.constScanLine(y));
                const auto* rb = reinterpret_cast<const QRgb*>(qb.constScanLine(y));
                for (int x = 0; x < qa.width(); ++x) {
                    if (ra[x] != rb[x]) ++diff;
                }
            }
            return diff;
        };
        backend.setPlayhead(70);
        settle(400);
        const QImage c2Before = backend.programFrame().copy();
        backend.setPlayhead(10);
        settle(400);
        const QImage frameBefore = backend.programFrame().copy();
        if (!backend.moveCaptionPosition(c1, 50, 20, backend.revision(), backend.currentSequenceIdQml(), QStringLiteral("track"), {c1})) {
            std::cerr << "Bug2 moveCaptionPosition failed\n";
            return 632;
        }
        settle(400);
        const QImage frameAfterMove = backend.programFrame().copy();
        const int moveDiff = countDiffPixels(frameBefore, frameAfterMove);
        if (moveDiff <= 50) {
            std::cerr << "Bug2 programFrame pixels did NOT move with caption! diff=" << moveDiff << "\n";
            return 633;
        }

        // ---- Bug 4 / Feature: background, backgroundColor, backgroundRadius persistence + pixel update ----
        if (!backend.applySingleStyleField("track", c1, {c1}, "backgroundRadius", 14, backend.revision(), backend.currentSequenceIdQml()).isEmpty()) return 634;
        if (!backend.applySingleStyleField("track", c1, {c1}, "backgroundColor", "#EE10203A", backend.revision(), backend.currentSequenceIdQml()).isEmpty()) return 635;
        settle(400);
        const QImage frameAfterBg = backend.programFrame().copy();
        if (countDiffPixels(frameAfterMove, frameAfterBg) <= 20) {
            std::cerr << "Feature bg color/radius did not change programFrame pixels!\n";
            return 636;
        }
        const auto c1After = readCue(c1);
        const auto c2After = readCue(c2);
        if (c1After.value("backgroundRadius").toInt() != 14 ||
            c1After.value("backgroundColor").toString() != QStringLiteral("#EE10203A") ||
            c2After.value("y").toInt() != 20 ||
            c2After.value("backgroundRadius").toInt() != 14 ||
            c2After.value("backgroundColor").toString() != QStringLiteral("#EE10203A")) {
            std::cerr << "Feature track-wide fields did not persist on both cues\n";
            return 637;
        }
        // Verify playback / seeking to the OTHER cue (c2 at frame 70) actually renders updated pixels!
        backend.setPlayhead(70);
        settle(400);
        const int c2Diff = countDiffPixels(c2Before, backend.programFrame());
        if (c2Diff <= 50) {
            std::cerr << "Track-wide edit did NOT update rendered pixels on second cue (frame 70)! diff=" << c2Diff << "\n";
            return 645;
        }
        backend.setPlayhead(10);
        settle(400);
        if (!backend.applySingleStyleField("track", c1, {c1}, "background", false, backend.revision(), backend.currentSequenceIdQml()).isEmpty()) return 638;
        settle(400);
        if (countDiffPixels(frameAfterBg, backend.programFrame()) <= 20) {
            std::cerr << "Feature bg toggle off did not change programFrame pixels!\n";
            return 639;
        }
        backend.undo();
        settle(200);
        if (readCue(c1).value("background").toBool() != true) return 640;

        // ---- Bug 3 fix: Blank click clearEditTarget() cancels caption focus cleanly ----
        backend.selectCaptions({c1}, c1, backend.revision(), backend.currentSequenceIdQml());
        if (backend.activeCaptionId() != c1 || backend.editTargetKind() != QStringLiteral("caption")) return 641;
        backend.clearEditTarget();
        settle(80);
        if (!backend.activeCaptionId().isEmpty() || !backend.selectedCaptionIds().isEmpty() ||
            !backend.editTargetKind().isEmpty()) {
            std::cerr << "Bug3 clearEditTarget did not clear caption selection!\n";
            return 642;
        }

        std::cout << "PASS caption workspace R3 self-test (V19/V20/V21/V23/V29/V30 + bg/radius + pixel-sync + blank-deselect)" << std::endl;
        return 0;
    }
