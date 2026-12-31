#pragma once
#include "ProgramExpr.h"
#include "project/Sqlite.h"

namespace manduo::program {
class Journal {
public:
    Journal(sqlite3* db,const std::string& instance,const Json& program);
    void settle();
    void executing(const std::string& step,const Json& args,const Json& identity);
    void complete(const std::string& step,const char* state,const Json& body);
private:
    project::DbPtr host_;
    sqlite3* db_;
    std::string scope_, id_, digest_, last_;
};
}
