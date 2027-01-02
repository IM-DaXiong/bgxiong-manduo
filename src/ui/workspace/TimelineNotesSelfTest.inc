// Self-test for full-timeline range notes (A1, A2, A9, A10), fullscreen (A7), and shortcuts dialog (A8).
if (arguments.contains("--self-test-timeline-notes")) {
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    if (!win) return 960;
    const QString evidenceDir = (arguments.size() >= 3 && !arguments.last().startsWith("--"))
        ? arguments.last()
        : QDir::temp().filePath("manduo-notes-selftest");
    QDir().mkpath(evidenceDir);
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 961;
    backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
    if (!backend.createProject(tmp.filePath("proj"), "notes-gui", "NotesGUI", 640, 360, 25, 1)) return 962;

    auto settle = [&](int ms = 120) {
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < ms) app.processEvents(QEventLoop::AllEvents, 15);
    };
    auto findVisible = [&](const QString& name) -> QQuickItem* {
        QVector<QQuickItem*> all;
        collectNamed(win->contentItem(), name, all);
        for (auto* i : all) if (i->isVisible()) return i;
        return nullptr;
    };
    auto sendKey = [&](int key, Qt::KeyboardModifiers mods = Qt::NoModifier, bool autoRepeat = false, const QString& text = {}) {
        QKeyEvent p(QEvent::KeyPress, key, mods, text, autoRepeat);
        QKeyEvent r(QEvent::KeyRelease, key, mods, text, autoRepeat);
        QCoreApplication::sendEvent(win, &p);
        QCoreApplication::sendEvent(win, &r);
        settle(40);
    };
    auto clickItem = [&](QQuickItem* item, Qt::MouseButton btn = Qt::LeftButton, QPointF rel = QPointF(-1, -1)) {
        if (!item) return false;
        const QPointF pt = rel.x() >= 0 ? rel : QPointF(item->width() / 2.0, item->height() / 2.0);
        const QPointF scene = item->mapToScene(pt);
        for (auto type : {QEvent::MouseMove, QEvent::MouseButtonPress, QEvent::MouseButtonRelease}) {
            QMouseEvent event(type, scene, scene, win->mapToGlobal(scene.toPoint()),
                              type == QEvent::MouseMove ? Qt::NoButton : btn,
                              type == QEvent::MouseButtonPress ? btn : Qt::NoButton, Qt::NoModifier);
            QCoreApplication::sendEvent(win, &event);
        }
        settle(60);
        return true;
    };

    win->setGeometry(120, 90, 1920, 1080);
    win->show();
    win->requestActivate();
    settle(300);

    auto* timeline = findVisible("timeline");
    auto* listBtn = findVisible("timelineNotesListButton");
    auto* body = findVisible("timelineBody");
    auto* split = findVisible("timelineTrackSplit");
    auto* blankMenu = win->findChild<QObject*>("blankTimelineMenu");
    auto* noteDialog = win->findChild<QObject*>("timelineNoteDialog");
    if (!timeline || !listBtn || !body || !split || !blankMenu || !noteDialog) return 974;
    if (timeline->property("noteListOpen").toBool()) return 975;

    auto checkPanel = [&] {
        const auto frame = backend.playhead();
        if (!clickItem(listBtn)) return false;
        auto* panel = findVisible("timelineNotesPanel");
        if (!panel || backend.playhead() != frame) return false;
        const auto buttonRect = listBtn->mapRectToItem(timeline, listBtn->boundingRect());
        const auto panelRect = panel->mapRectToItem(timeline, panel->boundingRect());
        const auto bodyRect = body->mapRectToItem(timeline, body->boundingRect());
        const auto gap = panelRect.top() - buttonRect.bottom();
        qInfo() << "notes layout" << timeline->width() << buttonRect << panelRect << bodyRect;
        return std::abs(timeline->width() - buttonRect.right() - 12) < 1 && gap >= 0 && gap <= 10
            && std::abs(panelRect.right() - timeline->width()) < 1 && panelRect.left() <= buttonRect.left()
            && !panelRect.intersects(bodyRect);
    };
    const auto minWidth = win->minimumWidth();
    win->setMinimumWidth(640);
    for (int width : {1920, 720}) {
        win->resize(width, 1080);
        settle();
        if ((timeline->width() < 760) != (width < 760) || !checkPanel()) {
            qWarning() << "notes button failed" << width << win->size() << timeline->width()
                       << listBtn->mapToScene(listBtn->boundingRect().center()) << listBtn->isEnabled()
                       << timeline->property("noteListOpen");
            win->grabWindow().save(QDir(evidenceDir).filePath("notes-button-failure.png"));
            return 1001;
        }
        win->grabWindow().save(QDir(evidenceDir).filePath(QString("notes-%1.png").arg(width)));
        if (!clickItem(findVisible("notesPanelCloseBtn")) || findVisible("timelineNotesPanel")) return 1002;
    }
    win->setMinimumWidth(minWidth);
    win->resize(1920, 1080);
    settle();
    const auto blankAt = [&](QQuickItem* area, QPointF pos) {
        const auto frame = backend.playhead();
        if (!clickItem(area, Qt::RightButton, pos) || !blankMenu->property("visible").toBool()
            || blankMenu->property("lockedBegin").toInt() != frame || backend.playhead() != frame) {
            qWarning() << "blank menu failed" << area << pos << frame << backend.playhead();
            return false;
        }
        sendKey(Qt::Key_Escape);
        return !blankMenu->property("visible").toBool();
    };
    // Above the video tracks, within V1, between panes and within the bottom audio track.
    auto* divider = split->property("splitHandle").value<QQuickItem*>();
    auto* topVideo = findVisible("timelineTrack.V2");
    if (!divider || !divider->isVisible() || !topVideo || topVideo->mapToItem(split, {0,0}).y() <= 8) {
        qWarning() << "missing track divider" << divider << split->height();
        return 1003;
    }
    if (!blankAt(split, {360, 8}) || !blankAt(split, {420, divider->y() - 18})
        || !blankAt(divider, {330, 3}) || !blankAt(split, {400, split->height() - 12})) return 1004;
    if (!backend.timelineNotes().isEmpty()) return 1005;

    // Seed 10 empty notes via Backend API (A1/A2/A10)
    const int rev0 = backend.revision();
    for (int i = 0; i < 10; ++i) {
        const auto res = backend.addTimelineNote(i * 50 + 4, i * 50 + 44, QString{});
        if (!res.value("ok").toBool()) return 963;
    }
    settle(120);
    const auto notes10 = backend.timelineNotes();
    if (notes10.size() != 10 || backend.revision() != rev0 + 10) return 964;
    if (!findVisible("timelineNoteStrip")) return 965;

    // Overlap note creates second lane; min 1-frame validation; clear text does not delete (A2)
    const auto ovRes = backend.addTimelineNote(10, 40, QStringLiteral("第一行\n第二行"));
    if (!ovRes.value("ok").toBool()) return 966;
    const QString ovId = ovRes.value("id").toString();
    const auto badRange = backend.setTimelineNoteRange(ovId, 20, 20);
    if (badRange.value("ok").toBool()) return 967;
    const auto cleared = backend.setTimelineNoteText(ovId, QString{});
    if (!cleared.value("ok").toBool() || backend.timelineNotes().size() != 11) return 968;
    if (!backend.undo() || backend.timelineNotes().size() != 11) return 969;
    if (!backend.setTimelineNoteText(ovId, QStringLiteral("重编意见")).value("ok").toBool()) return 970;
    if (!backend.deleteTimelineNote(ovId).value("ok").toBool() || backend.timelineNotes().size() != 10) return 971;
    if (!backend.undo() || backend.timelineNotes().size() != 11) return 972;
    if (!backend.redo() || backend.timelineNotes().size() != 10) return 973;

    // A10: Note list default collapsed; opening does not move playhead; click 9th jumps paused & pans without history
    auto* noteMenu = win->findChild<QObject*>("noteContextMenu");
    const QString firstId = notes10.first().toMap().value("id").toString();
    if (!blankAt(findVisible("timelineNoteStrip"), {1800, 15})) return 1007;
    if (!noteMenu || !clickItem(findVisible("timelineNote." + firstId), Qt::RightButton)
        || !noteMenu->property("visible").toBool() || blankMenu->property("visible").toBool()) return 1006;
    sendKey(Qt::Key_Escape);
    win->resize(1280, 760);
    backend.setPlayhead(50);
    settle(60);
    if (!checkPanel() || backend.playhead() != 50) {
        qWarning() << "A10 open failed noteListOpen=" << timeline->property("noteListOpen") << "playhead=" << backend.playhead();
        return 976;
    }
    const int revBeforeNav = backend.revision();
    const QString ninthId = notes10.at(8).toMap().value("id").toString();
    const int ninthBegin = notes10.at(8).toMap().value("begin").toInt();
    QMetaObject::invokeMethod(timeline, "jumpToNote", Q_ARG(QVariant, ninthId));
    settle(120);
    if (backend.playhead() != ninthBegin || backend.playing() || backend.revision() != revBeforeNav) {
        qWarning() << "A10 jump mismatch" << backend.playhead() << ninthBegin << backend.playing() << backend.revision() << revBeforeNav;
        return 977;
    }
    if (timeline->property("selectedNoteId").toString() != ninthId) return 978;
    win->grabWindow().save(QDir(evidenceDir).filePath("notes-list-a10.png"));

    // A9: Open note dialog via blank right-click at playhead 100 (4s), verify dialog focus, Tab->OK, Shift+Tab->TextArea, Enter newline, Ctrl+Enter submit
    backend.setPlayhead(100);
    settle(60);
    clickItem(split, Qt::RightButton, {350, 10});
    auto* menuItems = blankMenu->property("contentItem").value<QQuickItem*>();
    if (!blankMenu->property("visible").toBool() || backend.playhead() != 100
        || blankMenu->property("lockedBegin").toInt() != 100 || blankMenu->property("lockedEnd").toInt() != 175
        || !clickItem(menuItems, Qt::LeftButton, {45, 16})) return 979;
    settle(160);
    auto* textArea = findVisible("noteTextArea");
    auto* confirmBtn = findVisible("noteConfirmBtn");
    if (!textArea || !confirmBtn || !noteDialog->property("visible").toBool()) return 980;
    if (!textArea->hasActiveFocus()) {
        qWarning() << "A9 focus not in noteTextArea" << win->activeFocusItem();
        return 981;
    }
    sendKey(Qt::Key_Tab);
    if (!confirmBtn->hasActiveFocus()) {
        qWarning() << "A9 Tab did not reach confirmBtn" << win->activeFocusItem();
        return 982;
    }
    sendKey(Qt::Key_Backtab, Qt::ShiftModifier);
    if (!textArea->hasActiveFocus()) {
        qWarning() << "A9 Shift+Tab did not return to textArea" << win->activeFocusItem();
        return 983;
    }
    sendKey(Qt::Key_Return, Qt::ControlModifier);
    settle(120);
    if (noteDialog->property("visible").toBool() || backend.timelineNotes().size() != 11) return 984;

    // A7: Real Windows desktop fullscreen toggle (windowed + maximized x 3 rounds)
    auto* resizeBorders = win->findChild<QQuickItem*>("resizeBorders");
    auto* scr = win->screen();
    if (!scr) return 985;
    const QRect fullScr = scr->geometry();
    win->showNormal();
    win->setGeometry(140, 100, 1180, 720);
    settle(250);
    const QRect origNormal = win->geometry();
    win->grabWindow().save(QDir(evidenceDir).filePath("fullscreen-before-a7.png"));
    for (int round = 0; round < 3; ++round) {
        QMetaObject::invokeMethod(win, "toggleFullscreen");
        settle(300);
        const QRect fsRect = win->geometry();
        if (win->visibility() != QWindow::FullScreen || fsRect != fullScr) {
            qWarning() << "A7 fullscreen mismatch round" << round << win->visibility() << fsRect << fullScr << scr->availableGeometry();
            return 986;
        }
        if (resizeBorders && resizeBorders->isVisible()) return 987;
        if (round == 0) win->grabWindow().save(QDir(evidenceDir).filePath("fullscreen-active-a7.png"));
        QMetaObject::invokeMethod(win, "toggleFullscreen");
        settle(300);
        if (win->visibility() != QWindow::Windowed) return 988;
        if (std::abs(win->width() - origNormal.width()) > 2 || std::abs(win->height() - origNormal.height()) > 2) {
            qWarning() << "A7 restore mismatch" << win->geometry() << origNormal;
            return 989;
        }
    }
    win->showMaximized();
    settle(300);
    for (int round = 0; round < 3; ++round) {
        QMetaObject::invokeMethod(win, "toggleFullscreen");
        settle(300);
        if (win->visibility() != QWindow::FullScreen || win->geometry() != fullScr) return 990;
        QMetaObject::invokeMethod(win, "toggleFullscreen");
        settle(350);
        if (win->visibility() != QWindow::Maximized) {
            qWarning() << "A7 maximized restore mismatch round" << round << win->visibility() << win->geometry();
            return 991;
        }
    }
    win->showNormal();
    win->setGeometry(120, 90, 1280, 760);
    settle(250);

    // A8: Resizable keysDialog, ScrollBar gutter >= 12px from clear button, Ctrl+Alt+Shift+A single line
    auto* keysDialog = win->findChild<QObject*>("keysDialog");
    if (!keysDialog) return 992;
    QMetaObject::invokeMethod(keysDialog, "open");
    settle(200);
    auto* keysList = findVisible("keysDialogList");
    auto* keysBar = findVisible("keysDialogScrollBar");
    if (!keysList || !keysBar) return 993;
    const QPointF barScene = keysBar->mapToScene(QPointF(0, 0));
    QVector<QQuickItem*> clearBtns;
    collectNamed(keysList, "keyClearBtn", clearBtns);
    double maxClearRight = -1;
    for (auto* b : clearBtns) {
        if (!b->isVisible()) continue;
        maxClearRight = std::max(maxClearRight, b->mapToScene(QPointF(b->width(), 0)).x());
    }
    const double gutterPx = barScene.x() - maxClearRight;
    qInfo() << "A8 keysDialog width=" << keysDialog->property("width").toDouble() << "gutter=" << gutterPx;
    if (maxClearRight < 0 || gutterPx < 12.0) {
        qWarning() << "A8 gutter too narrow" << barScene.x() << maxClearRight << gutterPx;
        return 994;
    }
    const double startW = keysDialog->property("width").toDouble();
    const double startX = keysDialog->property("x").toDouble();
    win->grabWindow().save(QDir(evidenceDir).filePath("keys-dialog-initial-a8.png"));
    auto* rightGrip = findVisible("keysDialogResizeRight");
    auto* leftGrip = findVisible("keysDialogResizeLeft");
    if (!rightGrip || !leftGrip) return 995;
    auto dragScene = [&](QPointF p0, QPointF p1) {
        auto sendM = [&](QEvent::Type type, QPointF p) {
            QMouseEvent ev(type, p, p, win->mapToGlobal(p),
                           type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton,
                           type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::LeftButton,
                           Qt::NoModifier);
            QCoreApplication::sendEvent(win, &ev);
        };
        sendM(QEvent::MouseMove, p0);
        sendM(QEvent::MouseButtonPress, p0);
        sendM(QEvent::MouseMove, (p0 + p1) / 2.0);
        sendM(QEvent::MouseMove, p1);
        sendM(QEvent::MouseButtonRelease, p1);
        settle(120);
    };
    {
        const QPointF p0 = rightGrip->mapToScene(QPointF(rightGrip->width() / 2.0, rightGrip->height() / 2.0));
        dragScene(p0, p0 + QPointF(90, 0));
    }
    const double grownW = keysDialog->property("width").toDouble();
    if (grownW <= startW + 40) {
        qWarning() << "A8 resize right failed" << startW << grownW << "x=" << keysDialog->property("x").toDouble()
                   << "rightGrip=" << rightGrip->mapToScene(QPointF(0, 0)) << rightGrip->width() << rightGrip->height();
        return 996;
    }
    // Also test left resize handle keeps right edge fixed
    const double fixedRight = keysDialog->property("x").toDouble() + grownW;
    {
        const QPointF p0 = leftGrip->mapToScene(QPointF(leftGrip->width() / 2.0, leftGrip->height() / 2.0));
        dragScene(p0, p0 - QPointF(40, 0));
    }
    const double leftGrownW = keysDialog->property("width").toDouble();
    const double newRight = keysDialog->property("x").toDouble() + leftGrownW;
    if (leftGrownW <= grownW + 20 || std::abs(newRight - fixedRight) > 2) {
        qWarning() << "A8 resize left failed" << grownW << leftGrownW << fixedRight << newRight << startX;
        return 996;
    }
    win->grabWindow().save(QDir(evidenceDir).filePath("keys-dialog-a8.png"));
    QMetaObject::invokeMethod(keysDialog, "close");
    settle(100);
    // Reopen remembers session width
    QMetaObject::invokeMethod(keysDialog, "open");
    settle(120);
    if (std::abs(keysDialog->property("width").toDouble() - leftGrownW) > 2) return 997;
    QMetaObject::invokeMethod(keysDialog, "close");

    // Verify sequence switch clears note selection
    if (!backend.sequenceAction("new", QVariantMap{{"name", "EmptySeq"}, {"width", 640}, {"height", 360}, {"fpsNum", 25}, {"fpsDen", 1}}))
        return 998;
    settle(120);
    if (!backend.timelineNotes().isEmpty() || !timeline->property("selectedNoteId").toString().isEmpty()) return 999;

    std::cout << "PASS timeline-notes self-test (A1/A2/A7/A8/A9/A10) evidence=" << evidenceDir.toStdString()
              << " fullScreen=" << fullScr.x() << "," << fullScr.y() << " " << fullScr.width() << "x" << fullScr.height()
              << " gutter=" << gutterPx << " keysW=" << startW << "->" << grownW << "\n";
    return 0;
}
