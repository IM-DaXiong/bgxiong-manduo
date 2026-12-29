#pragma once
#include "Film.h"

namespace manduo::agent {
// Only verified wording and [firstFrame,endFrame) ranges may enter a schedule.
// Every verified result, reveal and interaction has its own required event ID.
// Each option covers the same required IDs. A capacity shortfall is explicit in
// uncovered. Option.repeated lists later IDs reusing unavoidable wording.
J scheduleEvents(const J& events,int maxLines,int minGapFrames,double fps);
}
