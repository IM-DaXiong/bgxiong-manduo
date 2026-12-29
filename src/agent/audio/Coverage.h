#pragma once
#include "Film.h"

namespace manduo::agent {
// Only verified wording and [firstFrame,endFrame) ranges may enter a schedule.
// requiredCount is the maximum simultaneous result/reveal count under timing
// and capacity constraints. coveredCount is the count in each distinct-wording
// option. uncovered is relative to the union of all options.
J scheduleEvents(const J& events,int maxLines,int minGapFrames,double fps);
}
