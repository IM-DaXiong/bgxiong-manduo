#pragma once
#include "Film.h"

namespace manduo::agent {
J compareVoices(const QString& data,const ListeningClip& anchor,const QList<ListeningClip>& candidates,
                const J& rules,std::function<bool()> cancel);
}
