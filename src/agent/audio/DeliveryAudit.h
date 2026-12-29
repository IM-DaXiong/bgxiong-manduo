#pragma once
#include "Balance.h"

namespace manduo::agent {
// Compare the decoded export with the original event frames and the selected
// speech stems. The mix is the actual output of Film::listen({draft}).
J auditDelivery(Film& film,const QString& source,const QString& draft,const J& lines,
                const QList<Stem>& speech,const ListeningClip& sound);
}
