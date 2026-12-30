// Native bin and proxy tests.
if (arguments.contains("--self-test-cut4-bin-filters")) {
    const QDir test(layoutOut);
    if (!backend.openProject(test.filePath("many"))) return 880;
    auto* bin=lookup(root,"mediaBin");
    if (!bin) return 881;
    bin->setProperty("scope","current");
    bin->setProperty("filters",QVariantMap{{"directory","不存在"},{"favorite",true}});
    const auto asVariant=[](const QVariant& v) {
        return v.metaType()==QMetaType::fromType<QJSValue>() ? v.value<QJSValue>().toVariant() : v;
    };
    if (!QMetaObject::invokeMethod(bin,"refreshHits",Q_ARG(QVariant,QVariant(0))) ||
        !asVariant(bin->property("hits")).toList().isEmpty() ||
        asVariant(bin->property("filters")).toMap().isEmpty()) return 882;
    if (!backend.openProject(test.filePath("gui-bin")) ||
        !asVariant(bin->property("filters")).toMap().isEmpty() ||
        asVariant(bin->property("hits")).toList().size()!=3) return 883;
    auto* queue=win->findChild<QObject*>("proxyQueue");
    if (!queue || !QMetaObject::invokeMethod(queue,"open")) return 884;
    for (const QString& alias:QStringList{"old","别名"}) {
        QVariant data=QVariantMap{{"id","old"},{"label",alias},{"route",""}},label;
        if (!QMetaObject::invokeMethod(queue,"jobLabel",Q_RETURN_ARG(QVariant,label),Q_ARG(QVariant,data)) ||
            label.toString()!=(alias=="old"?"old":"别名 · old")) return 885;
    }
    return capture("queue-labels.png")?0:886;
}
if (arguments.contains("--self-test-cut4-binproxy") || arguments.contains("--self-test-cut4-proxy")) {
    const QDir test(layoutOut);
    const auto many=test.filePath("many"), edits=test.filePath("gui-bin");
    if (!arguments.contains("--self-test-cut4-proxy")) {
    if (!backend.openProject(many)) return 851;
    auto* bin=lookup(root,"mediaBin");
    if (!bin) return 852;
    bin->setProperty("scope","current");
    const QStringList ids={"asset000","asset060","asset120"};
    const auto page=[&](int i){return QMetaObject::invokeMethod(bin,"refreshHits",Q_ARG(QVariant,QVariant(i)));};
    const auto choose=[&](int i){
        return QMetaObject::invokeMethod(bin,"choose",Q_ARG(QVariant,QVariant(ids[i])),
            Q_ARG(QVariant,QVariant(int(Qt::ControlModifier))));
    };
    for (int i=0;i<3;++i) {
        if (!page(i) || bin->property("page").toInt()!=i || !choose(i) || backend.binSelection()!=ids.mid(0,i+1))
            return 853+i;
    }
    bin->setProperty("scope","history");
    if (!page(0) || bin->property("hiddenSelection").toInt()!=3 || !capture("hidden.png")) return 856;
    bin->setProperty("scope","current");
    if (!page(0) || !backend.editBin({},"mkdir","场景") || !backend.editBin({},"mkdir","场景/内景") ||
        !backend.editBin(ids,"directory","场景/内景") ||
        !backend.editBin(ids,"addTags",R"(["精选","B-roll","Ｂ-roll"])")) return 857;
    const auto before=backend.revision();
    if (backend.editBin({},"moveDirectory",R"({"from":"场景","to":"场景/内景/循环"})") ||
        backend.revision()!=before || !backend.editBin({},"moveDirectory",R"({"from":"场景","to":"改名"})") ||
        !backend.undo() || !backend.binDirectories().contains("场景/内景") || !backend.redo()) return 858;
    auto rows=[&](const QString& opts) {
        return QJsonDocument::fromJson(backend.binJson("current","",160,0,opts).toUtf8()).array();
    };
    auto selected=[&]{
        const auto arr=rows(R"({"tag":"b-ROLL","directory":"改名/内景","sort":"long"})");
        if (arr.size()!=3) return false;
        for (int i=0;i<3;++i) {
            const auto o=arr.at(i).toObject();
            if (o["assetVersionId"].toString()!=ids[2-i] || o["tags"].toArray().size()!=2 ||
                o["keywords"].toString()!="画布保留") return false;
        }
        return true;
    };
    if (!selected() || rows(R"({"sort":"short"})").first().toObject()["assetVersionId"].toString()!=ids.first()) return 859;
    auto* tree=win->findChild<QObject*>("binDirectories");
    if (!tree || !QMetaObject::invokeMethod(tree,"open") || !capture("directories.png")) return 860;
    QMetaObject::invokeMethod(tree,"close");
    if (!backend.openProject(edits) || !backend.openProject(many) || backend.binSelection()!=ids || !selected()) return 861;
    }
    if (!backend.openProject(edits) || !backend.editBin({"old"},"remove") || !backend.sequenceJson().contains("old") ||
        !QFileInfo::exists(test.filePath("old.mov")) || !backend.editBin({"old"},"restore")) return 862;
    const auto rev=backend.revision();
    auto job=[&](const QString& id){
        for (const auto& row:backend.proxyJobs()) if (row.toMap()["id"].toString()==id) return row.toMap();
        return QVariantMap{};
    };
    const auto state=[&](const QString& id){return job(id)["status"].toString();};
    const auto waitJob=[&](const QString& id,const QString& status){
        return waitUntil(backend,[&]{return state(id)==status;},30000);
    };
    auto exportFile=[&](const QString& name){
        const auto file=test.filePath(name+".mp4");
        return backend.exportMediaFile(file) && waitUntil(backend,[&]{return !backend.exporting();},60000) &&
               QFileInfo(file).size()>0;
    };
    backend.selectAsset("old");
    backend.activateMonitor("program");
    backend.setPlayhead(31);
    if (!backend.programFrame().save(test.filePath("mask-original.png")) || !exportFile("original")) return 863;
    backend.enqueueProxies({"old","new","lost","old"});
    if (backend.proxyJobs().size()!=3) return 864;
    backend.proxyAction("pause");
    if (backend.proxyState()!="paused" || !backend.proxyJobAction(job("new")["key"].toString(),"cancel")) return 865;
    backend.selectAsset("new");
    backend.setSourcePlayhead(27);
    if (!waitJob("lost","failed") || !state("new").isEmpty() || state("old")!="paused") return 866;
    auto* queue=win->findChild<QObject*>("proxyQueue");
    if (!queue || !QMetaObject::invokeMethod(queue,"open") || !capture("proxy-queue.png")) return 867;
    QMetaObject::invokeMethod(queue,"close");
    if (!backend.proxyJobAction(job("old")["key"].toString(),"resume") || !waitJob("old","ready") ||
        backend.selectedAssetId()!="new" || backend.sourcePlayhead()!=27 || backend.proxyState()!="original") return 868;
    if (!QFile::copy(test.filePath("parked.mov"),test.filePath("lost.mov")) ||
        !backend.proxyJobAction(job("lost")["key"].toString(),"retry") || !waitJob("lost","ready")) return 869;
    backend.selectAsset("old");
    if (backend.proxyState()!="proxy") return 870;
    backend.proxyAction("original");
    backend.proxyAction("use");
    if (!waitJob("old","ready") || backend.proxyState()!="proxy") return 871;
    backend.setPlayhead(31);
    if (!backend.programFrame().save(test.filePath("mask-proxy.png")) || !exportFile("proxy-on")) return 872;
    backend.proxyAction("original");
    const QDir dir(edits+"/cache/proxy");
    int oldFiles=0;
    for (const auto& file:dir.entryList({"*.mdp"},QDir::Files)) {
        QFile meta(dir.filePath(file+".json"));
        if (!meta.open(QIODevice::ReadOnly) || QJsonDocument::fromJson(meta.readAll()).object()["version"].toString()!="old") continue;
        ++oldFiles;
        QFile bad(dir.filePath(file));
        if (!bad.open(QIODevice::ReadWrite) || !bad.seek(bad.size()/2)) return 873;
        const auto b=bad.read(1);
        if (b.isEmpty() || !bad.seek(bad.size()/2) || !bad.putChar(b[0]^0x7f)) return 874;
    }
    if (oldFiles!=1) return 875;
    backend.proxyAction("use");
    if (!waitJob("old","failed") || backend.proxyState()!="original" || backend.revision()!=rev) return 876;
    backend.proxyAction("clear");
    if (dir.entryList({"*.mdp"},QDir::Files).size()!=1) return 877;
    backend.proxyAction("build");
    backend.proxyAction("pause");
    if (!backend.openProject(many) || !backend.proxyJobs().isEmpty() || !backend.openProject(edits) || state("old")!="paused") return 878;
    if (!backend.proxyJobAction(job("old")["key"].toString(),"resume") || !waitJob("old","ready")) return 879;
    if (!backend.openProject(many) || !backend.openProject(edits) || state("lost")!="cached" ||
        !job("lost")["canClean"].toBool() || !backend.proxyJobAction(job("lost")["key"].toString(),"clear") ||
        dir.entryList({"*.mdp"},QDir::Files).size()!=1 || !state("lost").isEmpty() || !QFileInfo::exists(test.filePath("lost.mov")))
        return 880;

    // The rendered preview and the two proxy profiles have separate lifetimes.
    backend.selectAsset("old");
    backend.proxyAction("light");
    if (!waitUntil(backend,[&]{return backend.proxyState()=="light";},30000) ||
        dir.entryList({"*.mdp"},QDir::Files).size()!=2) return 881;
    const auto rendered=edits+"/cache/preview/program-v1.mdp";
    const auto enabled=[&]{return backend.previewCacheState()=="active";};
    backend.previewCacheAction("use");
    if (!waitUntil(backend,enabled,30000) || !QFileInfo(rendered).isFile() ||
        !exportFile("cache-on")) return 882;
    const auto written=QFileInfo(rendered).lastModified();
    backend.proxyAction("clear");
    if (!enabled() || dir.entryList({"*.mdp"},QDir::Files).size()!=1 ||
        backend.proxyState()!="original") return 883;
    backend.previewCacheAction("off");
    backend.previewCacheAction("use");
    if (!waitUntil(backend,enabled,30000) || QFileInfo(rendered).lastModified()!=written) return 884;
    backend.previewCacheAction("clear");
    if (QFileInfo::exists(rendered) || !backend.previewCacheState().isEmpty()) return 885;
    backend.previewCacheAction("build");
    if (!backend.openProject(many) || !backend.previewCacheState().isEmpty() ||
        !QFileInfo::exists(test.filePath("old.mov"))) return 886;
    return 0;
}
