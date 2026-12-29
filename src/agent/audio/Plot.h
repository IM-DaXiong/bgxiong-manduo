#pragma once
#include "Film.h"
#include <string>

namespace manduo::agent {
J observedLines(const J& observation);
J reviewPlot(const QString& data,Film& film,const QString& source,const J& initialPlan,
             const J& planSchema,const J& plotRules,std::function<bool()> cancel,
             std::function<void(QString)> progress,std::function<void(std::string,const J&)> log);
}
