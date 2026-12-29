#pragma once
#include <QByteArray>
#include <QList>
#include <QString>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>

namespace manduo::agent {

// One private, offline multimodal process per job. Call on the job's thread.
class LocalDirector {
public:
    explicit LocalDirector(const QString& dataRoot, std::function<bool()> cancelled);
    ~LocalDirector();
    nlohmann::json complete(const QString& prompt, const nlohmann::json& schema,
                            const QList<QByteArray>& images, const QList<QByteArray>& wav,
                            int maxTokens);
    QString modelName() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
