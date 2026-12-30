#pragma once

#ifdef MANDUO_CAPTIONS
#include <QByteArray>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QString>
#include <memory>

namespace manduo::agent {

// Single canonical offscreen QGuiApplication owner for manduo-mcp (both stdio & HTTP).
// Ensures Qt Quick / QPainter / caption rasterization always has a real QGuiApplication
// instead of falling back to QCoreApplication or leaking a lazy static raw pointer.
inline void configureOffscreenPlatformIfUnset() {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", QByteArrayLiteral("offscreen"));
    }
#ifdef _WIN32
    if (qEnvironmentVariable("QT_QPA_PLATFORM") == QStringLiteral("offscreen") &&
        qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR")) {
        const QString winDir = qEnvironmentVariable("WINDIR");
        if (!winDir.isEmpty()) {
            qputenv("QT_QPA_FONTDIR", (winDir + QStringLiteral("\\Fonts")).toLocal8Bit());
        }
    }
#endif
}

class OffscreenGuiAppGuard {
public:
    OffscreenGuiAppGuard(int& argc, char** argv) {
        if (QCoreApplication::instance()) return;
        configureOffscreenPlatformIfUnset();
        app_ = std::make_unique<QGuiApplication>(argc, argv);
    }

    bool ownsApp() const noexcept { return static_cast<bool>(app_); }
    static bool hasGuiApplication() noexcept {
        return qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr;
    }

private:
    std::unique_ptr<QGuiApplication> app_;
};

}  // namespace manduo::agent
#else
namespace manduo::agent {
class OffscreenGuiAppGuard {
public:
    OffscreenGuiAppGuard(int&, char**) {}
    bool ownsApp() const noexcept { return false; }
    static bool hasGuiApplication() noexcept { return false; }
};
}  // namespace manduo::agent
#endif
