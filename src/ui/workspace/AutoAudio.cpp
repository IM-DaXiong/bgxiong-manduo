#include "AutoAudio.h"
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QUrl>
#include <QVariant>
#include <cstdio>

namespace {
bool bindCreator(QProcessEnvironment& env, const QDir& package)
{
    const QString cliName = "BGXIONG_CREATOR_CLI", rootName = "BGXIONG_CREATOR_DATA_ROOT";
    // Never combine an explicit host with a different development data root.
    // Standalone development launches use the binding supplied by the publisher.
    if (!env.contains(cliName) && !env.contains(rootName)) {
        QFile receipt(package.filePath("manduo.build.json"));
        if (!receipt.open(QIODevice::ReadOnly)) return false;
        const auto binding = QJsonDocument::fromJson(receipt.readAll()).object()["creatorBinding"].toObject();
        env.insert(cliName, binding["cli"].toString());
        env.insert(rootName, binding["dataRoot"].toString());
    }
    const QFileInfo cli(env.value(cliName)), root(env.value(rootName));
    return cli.isAbsolute() && cli.isFile() && root.isAbsolute() && root.isDir();
}

bool outputContains(const QString& folder, const QString& path)
{
    const auto base = QFileInfo(folder).canonicalFilePath();
    const auto target = QFileInfo(path).canonicalFilePath();
    if (base.isEmpty() || target.isEmpty() || !QDir::isAbsolutePath(path)) return false;
    const auto relative = QDir(base).relativeFilePath(target);
    return !QDir::isAbsolutePath(relative) && relative != ".." && !relative.startsWith("../");
}
}

AutoAudio::AutoAudio()
{
    stopTimer_.setInterval(150);
    connect(&stopTimer_, &QTimer::timeout, this, &AutoAudio::sendStop);
    connect(&worker_, &QProcess::readyReadStandardOutput, this, [this] { consume(false); });
    worker_.setProcessChannelMode(QProcess::ForwardedErrorChannel);
    connect(&worker_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) complete(tr("无法启动智能配音配乐，请检查漫朵运行文件。"));
    });
    connect(&worker_, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        consume(true);
        if (!result_.value("ok").toBool(true) && !result_.value("error").toString().isEmpty()) {
            complete(result_.value("error").toString());
            return;
        }
        const auto project = result_.value("project").toString();
        const auto file = result_.value("file").toString();
        if (status != QProcess::NormalExit || code != 0 || !result_.value("ok").toBool() ||
            !outputContains(output_, project) || !outputContains(output_, file) ||
            !QFileInfo(QDir(project).filePath("project.manduo")).isFile() || !QFileInfo(file).isFile()) {
            complete(tr("任务未返回有效工程和成片，请检查输出目录。"));
            return;
        }
        project_ = project;
        file_ = file;
        complete({});
    });
}

void AutoAudio::notify(const QJsonObject& event)
{
    emit changed();
    emit eventLine(QJsonDocument(event).toJson(QJsonDocument::Compact) + '\n');
}

void AutoAudio::complete(const QString& error)
{
    stopTimer_.stop();
    running_ = stopping_ = false;
    status_ = error.isEmpty() ? tr("已完成") : error;
    if (error.isEmpty()) notify(result_);
    else notify({{"ok", false}, {"error", error}});
}

void AutoAudio::consume(bool flush)
{
    pending_ += worker_.readAllStandardOutput();
    while (!pending_.isEmpty()) {
        const auto end = pending_.indexOf('\n');
        if (end < 0 && !flush) return;
        const auto n = end < 0 ? pending_.size() : end + 1;
        const auto row = QJsonDocument::fromJson(pending_.left(n)).object();
        pending_.remove(0, n);
        if (row.value("ok").isBool()) result_ = row;
        else if (!stopping_ && !row.value("stage").toString().isEmpty()) {
            status_ = row.value("stage").toString();
            notify(row);
        }
    }
}

void AutoAudio::start(const QString& source, const QString& output, const QString& brief)
{
    if (running_) return;
    running_ = true;
    status_ = tr("正在准备");
    pending_.clear();
    result_ = {};
    project_.clear();
    file_.clear();
    output_ = QDir::cleanPath(output.trimmed());
    notify({{"stage", status_}});
    const QFileInfo input(source.trimmed()), dest(output_);
    if (!input.isAbsolute() || !input.isFile() || brief.trimmed().isEmpty())
        return complete(tr("请选择视频并填写剪辑要求。"));
    if (!dest.isAbsolute() || !dest.dir().exists() || dest.exists() || dest.isSymLink())
        return complete(tr("请在已有目录下指定尚不存在的新文件夹。"));
    const QDir package(QCoreApplication::applicationDirPath());
    auto env = QProcessEnvironment::systemEnvironment();
    if (!bindCreator(env, package))
        return complete(tr("未连接比格熊，请从比格熊打开漫朵。"));
    worker_.setProcessEnvironment(env);
    worker_.setWorkingDirectory(package.absolutePath());
#ifdef Q_OS_WIN
    const auto program = package.filePath("manduo-cli.exe");
#else
    const auto program = package.filePath("manduo-cli");
#endif
    const QJsonObject request{{"source", input.absoluteFilePath()}, {"output", dest.absoluteFilePath()}, {"brief", brief}};
    worker_.start(program, {"auto-audio"});
    worker_.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    worker_.closeWriteChannel();
}

void AutoAudio::stop()
{
    if (!running_ || stopping_) return;
    stopping_ = true;
    status_ = tr("正在停止");
    notify({{"stage", status_}});
    // The CLI owns directory creation. A cancellation during startup must not
    // cause a false collision with the new-directory requirement.
    stopTimer_.start();
    sendStop();
}

void AutoAudio::sendStop()
{
    if (!QDir(output_).exists()) return;
    QFile marker(QDir(output_).filePath("STOP"));
    if (!marker.exists() && !marker.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
        status_ = tr("无法写入停止请求，请检查输出目录权限。");
        stopping_ = false;
        emit changed();
    }
    stopTimer_.stop();
}

void AutoAudio::viewFilm()
{
    if (!file_.isEmpty() && !QDesktopServices::openUrl(QUrl::fromLocalFile(file_))) {
        status_ = tr("无法打开播放器，请在输出目录查看成片。");
        emit changed();
    }
}

bool AutoAudio::driveTest(QObject* window, const QString& request)
{
    QFile file(request);
    if (!window || !file.open(QIODevice::ReadOnly)) return false;
    const auto input = QJsonDocument::fromJson(file.readAll()).object();
    if (input.size() != 3 || !input["source"].isString() || !input["output"].isString() || !input["brief"].isString())
        return false;
    auto* events = new QFile(request + ".events", this);
    if (!events->open(QIODevice::WriteOnly | QIODevice::NewOnly)) return false;
    connect(this, &AutoAudio::eventLine, events, [this,events](const QByteArray& line) {
        events->write(line);
        events->flush();
        std::fwrite(line.constData(), 1, line.size(), stdout);
        std::fflush(stdout);
        if (!running_) QCoreApplication::exit(project_.isEmpty() ? 2 : 0);
    });
    QTimer::singleShot(0, this, [this,window,input] {
        if (!QMetaObject::invokeMethod(window, "driveAudioForm", Q_ARG(QVariant, input.toVariantMap())) ||
            (!running_ && status_.isEmpty())) complete(tr("未触发智能配音配乐界面。"));
    });
    return true;
}
