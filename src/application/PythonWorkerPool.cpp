#include "PythonWorkerPool.h"
#include "PythonSession.h"
#if defined(MANDUO_CAPTIONS) && defined(_WIN32) && defined(MANDUO_RUNNER_SHA)
#include <QThread>
#include <chrono>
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
using Clock=std::chrono::steady_clock;
struct Pending {
    // Bound the whole spare lifetime, including slow process preparation.
    const Clock::time_point deadline=Clock::now()+30s;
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
        bool preparationExpired=false;
        try {
            auto ready=make([&]{
                preparationExpired=Clock::now()>=deadline;
                return stop.stop_requested() || preparationExpired;
            });
            std::unique_lock guard(mutex);
            changed.wait_until(guard,deadline,[&]{return consumer || stop.stop_requested();});
            expired=Clock::now()>=deadline;
            if(!expired && consumer && !stop.stop_requested()) {
                // Qt objects may only be pushed by the current owner. No signal
                // handlers, outstanding script reads or borrowed catalog live here.
                if(!ready->process.moveToThread(consumer))
                    throw Error("ISOLATION_UNAVAILABLE","stage=handoff exit=0 stderr=");
                result=std::move(ready);
            }
        } catch(...) {
            std::lock_guard guard(mutex);
            expired=preparationExpired;
            if(!expired) {
                failure=std::current_exception();
                if(!stop.stop_requested())std::clog<<"PY_SPARE_FAILED host=manduo\n";
            }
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
    if(next->expired || Clock::now()>=next->deadline)return {};
    next->consumer=QThread::currentThread();
    next->changed.notify_all();
    while(!next->complete) {
        if(next->changed.wait_for(lock,50ms)==std::cv_status::timeout && !next->complete)
            require(!cancelled(),"CANCELLED");
    }
    if(next->failure)std::rethrow_exception(next->failure);
    // No business frame has been sent. Expiry can only discard a blank worker.
    if(next->expired || Clock::now()>=next->deadline)return {};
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
