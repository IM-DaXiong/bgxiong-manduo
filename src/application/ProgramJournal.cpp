#include "ProgramJournal.h"
#include "RuntimeRegistry.h"
#include "project/Sha256.h"
#include "project/Schema.h"
#include "common/PathUtf8.h"
#include <algorithm>
#include <chrono>

namespace manduo::program {
using namespace manduo::project;

static DbPtr openHostIndex(const std::string& path) {
    // Concurrent WAL initialization can return BUSY without invoking the busy
    // handler. Retry the unopened index only, before any admission or dispatch.
    using Clock = std::chrono::steady_clock;
    const auto deadline = Clock::now() + std::chrono::seconds(5);
    for (int delay = 1; ; delay = std::min(delay * 2, 16)) {
        try {
            return openDb(path);
        } catch (const SqliteError& error) {
            if (error.code != SQLITE_BUSY || Clock::now() >= deadline) throw;
            sqlite3_sleep(delay);
        }
    }
}

Journal::Journal(HostIndex& host,sqlite3* db,const std::string& instance,const Json& program)
    : db_(db), id_(program.at("programId").get<std::string>()), digest_(sha256Bytes(program.dump())) {
    const auto dir=application::defaultRuntimeRegistryPath().parent_path();
    require(dir.is_absolute(),"MISSING_HOST_SCOPE");
    scope_=sha256Bytes(Json::array({pathToUtf8(dir),instance}).dump());
    if(!db_) {
        const auto path=pathToUtf8(dir/"manduo-program.sqlite");
        if(!host.connection || host.path!=path) {
            std::filesystem::create_directories(dir);
            auto connection=openHostIndex(path);
            // Keep the default checkpoints, locking and durability. On VFSes
            // supporting persistent WAL, reuse its files across CLI processes.
            int persist=1;
            const int rc=sqlite3_file_control(connection.get(),"main",SQLITE_FCNTL_PERSIST_WAL,&persist);
            if(rc!=SQLITE_NOTFOUND)check(rc,connection.get(),"host WAL");
            Transaction init(connection.get());
            check(sqlite3_exec(connection.get(),kProgramSchemaSql,nullptr,nullptr,nullptr),connection.get(),"program index");
            init.commit();
            host.path=path;
            host.connection=std::move(connection);
        }
        db_=host.connection.get();
    }
    Transaction tx(db_);
    auto insert=prepare(db_,"INSERT INTO program_control(scope,id,digest,state) VALUES (?,?,?,'admitted') "
                            "ON CONFLICT(scope,id) DO NOTHING");
    bindText(insert.get(),1,scope_); bindText(insert.get(),2,id_); bindText(insert.get(),3,digest_);
    check(sqlite3_step(insert.get()),db_,"admit program");
    if(!sqlite3_changes(db_)) {
        auto get=prepare(db_,"SELECT digest,state FROM program_control WHERE scope=? AND id=?");
        bindText(get.get(),1,scope_); bindText(get.get(),2,id_);
        require(sqlite3_step(get.get())==SQLITE_ROW,"PROGRAM_UNKNOWN");
        require(columnText(get.get(),0)==digest_,"PROGRAM_CONFLICT");
        require(columnText(get.get(),1)=="settled","PROGRAM_UNKNOWN");
        // A durable tombstone never permits re-dispatch. Native edit receipts remain authoritative.
        throw Error("RESULT_EXPIRED");
    }
    tx.commit();
}

void Journal::settle() {
    auto cas=prepare(db_,"UPDATE program_control SET state='settled' WHERE scope=? AND id=? AND digest=? AND state='admitted' AND step=?");
    bindText(cas.get(),1,scope_); bindText(cas.get(),2,id_); bindText(cas.get(),3,digest_); bindText(cas.get(),4,last_);
    check(sqlite3_step(cas.get()),db_,"settle program");
    require(sqlite3_changes(db_)==1,"PROGRAM_UNKNOWN");
}

void Journal::executing(const std::string& step,const Json& args,const std::string& requestId) {
    Transaction tx(db_);
    auto cas=prepare(db_,"UPDATE program_control SET state='executing',step=? WHERE scope=? AND id=? AND digest=? "
                         "AND step=? AND state='admitted'");
    bindText(cas.get(),1,step); bindText(cas.get(),2,scope_); bindText(cas.get(),3,id_);
    bindText(cas.get(),4,digest_); bindText(cas.get(),5,last_);
    check(sqlite3_step(cas.get()),db_,"claim step");
    require(sqlite3_changes(db_)==1,"PROGRAM_UNKNOWN");
    auto insert=prepare(db_,"INSERT INTO program_effect(scope,id,step,args_hash,request_id) VALUES (?,?,?,?,?)");
    bindText(insert.get(),1,scope_); bindText(insert.get(),2,id_); bindText(insert.get(),3,step);
    bindText(insert.get(),4,sha256Bytes(args.dump()));
    bindText(insert.get(),5,requestId);
    check(sqlite3_step(insert.get()),db_,"record step");
    tx.commit();
    last_=step;
}
void Journal::complete(const std::string& step,const char* state,const Json& body) {
    Transaction tx(db_);
    auto cas=prepare(db_,"UPDATE program_control SET state='admitted' WHERE scope=? AND id=? AND digest=? AND step=? AND state='executing'");
    bindText(cas.get(),1,scope_); bindText(cas.get(),2,id_); bindText(cas.get(),3,digest_); bindText(cas.get(),4,step);
    check(sqlite3_step(cas.get()),db_,"complete program step");
    require(sqlite3_changes(db_)==1,"PROGRAM_UNKNOWN");
    auto update=prepare(db_,"UPDATE program_effect SET state=?,receipt_id=? WHERE scope=? AND id=? AND step=? AND state='executing'");
    bindText(update.get(),1,state); bindText(update.get(),2,body.value("receiptId",body.value("jobId",body.value("taskId","")))); bindText(update.get(),3,scope_);
    bindText(update.get(),4,id_); bindText(update.get(),5,step);
    check(sqlite3_step(update.get()),db_,"settle step");
    require(sqlite3_changes(db_)==1,"PROGRAM_UNKNOWN");
    tx.commit();
}
}
