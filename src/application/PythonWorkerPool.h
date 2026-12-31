#pragma once
#if defined(MANDUO_CAPTIONS) && defined(_WIN32) && defined(MANDUO_RUNNER_SHA)
#include <QProcess>
#include <functional>
#include <memory>

namespace manduo::program::python {
// One ready process may wait for the next task. It never carries program or
// session state and can be transferred from its preparing thread only once.
struct PythonWorker {
    std::shared_ptr<void> pinnedRunner;
    QProcess process;
    ~PythonWorker();
};
using WorkerPtr=std::unique_ptr<PythonWorker>;
using PrepareWorker=std::function<WorkerPtr(const std::function<bool()>&)>;
WorkerPtr takeWorker(const QString& runtime,const std::function<bool()>& cancelled);
void prepareSpare(const QString& runtime,PrepareWorker prepare);
}
#endif
