#pragma once
#include "ProgramExpr.h"
#include "project/Sqlite.h"

namespace manduo::program {
struct HostIndex {
    std::string path;
    project::DbPtr connection;
};
class Journal {
public:
    Journal(HostIndex& host,sqlite3* db,const std::string& instance,const Json& program);
    void settle();
    void executing(const std::string& step,const Json& args,const std::string& requestId);
    void complete(const std::string& step,const char* state,const Json& body);
private:
    sqlite3* db_;
    std::string scope_, id_, digest_, last_;
};
}
