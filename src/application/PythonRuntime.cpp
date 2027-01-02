#include "PythonSession.h"
#include "PythonWorkerPool.h"
#include "RuntimeRegistry.h"
#include "project/Sha256.h"
#include "contracts.h"
#include "common/PathUtf8.h"
#include <fstream>
#include <iostream>
#if defined(MANDUO_CAPTIONS) && defined(_WIN32) && defined(MANDUO_RUNNER_SHA)
#define PYTHON_WINDOWS
#include "agent/WorkspaceClient.h"
#include <QProcess>
#include <QDir>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFile>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QProcessEnvironment>
#define NOMINMAX
#include <windows.h>
#endif

namespace manduo::program::python {
namespace {
constexpr auto version="3.12.13-20260310";
#ifdef PYTHON_WINDOWS
QString component(const QString& path) {
    return QDir(QCoreApplication::applicationDirPath()).filePath("creator-python/"+path);
}
std::string isolationDetail(QProcess& proc, const char* stage) {
    if(proc.state()!=QProcess::NotRunning) proc.waitForFinished(200);
    auto err=QString::fromUtf8(proc.readAllStandardError());
    const auto home=QDir::homePath();
    if(!home.isEmpty()) err.replace(home, "~");
    if(err.size()>300) err=err.left(300);
    return std::string("stage=")+stage+" exit="+std::to_string(proc.exitCode())+" stderr="+err.toStdString();
}
[[noreturn]] void isolationFailed(QProcess& proc, const char* stage) {
    throw Error("ISOLATION_UNAVAILABLE", isolationDetail(proc, stage));
}
QString interpreter() {
    const auto host=application::discoverRuntime().creatorDataRoot;
    const auto local=application::defaultRuntimeRegistryPath().parent_path()/"Manduo";
    for(auto root:{host,local}) {
        if(!root.is_absolute())continue;
        auto runtime=root/"runtimes";
        std::ifstream input(runtime/"active.json");
        if(!input)continue;
        auto active=Json::parse(input,nullptr,false);
        if(!active.is_object() || !active.contains("python") || active.at("python")!=version)continue;
        auto exe=runtime/"python"/version/"python.exe";
        if(std::filesystem::is_regular_file(exe) &&
           project::sha256File(exe)=="68308e2072245172146c395943c668e65c7f4a0c7e0685f35dd78ca8598b36f9")
            return QString::fromStdWString(exe.wstring());
    }
    return {};
}
// Keep a read-only handle until the verified process exits.
struct PinnedFile {
    HANDLE handle;
    PinnedFile(const QString& path,const std::string& digest)
      :handle(CreateFileW(path.toStdWString().c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                         OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)) {
        require(handle!=INVALID_HANDLE_VALUE,"COMPONENT_INVALID");
        try {
            require(project::sha256File(std::filesystem::path(path.toStdWString()))==digest,"COMPONENT_INVALID");
        } catch(...) {CloseHandle(handle);throw;}
    }
    ~PinnedFile(){CloseHandle(handle);}
};
void start(QProcess& proc,const QString& exe,const QStringList& args) {
    proc.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args){args->flags|=CREATE_NO_WINDOW;});
    auto env=QProcessEnvironment::systemEnvironment();
    QProcessEnvironment child;
    for(auto key:{"SystemRoot","WINDIR","TEMP","TMP","LOCALAPPDATA","USERPROFILE","APPDATA"})
        if(env.contains(key))child.insert(key,env.value(key));
    proc.setProcessEnvironment(child);
    proc.setWorkingDirectory(QFileInfo(exe).absolutePath());
    proc.start(exe,args);
    require(proc.waitForStarted(4000),"COMPONENT_INVALID");
}
#endif
}

Json runtime() {
    Json r={{"supported",false},{"state","unsupported"},
        {"component",{{"version",version},{"bytes",45928901},{"name","Python 3.12.13"}}}};
#ifdef PYTHON_WINDOWS
    r["supported"]=true;
    try {
        if(!QFileInfo::exists(component("bgx-python-runner.exe")) ||
           !QFileInfo::exists(component("sdk/bgxiong/_worker.py")))r["state"]="componentMissing";
        else r["state"]=interpreter().isEmpty()?"missing":"ready";
    } catch(...) {r["state"]="invalid";}
#endif
    return r;
}

Json confirm(const Catalog& c,Json detail) {
#ifdef PYTHON_WINDOWS
    const auto target=c.projectBinding();
    if(target.at("kind")=="project") {
        auto id=QString::fromStdString(target.value("workspaceId",""));
        if(id.isEmpty()) {
            for(const auto& window:workspace::windows()) {
                const auto status=workspace::call(window,{{"action","status"}},500);
                if(target.at("id")==status.value("projectId","") && target.at("path")==status.value("path","")){
                    require(id.isEmpty(),"AMBIGUOUS_PROJECT");
                    id=window;
                }
            }
        }
        if(!id.isEmpty()) {
            detail["action"]="pythonConfirm";
            detail["projectId"]=target.at("id");
            detail["path"]=target.at("path");
            auto response=workspace::call(id,detail,60000);
            require(c.scopeCurrent() && target==c.projectBinding(),"ACCESS_CHANGED");
            return response;
        }
    }
#endif
    return {{"ok",false},{"code","CONFIRMATION_REQUIRED"}};
}

void prepareRuntime(const Catalog& c,bool interactive) {
    const auto info=runtime();
    require(info.at("supported")==true,"SCRIPT_UNSUPPORTED");
    if(info.at("state")=="ready")return;
    require(info.at("state")=="missing","COMPONENT_INVALID");
#if defined(PYTHON_WINDOWS) && defined(MANDUO_PY_INSTALL_SHA)
    if(interactive && !c.shortLived) {
        const auto reply=confirm(c,{{"kind","install"}});
        if(reply.value("ok",false)) {
            auto exe=component("manduo-python-install.exe");
            PinnedFile pin(exe,MANDUO_PY_INSTALL_SHA);
            QProcess proc;
            start(proc,exe,{"--confirmed"});
            QDeadlineTimer timeout(1200000);
            while(!proc.waitForFinished(100)) {
                if(timeout.hasExpired() || c.pythonInterrupted() || !c.scopeCurrent()) {
                    proc.closeWriteChannel();
                    if(!proc.waitForFinished(2500))proc.kill();
                    throw Error("CANCELLED");
                }
                proc.readAllStandardOutput();
            }
            if(proc.exitCode()!=0 || proc.exitStatus()!=QProcess::NormalExit || interpreter().isEmpty()) {
                qWarning()<<"[COMPONENT_DL] Python 3.12.13 -> BGXiong/Manduo/runtimes/python: install failed"
                          <<proc.readAllStandardError().left(512);
                throw Error("INSTALL_FAILED");
            }
            return;
        }
        require(reply.value("code","")!="CANCELLED","CANCELLED");
    }
#endif
    throw Error("RUNTIME_REQUIRED");
}

Json runIsolated(const Json& request,const Handler& handler,const std::function<bool()>& cancelled,
                 bool shortLived,const std::function<void()>& beforeSend) {
#ifdef PYTHON_WINDOWS
    QDeadlineTimer limit(60000);
    QElapsedTimer elapsed;
    elapsed.start();
    const auto exe=component("bgx-python-runner.exe");
    const auto python=interpreter();
    require(!python.isEmpty(),"RUNTIME_REQUIRED");
    const auto sdk=component("sdk");
    const auto check=[&] {
        require(!limit.hasExpired(),"LIMIT_EXCEEDED");
        return cancelled();
    };
    const auto prepare=[exe,python,sdk](const std::function<bool()>& interrupted) {
        auto worker=std::make_unique<PythonWorker>();
        worker->pinnedRunner=std::make_shared<PinnedFile>(exe,MANDUO_RUNNER_SHA);
        auto& proc=worker->process;
        start(proc,exe,{"--python",python,"--sdk",sdk});
        const QByteArray ready="{\"type\":\"ready\",\"version\":1}\n";
        while(!proc.canReadLine()) {
            require(!interrupted(),"CANCELLED");
            if(proc.state()==QProcess::NotRunning) isolationFailed(proc,"start");
            require(proc.bytesAvailable()<=ready.size(),"FRAME_INVALID");
            proc.waitForReadyRead(50);
        }
        require(proc.readLine()==ready && proc.bytesAvailable()==0,"FRAME_INVALID");
        return worker;
    };
    // Only an actual script request reaches this point. Discovery, native
    // programs and a single-use CLI must never own or consume a spare.
    const bool prewarm=!shortLived && qEnvironmentVariable("MANDUO_PYTHON_PREWARM")!="0";
    auto worker=prewarm?takeWorker(python,check):WorkerPtr{};
    const bool spare=bool(worker);
    if(!worker)worker=prepare(check);
    // The executable handle is pinned by the worker throughout its lifetime.
    // On a hot handoff also verify that the installed SDK has not been replaced.
    if(spare) {
        static const auto lock=Json::parse(pythonComponentText);
        for(const auto& item:lock.at("sdkFiles")) {
            const auto path=QDir(sdk).filePath(QString::fromStdString(item.at("path").get<std::string>()));
            require(project::sha256File(std::filesystem::path(path.toStdWString()))==item.at("sha256").get<std::string>(),
                    "COMPONENT_INVALID");
        }
    }
    auto& proc=worker->process;
    if(proc.state()!=QProcess::Running || proc.bytesAvailable()!=0) isolationFailed(proc,"handoff");
    beforeSend();
    require(!check(),"CANCELLED");
    std::clog<<"PY_READY host=manduo spare="<<spare<<" elapsedMs="<<elapsed.elapsed()<<'\n';
    auto send=[&](const Json& v) {
        auto line=QByteArray::fromStdString(v.dump());
        require(line.size()<=frameSize,"LIMIT_EXCEEDED");
        line.append('\n');
        require(proc.write(line)==line.size(),"BRIDGE_CLOSED");
    };
    static const auto wire=Json::parse(pythonWireText);
    send(request);
    if(prewarm)prepareSpare(python,prepare);
    for(unsigned n=0;n<=maxSteps;++n) {
        require(!limit.hasExpired(),"LIMIT_EXCEEDED");
        while(!proc.canReadLine()) {
            require(!cancelled(),"CANCELLED");
            require(!limit.hasExpired() && proc.bytesAvailable()<=frameSize,"LIMIT_EXCEEDED");
            if(proc.state()==QProcess::NotRunning) isolationFailed(proc,"execute");
            proc.waitForReadyRead(50);
        }
        const auto line=proc.readLine(frameSize+2);
        require(line.endsWith('\n') && line.size()<=frameSize+1,"FRAME_INVALID");
        auto frame=decode(line.toStdString());
        require(!frame.is_discarded() && matches(wire,frame),"FRAME_INVALID");
        if(frame.at("type")=="error" || frame.at("type")=="end") {
            require((proc.state()==QProcess::NotRunning || proc.waitForFinished(int(qMin<qint64>(2000,limit.remainingTime())))) &&
                proc.exitStatus()==QProcess::NormalExit && proc.exitCode()==0 &&
                proc.readAllStandardOutput().isEmpty(),"BRIDGE_CLOSED");
            require(!limit.hasExpired(),"LIMIT_EXCEEDED");
            std::clog<<"PY_PROCESS_END host=manduo elapsedMs="<<elapsed.elapsed()<<'\n';
            return frame;
        }
        require(!cancelled(),"CANCELLED");
        require(request.at("mode")!="check","FRAME_INVALID");
        auto response=handler(frame);
        require(!check(),"CANCELLED");
        send({{"ok",true},{"value",std::move(response)}});
    }
    throw Error("LIMIT_EXCEEDED");
#else
    throw Error("SCRIPT_UNSUPPORTED");
#endif
}
}
