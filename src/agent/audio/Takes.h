#pragma once
#include "application/ToolCatalog.h"
#include <QStringList>
#include <functional>

namespace manduo::agent {
using J=nlohmann::json;

class Takes {
public:
    Takes(application::ToolCatalog& catalog,QString runId,QString output,
          std::function<bool()> cancelled,std::function<void(QString)> progress);
    J generate(QString kind,QString cue,J requests,int round=0);
    J review(J batch,J prior=nullptr);
    QStringList mix(J item,J placement,int revision);
    J apply(J reviewed,int chosen,J reasons,J placement,int revision);

    // Only the synchronous select call in apply() may carry this identity.
    static bool internalSelection(const J& args) {
        return selecting_ && *selecting_==args;
    }
private:
    inline static thread_local const J* selecting_=nullptr;
    application::ToolCatalog& catalog_;
    std::string run_;
    QString output_;
    std::function<bool()> cancelled_;
    std::function<void(QString)> progress_;
    void check() const;
    J call(const std::string& kind,const J& args);
    QString wave(const J& reply,const J& data,const QString& prefix);
    void save(const QString& file,const J& data) const;
    int serial_=0;
};
}
