#include "ProgramExpr.h"
#include <algorithm>
#include <charconv>
#include <unordered_set>

namespace manduo::program {
// nlohmann converts overflowing integer tokens to double. Reject before a
// rounded frame position or request identity can enter an expression.
static void checkNumbers(std::string_view bytes) {
    for(size_t i=0;i<bytes.size();++i) {
        if(bytes[i]=='"') {
            while(++i<bytes.size() && bytes[i]!='"') if(bytes[i]=='\\') ++i;
        } else if(bytes[i]=='-' || (bytes[i]>='0' && bytes[i]<='9')) {
            const auto begin=i;
            bool integerToken=true;
            while(i+1<bytes.size()) {
                const auto c=bytes[i+1];
                if(c=='.' || c=='e' || c=='E' || c=='+' || c=='-') integerToken=false;
                else if(c<'0' || c>'9') break;
                ++i;
            }
            if(integerToken && i-begin>=18) {
                const auto* p=bytes.data()+begin;
                const auto* end=bytes.data()+i+1;
                uint64_t positive;
                int64_t negative;
                auto parsed=*p=='-' ? std::from_chars(p,end,negative) : std::from_chars(p,end,positive);
                require(parsed.ec==std::errc{} && parsed.ptr==end,"EXPR_INTEGER");
            }
        }
    }
}

Json decode(std::string_view bytes) {
    using Event=Json::parse_event_t;
    std::vector<std::unordered_set<std::string>> keys;
    try {
        checkNumbers(bytes);
        return Json::parse(bytes,[&](int depth, Event e, Json& v) {
            require(depth<=67,"EXPR_BUDGET"); // JSON-RPC envelope plus program
            if(e==Event::object_start) keys.emplace_back();
            if(e==Event::key) require(keys.back().insert(v.get<std::string>()).second,"DUPLICATE_KEY");
            if(e==Event::object_end) keys.pop_back();
            return true;
        });
    } catch(const std::exception&) { return Json(Json::value_t::discarded); }
}

bool boolean(const Json& v) {
    require(v.is_boolean(),"EXPR_TYPE");
    return v.get<bool>();
}
bool expression(const Json& node) {
    if(node.is_object()) for(auto it=node.begin();it!=node.end();++it)
        if(it.key().starts_with("$")) return true;
    return false;
}

static Json::json_pointer pointer(const std::string& value) {
    try { return Json::json_pointer(value); }
    catch(const Json::exception&) { throw Error("EXPR_POINTER"); }
}
static const Json& lookup(const Json& value,const std::string& path) {
    try { return value.at(pointer(path)); }
    catch(const Json::exception&) { throw Error("EXPR_POINTER"); }
}
using Kind=Json::value_t;
static int64_t integer(const Json& v) {
    constexpr int64_t limit=9007199254740991LL;
    require(v.is_number(),"EXPR_TYPE");
    require(v.is_number_integer(),"EXPR_INTEGER");
    if(v.is_number_unsigned()) require(v.get<uint64_t>()<=static_cast<uint64_t>(limit),"EXPR_INTEGER");
    const auto number=v.get<int64_t>();
    require(number>=-limit && number<=limit,"EXPR_INTEGER");
    return number;
}
static Expressions::Shape shapeOf(const Json& v) {
    if(!v.is_number()) return {v.type()};
    if(v.is_number_integer()) {
        constexpr int64_t limit=9007199254740991LL;
        if(v.is_number_unsigned() && v.get<uint64_t>()>limit) return {Kind::number_float};
        auto n=v.get<int64_t>();
        if(n>=-limit && n<=limit) return {Kind::number_integer,n};
    }
    return {Kind::number_float};
}
void Expressions::Shape::expect(Kind expected) const {
    if(expected==Kind::number_integer && kind==Kind::number_float) throw Error("EXPR_INTEGER");
    require(kind==Kind::discarded || kind==expected,"EXPR_TYPE");
}
void Expressions::Shape::sortable() const {
    if(kind!=Kind::string) expect(Kind::number_integer);
}
const Json* Expressions::validateArguments(const Json& node) {
    sawOperator=false;
    validate(node).expect(Kind::object);
    if(node.contains("$literal")) return &node.at("$literal");
    // A nested $literal, even without dependencies, must still be unwrapped.
    return sawOperator ? nullptr : &node;
}
Expressions::Shape Expressions::validate(const Json& n, bool inCollection, unsigned depth) {
    require(depth<=64,"EXPR_BUDGET");
    if(depth==0) require(n.dump().size()<=8388608,"EXPR_BUDGET");
    if(!n.is_structured()) return shapeOf(n);
    if(!expression(n)) {
        for(const auto& child:n) validate(child,inCollection,depth+1);
        return shapeOf(n);
    }
    sawOperator=true;
    require(n.size()==1,"EXPR_INVALID");
    const auto& key=n.begin().key();
    const auto& val=n.begin().value();
    if(key=="$literal") return shapeOf(val);
    if(key=="$ref") {
        require(val.is_string(),"EXPR_REFERENCE");
        const auto ref=val.get<std::string>();
        const auto sep=ref.find('#');
        auto id=ref.substr(0,sep);
        require(sep!=std::string::npos && defined.contains(id),"EXPR_REFERENCE");
        dependencies.insert(id);
        pointer(ref.substr(sep+1));
        return {};
    }
    if(key=="$item") {
        require(inCollection,"EXPR_ITEM");
        require(val.is_string(),"EXPR_POINTER");
        pointer(val.get<std::string>());
        return {};
    }
    if(key=="$assert") {
        validate(val,inCollection,depth+1).expect(Kind::boolean);
        return {Kind::boolean};
    }
    if(key=="$and") {
        require(val.is_array() && !val.empty(),"EXPR_INVALID");
        for(const auto& item:val) validate(item,inCollection,depth+2).expect(Kind::boolean);
        return {Kind::boolean};
    }
    const bool collection=key=="$map" || key=="$sortBy" || key=="$filter";
    require(collection || key=="$eq" || key=="$lt" || key=="$add" || key=="$sub","EXPR_INVALID");
    require(val.is_array() && val.size()==2,"EXPR_INVALID");
    auto a=validate(val[0],inCollection,depth+2);
    auto b=validate(val[1],inCollection || collection,depth+2);
    if(collection) {
        a.expect(Kind::array);
        if(key=="$filter") b.expect(Kind::boolean);
        if(key=="$sortBy") b.sortable();
        return {Kind::array};
    }
    if(key=="$add" || key=="$sub") {
        a.expect(Kind::number_integer);
        b.expect(Kind::number_integer);
        if(a.number && b.number)
            return {Kind::number_integer, integer(key=="$add"? *a.number+*b.number : *a.number-*b.number)};
        return {Kind::number_integer};
    }
    if(key=="$lt") { a.sortable(); b.sortable(); }
    require(a.kind!=Kind::number_float && b.kind!=Kind::number_float,"EXPR_INTEGER");
    if(a.kind!=Kind::discarded) b.expect(a.kind);
    return {Kind::boolean};
}
static void sameType(const Json& a,const Json& b) {
    if(a.is_number()) integer(a);
    if(b.is_number()) integer(b);
    require(a.type()==b.type() || (a.is_number()&&b.is_number()),"EXPR_TYPE");
}
void Expressions::tick(size_t items) {
    require(items<=remainingItems && Clock::now()<=deadline,"EXPR_BUDGET");
    remainingItems-=items;
}
void Expressions::charge(size_t size) {
    require(size<=remainingBytes,"EXPR_BUDGET");
    remainingBytes-=size;
}
void Expressions::store(const std::string& id, Json value) {
    const auto bytes=value.dump().size();
    charge(bytes);
    values.emplace(id,StoredValue{std::move(value),bytes});
}
Json Expressions::finish(const Json& node) {
    // Native data is immutable. Returning one entire step is the last use of
    // its value, so reuse its measured size without copying the whole timeline.
    if(node.is_object() && node.size()==1 && node.contains("$ref")) {
        const auto& ref=node.at("$ref").get_ref<const std::string&>();
        if(!ref.empty() && ref.find('#')==ref.size()-1) {
            const auto started=Clock::now();
            deadline=started+remainingTime;
            auto found=values.find(ref.substr(0,ref.size()-1));
            require(found!=values.end(),"EXPR_REFERENCE");
            charge(found->second.bytes); // reference
            tick();
            charge(found->second.bytes); // final output
            return std::move(found->second.data);
        }
    }
    auto result=eval(node);
    account(result);
    return result;
}
// Count expression time only. Native calls have their own timeouts.
Json Expressions::eval(const Json& node) {
    const auto started=Clock::now();
    deadline=started+remainingTime;
    auto value=evaluate(node,nullptr);
    tick();
    remainingTime-=Clock::now()-started;
    return value;
}
Json Expressions::evaluate(const Json& n, const Json* item) {
    tick();
    if(!n.is_structured()) return n;
    if(!expression(n)) {
        Json out(n.type());
        for(auto it=n.begin();it!=n.end();++it) {
            if(n.is_array()) out.push_back(evaluate(*it,item));
            else out[it.key()]=evaluate(*it,item);
        }
        return out;
    }
    const auto& key=n.begin().key();
    const auto& val=n.begin().value();
    if(key=="$literal") return val;
    if(key=="$ref") {
        const auto ref=val.get<std::string>();
        const auto sep=ref.find('#');
        const auto found=values.find(ref.substr(0,sep));
        require(found!=values.end(),"EXPR_REFERENCE");
        if(sep+1==ref.size()) {
            charge(found->second.bytes);
            return found->second.data;
        }
        const auto& result=lookup(found->second.data,ref.substr(sep+1));
        account(result);
        return result;
    }
    if(key=="$item") {
        require(item!=nullptr,"EXPR_ITEM");
        const auto& result=lookup(*item,val.get<std::string>());
        account(result);
        return result;
    }
    if(key=="$assert") {
        require(boolean(evaluate(val,item)),"EXPR_ASSERT");
        return true;
    }
    if(key=="$and") {
        bool all=true;
        for(const auto& child:val) all&=boolean(evaluate(child,item));
        return all;
    }
    auto a=evaluate(val[0],item);
    if(key=="$map" || key=="$filter" || key=="$sortBy") {
        require(a.is_array(),"EXPR_TYPE");
        tick(a.size());
        Json result=Json::array();
        std::vector<std::pair<Json,size_t>> order;
        size_t sortBytes=0;
        for(size_t i=0;i<a.size();++i) {
            auto value=evaluate(val[1],&a[i]);
            if(key=="$map") {
                account(value);
                result.push_back(std::move(value));
            } else if(key=="$filter") {
                if(boolean(value)) result.push_back(std::move(a[i]));
            } else {
                if(!value.is_string()) integer(value);
                sortBytes+=value.dump().size();
                require(sortBytes<=8388608,"EXPR_BUDGET");
                if(!order.empty()) sameType(order[0].first,value);
                order.emplace_back(std::move(value),i);
            }
        }
        std::stable_sort(order.begin(),order.end(),[&](auto& l,auto& r){ tick(); return l.first<r.first; });
        for(const auto& pair:order) result.push_back(std::move(a[pair.second]));
        return result;
    }
    auto b=evaluate(val[1],item);
    sameType(a,b);
    if(key=="$eq") return a==b;
    if(key=="$lt") {
        require(a.is_string() || a.is_number(),"EXPR_TYPE");
        return a<b;
    }
    const auto x=integer(a), y=integer(b);
    return integer(key=="$add" ? x+y : x-y);
}
}
