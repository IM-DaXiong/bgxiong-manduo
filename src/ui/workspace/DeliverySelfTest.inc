if (arguments.contains("--self-test-cut4-delivery")) {
    auto* dialog=win->findChild<QObject*>("renderDialog");
    auto path=[&](const char* name){return QDir(layoutOut).filePath(name);};
    if (!dialog || !backend.sequenceAction("copy",{{"name","交付版"}}) ||
        !backend.sequenceAction("configure",{{"width",360},{"height",640}}) ||
        !QMetaObject::invokeMethod(dialog,"open") || !capture("profile.png")) return 861;
    QElapsedTimer probe;probe.start();
    while (dialog->property("probing").toBool() && probe.elapsed()<15000) settle();
    auto codecs=dialog->property("supported").toStringList();
    if (codecs.isEmpty()) codecs=dialog->property("supported").value<QJSValue>().toVariant().toStringList();
    if (!codecs.contains("prores") || !codecs.contains("h264") || !codecs.contains("hevc")) return 873;
    auto field=[&](const char* name,const char* value){
        auto item=lookup(root,name);
        return item && item->setProperty("text",QString::fromUtf8(value));
    };
    auto configure=[&](){
        QVariant result;
        if (!QMetaObject::invokeMethod(dialog,"settings",Q_RETURN_ARG(QVariant,result))) return QVariantMap{};
        if (result.canConvert<QJSValue>()) return result.value<QJSValue>().toVariant().toMap();
        return result.toMap();
    };
    dialog->setProperty("codec","prores");
    dialog->setProperty("sizeOption",5);
    settle();
    if (!field("outputFps","23.976") || !dialog->property("valid").toBool()) return 874;
    const auto decimal=configure();
    if (decimal["fps"].toInt()!=23976 || decimal["fpsDen"].toInt()!=1000) return 875;
    if (!field("outputWidth","642") || !field("outputHeight","364") || !field("outputFps","30000/1001") ||
        !field("deliveryName","审片") || !dialog->property("valid").toBool() ||
        !QMetaObject::invokeMethod(dialog,"savePreset",Q_ARG(QVariant,QVariant(false))) ||
        !capture("preset.png") || !QMetaObject::invokeMethod(dialog,"close")) return 862;
    settle();
    backend.setSettingsFileForTest(tmp.filePath("other.ini"));
    if (backend.deliveryPresets().contains("审片")) return 863;
    backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
    dialog->setProperty("codec","h264");
    dialog->setProperty("sizeOption",0);
    if (!QMetaObject::invokeMethod(dialog,"open")) return 864;
    settle();
    if (!QMetaObject::invokeMethod(dialog,"preset",Q_ARG(QVariant,QVariant("审片"))) ||
        !capture("restored.png")) return 865;
    auto config=configure();
    if (config["width"].toInt()!=642 || config["fpsDen"].toInt()!=1001 || config["codec"]!="prores") return 866;
    if (!backend.exportMediaFile(path("frozen.mov"),false,config)) return 867;
    dialog->setProperty("codec","h264");
    dialog->setProperty("sizeOption",0);
    if (!field("outputFps","") || !backend.exportMediaFile(path("selected.mp4"),false,configure()) ||
        !backend.exportMediaFile(path("changed.mp4")) || !backend.exportMediaFile(path("canceled.mp4"))) return 868;
    QFile changed(path("changed.mp4"));
    if (!changed.open(QIODevice::WriteOnly|QIODevice::NewOnly) || changed.write("keep")!=4) return 869;
    changed.close();
    backend.manageExport(backend.exportJobs().last().toMap()["id"].toInt(),"cancel");
    if (!backend.sequenceAction("switch",{{"childId","seq-1"}}) || !capture("running.png")) return 870;
    QElapsedTimer limit;limit.start();
    while (backend.exporting() && limit.elapsed()<120000) {
        app.processEvents(QEventLoop::AllEvents,30);QThread::msleep(10);
    }
    const auto jobs=backend.exportJobs();
    QFile out(path("jobs.json"));
    if (out.open(QIODevice::WriteOnly)) out.write(QJsonDocument::fromVariant(jobs).toJson());
    if (jobs.size()!=4 || !capture("finished.png")) return 871;
    if (jobs[0].toMap()["state"]!="done" || jobs[1].toMap()["state"]!="done" ||
        jobs[2].toMap()["state"]!="failed" || jobs[3].toMap()["state"]!="canceled" ||
        !changed.open(QIODevice::ReadOnly) || changed.readAll()!="keep" || QFile::exists(path("canceled.mp4"))) return 872;
    return 0;
}
