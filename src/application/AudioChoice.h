#pragma once
#include "application/CreatorAudio.h"
namespace manduo::application::audio {
J mix(Scope&,const J& args,const std::filesystem::path& src,Sequence seq,int64_t frames,const std::atomic<bool>&);
J choice(Scope&,const J& args,const J& ref,const std::atomic<bool>&);
}
