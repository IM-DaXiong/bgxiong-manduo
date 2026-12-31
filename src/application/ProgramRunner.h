#pragma once
#include "OperationCatalog.h"

namespace manduo::program {
Json execute(Catalog& catalog,const std::string& entry,const Json& program);
}
