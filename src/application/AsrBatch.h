#pragma once
#include <string>
#include <vector>

namespace manduo::application {

// The stream number is its ordinal among audio streams, not an AVStream index.
inline std::vector<std::string> asrRoute(int stream,const std::string& channel) {
    if (stream<0 || (channel!="left" && channel!="right" && channel!="stereo")) return {};
    std::vector<std::string> args{"-map","0:a:"+std::to_string(stream)};
    if (channel!="stereo") args.insert(args.end(),{"-af",channel=="left"?"pan=mono|c0=c0":"pan=mono|c0=c1"});
    return args;
}

// Transport-independent identity shared by the Qt and stdio clients.
struct AsrBatch {
    std::string batchId, modelId, modelName, selection, timing;

    bool validFor(const std::string& requested) const {
        return !batchId.empty() && !modelId.empty() && !modelName.empty() &&
            selection == (requested.empty() ? "default" : "explicit") &&
            (timing == "unitTimed" || timing == "segmentTimed");
    }
    bool operator==(const AsrBatch&) const = default;
};

} // namespace manduo::application
