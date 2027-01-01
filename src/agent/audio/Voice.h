#pragma once
#include "Film.h"

namespace manduo::agent {
// Only restrict objectively unusable recordings. A pass says nothing about
// matching the script, the narrator or the picture. Both takes still go to review.
J restrictNarration(const QList<ListeningClip>& candidates,J& allowed,J& schema);
J compareVoices(const QString& data,const ListeningClip& anchor,const QList<ListeningClip>& candidates,
                const J& rules,std::function<bool()> cancel);
}
