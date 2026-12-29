if (arguments.contains("--self-test-cut4-visual")) {
    auto deck=lookup(root,"programMonitor");
    if (!deck) return 781;
    auto* panel=deck->findChild<QObject*>("layerEditor");
    if (!panel) return 782;
    auto invoke=[&](const char* name,QVariant value) {
        return QMetaObject::invokeMethod(panel,name,Q_ARG(QVariant,value));
    };
    const auto id=backend.selectedClipId();
    const auto original=backend.revision();
    if (!invoke("start",false) || !invoke("setShape","rect") || !capture("mask-start.png")) return 783;
    auto* canvas=lookup(root,"shapeControl");
    if (!canvas || !drag(canvas,canvas->width()*.5,canvas->width()*.61)) return 784;
    if (!QMetaObject::invokeMethod(panel,"key",Q_ARG(QVariant,QVariant("shapeKeys")),Q_ARG(QVariant,QVariant(false))) ||
        !invoke("apply",true) || !panel->property("previewed").toBool() || backend.revision()!=original ||
        !capture("mask-preview.png")) return 785;
    if (!invoke("apply",false) || backend.revision()!=original+1) return 786;
    settle();
    auto shape=QJsonDocument::fromJson(backend.selectedClipJson().toUtf8()).object()["transform"].toObject()["effects"].toObject();
    if (shape["shapeKeys"].toArray().size()!=1 || shape["points"].toArray().first().toArray().first().toDouble()<.33 ||
        !backend.undo()) return 787;
    backend.selectClip(id);
    backend.setPlayhead(30);
    settle();
    if (!invoke("start",true) ||
        !QMetaObject::invokeMethod(panel,"grade",Q_ARG(QVariant,QVariant("saturation")),Q_ARG(QVariant,QVariant(0.))) ||
        !invoke("apply",true) || !panel->property("previewed").toBool() || !capture("grade-preview.png") ||
        !invoke("apply",false)) return 788;
    auto layers=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["adjustments"].toArray();};
    if (layers().size()!=1 || layers()[0].toObject()["transform"].toObject()["saturation"].toDouble()!=0 ||
        !capture("on-timeline.png")) return 789;
    const auto layerId=layers().first().toObject()["id"].toString();
    auto block=[&]{return lookup(root,"timelineAdjustment."+layerId);};
    auto edge=[&](const char* field){return layers().first().toObject().value(field).toInt();};
    const int initialStart=edge("begin"),initialEnd=edge("end");
    auto* rect=block();
    if (!rect || !drag(rect,rect->width()*.5,rect->width()*.5-10) || edge("begin")>=initialStart ||
        edge("end")-edge("begin")!=initialEnd-initialStart) return 793;
    const int moved=edge("begin"),movedEnd=edge("end");
    rect=block();
    if (!rect || !drag(rect,rect->width()-2,rect->width()-10) || edge("begin")!=moved ||
        edge("end")>=movedEnd || !capture("shorter.png")) return 794;
    if (!backend.undo() || edge("end")!=movedEnd || !backend.undo() || edge("begin")!=initialStart ||
        !backend.undo() || !layers().isEmpty()) return 795;
    settle();
    win->requestActivate();
    root->forceActiveFocus();
    settle();
    const auto pos=backend.playhead();
    const auto before=backend.programFrame().copy();
    const auto focus=win->activeFocusItem();
    deck->setProperty("safeFrame",true);
    deck->setProperty("thirds",true);
    deck->setProperty("customGuides",true);
    if (before.isNull() || !capture("guides.png")) return 790;
    auto sendKey=[&](QWindow* target,int code) {
        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
            QKeyEvent event(type,code,Qt::NoModifier);
            QCoreApplication::sendEvent(target,&event);
        }
        settle();
    };
    sendKey(win,Qt::Key_F11);
    QQuickWindow* full=nullptr;
    for (auto* window:QGuiApplication::allWindows())
        if (window->objectName()=="programReviewWindow" && window->isVisible()) full=qobject_cast<QQuickWindow*>(window);
    if (!full || full->visibility()!=QWindow::FullScreen ||
        !full->grabWindow().save(QDir(layoutOut).filePath("review.png"))) return 791;
    sendKey(full,Qt::Key_Escape);
    if (full->isVisible() || backend.playhead()!=pos || before!=backend.programFrame() || win->activeFocusItem()!=focus) return 792;
    std::cout<<"PASS mask drag, keyed preview, grade layer, undo, guides, full screen F11/Esc, unchanged focus and pixels"<<std::endl;
    return 0;
}
