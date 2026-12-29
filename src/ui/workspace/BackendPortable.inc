void Backend::inspectBackups(QString original) {
    if (copyingProject() || recoveryBusy_) return;
    if (original.isEmpty()) original=nativePickFolder(L"选择需要恢复的原工程目录");
    if (original.isEmpty()) return;
    original=normalizeProjectDir(original);
    auto token=copyCancel_=std::make_shared<std::atomic_bool>(false);
    emit canvasWorkflowChanged();
    refresh("正在检查恢复点");
    auto* job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto data=job->result();
        job->deleteLater();
        copyCancel_.reset();
        emit canvasWorkflowChanged();
        if (*token) {refresh("已取消检查");return;}
        if (data.isEmpty()) {refresh("无法读取恢复点，请检查原工程目录和磁盘连接");return;}
        refresh(data=="[]"?"该目录没有恢复点":"请选择可用的恢复点");
        emit recoveryInspected(original,data);
    });
    job->setFuture(QtConcurrent::run([original]()->QString {
        try {return QString::fromStdString(manduo::project::ProjectStore::inspectRecovery(
            manduo::pathFromUtf8(original.toStdString())).dump());}
        catch (const std::exception&) {return {};}
    }));
}

void Backend::recoverCopy(const QString& id,QString destination) {
    if (session_ && recoveryPoints().contains(id)) recoverFrom(projectPath(),id,destination);
}

void Backend::recoverFrom(const QString& original,const QString& id,QString destination) {
    if (original.isEmpty() || canvasBusy() || recoveryBusy_ || copyingProject()) return;
    const auto target=session_;
    if (destination.isEmpty()) {
        auto parent=nativePickFolder(L"选择存放恢复副本的上级目录");
        if (parent.isEmpty() || target!=session_) return;
        destination=QDir(parent).filePath("Manduo-Recovered-"+QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss"));
    }
    const auto path=normalizeProjectDir(destination);
    QString err;
    if (!preflightDirectory(SwitchPurpose::CreateDir,path,&err)) {refresh(err);return;}
    auto token=copyCancel_=std::make_shared<std::atomic_bool>(false);
    recoveryBusy_=true;
    emit canvasWorkflowChanged();
    refresh("正在恢复到新工程");
    auto* job=new QFutureWatcher<QString>(this);
    connect(job,&QFutureWatcher<QString>::finished,this,[=,this] {
        const auto error=job->result();
        job->deleteLater();
        recoveryBusy_=false;
        copyCancel_.reset();
        emit canvasWorkflowChanged();
        if (!error.isEmpty()) {refresh(*token?"已取消恢复":mapProjectError(error));return;}
        if (session_!=target) {refresh("已恢复到 "+path);return;}
        openProjectPrompt(path);
    });
    job->setFuture(QtConcurrent::run([original,id,path,token]()->QString {
        try {
            manduo::project::ProjectStore::recoverAt(manduo::pathFromUtf8(original.toStdString()),
                id.toStdString(),manduo::pathFromUtf8(path.toStdString()),token.get());
            return {};
        } catch (const std::exception& e) {return QString::fromUtf8(e.what());}
    }));
}

void Backend::inspectPackage(bool used) {
    if (!session_ || copyingProject() || canvasBusy()) return;
    const auto id=used?QString::fromStdString(session_->store().sequenceIds().front()):QString{};
    runPackage(id,{},revision());
}

void Backend::publishPackage(const QString& original,const QString& id,qint64 rev,QString destination) {
    if (!session_ || copyingProject() || canvasBusy()) return;
    if (destination.isEmpty()) {
        auto parent=nativePickFolder(L"选择存放工程包的上级目录");
        if (parent.isEmpty()) return;
        destination=QDir(parent).filePath("Manduo-"+QDateTime::currentDateTime().toString("yyyyMMdd-hhmmss"));
    }
    if (!session_ || projectPath()!=original || rev!=revision() ||
        (!id.isEmpty() && QString::fromStdString(session_->store().sequenceIds().front())!=id)) {
        refresh("工程或序列已变化，请重新检查打包内容");
        return;
    }
    QString error;
    if (!preflightDirectory(SwitchPurpose::CreateDir,destination,&error)) {refresh(error);return;}
    runPackage(id,destination,rev);
}

void Backend::runPackage(const QString& id,const QString& destination,qint64 rev) {
    const auto target=session_;
    const bool inspect=destination.isEmpty();
    const auto original=projectPath();
    auto token=copyCancel_=std::make_shared<std::atomic_bool>(false);
    emit canvasWorkflowChanged();
    refresh(inspect?"正在核对工程原件":"正在复制工程与原件");
    const auto fonts=QFontDatabase::families();
    auto* job=new QFutureWatcher<QJsonObject>(this);
    connect(job,&QFutureWatcher<QJsonObject>::finished,this,[=,this] {
        const auto result=job->result();
        job->deleteLater();
        copyCancel_.reset();
        emit canvasWorkflowChanged();
        if (!result["ok"].toBool()) {
            refresh(*token?"已取消打包":result["message"].toString());
            if (!inspect || *token || !result.contains("issues")) return;
        }
        if (!inspect) {refresh("已生成工程包 "+destination);return;}
        if (session_!=target || revision()!=rev) {refresh("工程已变化，请重新检查打包内容");return;}
        refresh(result["ok"].toBool()?"原件已核对":result["message"].toString());
        emit packageInspected(original,QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact)));
    });
    job->setFuture(QtConcurrent::run([target,token,fonts,inspect,destination,id,rev]()->QJsonObject {
        try {
            auto result=target->store().packageSnapshot(manduo::pathFromUtf8(destination.toStdString()),
                id.toStdString(),inspect,token.get(),[&](const std::string& font) {
                    return fonts.contains(QString::fromStdString(font),Qt::CaseInsensitive);
                },rev);
            result.erase("media");
            return QJsonDocument::fromJson(QByteArray::fromStdString(result.dump())).object();
        } catch (const std::exception& e) {
            return {{"ok",false},{"message","未生成工程包，请检查原件、目标目录和可用空间。"+QString::fromUtf8(e.what())}};
        }
    }));
}
