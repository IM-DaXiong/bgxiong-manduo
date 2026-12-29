#pragma once
#include "application/CreatorAudio.h"
namespace manduo::application {
inline nlohmann::json speechSchema(){return audio::schema(false);}
inline nlohmann::json speechAttach(Session& s,const nlohmann::json& args,const std::atomic<bool>& cancel) {
    return audio::bridge(s,args,cancel,false);
}
}
