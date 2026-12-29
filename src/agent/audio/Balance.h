#pragma once

#include "Film.h"
#include <QList>

namespace manduo::agent {

struct Stem {
    ListeningClip clip;
    double startSec, gainDb;
};

// Use timeline seconds, the placed duration in clip.seconds and the effective
// clip + track gain. The music bed is measured before dialogue ducking.
// ok refers to the current mix. Apply any proposed deltas, then measure again.
J balance(const QList<Stem>& voices, const Stem* source, const Stem& music, const J& rules);

}
