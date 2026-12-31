#include "CreatorProcess.h"
#include "application/RuntimeRegistry.h"
#include <QFileInfo>
#include <QProcess>
#include <QUuid>
#include <set>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo::application {
namespace {
using Json=nlohmann::json;
Json failure(const std::string& code) {
    return {{"ok",false},{"code",code},{"timelineChanged",false}};
}

// Resolve once for discovery and execution. Never infer a data domain from PATH,
// the open project, agent arguments, or another running user session.
struct Host {
    QFileInfo exe{qEnvironmentVariable("BGXIONG_CREATOR_CLI")};
    QFileInfo root{qEnvironmentVariable("BGXIONG_CREATOR_DATA_ROOT")};
    Host() {
        if (exe.filePath().isEmpty() && root.filePath().isEmpty()) {
            auto runtime=discoverRuntime();
            exe=QFileInfo(QString::fromStdWString(runtime.creatorCli.wstring()));
            root=QFileInfo(QString::fromStdWString(runtime.creatorDataRoot.wstring()));
        }
    }
    Json api(const QString& entry,const Json& args,bool planning=false) const {
        if (!exe.isAbsolute() || !exe.isFile() || !root.isAbsolute() || !root.isDir())
            return failure("motion_host_unbound");
        QProcess process;
#ifdef Q_OS_WIN
        process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* args) {
            args->flags |= CREATE_NO_WINDOW;
        });
#endif
        process.setWorkingDirectory(exe.absolutePath());
        process.start(exe.absoluteFilePath(),{"--data-root",root.absoluteFilePath(),"--json","api",entry,"--file","-"});
        if (!process.waitForStarted(4000)) return failure("motion_host_unavailable");
        const auto input=args.dump();
        process.write(input.data(),qint64(input.size()));
        process.closeWriteChannel();
        if (!process.waitForFinished(planning ? 315000 : 30000)) {
            process.kill();
            process.waitForFinished(2000);
            return failure("motion_outcome_unknown");
        }
        auto response=Json::parse(process.readAllStandardOutput().toStdString(),nullptr,false);
        if (process.exitStatus()!=QProcess::NormalExit || !response.is_object() ||
            !response.contains("structuredContent") || !response.at("structuredContent").is_object() ||
            !response.contains("isError") || !response.at("isError").is_boolean() ||
            (process.exitCode()!=0 && response.at("isError")!=true))
            return failure("motion_host_invalid_reply");
        return response;
    }
    Json discover(const QString& entry,const Json& query) const {
        auto reply=api(entry,query);
        if(!reply.contains("structuredContent"))return reply;
        auto& sc=reply.at("structuredContent");
        if(reply.at("isError")==true || !sc.contains("programVersion") || sc.at("programVersion")!=1 ||
           !sc.contains("catalogRev") || !sc.at("catalogRev").is_string() ||
           sc.at("catalogRev").get_ref<const std::string&>().empty())
            return failure("motion_host_invalid_reply");
        return {{"ok",true},{"data",std::move(sc)}};
    }
};
}

Json creatorFind(const Json& filters) {
    Host host;
    Json query=filters;
    auto first=host.discover("find",query);
    if(!first.value("ok",false) || !first.at("data").contains("operations")) return first;
    auto& data=first.at("data");
    if(!data.at("operations").is_array())return failure("motion_host_invalid_reply");
    std::set<std::string> seen;
    auto cursor=data.value("nextCursor",Json{});
    while(!cursor.is_null() && cursor!="") {
        if(!cursor.is_string() || !seen.insert(cursor.get<std::string>()).second)
            return failure("motion_host_invalid_reply");
        query["cursor"]=cursor;
        auto page=host.discover("find",query);
        if(!page.value("ok",false))return page;
        auto& next=page.at("data");
        if(next.at("catalogRev")!=data.at("catalogRev") || !next.contains("operations") ||
           !next.at("operations").is_array() || next.at("operations").empty())
            return failure("motion_host_invalid_reply");
        for(auto& row:next.at("operations")) data.at("operations").push_back(std::move(row));
        cursor=next.value("nextCursor",Json{});
    }
    data.erase("nextCursor");
    return first;
}

Json creatorRules(const std::string& catalogRev,const Json& query) {
    Json input=query;
    input["view"]="rules";
    input["catalogRev"]=catalogRev;
    auto rules=Host{}.discover("describe",input);
    if(rules.value("ok",false) && rules.at("data").at("catalogRev")!=catalogRev)
        return failure("motion_host_invalid_reply");
    return rules;
}

Json creatorProcess(const std::string& operation,Json args,bool media,bool readOnly) {
    if(!args.is_object())return failure("motion_invalid_params");
    auto context=args.value("callContext",Json::object());
    if(!context.is_object())return failure("motion_invalid_params");
    args.erase("callContext");
    auto id=QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString();
    if(context.contains("hostIdempotencyKey")) {
        const auto& key=context.at("hostIdempotencyKey");
        if(!key.is_string() || key.get_ref<const std::string&>().empty())return failure("motion_invalid_params");
        id=key.get<std::string>();
        context.erase("hostIdempotencyKey");
    }
    if(!context.contains("schemaVersion")) context["schemaVersion"]=4;
    if(!context.contains("mode")) context["mode"]="execute";
    if(!context.contains("includeImageContent")) context["includeImageContent"]=false;
    Host host;
    auto version=host.discover("describe",{{"view","version"}});
    if(!version.value("ok",false))return version;
    const auto& rev=version.at("data").at("catalogRev");
    const Json step={{"id","s"},{"op",operation},{"args",{{"$literal",std::move(args)}}}};
    const Json program={{"programVersion",1},{"catalogRev",rev},{"programId",id},
        {"callContext",std::move(context)},{"steps",Json::array({step})},{"return",{{"$ref","s#"}}}};
    const bool planning=operation=="motion.packaging.plan.create" || operation=="motion.packaging.plan.reselect";
    auto response=host.api(readOnly?"read":"run",program,planning);
    if(!response.contains("structuredContent"))return response;
    const auto& sc=response.at("structuredContent");
    if(!sc.contains("programId") || sc.at("programId")!=id || !sc.contains("catalogRev") ||
       sc.at("catalogRev")!=rev || !sc.contains("state") || !sc.contains("steps") ||
       !sc.at("steps").is_array() || sc.at("steps").size()!=1)
        return failure("motion_host_invalid_reply");
    const auto& result=sc.at("steps").front();
    if(!result.is_object() || !result.contains("id") || result.at("id")!="s" ||
       !result.contains("op") || result.at("op")!=operation)
        return failure("motion_host_invalid_reply");
    if(sc.at("state")=="unknown")return failure("motion_outcome_unknown");
    if(sc.at("state")=="failed" && response.at("isError")==true && sc.contains("error") &&
       sc.at("error").is_object()) {
        Json out={{"ok",false},{"error",sc.at("error")},{"toolId",operation}};
        if(operation=="generation.submit" || operation=="audio.change.prepare") {
            out["code"]="motion_host_call_failed";
            // Never turn contradictory dispatch evidence into a retryable refusal.
            for(const auto* key:{"taskId","aiTaskId","jobId","planRef","changeSetId","receipt","data"}) {
                if(sc.contains(key))out[key]=sc.at(key);
                if(result.contains(key))out[key]=result.at(key);
            }
            if(sc.contains("output") && !sc.at("output").is_null())out["data"]=sc.at("output");
        }
        return out;
    }
    if(response.at("isError")!=false || (sc.at("state")!="succeeded" && sc.at("state")!="pending") ||
       !result.contains("state") || result.at("state")!=sc.at("state") || !sc.contains("output"))
        return failure("motion_host_invalid_reply");
    Json out={{"ok",true},{"data",sc.at("output")}};
    if(result.contains("request"))out["request"]=result.at("request");
    if(media) {
        if(!response.contains("content") || !response.at("content").is_array())return failure("motion_host_invalid_reply");
        out["content"]=std::move(response.at("content"));
    }
    return out;
}
}
