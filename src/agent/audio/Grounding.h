#pragma once
#include "Film.h"
#include <optional>

namespace manduo::agent {
// All source and timeline indices are zero based. Interval ends are exclusive.
J groundEvent(const EvidenceWindow& window,const J& wide,const J& close,const J& review,const J& rules);
bool participantSeen(const J& observations,const EvidenceWindow& w,const J& rules);
J groundExchange(const EvidenceWindow& w,const J& observations,const J& contact,const J& sequence,
                 const J& support,const J& scene,const J& rules);
J resultEvidence(const J& target,const J& boundary,const J& proposal);
J groundTransition(const EvidenceWindow& w,const std::string& channel,const J& proposal,const J& review,const J& rules);
std::optional<int> timedStart(const J& line,const ListeningClip& voice,int cursor,int frames,double fps);
bool coversEvent(const J& line,int begin,int end,int frames);
}
