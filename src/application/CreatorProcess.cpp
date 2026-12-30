#include "CreatorProcess.h"
#include "application/RuntimeRegistry.h"
#include <QFileInfo>
#include <QProcess>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo::application {
using Json=nlohmann::json;
static Json failure(const std::string& code) {
    return {{"ok",false},{"code",code},{"timelineChanged",false}};
}

// The host supplies both absolute paths. Never infer a data domain from PATH, the
// open project, agent arguments, or another running user session.
Json creatorProcess(QStringList cmd, const std::string& input,bool raw) {
    QFileInfo exe(qEnvironmentVariable("BGXIONG_CREATOR_CLI"));
    QFileInfo root(qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT"));
    if (!exe.isAbsolute() || !exe.isFile() || !root.isAbsolute() || !root.isDir()) {
        const auto disc = discoverRuntime();
        if (!disc.creatorCli.empty() && !disc.creatorDataRoot.empty()) {
            exe = QFileInfo(QString::fromStdWString(disc.creatorCli.wstring()));
            root = QFileInfo(QString::fromStdWString(disc.creatorDataRoot.wstring()));
        }
    }
    if (!exe.isAbsolute() || !exe.isFile() || !root.isAbsolute() || !root.isDir())
        return failure("motion_host_unbound");
    QProcess process;
#ifdef Q_OS_WIN
    process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
        args->flags |= CREATE_NO_WINDOW;
    });
#endif
    process.setWorkingDirectory(exe.absolutePath());
    process.start(exe.absoluteFilePath(), QStringList{"--data-root", root.absoluteFilePath(), "--json"} + cmd);
    if (!process.waitForStarted(4000)) return failure("motion_host_unavailable");
    if (!input.empty()) process.write(input.data(), qint64(input.size()));
    process.closeWriteChannel();
    const bool planning=cmd.value(0)=="call" && (cmd.value(1)=="motion.packaging.plan.create"
        || cmd.value(1)=="motion.packaging.plan.reselect");
    // The host allows 300 seconds for inference. Leave time to return its receipt.
    if (!process.waitForFinished(planning ? 315000 : 30000)) {
        process.kill();
        process.waitForFinished(2000);
        return failure("motion_outcome_unknown");
    }
    auto response = Json::parse(process.readAllStandardOutput().toStdString(), nullptr, false);
    if (response.is_object() && response.contains("structuredContent") && !response.at("structuredContent").is_object())
        return failure("motion_host_invalid_reply");
    if (!raw && response.is_object() && response.contains("structuredContent"))
        response = response.at("structuredContent").get<Json>();
    if (!response.is_object()) return failure("motion_host_invalid_reply");
    if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
        response["ok"] = false;
        if (!response.contains("code")) response["code"] = "motion_host_call_failed";
    }
    return response;
}

}
