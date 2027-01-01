#pragma once
#include <QByteArray>
#include <QList>
#include <QString>
#include <QStringList>
#include <functional>
#include <memory>
#include <nlohmann/json.hpp>

namespace manduo::agent {

// Each role owns a private, offline process. Call on the job's thread.
class LocalDirector {
public:
    enum class Role { Sound, Vision };
    explicit LocalDirector(const QString& dataRoot, std::function<bool()> cancelled, Role role=Role::Sound);
    ~LocalDirector();
    // Only the explanatory copy may reference equal A/B rubrics. Both
    // the sampler and the response validator keep the complete schema.
    static nlohmann::json promptSchema(const nlohmann::json& schema);
    using Observer = std::function<void(const nlohmann::json&)>;
    nlohmann::json complete(const QString& prompt, const nlohmann::json& schema,
                            const QList<QByteArray>& images, const QList<QByteArray>& wav,
                            int maxTokens, const QStringList& imageLabels, const Observer& observe);
    QString modelName() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
}
