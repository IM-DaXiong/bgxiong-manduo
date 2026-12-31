#include "PythonWorkerPool.h"
#include "PythonSession.h"
#if defined(MANDUO_CAPTIONS) && defined(_WIN32) && defined(MANDUO_RUNNER_SHA)
#include <QThread>
#include <condition_variable>
#include <thread>
#include <mutex>
#include <iostream>

namespace manduo::program::python {
PythonWorker::~PythonWorker() {
    if(process.state()!=QProcess::NotRunning) {
        process.closeWriteChannel();
        if(!process.waitForFinished(200)) {
            process.kill();
            process.waitForFinished(2000);
        }
    }
}
namespace {
using namespace std::chrono_literals;
struct Pending {
    QString runtime;
    std::mutex mutex;
    std::condition_variable changed;
    bool complete=false,expired=false;
    std::exception_ptr failure;
    QThread* consumer=nullptr;
    WorkerPtr result;
    std::jthread owner;

    Pending(QString runtime, PrepareWorker prepare)
        :runtime(std::move(runtime)),owner([this,make=std::move(prepare)](std::stop_token stop) {
        try {
            auto ready=make([&]{return stop.stop_requested();});
            std::unique_lock guard(mutex);
            if(!changed.wait_for(guard,30s,[&]{return consumer || stop.stop_requested();}))expired=true;
            if(consumer && !stop.stop_requested()) {
                // Qt objects may only be pushed by the current owner. No signal
                // handlers, outstanding script reads or borrowed catalog live here.
                require(ready->process.moveToThread(consumer),"ISOLATION_UNAVAILABLE");
                result=std::move(ready);
            }
        } catch(...) {
            std::lock_guard guard(mutex);
            failure=std::current_exception();
            if(!stop.stop_requested())std::clog<<"PY_SPARE_FAILED host=manduo\n";
        }
        std::lock_guard guard(mutex);
        complete=true;
        changed.notify_all();
    }) {}
    ~Pending() {
        {std::lock_guard guard(mutex);owner.request_stop();}
        changed.notify_all();
        owner.join();
    }
};
std::mutex slotMutex;
std::unique_ptr<Pending> slot;
}
void stopPythonWorkers() {
    std::lock_guard lock(slotMutex);
    slot.reset();
}
WorkerPtr takeWorker(const QString& runtime,const std::function<bool()>& cancelled) {
    std::unique_ptr<Pending> next;
    {std::lock_guard lock(slotMutex);next=std::move(slot);}
    if(!next || next->runtime!=runtime)return {};
    std::unique_lock lock(next->mutex);
    if(next->expired)return {};
    next->consumer=QThread::currentThread();
    next->changed.notify_all();
    while(!next->complete) {
        if(next->changed.wait_for(lock,50ms)==std::cv_status::timeout && !next->complete)
            require(!cancelled(),"CANCELLED");
    }
    if(next->failure)std::rethrow_exception(next->failure);
    return std::move(next->result);
}
void prepareSpare(const QString& runtime,PrepareWorker prepare) {
    std::lock_guard lock(slotMutex);
    if(!slot) {
        try {slot=std::make_unique<Pending>(runtime,std::move(prepare));}
        catch(...) {std::clog<<"PY_SPARE_FAILED host=manduo\n";}
    }
}
}
#else
namespace manduo::program::python {void stopPythonWorkers() {}}
#endif
