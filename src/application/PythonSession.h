#pragma once
#include "OperationCatalog.h"

namespace manduo::program::python {
inline constexpr auto apiRev="py31.1";
inline constexpr size_t frameSize=1024*1024, maxSource=128*1024, maxSteps=512, pageSize=65536;
const Json& scriptSchema();
void validate(const std::string& entry,const Json& request);
Json executeScript(Catalog&,const std::string&,const Json&);
Json capabilities();
Json runtime();
void prepareRuntime(const Catalog&,bool interactive);
using Handler=std::function<Json(const Json&)>;
Json reviewSheet(Catalog&,Json&,const std::string&,const Json&,const Handler&);
Json runIsolated(const Json& request,const Handler& handler,const std::function<bool()>& cancelled,
                 bool shortLived,const std::function<void()>& beforeSend);
void stopPythonWorkers();
Json failed(const Catalog&,const Json&,const std::string&,const std::string& phase="admit");
std::string requestDigest(const Json&);
std::string scopeOf(const Catalog&);
Json workflows(const Catalog&,const Json&);
Json confirm(const Catalog&,Json);
}
