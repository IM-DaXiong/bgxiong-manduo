// Supplemental replay only. Read real saved media, requested order and engine
// receipts. No mock Creator endpoint, project edit, model request or render.
#include "application/MotionAutoPlan.h"
#include <fstream>
#include <iostream>

using namespace manduo::motion;

static Json readFile(const char* path) {
    std::ifstream in(path);
    return Json::parse(in);
}

int main(int argc,char** argv) {
    if (argc!=5) return 1;
    const auto items=readFile(argv[1]);
    const auto sequence=readFile(argv[2]);
    const auto receipt=readFile(argv[3]);
    const auto& plan=receipt.at("planning").at("plan");
    const auto& scenes=receipt.at("data").at("scenes");
    // Confirm this is a readable producer receipt before testing the guards.
    checkScenes(checkedCards(plan,Json::object(),items,Json::object()),scenes);
    if (std::string(argv[4])=="default-overlap") {
        const Json visual={{"visionEnabled",true}};
        Json ordered=visual;
        ordered["templateSequence"]=sequence;
        checkScenes(checkedCards(plan,ordered,items,Json::object()),scenes);
        std::cout<<"explicit order accepted\n";
        try {
            checkedCards(plan,visual,items,Json::object());
        } catch (const std::runtime_error& e) {
            std::cout<<e.what()<<'\n';
            return std::string(e.what())=="motion_duplicate_shot" ? 0 : 2;
        }
        return 2;
    }
    const bool accepted=std::string(argv[4])=="accepted";
    if (!accepted && std::string(argv[4])!="rejected") return 1;
    auto run=[&](const Json& options,const std::string& reason) {
        try {
            checkScenes(checkedCards(plan,options,items,Json::object()),scenes);
            std::cout<<"accepted\n";
            return accepted;
        } catch (const std::runtime_error& e) {
            std::cout<<e.what()<<'\n';
            return !accepted && reason==e.what();
        }
    };
    const bool order=run({{"templateSequence",sequence}},"motion_template_sequence_changed");
    const bool shots=run({{"visionEnabled",true}},"motion_visual_evidence_missing");
    return order && shots ? 0 : 2;
}
