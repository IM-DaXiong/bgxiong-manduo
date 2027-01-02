#pragma once
#include "application/MotionProjectClient.h"
#include <QString>
#include <nlohmann/json.hpp>

namespace manduo::workspace::reads {
using Json = nlohmann::json;

// Only send descriptions we own. Never copy the query, transcript, paths,
// arbitrary tool arguments, or the result into the presentation text.
inline const char* label(const std::string& name, const Json& args) {
    if (name=="manduo_open_project") return "打开工程";
    if (name=="manduo_project_status") return "读取工程状态";
    if (name=="manduo_import_status") return "读取导入进度";
    if (name=="manduo_list_assets") return "读取素材箱";
    if (name=="manduo_list_folder") return "扫描文件夹";
    if (name=="manduo_asset_detail") return "读取素材详情";
    if (name=="manduo_search") return "搜索素材";
    if (name=="manduo_search_events") return "搜索素材事件";
    if (name=="manduo_list_analysis") return "读取素材分析列表";
    if (name=="manduo_shot_analysis_read") return "读取镜头分析";
    if (name=="manduo_get_episode_context") return "读取剧集资料";
    if (name=="manduo_read_source_frames") return "读取素材画面";
    if (name=="manduo_read_source_audio") return "读取素材音频";
    if (name=="manduo_dump_sequence") return args.contains("range") ? "序列区间" : "读取时间线";
    if (name=="manduo_find_marked_clips")
        return args.value("view","")=="notes" ? "读取时间线便签" : "读取标记片段";
    if (name=="manduo_inspect_cut") return "检查剪辑点";
    if (name=="manduo_inspect_visual") return "检查画面设置";
    if (name=="manduo_review_program_frames") return "读取成片画面";
    if (name=="manduo_review_program_range") return "读取成片区间";
    if (name=="manduo_quality_check") return "检查成片质量";
    if (name=="manduo_verify_delivery") return "核对导出文件";
    if (name=="manduo_edit_history") return "读取修改记录";
    if (name=="manduo_plan_decisions") return "规划剪辑方案";
    if (name=="manduo_run_status") return "读取剪辑进度";
    if (name=="manduo_job_status") return "读取任务状态";
    if (name=="manduo_job_list") return "读取任务列表";
    if (name=="manduo_receipt_detail") return "读取任务回执";
    if (name=="manduo_package" && args.value("checkOnly",false)) return "检查打包素材";
    if (name=="manduo_timeline_exchange" && args.value("preview",false)) return "检查时间线导出";

    // Mixed read/write tools require an explicit read action. Discovery,
    // handshake and idle editor polling do not count as project reads.
    const auto action=args.value("action","");
    if (name=="manduo_sequence" && action=="list") return "读取序列列表";
    if (name=="manduo_music_budget" && (action=="status" || action=="reconcile")) return "读取配乐预算";
    if (name=="manduo_multicam") {
        if (action=="inspect") return "检查多机位";
        if (action=="align") return "核对多机位同步";
        if (action=="suggest") return "分析机位选择";
    }
    if (name=="manduo_motion_project") {
        if (action=="local.media") return "读取图卡素材";
        if (action=="local.references") return "读取图卡引用";
        if (MotionProjectClient::readOnlyAction(action)) return "读取动态图卡资料";
    }
    if (name=="manduo_music" || name=="manduo_speech") {
        const bool music=name=="manduo_music";
        if (action=="status") return music?"读取配乐进度":"读取配音进度";
        if (action=="candidates") return music?"读取候选配乐":"读取候选配音";
        if (action=="inspect") return music?"检查候选配乐":"检查候选配音";
        if (action=="review" || action=="audition") return music?"试听候选配乐":"试听候选配音";
        if (action=="mix") return music?"试听配乐混音":"试听配音混音";
        if (action=="preflight") return music?"检查配乐条件":"检查配音条件";
        if (!music && action=="quote") return "查询配音费用";
        if (!music && action=="planGet") return "读取配音方案";
    }
    return nullptr;
}

inline std::string frameRange(int64_t begin, int64_t end) {
    if (begin<0 || end<=begin) return {};
    return "第 "+std::to_string(begin)+" 帧起 · 共 "+std::to_string(end-begin)+" 帧";
}

inline std::string frames(const Json& item) {
    auto it=item.find("frames");
    if (it==item.end() || !it->is_array() || it->empty()) return {};
    if (it->size()==1 && it->front().is_number_integer()) return "第 "+it->front().dump()+" 帧";
    return "抽取 "+std::to_string(it->size())+" 帧";
}

// Asset IDs are lookup keys only. The receiving workspace resolves its own
// display name after matching the project and never prints an unknown ID.
inline void asset(Json& message, const Json& item) {
    auto it=item.find("assetVersionId");
    if (it!=item.end() && it->is_string() && it->get_ref<const std::string&>().size()<=512)
        message["assetVersionId"]=*it;
}

inline Json batchItem(const Json& item, size_t index, size_t total) {
    auto detail=std::to_string(index+1)+" / "+std::to_string(total);
    if (auto count=frames(item); !count.empty()) detail+=" · "+count;
    Json message={{"detail",detail},{"assetVersionId",""}};
    asset(message,item);
    return message;
}

inline std::string timeline(const Json& args) {
    auto it=args.find("trackIds");
    if (it==args.end() || !it->is_array() || it->empty())
        if (args.contains("range")) return "序列区间";
        return args.value("summaryOnly",false)?"序列摘要":"";
    std::string names;
    for (const auto& track:*it) {
        if (!track.is_string()) continue;
        const auto& id=track.get_ref<const std::string&>();
        if (id.size()<2 || id.size()>6 || (id[0]!='V' && id[0]!='A') ||
            id.find_first_not_of("0123456789",1)!=std::string::npos || names.size()>20)
            return std::to_string(it->size())+" 条指定轨道";
        if (!names.empty()) names+="、";
        names+=id;
    }
    return names;
}

inline Json describe(const std::string& name, const Json& args, const char* source) {
    const auto text=label(name,args);
    if (!text) return nullptr;
    Json message={{"action","read"},{"source",source},{"label",text}};
    if (name=="manduo_read_source_frames" && args.contains("items") &&
        args.at("items").is_array() && !args.at("items").empty()) {
        const auto& items=args.at("items");
        message.update(batchItem(items.front(),0,items.size()));
        return message;
    }
    if (name=="manduo_asset_detail" || name=="manduo_list_analysis" || name=="manduo_search_events" ||
        name=="manduo_read_source_frames" || name=="manduo_read_source_audio") asset(message,args);
    std::string detail;
    if (name=="manduo_read_source_frames" || name=="manduo_review_program_frames")
        detail=frames(args);
    else if (name=="manduo_review_program_range")
        detail=frameRange(args.value("beginFrame",int64_t{-1}),args.value("endFrame",int64_t{-1}));
    else if (name=="manduo_quality_check")
        detail=frameRange(args.value("rangeStart",int64_t{0}),args.value("rangeEnd",int64_t{0}));
    else if (name=="manduo_read_source_audio") {
        const auto start=args.value("startSec",0.0), duration=args.value("durationSec",5.0);
        if (start>=0 && duration>0)
            detail=QStringLiteral("%1 秒起 · 时长 %2 秒").arg(start).arg(duration).toStdString();
    } else if (name=="manduo_dump_sequence") detail=timeline(args);
    else if (name=="manduo_inspect_cut" && args.value("frame",int64_t{-1})>=0)
        detail="第 "+args.at("frame").dump()+" 帧";
    else if (name=="manduo_get_episode_context") {
        const auto section=args.value("section","");
        if (section=="list") detail="剧集列表";
        if (section=="summary") detail="摘要";
        if (section=="script") detail="剧本";
        if (section=="scenes") detail="场景";
        if (section=="characters") detail="角色";
        if (section=="slots") detail="分镜";
    } else if (name=="manduo_shot_analysis_read") {
        const auto view=args.value("view","summary");
        if (view=="summary") detail="摘要";
        if (view=="shots") detail="镜头列表";
        if (view=="candidates") detail="候选镜头";
        if (view=="events") detail="画面事件";
        if (view=="audio") detail="音频";
        if (view=="missing") detail="缺失项";
    }
    if (!detail.empty()) message["detail"]=detail;
    return message;
}
}
