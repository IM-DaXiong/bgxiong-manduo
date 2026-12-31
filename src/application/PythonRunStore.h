#pragma once
#include "PythonSession.h"
#include "project/Sqlite.h"

namespace manduo::program::python {
std::string randomId();
class RunStore {
    project::DbPtr db;
    std::string scope;
    std::string pack(const Json&) const;
    Json unpack(const std::string&) const;
    void updateInTransaction(Json&,bool cancel);
    project::StmtPtr sql(const char*,const std::vector<std::string>&) const;
public:
    explicit RunStore(const Catalog&,bool create);
    Json find(const Json&) const;
    bool claim(Json&);
    void update(Json&,bool cancel=false);
    void cancel(const Json&);
    bool cancelled(const Json&) const;
    void begin(const Json&,const std::string&,const std::string&,const Json&,bool);
    void settle(const Json&,const std::string&,const Json&);
    void finishBatch(Json&,const std::string&,const Json&,bool writes);
    Json workflow(const Json&) const;
    Json list() const;
    static Json version(const Catalog&);
    Json priorManagement(const Json&) const;
    Json manage(const Json&,const Json&);
};
Json manageWorkflow(const Catalog&,const Json&,RunStore&);
Json page(const Json& run,const std::string& cursor={});
Json responseFor(const Json& run);
}
