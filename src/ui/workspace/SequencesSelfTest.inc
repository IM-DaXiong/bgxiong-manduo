if (arguments.contains("--self-test-cut4-freeze")) {
    auto path=[&](QString f){return QDir(layoutOut).filePath(f+".mp4");};
    auto doc=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
    if (!backend.sequenceAction("compound",{{"name","片头"}})) return 841;
    auto first=doc()["nested"].toArray().first().toObject();
    auto child=first["childId"].toString();
    if (!backend.sequenceAction("insert",{{"childId",child},{"begin",first["end"].toInt()}}) ||
        !backend.exportMediaFile(path("frozen")) || !backend.sequenceAction("enter",{{"childId",child}})) return 842;
    const auto text=QStringLiteral(R"([{"begin":0,"end":48,"text":"制作组","size":42,"color":"#FF0000","y":30}])");
    if (!backend.saveCaptions(text,backend.revision()) || !backend.sequenceAction("back",{}) ||
        !backend.exportMediaFile(path("live"))) return 843;
    QElapsedTimer t;t.start();
    while(backend.exporting() && t.elapsed()<90000) {
        app.processEvents(QEventLoop::AllEvents,30);
        QThread::msleep(10);
    }
    const auto jobs=backend.exportJobs();
    if (jobs.size()!=2 || jobs.first().toMap()["state"]!="done" || jobs.last().toMap()["state"]!="done") return 844;
    return 0;
}
if (arguments.contains("--self-test-cut4-sequences")) {
    auto doc=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
    auto id=[&]{return doc()["sequenceId"].toString();};
    if (!click(lookup(root,"openSequences")) || !capture("sequences.png")) return 831;
    auto* name=lookup(root,"sequenceName");
    if (!name || !name->setProperty("text",QString("预告")) || !click(lookup(root,"copySequence")) ||
        id()=="seq-1" || doc()["name"]!="预告" || !capture("copy.png")) return 832;
    auto* dialog=win->findChild<QObject*>("sequencesDialog");
    if (!dialog || !QMetaObject::invokeMethod(dialog,"close")) return 833;
    settle();
    const auto child=id();
    auto change=[&](QString key) {return backend.sequenceAction("switch",{{"childId",key}});};
    if (!change("seq-1") || id()!="seq-1" || !change(child) || id()!=child ||
        !backend.sequenceAction("configure",{{"width",360},{"height",640}}) ||
        doc()["width"]!=360 || !capture("portrait.png")) return 834;
    if (!backend.undo() || doc()["width"]!=640 || !backend.redo() || doc()["width"]!=360 ||
        !backend.openProject(tmp.filePath("demo")) || id()!=child) return 835;
    if (!change("seq-1") || !backend.sequenceAction("insert",{{"childId",child},{"begin",96}}) ||
        doc()["nested"].toArray().size()!=1) return 836;
    backend.setPlayhead(120);
    settle();
    if (backend.programFrame().isNull() || !capture("nested.png")) return 837;
    if (!backend.sequenceAction("enter",{{"childId",child}}) || !backend.insideSequence() ||
        !backend.sequenceAction("back",{}) || id()!="seq-1" || backend.playhead()!=120) return 838;
    const auto ref=doc()["nested"].toArray().first().toObject()["id"].toString();
    if (!backend.sequenceAction("dissolve",{{"refId",ref}}) || !doc()["nested"].toArray().isEmpty() ||
        !backend.undo() || doc()["nested"].toArray().size()!=1) return 839;
    return 0;
}
