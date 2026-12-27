// A host-owned launch has one empty window and one private stdin pipe. No
// project or workspace is published until that window owns the opened project.
#include <QFutureWatcher>
#include <QtConcurrentRun>
#include <QDeadlineTimer>
#include <QPointer>
#ifndef Q_OS_WIN
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace {
void afterFirstFrame(QQuickWindow& window, std::function<void()> begin) {
    // A minimized window may not swap a frame. Do not block the host there.
    auto* once=new QTimer(&window);
    once->setSingleShot(true);
    QObject::connect(once,&QTimer::timeout,once,[once,begin=std::move(begin)] {
        once->deleteLater();
        begin();
    });
    QObject::connect(&window,&QQuickWindow::frameSwapped,once,[once] {
        if (once->isActive()) once->start(0);
    },Qt::ConnectionType(Qt::SingleShotConnection | Qt::QueuedConnection));
    once->start(1000);
}

class TrailerInputGuard final : public QObject {
    QPointer<QQuickItem> controls_;
public:
    explicit TrailerInputGuard(QQuickWindow& window) : QObject(&window),
        controls_(window.findChild<QQuickItem*>("windowControls")) {
        qApp->installEventFilter(this);
    }
    bool eventFilter(QObject*,QEvent* event) override {
        // Keep minimize, maximize, close and native window notifications.
        // Application shortcuts can fire even in a disabled QML subtree.
        if (event->type()==QEvent::Shortcut || event->type()==QEvent::ShortcutOverride ||
            event->type()==QEvent::Drop || event->type()==QEvent::DragEnter ||
            event->type()==QEvent::DragMove || event->type()==QEvent::FileOpen) return true;
        if (auto* pointer=dynamic_cast<QPointerEvent*>(event)) {
            if (!controls_ || !pointer->pointCount()) return true;
            const auto pos=controls_->mapFromScene(pointer->point(0).scenePosition());
            return !controls_->contains(pos);
        }
        return event->type()==QEvent::KeyPress || event->type()==QEvent::KeyRelease;
    }
};

QString readTrailerProject(const std::shared_ptr<std::atomic_bool>& cancelled) {
    const int testTimeout=qEnvironmentVariableIntValue("MANDUO_TEST_TRAILER_TIMEOUT_MS");
    QDeadlineTimer limit(!qEnvironmentVariableIsEmpty("MANDUO_TEST_ROOT") && testTimeout>0
                        ? testTimeout : 1200*1000);
    QByteArray line;
    char data[4096];
#ifdef Q_OS_WIN
    const auto pipe=GetStdHandle(STD_INPUT_HANDLE);
    if (!pipe || pipe==INVALID_HANDLE_VALUE || GetFileType(pipe)!=FILE_TYPE_PIPE) return {};
#endif
    while (!*cancelled && !limit.hasExpired()) {
#ifdef Q_OS_WIN
        DWORD available=0, n=0;
        if (!PeekNamedPipe(pipe,nullptr,0,nullptr,&available,nullptr)) return {};
        if (!available) { QThread::msleep(40); continue; }
        if (!ReadFile(pipe,data,std::min<DWORD>(available,sizeof(data)),&n,nullptr) || !n) return {};
#else
        pollfd input{STDIN_FILENO,POLLIN,0};
        const auto ready=::poll(&input,1,40);
        if (ready<0 && errno!=EINTR) return {};
        if (ready<=0) continue;
        const auto n=::read(STDIN_FILENO,data,sizeof(data));
        if (n<=0) return {};
#endif
        line.append(data,qsizetype(n));
        if (line.size()>128*1024) return {};
        const auto end=line.indexOf('\n');
        if (end<0) continue;
        if (end+1!=line.size() || !line.isValidUtf8()) return {};
        const auto payload=QJsonDocument::fromJson(line).object();
        const auto path=payload.value("projectPath").toString();
        if (payload.size()!=1 || path.isEmpty() || path.contains(QChar::Null) ||
            !QFileInfo(path).isAbsolute() || !QFileInfo(QDir(path).filePath("project.manduo")).isFile()) return {};
        return path;
    }
    return {};
}

bool replyTrailer(bool ok) {
    const QByteArray reply=ok ? "{\"ok\":true}\n" : "{\"ok\":false}\n";
#ifdef Q_OS_WIN
    const auto pipe=GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD n=0;
    return pipe && pipe!=INVALID_HANDLE_VALUE && GetFileType(pipe)==FILE_TYPE_PIPE &&
           WriteFile(pipe,reply.constData(),DWORD(reply.size()),&n,nullptr) && n==DWORD(reply.size());
#else
    return ::write(STDOUT_FILENO,reply.constData(),reply.size())==reply.size();
#endif
}

void beginTrailerPreparation(QQuickWindow& window, Backend& backend) {
    auto* guard=new TrailerInputGuard(window);
    auto cancelled=std::make_shared<std::atomic_bool>(false);
    QObject::connect(qApp,&QCoreApplication::aboutToQuit,&window,[cancelled]{ *cancelled=true; });
    emit backend.importFlowStarted(QObject::tr("正在准备粗剪"));
    afterFirstFrame(window,[&window,&backend,cancelled,guard] {
        auto* job=new QFutureWatcher<QString>(&window);
        QObject::connect(job,&QFutureWatcher<QString>::finished,&window,[job,&window,&backend,guard,cancelled] {
            job->deleteLater();
            if (*cancelled || !backend.preparingTrailer()) return;
            const auto path=job->result();
            const bool empty=backend.projectPath().isEmpty() && !backend.importing() && !backend.canvasBusy();
            const bool opened=empty && !path.isEmpty() && backend.openProject(path);
            const bool sent=replyTrailer(opened);
            qApp->removeEventFilter(guard);
            guard->deleteLater();
            if (opened && sent) {
                backend.finishTrailerPreparation();
            } else if (empty) {
                // Only this isolated launch may close itself. It has never
                // accepted a user edit, even if the host lost the reply pipe.
                window.hide();
                QCoreApplication::exit(2);
            } else {
                backend.finishTrailerPreparation();
            }
        });
        job->setFuture(QtConcurrent::run([cancelled]{return readTrailerProject(cancelled);}));
    });
}
} // namespace
