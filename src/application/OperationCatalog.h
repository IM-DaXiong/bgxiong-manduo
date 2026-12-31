#pragma once
#include "ProgramExpr.h"
#include <functional>

namespace manduo::program {
enum class Effect { Read, Open, Preview, Commit };
struct Operation {
    std::string description;
    Json schema;
    Effect effect;
    std::function<Json(const Json&)> execute;
    const char* effectName() const;
    void check(const Json& args, bool isStatic) const;
};
class Journal;
struct Catalog {
    std::function<std::unique_ptr<Journal>(const Json&,bool)> admit;
    std::map<std::string, Operation> operations;
    std::string revision;
    std::function<bool(const Json&)> authorized;
    std::function<bool()> cancelled;
    Json describe(const Json& args, bool find=false) const;
    const Operation& resolve(const std::string& name) const;
    void seal(const std::string& scope);
};
const Json& schema();
bool matches(const Json& schema, const Json& value, bool allowExpr=false);
Json tools();
}
