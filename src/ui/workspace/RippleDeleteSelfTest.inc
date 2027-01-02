// Real shortcuts and the QML toolbar against an isolated timeline. Supply one
// video with an audio stream and at least 3 seconds of media.
if (arguments.contains("--self-test-ripple-delete")) {
    auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0));
    QTemporaryDir tmp;
    if (!win || !tmp.isValid()) return 840;
    if (!backend.createProject(tmp.filePath("timeline"),"ripple","Ripple",640,360,24,1) ||
        !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1"))
        return 841;
    auto clips=[&](QString key) {
        const auto tracks=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()[key].toArray();
        return tracks.isEmpty()?QJsonArray{}:tracks.first().toObject()["clips"].toArray();
    };
    const auto video=clips("videoTracks"), audio=clips("audioTracks");
    if (video.size()!=1 || audio.size()!=1) return 842;
    const auto id=audio.first().toObject()["clipId"].toString();
    const auto end=video.first().toObject()["timeline"].toObject()["end"].toInt();
    backend.selectClip(id);
    if (end<72 || !backend.unlinkSelected() || !backend.trimSelected(12,36,id)) return 843;
    const auto before=clips("videoTracks"), sound=clips("audioTracks");
    auto restored=[&]{return clips("videoTracks")==before && clips("audioTracks")==sound;};
    auto pictureExtracted=[&]{
        const auto items=clips("videoTracks");
        if (items.size()!=2) return false;
        const auto left=items.first().toObject(), right=items.last().toObject();
        return left["timeline"].toObject()["end"].toInt()==12 &&
               right["timeline"].toObject()["begin"].toInt()==12 &&
               right["timeline"].toObject()["end"].toInt()==end-24 &&
               right["sourceStart"]==sound.first().toObject()["sourceEnd"];
    };
    auto extracted=[&]{return pictureExtracted() && clips("audioTracks").isEmpty();};
    auto settle=[&] { QElapsedTimer t; t.start(); while (t.elapsed()<120) app.processEvents(QEventLoop::AllEvents,20); };
    win->resize(1366,768);
    win->show();
    win->requestActivate();
    settle();
    auto* ripple=win->findChild<QQuickItem*>("timelineRippleButton");
    auto* magnet=win->findChild<QQuickItem*>("timelineSnapButton");
    if (!ripple || !magnet) return 844;
    const auto snap=magnet->property("checked").toBool();
    auto mode=[&](bool active) {
        if (ripple->property("checked").toBool()!=active) {
            const auto pt=ripple->mapToScene(ripple->boundingRect().center());
            for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
                QMouseEvent event(type,pt,pt,win->mapToGlobal(pt),Qt::LeftButton,
                    type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&event);
            }
            settle();
        }
        return ripple->property("primary").toBool()==active && ripple->property("checked").toBool()==active &&
               backend.layoutValue("rippleTrim",false).toBool()==active && magnet->property("checked").toBool()==snap;
    };
    auto key=[&](int k,Qt::KeyboardModifiers modifiers) {
        backend.selectClip(id);
        settle();
        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
            QKeyEvent event(type,k,modifiers);
            QCoreApplication::sendEvent(win,&event);
        }
        settle();
    };
    // Check before mode() can mask a startup mismatch by clicking the button.
    const bool initial=arguments.contains("--ripple-on");
    const bool displayed=ripple->property("checked").toBool();
    const bool effective=backend.layoutValue("rippleTrim",false).toBool();
    std::cerr<<"ripple startup: saved="<<initial<<" displayed="<<displayed<<" effective="<<effective<<std::endl;
    if (displayed!=initial || effective!=initial || ripple->property("primary").toBool()!=initial) return 845;
    key(Qt::Key_Delete,Qt::NoModifier);
    if (initial ? !extracted() : (clips("videoTracks")!=before || !clips("audioTracks").isEmpty())) return 845;
    if (!backend.undo() || !restored() || !mode(false)) return 845;
    // An unrelated picture crosses both cuts. Exercise the shortcuts, including undo.
    for (auto bracket:{Qt::Key_BracketLeft,Qt::Key_BracketRight}) {
        backend.activateMonitor("program");
        backend.setPlayhead(24);
        const auto rev=backend.revision();
        key(bracket,Qt::ControlModifier|Qt::ShiftModifier);
        if (backend.revision()!=rev+1 || restored() ||
            backend.playhead()!=(bracket==Qt::Key_BracketLeft?12:24)) return 852;
        key(Qt::Key_Z,Qt::ControlModifier);
        if (!restored()) return 853;
    }
    auto click=[&](const QString& name) {
        QVector<QQuickItem*> hits;
        collectNamed(win->contentItem(),name,hits);
        if (hits.isEmpty() || !hits.front()->isVisible()) { qWarning()<<"missing"<<name;return false; }
        const auto pt=hits.front()->mapToScene(hits.front()->boundingRect().center());
        for(auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent e(type,pt,pt,win->mapToGlobal(pt),Qt::LeftButton,
                type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(win,&e);
        }
        settle();
        qInfo()<<"track click"<<name<<backend.selectedClipId()<<backend.revision();
        return true;
    };
    const auto rev0=backend.revision();
    backend.selectClip(id);
    backend.setPlayhead(20);
    if (backend.selectedClipId()!=id || !click("timelineSelectionFollow") ||
        backend.selectedClipId()!=before.first().toObject()["clipId"].toString()) return 854;
    if (!click("trackActive.V1") || backend.selectedClipId()!=id) return 855;
    backend.setPlayhead(36);
    if (!backend.selectedClipId().isEmpty()) return 856;
    backend.setPlayhead(12);
    if (backend.selectedClipId()!=id || !click("trackActive.A1") || !backend.selectedClipId().isEmpty()) return 857;
    if (!click("trackActive.A1") || !click("trackActive.V1") || !click("timelineSelectionFollow") ||
        backend.revision()!=rev0) return 858;
    for (const auto& control:QStringList{"trackMute.A1","trackSolo.A1","trackVideo.V1"}) {
        const auto rev=backend.revision();
        if (!click(control) || backend.revision()!=rev+1) return 859;
        const auto tracks=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
        const auto field=control.contains("Mute")?"muted":control.contains("Solo")?"solo":"hidden";
        if (!tracks[control.endsWith("V1")?"videoTracks":"audioTracks"].toArray().first().toObject()[field].toBool() ||
            !backend.undo()) return 860;
        settle();
    }
    const auto width=ripple->width();
    // A separate instance writes the same preferences but must not silently
    // change the scope of Delete in an already-open window.
    QSettings other(timelineSettings.filePath("settings.ini"),QSettings::IniFormat);
    other.setValue("layout/rippleTrim",true);
    other.sync();
    key(Qt::Key_Delete,Qt::NoModifier);
    if (clips("videoTracks")!=before || !clips("audioTracks").isEmpty() || !backend.undo() || !restored()) return 846;
    key(Qt::Key_Backspace,Qt::ShiftModifier);
    if (!extracted() || !backend.undo() || !restored()) return 847;
    if (!mode(true) || width!=ripple->width() || !backend.setTrackLocked("V1",true)) return 848;
    other.setValue("layout/rippleTrim",false);
    other.sync();
    const auto revision=backend.revision();
    key(Qt::Key_Backspace,Qt::NoModifier);
    if (backend.revision()!=revision || !restored() || !backend.setTrackLocked("V1",false)) return 849;
    key(Qt::Key_Delete,Qt::NoModifier);
    if (!extracted() || !backend.undo() || !restored() || !backend.redo() || !extracted() || !backend.undo()) return 850;
    key(Qt::Key_Delete,Qt::ShiftModifier);
    if (!extracted() || !backend.undo() || !restored() || !mode(false)) return 851;
    // A following recording must close the same gap as the picture.
    backend.selectClip(id);
    if (!backend.invokeAction("edit.duplicate") || !mode(true)) return 851;
    const auto pair=clips("audioTracks");
    if (pair.size()!=2) return 851;
    key(Qt::Key_Delete,Qt::NoModifier);
    const auto remaining=clips("audioTracks");
    if (remaining.size()!=1 || remaining.first().toObject()["clipId"]!=pair.last().toObject()["clipId"] ||
        remaining.first().toObject()["timeline"]!=sound.first().toObject()["timeline"] ||
        !pictureExtracted() || !backend.undo() || clips("audioTracks")!=pair || clips("videoTracks")!=before)
        return 851;
    std::cerr<<"ripple-delete: startup, button, snap, shortcuts, lock, source boundaries, audio follow, undo/redo passed\n";
    return 0;
}
