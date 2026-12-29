#pragma once
#include "application/CreatorAudio.h"
namespace manduo::application {
inline nlohmann::json musicSchema(){return audio::schema(true);}
inline nlohmann::json musicCreator(Session& s,const nlohmann::json& args,const std::atomic<bool>& cancel) {
    return audio::bridge(s,args,cancel,true);
}
}
