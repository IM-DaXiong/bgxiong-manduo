#pragma once
#include "Film.h"
#include <optional>

namespace manduo::agent {
// All source and timeline indices are zero based. Interval ends are exclusive.
J groundEvent(const EvidenceWindow& window,const J& local,const J& witness,const J& review);
std::optional<int> timedStart(const J& line,const ListeningClip& voice,int cursor,int frames,double fps);
bool coversEvent(const J& line,int begin,int end,int frames);
}
