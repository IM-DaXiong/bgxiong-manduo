#pragma once
#include "ProgramExpr.h"
#include <functional>
#include <vector>

namespace manduo::program {
enum class Effect { Read, Open, Preview, Commit, Mixed, Host, Job };
Effect classify(const std::string&,bool);
const char* effectName(Effect);
// Public failure text. nextAction stays in {status, review, describe, installPython}.
Json explain(const std::string& code, const std::string& detail={});
std::string clipUtf8(std::string text, size_t limit);
struct Operation;
// Python target kinds accepted by this operation. Shared by describe and execution.
std::vector<std::string> targetKinds(const Operation& op);
struct ArgumentError : Error {
    explicit ArgumentError(std::string path) : Error("INVALID_ARGUMENTS"), pointer(std::move(path)) {}
    std::string pointer;
};
struct Operation {
    std::string name,description;
    Json schema;
    Effect effect;
    std::function<Json(const Json&)> execute;
    Effect effective(const Json& args) const;
    void check(const Json& args, bool isStatic) const;
};
class Journal;
struct Catalog {
    std::function<std::unique_ptr<Journal>(const Json&,bool)> admit;
    std::map<std::string, Operation> operations;
    std::string revision,rulesRevision,sealedScope,signatureTail;
    Json ruleSources=Json::array();
    Json rules=Json::array();
    bool shortLived=false;
    std::function<void()> prepareSession;
    std::function<std::string(const Operation&,const Json&)> requestId;
    std::shared_ptr<Json> media=std::make_shared<Json>(Json::array());
    std::function<bool(const Json&)> authorized;
    std::function<bool()> cancelled;
    std::function<Json()> projectBinding;
    std::function<Json()> projectRevision;
    std::function<bool()> pythonInterrupted;
    std::string principal;
    std::function<bool(const Json&)> pythonAuthorized;
    std::function<bool()> scopeCurrent;
    std::function<bool()> rulesCurrent;
    std::function<bool(const std::string&)> workspaceAvailable;
    Json describe(const Json& args, bool find=false) const;
    const Operation& resolve(const std::string& name) const;
    void seal(const std::string& scope);
};
const Json& schema();
bool matchesValue(const Json&,const Json&,bool,std::string*);
void validateProgramEnvelope(const std::string& entry,const Json& request);
bool matches(const Json& schema, const Json& value, bool allowExpr=false);
Json tools(bool python=false);
}
