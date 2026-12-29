if (arguments.contains("--self-test-cut4-restore-full")) {
    const QDir qa(layoutOut);
    const auto original=qa.filePath("broken");
    const auto points=manduo::project::ProjectStore::inspectRecovery(manduo::pathFromUtf8(original.toStdString()));
    if (points.size()!=2 || !points.back().at("valid").get<bool>()) return 862;
    const auto id=QString::fromStdString(points.back().at("id").get<std::string>());
    // Limit only the temporary copy's SQLite connection, not the source or
    // the machine's actual disk. A page allocation now returns SQLITE_FULL.
    const auto limit=+[](sqlite3* db,char**,const sqlite3_api_routines*)->int {
        const auto filename=QString::fromUtf8(sqlite3_db_filename(db,"main"));
        if (!filename.contains(".manduo-recovery-") || filename.contains("project.manduo.saving"))
            return SQLITE_OK;
        return sqlite3_exec(db,
            "CREATE TABLE qa_growth(data BLOB);"
            "CREATE TEMP TRIGGER qa_limit BEFORE UPDATE ON media_object BEGIN "
            "INSERT INTO qa_growth VALUES(zeroblob(1048576)); END;"
            "PRAGMA max_page_count=1;",nullptr,nullptr,nullptr);
    };
    const auto hook=reinterpret_cast<void(*)()>(limit);
    if (sqlite3_auto_extension(hook)!=SQLITE_OK) return 860;
    bool full=false;
    try {
        manduo::project::ProjectStore::recoverAt(manduo::pathFromUtf8(original.toStdString()),id.toStdString(),
            manduo::pathFromUtf8(qa.filePath("disk-full").toStdString()));
    } catch (const manduo::project::SqliteError& error) {full=error.code==SQLITE_FULL;}
      catch (const std::exception&) {}
    sqlite3_cancel_auto_extension(hook);
    if (!full || qa.exists("disk-full")) return 861;
    return 0;
}
if (arguments.contains("--self-test-cut4-portable")) {
    const QDir qa(layoutOut);
    const auto original=qa.filePath("broken"), restored=qa.filePath("gui-restored");
    const auto oldProject=backend.projectPath();
    auto* points=win->findChild<QObject*>("restoreDialog");
    auto* package=win->findChild<QObject*>("packageDialog");
    if (!points || !package) return 851;
    QObject guard;
    QJsonArray checked;
    QJsonObject report;
    QObject::connect(&backend,&Backend::recoveryInspected,&guard,[&](QString,QString data) {
        checked=QJsonDocument::fromJson(data.toUtf8()).array();
    });
    QObject::connect(&backend,&Backend::packageInspected,&guard,[&](QString,QString data) {
        report=QJsonDocument::fromJson(data.toUtf8()).object();
    });
    auto idle=[&] {return waitUntil(backend,[&]{return !backend.copyingProject();});};
    backend.openProjectPrompt(original);
    if (!waitUntil(backend,[&]{return !checked.isEmpty();}) || !idle() || backend.projectPath()!=oldProject ||
        checked.size()!=2 || checked.first().toObject()["valid"].toBool() ||
        !checked.last().toObject()["valid"].toBool() || !points->property("visible").toBool() ||
        !capture("recovery-choices.png")) return 852;
    QMetaObject::invokeMethod(points,"close");
    const auto id=checked.last().toObject()["id"].toString();
    backend.recoverFrom(original,id,qa.filePath("cancelled-recovery"));
    backend.cancelProjectCopy();
    if (!idle() || backend.projectPath()!=oldProject || qa.exists("cancelled-recovery")) return 853;
    backend.recoverFrom(original,id,restored);
    if (!idle() || QDir(backend.projectPath())!=QDir(restored)) return 854;
    backend.inspectPackage(true);
    if (!idle() || !report["ok"].toBool() || report["sequenceId"]!="seq-1" ||
        !package->property("visible").toBool() || !capture("package-choices.png")) return 855;
    QMetaObject::invokeMethod(package,"close");
    const auto rev=backend.revision();
    backend.publishPackage(backend.projectPath(),"seq-1",rev,qa.filePath("cancelled-package"));
    backend.cancelProjectCopy();
    if (!idle() || qa.exists("cancelled-package")) return 856;
    backend.publishPackage(backend.projectPath(),"seq-1",rev,qa.filePath("gui-used"));
    if (!idle() || !qa.exists("gui-used/manifest.json") || backend.revision()!=rev) return 857;
    if (!backend.setMarker(10,"改动")) return 858;
    backend.publishPackage(backend.projectPath(),"seq-1",rev,qa.filePath("stale-package"));
    if (!idle() || qa.exists("stale-package")) return 859;
    return 0;
}
