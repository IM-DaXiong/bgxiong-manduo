#include "PythonRunStore.h"
#include "RuntimeRegistry.h"
#include "common/PathUtf8.h"
#include "project/Sha256.h"
#include <random>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#include <wincrypt.h>
#endif
namespace manduo::program::python {
using namespace manduo::project;
std::string randomId() {
    std::random_device rng;
    std::string bytes;
    for(int n=0;n<8;++n)bytes+=std::to_string(rng())+":";
    return sha256Bytes(bytes);
}
#ifdef _WIN32
static std::string protect(const std::string& bytes,const std::string& scope,bool encrypt) {
    auto blob=[](const std::string& s){return DATA_BLOB{static_cast<DWORD>(s.size()),(BYTE*)s.data()};};
    auto input=blob(bytes),entropy=blob(scope);
    DATA_BLOB out{};
    require(encrypt ? CryptProtectData(&input,nullptr,&entropy,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out)
                    : CryptUnprotectData(&input,nullptr,&entropy,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&out),"STORE_UNAVAILABLE");
    std::string value(reinterpret_cast<char*>(out.pbData),out.cbData);
    SecureZeroMemory(out.pbData,out.cbData);
    LocalFree(out.pbData);
    return value;
}
#else
static std::string protect(const std::string&,const std::string&,bool) {throw Error("ISOLATION_UNAVAILABLE");}
#endif
std::string RunStore::pack(const Json& obj) const {return protect(obj.dump(),scope,true);}
Json RunStore::unpack(const std::string& data) const {
    auto row=decode(protect(data,scope,false));require(row.is_object(),"STORE_CORRUPT");return row;
}
static std::string payload(sqlite3_stmt* s,int field) {
    auto data=sqlite3_column_blob(s,field);
    require(data && sqlite3_column_bytes(s,field)>0,"RESULT_EXPIRED");
    return std::string(static_cast<const char*>(data),sqlite3_column_bytes(s,field));
}
StmtPtr RunStore::sql(const char* statement,const std::vector<std::string>& fields) const {
    require(bool(db),"RESULT_EXPIRED");
    auto stmt=prepare(db.get(),statement);
    int i=0;
    for(const auto& value:fields) {
        ++i;
        if(value.find(char(0))!=std::string::npos)
            check(sqlite3_bind_blob(stmt.get(),i,value.data(),int(value.size()),SQLITE_TRANSIENT),db.get(),"blob");
        else bindText(stmt.get(),i,value);
    }
    return stmt;
}
RunStore::RunStore(const Catalog& c,bool create):scope(scopeOf(c)) {
    auto root=application::defaultRuntimeRegistryPath().parent_path();
    require(root.is_absolute(),"MISSING_HOST_SCOPE");
    auto path=root/"manduo-python-v1.sqlite";
    if(!create && !std::filesystem::exists(path))return;
    if(create)std::filesystem::create_directories(root);
    // WAL initialization can report SQLITE_BUSY before its busy handler is installed.
    for(int delay=1;;delay*=2){
        try {db=openDb(pathToUtf8(path));break;}
        catch(const SqliteError& e){
            if(e.code!=SQLITE_BUSY || delay>256)throw;
            sqlite3_sleep(delay);
        }
    }
    check(sqlite3_exec(db.get(),"PRAGMA synchronous=FULL",nullptr,nullptr,nullptr),db.get(),"sync");
    Transaction tx(db.get());
    auto v=prepare(db.get(),"PRAGMA user_version");require(sqlite3_step(v.get())==SQLITE_ROW,"STORE_CORRUPT");
    int version=sqlite3_column_int(v.get(),0);v.reset();
    require(version==1 || (version==0 && create),"STORE_VERSION");
    if(!version)check(sqlite3_exec(db.get(),R"(
        CREATE TABLE runs(scope TEXT,id TEXT,ref TEXT UNIQUE,digest TEXT,rev INTEGER,cancel INTEGER DEFAULT 0,
          data BLOB,until INTEGER,lease INTEGER,state TEXT,PRIMARY KEY(scope,id));
        CREATE TABLE batches(ref TEXT,child TEXT,ordinal INTEGER,effect TEXT,digest TEXT,result BLOB,
          PRIMARY KEY(ref,ordinal),UNIQUE(ref,child),UNIQUE(ref,effect));
        CREATE TABLE checkpoints(ref TEXT,rev INTEGER,data BLOB,PRIMARY KEY(ref,rev));
        CREATE TABLE workflows(scope TEXT,id TEXT,ver INTEGER,digest TEXT,data BLOB,enabled INTEGER DEFAULT 1,
          PRIMARY KEY(scope,id,ver));
        CREATE TABLE management(scope TEXT,id TEXT,digest TEXT,result BLOB,PRIMARY KEY(scope,id));
        PRAGMA user_version=1;
    )",nullptr,nullptr,nullptr),db.get(),"schema");
    if(create)check(sqlite3_exec(db.get(),R"(
        DELETE FROM checkpoints WHERE ref IN (SELECT ref FROM runs WHERE until<unixepoch());
        UPDATE batches SET result=NULL WHERE result IS NOT NULL AND ref IN (SELECT ref FROM runs WHERE until<unixepoch());
        UPDATE runs SET data=NULL WHERE until<unixepoch() AND data IS NOT NULL;
    )",nullptr,nullptr,nullptr),db.get(),"expiry");
    tx.commit();
}
Json RunStore::find(const Json& p) const {
    const bool ref=p.contains("runRef");
    auto get=sql(ref?"SELECT data,lease<unixepoch(),rev,until<unixepoch() FROM runs WHERE scope=? AND ref=?"
                   :"SELECT data,lease<unixepoch(),rev,until<unixepoch() FROM runs WHERE scope=? AND id=?",
                   {scope,ref?p.at("runRef").get<std::string>():p.at("programId").get<std::string>()});
    require(sqlite3_step(get.get())==SQLITE_ROW && !sqlite3_column_int(get.get(),3),"RESULT_EXPIRED");
    auto row=unpack(payload(get.get(),0));
    require(row.at("rev")==sqlite3_column_int64(get.get(),2),"STORE_CORRUPT");
    require(p.at("action")=="workflow.save" || row.at("programId")==p.at("programId"),"ACCESS_CHANGED");
    if(p.contains("requestDigest"))require(row.at("digest")==p.at("requestDigest") && p.at("target")==row.at("input").at("target"),"ACCESS_CHANGED");
    if(row.at("state")=="running" && sqlite3_column_int(get.get(),1)){
        row["state"]="unknown";
        row["error"]={{"code","PROGRAM_UNKNOWN"},{"phase","receipt"},{"writeState","unknown"},
            {"retryable",false},{"nextAction","status"}};
    }
    return row;
}
bool RunStore::claim(Json& row) {
    Transaction tx(db.get());
    auto get=sql("SELECT digest FROM runs WHERE scope=? AND id=?",{scope,row.at("programId")});
    auto rc=sqlite3_step(get.get());check(rc,db.get(),"lookup");
    if(rc==SQLITE_ROW) {
        require(row.at("digest")==columnText(get.get(),0),"SCRIPT_CONFLICT");
        return false;
    }
    auto count=prepare(db.get(),"SELECT count(*) FROM runs WHERE state='running' AND lease>=unixepoch()");
    require(sqlite3_step(count.get())==SQLITE_ROW && sqlite3_column_int(count.get(),0)<2,"LIMIT_EXCEEDED");
    auto s=sql("INSERT INTO runs(scope,id,ref,digest,rev,data,until,lease,state) VALUES (?,?,?,?,1,?,unixepoch()+86400,unixepoch()+90,'running')",
               {scope,row.at("programId"),row.at("runRef"),row.at("digest"),pack(row)});
    check(sqlite3_step(s.get()),db.get(),"claim");
    tx.commit();return true;
}
void RunStore::update(Json& row,bool cancel) {
    Transaction tx(db.get());
    updateInTransaction(row,cancel);
    tx.commit();
}
void RunStore::updateInTransaction(Json& row,bool cancel) {
    const auto rev=row.at("rev").get<int>();
    row["rev"]=rev+1;
    auto state=row.at("state").get<std::string>();
    auto s=sql("UPDATE runs SET rev=rev+1,data=?,lease=unixepoch()+90,state=?,cancel=max(cancel,CAST(? AS INTEGER)) WHERE scope=? AND ref=? AND rev=?",
               {pack(row),state,cancel?"1":"0",scope,row.at("runRef"),std::to_string(rev)});
    check(sqlite3_step(s.get()),db.get(),"update"); require(sqlite3_changes(db.get())==1,"SCRIPT_CONFLICT");
    if(state=="paused") {
        auto cp=sql("INSERT INTO checkpoints(ref,rev,data) VALUES (?,?,?)",{row.at("runRef"),std::to_string(rev+1),pack(row.at("checkpoint"))});
        check(sqlite3_step(cp.get()),db.get(),"checkpoint");
    }
}
void RunStore::cancel(const Json& row) {
    auto s=sql("UPDATE runs SET cancel=1 WHERE scope=? AND ref=? AND state='running'",{scope,row.at("runRef")});
    check(sqlite3_step(s.get()),db.get(),"cancel");
}
bool RunStore::cancelled(const Json& row) const {
    auto s=sql("SELECT cancel FROM runs WHERE scope=? AND ref=?",{scope,row.at("runRef")});
    return sqlite3_step(s.get())!=SQLITE_ROW || sqlite3_column_int(s.get(),0);
}
void RunStore::begin(const Json& row,const std::string& child,const std::string& effect,const Json& args,bool writes) {
    Transaction tx(db.get());
    require(!cancelled(row),"CANCELLED");
    auto s=sql("INSERT INTO batches(ref,child,ordinal,effect,digest) VALUES (?,?,?,nullif(?,''),?) ON CONFLICT DO NOTHING",
        {row.at("runRef"),child,std::to_string(row.at("ordinal").get<unsigned>()),writes?sha256Bytes(effect):"",requestDigest(args)});
    check(sqlite3_step(s.get()),db.get(),"intent");require(sqlite3_changes(db.get())==1,"EFFECT_CONFLICT");
    tx.commit();
}
void RunStore::settle(const Json& row,const std::string& child,const Json& value) {
    auto s=sql("UPDATE batches SET result=? WHERE ref=? AND child=? AND result IS NULL",{pack(value),row.at("runRef"),child});
    check(sqlite3_step(s.get()),db.get(),"receipt");require(sqlite3_changes(db.get())==1,"PROGRAM_UNKNOWN");
}
void RunStore::finishBatch(Json& row,const std::string& child,const Json& value,bool writes) {
    if(writes) {
        // Keep the independent durable receipt after real effects.
        settle(row,child,value);
        update(row);
        return;
    }
    // A read-only response and its visible step list become durable together.
    // The admission record remains committed before executing any operation.
    Transaction tx(db.get());
    settle(row,child,value);
    updateInTransaction(row,false);
    tx.commit();
}
Json RunStore::workflow(const Json& ref) const {
    auto s=sql("SELECT data FROM workflows WHERE scope=? AND id=? AND ver=? AND digest=? AND enabled=1",
        {scope,ref.at("id"),ref.at("version").dump(),ref.at("digest")});
    require(sqlite3_step(s.get())==SQLITE_ROW,"WORKFLOW_UNAVAILABLE");
    return unpack(payload(s.get(),0));
}
Json RunStore::version(const Catalog& c){
    auto root=application::defaultRuntimeRegistryPath().parent_path();
    auto path=root/"manduo-python-v1.sqlite";
    const auto scope=scopeOf(c);
    Json rows=Json::array({scope});
    if(!root.is_absolute() || !std::filesystem::exists(path))return requestDigest(rows);
    sqlite3* raw=nullptr;
    auto rc=sqlite3_open_v2(pathToUtf8(path).c_str(),&raw,SQLITE_OPEN_READONLY,nullptr);
    DbPtr db(raw);
    require(rc==SQLITE_OK,"STORE_UNAVAILABLE");
    auto s=prepare(raw,"SELECT id,ver,digest FROM workflows WHERE scope=? AND enabled=1 ORDER BY id,ver");
    bindText(s.get(),1,scope);
    while((rc=sqlite3_step(s.get()))==SQLITE_ROW)
        rows.push_back(Json::array({columnText(s.get(),0),sqlite3_column_int(s.get(),1),columnText(s.get(),2)}));
    check(rc,raw,"workflow revision");return requestDigest(rows);
}
Json RunStore::list() const {
    Json rows=Json::array();
    if(!db)return rows;
    auto s=sql("SELECT data FROM workflows WHERE scope=? AND enabled=1 ORDER BY id,ver",{scope});
    for(;;){
        int rc=sqlite3_step(s.get());check(rc,db.get(),"list");if(rc==SQLITE_DONE)break;
        auto info=unpack(payload(s.get(),0));
        info.erase("source");rows.push_back(std::move(info));
    }
    return rows;
}
Json RunStore::priorManagement(const Json& p) const {
    if(!db)return nullptr;
    const auto digest=requestDigest(p);
    auto old=sql("SELECT digest,result FROM management WHERE scope=? AND id=?",{scope,p.at("programId")});
    auto rc=sqlite3_step(old.get());check(rc,db.get(),"lookup");
    if(rc==SQLITE_ROW) {
        require(columnText(old.get(),0)==digest,"SCRIPT_CONFLICT");
        return unpack(payload(old.get(),1));
    }
    return nullptr;
}
Json RunStore::manage(const Json& p,const Json& info) {
    Transaction tx(db.get());
    auto prior=priorManagement(p);
    if(!prior.is_null())return prior;
    const auto digest=requestDigest(p);
    auto result=info.at("workflowRef");
    const auto id=result.at("id").get<std::string>();
    if(p.at("action")=="workflow.save") {
        if(p.contains("baseWorkflowRef"))workflow(p.at("baseWorkflowRef"));
        auto s=sql("INSERT INTO workflows(scope,id,ver,digest,data) VALUES (?,?,?,?,?) ON CONFLICT DO NOTHING",
            {scope,id,result.at("version").dump(),result.at("digest"),pack(info)});
        check(sqlite3_step(s.get()),db.get(),"save");require(sqlite3_changes(db.get())==1,"SCRIPT_CONFLICT");
    } else {
        auto s=sql("UPDATE workflows SET enabled=0 WHERE scope=? AND id=? AND ver=? AND digest=? AND enabled=1",
            {scope,id,result.at("version").dump(),result.at("digest")});
        check(sqlite3_step(s.get()),db.get(),"retire");require(sqlite3_changes(db.get())==1,"WORKFLOW_UNAVAILABLE");
        result["retired"]=true;
    }
    auto put=sql("INSERT INTO management(scope,id,digest,result) VALUES (?,?,?,?)",{scope,p.at("programId"),digest,pack(result)});
    check(sqlite3_step(put.get()),db.get(),"manage");tx.commit();
    return result;
}
}
