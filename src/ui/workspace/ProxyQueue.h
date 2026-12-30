#pragma once
#include <QObject>
#include <QThreadPool>
#include <QVariantList>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>
#include "domain/Model.h"

// One queue per open project. Files and names are always resolved through
// the live store. A queue receipt never supplies input or output paths.
class ProxyQueue : public QObject {
public:
    struct Request {
        QString id,label,hash,file;
        int audio{},width{},height{};
        QString channel{"stereo"};
        manduo::Rational projectRate{24,1};
        bool light=false;
        QString key() const;
        QString route() const;
    };
    struct Result {
        QString error,target;
        manduo::Rational rate{24,1};
        int count{};
    };
    using Resolve=std::function<Request(const QString&)>;
    using Finish=std::function<void(const Request&,const Result&)>;
    void open(const QString& project,Resolve resolve,Finish finish,std::function<void()> changed);
    void close();
    ~ProxyQueue() override {close();}
    void enqueue(const Request& source,const QString& mode);
    bool action(const QString& key,const QString& action);
    QString state(const QString& key) const;
    int progress(const QString& key) const {
        const auto job=lookup(key);
        return job ? job->progress.load() : 0;
    }
    QVariantList items() const;
    static QString cache(const QString& root,const Request& request,manduo::Rational rate,int width,int height);
private:
    struct Job {
        Request request;
        QString mode,status,error,target;
        manduo::Rational cachedRate{0,1};
        std::atomic<int> control{0},progress{0};
        std::atomic<bool> started{false};
    };
    using Ptr=std::shared_ptr<Job>;
    QList<Ptr> jobs_;
    QString project_;
    Resolve resolve_;
    Finish finish_;
    std::function<void()> changed_;
    QThreadPool pool_;
    QTimer timer_;
    Ptr lookup(const QString& key) const;
    void save();
    void schedule(const Ptr& job);
    static Result render(const QString& root,const Ptr& job,QThreadPool* pool);
};
