// Offline transport fixture. Input/output records are provided by the test only.
// No real Creator process or model is started.
#include <fstream>
#include <chrono>
#include <thread>
#include <iostream>
#include <filesystem>
#include <nlohmann/json.hpp>
using J=nlohmann::json;

int main(int argc,char** argv) {
    if(argc!=8 || std::string(argv[1])!="--data-root" || std::string(argv[3])!="--json" ||
       std::string(argv[4])!="api" || std::string(argv[6])!="--file" || std::string(argv[7])!="-")return 2;
    const auto dir=std::filesystem::u8path(argv[2]);
    const std::string entry=argv[5];
    J request;
    std::cin>>request;
    J sc={{"programVersion",1},{"catalogRev","fixture"}};
    auto emit=[&](bool failed,const J& content=J::array()) {
        std::cout<<J{{"structuredContent",sc},{"isError",failed},{"content",content}}.dump();
        return failed?1:0;
    };
    if(entry=="find" && request.at("query")=="audio.candidate.review") {
        sc["operations"]=J::array({{{"operationId","audio.candidate.review"}}});
        return emit(false);
    }
    if(entry=="describe") {
        if(request.at("view")=="version")return emit(false);
        if(request.at("view")!="rules" || request.at("catalogRev")!="fixture")return 2;
        J answers;
        std::ifstream(dir/"answers.json")>>answers;
        sc.update(answers.at("rules"));
        return emit(false);
    }
    if((entry!="run" && entry!="read") || request.at("programVersion")!=1 ||
       request.at("catalogRev")!="fixture" || request.at("steps").size()!=1 ||
       request.at("return").at("$ref")!="s#" || request.at("callContext").at("mode")!="execute")return 2;
    const auto& step=request.at("steps").at(0);
    if(step.at("id")!="s")return 2;
    const std::string method=step.at("op");
    const auto& input=step.at("args").at("$literal");
    std::ofstream(dir/"programs.jsonl",std::ios::app)<<request.dump()<<"\n";
    std::ofstream(dir/"calls.jsonl",std::ios::app)<<J::array({method,input}).dump()<<"\n";
    const auto paused=dir/("pause-"+method);
    if(std::filesystem::exists(paused)) {
        std::ofstream(dir/("entered-"+method))<<"ready";
        for(int i=0;i<500 && std::filesystem::exists(paused);++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    J answers;
    std::ifstream(dir/"answers.json")>>answers;
    std::string key=method;
    if(input.contains("taskId"))key+=":"+input.at("taskId").get<std::string>();
    auto source=input.value("source",input);
    if(source.contains("sha256")) {
        key=method+":"+source.at("sha256").get<std::string>();
        if(input.contains("cursor"))key+=":"+input.at("cursor").get<std::string>();
    }
    if(method=="speech.model.describe" || method=="speech.preflight" ||
       method=="generation.quote" || method=="generation.submit") {
        const auto ref=J::json_pointer(method=="speech.model.describe"?"/selectionRef":"/input/selectionRef");
        if(input.contains(ref) && input.at(ref).is_string()) {
            const auto specific=method+":"+input.at(ref).get<std::string>();
            if(answers.contains(specific))key=specific;
        }
    }
    if(method=="music.model.describe" || method=="music.preflight") {
        const auto model=J::json_pointer("/selection/modelId");
        if(input.contains(model) && input.at(model).is_string()) {
            const auto specific=method+":"+input.at(model).get<std::string>();
            if(answers.contains(specific))key=specific;
        }
    }
    if((method=="music.model.describe" || method=="music.models.list" ||
        method=="speech.models.list" || method=="speech.model.describe") && input.contains("cursor"))
        key+=":"+input.at("cursor").get<std::string>();
    if(method=="music.preflight") {
        const auto model=J::json_pointer("/input/quality/plannerModel");
        if(input.contains(model) && input.at(model).is_string()) {
            const auto specific=key+":"+input.at(model).get<std::string>();
            if(answers.contains(specific))key=specific;
        }
    }
    if(!answers.contains(key)) {std::cout<<R"({"ok":false,"code":"fixture_key_unknown"})";return 1;}
    const auto& reply=answers.at(key);
    const auto& native=reply.contains("structuredContent")?reply.at("structuredContent"):reply;
    const bool failed=!native.value("ok",true);
    sc["programId"]=request.at("programId");
    sc["state"]=failed?"failed":"succeeded";
    sc["steps"]=J::array({{{"op",method},{"id","s"},{"state",sc["state"]}}});
    if(failed) {
        if(!native.contains("error")) {
            sc["state"]="unknown";
            sc["steps"][0]["state"]="unknown";
        } else {
            sc["error"]=native.at("error");
            for(auto key:{"data","jobId","taskId","receipt"})if(native.contains(key))sc[key]=native.at(key);
        }
    } else sc["output"]=native.at("data");
    return emit(failed,reply.value("content",J::array()));
}
