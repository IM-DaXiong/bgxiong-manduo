#pragma once
#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <nlohmann/json.hpp>

namespace manduo::program {
using Json = nlohmann::json;
struct Error : std::runtime_error {
    std::string detail;
    explicit Error(const std::string& code, std::string detail={})
        : std::runtime_error(code), detail(std::move(detail)) {}
};
inline void require(bool ok, const char* code) { if (!ok) throw Error(code); }
Json decode(std::string_view bytes);
bool boolean(const Json& value);
bool expression(const Json& node);

class Expressions {
public:
    struct Shape {
        Json::value_t kind=Json::value_t::discarded; // depends on a prior result
        std::optional<int64_t> number;
        void expect(Json::value_t expected) const;
        void sortable() const;
    };
    Shape validate(const Json& node, bool inCollection=false, unsigned depth=0);
    // Returns a borrowed, immutable object only when no evaluation is required.
    const Json* validateArguments(const Json& node);
    Json eval(const Json& node);
    void store(const std::string& id, Json value);
    Json finish(const Json& node);
    std::set<std::string> defined, dependencies;
private:
    struct StoredValue { Json data; size_t bytes; };
    std::map<std::string,StoredValue> values;
    void charge(size_t bytes);
    void account(const Json& value) {charge(value.dump().size());}
    Json evaluate(const Json& node, const Json* item);
    void tick(size_t items=0);
    size_t remainingItems=100000, remainingBytes=8388608;
    using Clock=std::chrono::steady_clock;
    Clock::duration remainingTime=std::chrono::seconds(2);
    Clock::time_point deadline;
    bool sawOperator=false;
};
}
