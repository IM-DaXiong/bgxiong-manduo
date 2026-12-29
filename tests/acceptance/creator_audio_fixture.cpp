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
    if(argc!=8 || std::string(argv[1])!="--data-root" || std::string(argv[4])!="call")return 2;
    const auto dir=std::filesystem::u8path(argv[2]);
    const std::string method=argv[5];
    J input;
    std::cin>>input;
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
    std::cout<<reply.dump();
    // The Creator CLI preserves a typed refusal on stdout even on nonzero exit.
    if(reply.contains("structuredContent") && !reply.at("structuredContent").value("ok",true))return 1;
}
