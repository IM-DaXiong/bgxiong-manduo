#pragma once
#include "domain/Model.h"

namespace manduo::application {
void freshIds(Sequence& seq,const Id& key);
int64_t sequenceEnd(const Sequence& seq);
void appendChild(Sequence& parent,Sequence child,const NestedRef& ref);
Sequence extractSelection(Sequence& parent,const std::vector<Id>& selected,const Id& childId);
}
