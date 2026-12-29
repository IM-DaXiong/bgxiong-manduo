#pragma once
#include "Film.h"
#include <optional>

namespace manduo::agent {
// All source and timeline indices are zero based. Interval ends are exclusive.
J groundEvent(const EvidenceWindow& window,const J& wide,const J& close,const J& review,const J& rules);
J groundTransition(const EvidenceWindow& w,const std::string& channel,const J& proposal,const J& review,const J& rules);
std::optional<int> timedStart(const J& line,const ListeningClip& voice,int cursor,int frames,double fps);
bool coversEvent(const J& line,int begin,int end,int frames);
}
