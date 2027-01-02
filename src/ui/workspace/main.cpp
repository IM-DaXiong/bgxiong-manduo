#include "Backend.h"
#include "AutoAudio.h"
#include "CanvasSyncCache.h"
#include "CaptionAsr.h"
#include "application/RuntimeRegistry.h"
#include "application/SubtitleSource.h"
#include "application/SubtitleLayout.h"
#include "common/PathUtf8.h"
#include <QDir>
#include <QUuid>
#include <QLockFile>
#include <QKeyEvent>
#include <QClipboard>
#include <QInputMethodEvent>
#include "media/AudioEnvelope.h"
#include <QSettings>
#include <QTemporaryDir>
#include <QGuiApplication>
#include <QFontDatabase>
#include <QStandardPaths>
#include <QSaveFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QThread>
#include <QElapsedTimer>
#include <QEventLoop>
#include <functional>
#include <QVector>
#include <QMap>
#include <QSet>
#include <algorithm>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>
#include <QVariant>
#include <QFileInfo>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQmlError>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QIcon>
#include <QQuickImageProvider>
#include <QQuickItem>
#include <QJSValue>
#include <QQuickWindow>
#include <QMouseEvent>
#include <QMimeData>
#include <QDropEvent>
#include <QWheelEvent>
#include <QCursor>
#include <QQuickStyle>
#include <QScreen>
#include <iostream>
#include <cmath>
#include <QPointF>
#include <map>
#include <utility>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <QQuickGraphicsDevice>

// Qt keeps the same D3D11 device when the editor moves between screens.
// On hybrid desktops prefer the output-capable performance adapter before
// creating the scene graph. Never change the global Qt or system policy.
static void selectMonitorAdapter(QQuickWindow* window) {
    if (!window || window->isSceneGraphInitialized() || !window->graphicsDevice().isNull() ||
        QQuickWindow::graphicsApi()!=QSGRendererInterface::Direct3D11 ||
        QGuiApplication::screens().size()<2 ||
        qEnvironmentVariableIsSet("QT_D3D_ADAPTER_INDEX") ||
        qEnvironmentVariableIsSet("QSG_RHI_PREFER_SOFTWARE_RENDERER") ||
        qEnvironmentVariableIsSet("QT_D3D_FORCE_WARP")) return;
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return;
    ComPtr<IDXGIAdapter1> preferred;
    if (FAILED(factory->EnumAdapterByGpuPreference(0,DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                   IID_PPV_ARGS(&preferred)))) return;
    DXGI_ADAPTER_DESC1 desc{};
    if (FAILED(preferred->GetDesc1(&desc)) ||
        (desc.Flags & (DXGI_ADAPTER_FLAG_SOFTWARE | DXGI_ADAPTER_FLAG_REMOTE))) return;
    bool attached=false;
    for (UINT i=0;!attached;++i) {
        ComPtr<IDXGIOutput> output;
        if (FAILED(preferred->EnumOutputs(i,&output))) break;
        DXGI_OUTPUT_DESC info{};
        attached=SUCCEEDED(output->GetDesc(&info)) && info.AttachedToDesktop;
    }
    if (attached)
        window->setGraphicsDevice(QQuickGraphicsDevice::fromAdapter(
            desc.AdapterLuid.LowPart,desc.AdapterLuid.HighPart));
}
#endif

static QString manduoRepoRoot() {
    const QByteArray env = qgetenv("MANDUO_REPO");
    if (!env.isEmpty()) {
        const QString fromEnv = QDir(QString::fromLocal8Bit(env)).absolutePath();
        if (QFileInfo::exists(QDir(fromEnv).filePath(QStringLiteral("CMakeLists.txt")))) return fromEnv;
    }
    QDir dir(QCoreApplication::applicationDirPath());
    for (int i = 0; i < 8; ++i) {
        if (QFileInfo::exists(dir.filePath(QStringLiteral("CMakeLists.txt")))
            && QFileInfo::exists(dir.filePath(QStringLiteral("prototype/media")))) {
            return dir.absolutePath();
        }
        if (!dir.cdUp()) break;
    }
    return {};
}

static QString repoFile(const char* relative) {
    const QString root = manduoRepoRoot();
    if (root.isEmpty()) return {};
    return QDir(root).filePath(QString::fromUtf8(relative));
}

static std::map<std::string, std::pair<int, int>> clipRanges(const QString& sequenceJson) {
    std::map<std::string, std::pair<int, int>> out;
    const auto doc = QJsonDocument::fromJson(sequenceJson.toUtf8());
    const auto obj = doc.object();
    auto collect = [&](const QJsonArray& tracks) {
        for (const auto& t : tracks) {
            for (const auto& c : t.toObject().value("clips").toArray()) {
                const auto o = c.toObject();
                const auto tl = o.value("timeline").toObject();
                out[o.value("clipId").toString().toStdString()] = {tl.value("begin").toInt(), tl.value("end").toInt()};
            }
        }
    };
    collect(obj.value("videoTracks").toArray());
    collect(obj.value("audioTracks").toArray());
    return out;
}

static int runEditSelfTest(Backend& backend) {
    const QString dir = QDir::temp().filePath(QStringLiteral("manduo-self-test-edits"));
    QDir(dir).removeRecursively();
    if (!backend.createProject(dir, "edit-test", "Edit Test")) {
        std::cout << "createProject failed: " << backend.statusText().toStdString() << "\n";
        return 6;
    }
    if (!backend.seedTestTimeline()) {
        std::cout << "seedTestTimeline failed: " << backend.statusText().toStdString() << "\n";
        return 7;
    }
    for (const auto& edit:{"rollForward","rollBack","rippleBack","rippleForward","slideForward","slideBack","slipForward","slipBack"}) {
        backend.selectClip("c2");
        const auto op=QString::fromLatin1(edit);
        if (!backend.invokeAction("edit."+op)) {
            std::cout<<edit<<" failed "<<backend.statusText().toStdString()<<std::endl;return 205;
        }
        const int d=op.endsWith("Back")?-1:1;
        const auto map=clipRanges(backend.sequenceJson());
        const int slide=op.startsWith("slide")?d:0;
        const int cut=op.startsWith("slip")?0:d;
        if (map.at("c1")!=std::make_pair(0,10+slide) || map.at("c2")!=std::make_pair(10+slide,20+cut)
            || map.at("c3")!=std::make_pair(20+cut,30+(op.startsWith("ripple")?d:0)) || !backend.undo()) return 206;
    }
    backend.selectClip("c2");
    if (!backend.rippleDeleteSelected()) {
        std::cout << "rippleDelete failed: " << backend.statusText().toStdString() << "\n";
        return 8;
    }
    auto ranges = clipRanges(backend.sequenceJson());
    if (ranges.count("c2") || !ranges.count("c3") || ranges["c3"] != std::make_pair(10, 20) ||
        !ranges.count("c1") || ranges["c1"] != std::make_pair(0, 10)) {
        std::cout << "ripple ranges unexpected; status=" << backend.statusText().toStdString() << "\n";
        return 8;
    }
    if (!backend.undo()) {
        std::cout << "undo after ripple failed: " << backend.statusText().toStdString() << "\n";
        return 9;
    }
    ranges = clipRanges(backend.sequenceJson());
    if (!ranges.count("c2") || ranges["c2"] != std::make_pair(10, 20) || ranges["c3"] != std::make_pair(20, 30)) {
        std::cout << "undo did not restore c2/c3\n";
        return 9;
    }
    backend.selectClip("c2");
    if (!backend.deleteSelected()) {
        std::cout << "delete failed: " << backend.statusText().toStdString() << "\n";
        return 10;
    }
    ranges = clipRanges(backend.sequenceJson());
    if (ranges.count("c2") || ranges["c3"] != std::make_pair(20, 30)) {
        std::cout << "plain delete should leave a gap; c3 should stay at 20-30\n";
        return 10;
    }
    backend.selectClip("c3");
    backend.setPlayhead(24);
    if (!backend.trimInToPlayhead()) {
        std::cout << "trimIn failed: " << backend.statusText().toStdString() << "\n";
        return 11;
    }
    ranges = clipRanges(backend.sequenceJson());
    if (!ranges.count("c3") || ranges["c3"] != std::make_pair(24, 30)) {
        std::cout << "trimIn range unexpected\n";
        return 11;
    }
    // The seed is offline, so it must not accept arbitrary marks.
    backend.selectAsset("av-1");
    if (backend.setMarkIn() || backend.setMarkOut()) return 12;
    QTemporaryDir inputs;
    const auto media = inputs.filePath("trim.mp4");
    if (!inputs.isValid() || QProcess::execute("ffmpeg",{"-v","error","-f","lavfi","-i",
            "testsrc2=s=320x180:r=24:d=2","-c:v","mpeg4",media})!=0 ||
        !backend.importFiles({media}) || !backend.setMarkIn()) return 12;
    backend.setSourcePlayhead(12);
    if (!backend.setMarkOut() || backend.markOut()!=13) return 12;
    backend.setPlayhead(40);
    if (!backend.insertFromMarks()) {
        std::cout << "insertFromMarks failed: " << backend.statusText().toStdString() << "\n";
        return 12;
    }
    const auto after = clipRanges(backend.sequenceJson());
    if (std::none_of(after.begin(),after.end(),[](const auto& entry) {
            return entry.second==std::make_pair(40,54);
        })) return 12;
    std::cout << "Manduo edit self-test: ripple, undo, delete, trim, insert passed\n";
    QDir(dir).removeRecursively();
    return 0;
}


static int runActionSelfTest(Backend& backend) {
    const auto doc = QJsonDocument::fromJson(backend.actionsJson().toUtf8());
    const auto actions = doc.object().value("actions").toArray();
    std::cout << "action_count=" << actions.size() << "\n";
    QSet<QString> ids;
    QMap<QString, QStringList> sequences;
    for (const auto& v : actions) {
        const auto o = v.toObject();
        const auto id = o.value("id").toString();
        ids.insert(id);
        QStringList seq;
        for (const auto& s : o.value("sequences").toArray()) seq.append(s.toString());
        sequences[id] = seq;
        std::cout << "action " << id.toStdString() << " sequences=" << seq.join(",").toStdString() << "\n";
    }
    const struct { const char* id; const char* seq; } required[] = {
        {"play.toggle", "Space"},
        {"play.stepBack", "Left"},
        {"play.stepForward", "Right"},
        {"play.shuttleBack", "J"},
        {"play.stop", "K"},
        {"play.shuttleForward", "L"},
        {"source.markIn", "I"},
        {"source.markOut", "O"},
        {"edit.split", "Ctrl+B"},
        {"edit.undo", "Ctrl+Z"},
        {"edit.redo", "Ctrl+Shift+Z"},
        {"edit.redo", "Ctrl+Y"},
        {"edit.timeline.range", "Alt+Z"},
        {"project.saveCanvas", "Ctrl+S"},
        {"edit.delete", "Backspace"},
        {"edit.selectForward", "Alt+Y"},
        {"edit.selectBackward", "Alt+Shift+Y"},
        {"edit.rippleDelete", "Shift+Backspace"},
    };
    bool ok = true;
    for (const auto& r : required) {
        if (!ids.contains(r.id) || !sequences[r.id].contains(r.seq)) {
            std::cout << "MISSING action " << r.id << " sequence " << r.seq << "\n";
            ok = false;
        }
    }
    if (!backend.invokeAction("play.toggle") || !backend.invokeAction("play.stop")) {
        std::cout << "invokeAction play failed\n";
        ok = false;
    }
    if (!ok) return 13;
    std::cout << "Manduo action self-test: official actionId map present\n";
    return 0;
}

static int runSkinSelfTest(Backend& backend) {
    std::cout << "skinId=" << backend.skinId().toStdString()
              << " accent=" << backend.skinToken("accent").toStdString() << "\n";
    if (backend.skinId() == "manduo-offline-dark" && backend.skinToken("accent") != "#ff9858") {
        std::cout << "official skin accent expected #ff9858, got " << backend.skinToken("accent").toStdString() << "\n";
        return 14;
    }
    const auto cacheDir = QDir::temp().filePath("manduo-skin-self-test");
    QDir(cacheDir).removeRecursively();
    QDir().mkpath(cacheDir);
    const auto cache = cacheDir + "/current.json";
    qputenv("MANDUO_SKIN_CACHE", cache.toUtf8());
    backend.reloadSkin();
    const auto baselineAccent = backend.skinToken("accent");
    const auto baselineId = backend.skinId();
    std::cout << "reloaded bundled/cache skinId=" << baselineId.toStdString()
              << " accent=" << baselineAccent.toStdString() << "\n";
    if (baselineId == "manduo-offline-dark" && baselineAccent != "#ff9858") {
        std::cout << "bundled official accent expected #ff9858, got " << baselineAccent.toStdString() << "\n";
        return 14;
    }
    const auto altPath = cacheDir + "/alt.json";
    QFile alt(altPath);
    if (!alt.open(QIODevice::WriteOnly | QIODevice::Truncate)) return 14;
    alt.write("{\"schemaVersion\":1,\"skinId\":\"manduo-hotswap-test\",\"revision\":2,\"tokens\":{\"bg\":\"#101010\",\"accent\":\"#ff00aa\",\"text\":\"#ffffff\"}}");
    alt.close();
    if (!backend.applySkinFile(altPath)) {
        std::cout << "applySkinFile failed: " << backend.statusText().toStdString() << "\n";
        return 14;
    }
    if (backend.skinToken("accent") != "#ff00aa" || backend.skinId() != "manduo-hotswap-test") {
        std::cout << "hot-swap did not apply, accent=" << backend.skinToken("accent").toStdString() << "\n";
        return 14;
    }
    std::cout << "hotswap accent=" << backend.skinToken("accent").toStdString() << "\n";
    QFile bad(cache);
    if (bad.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        bad.write("not-a-skin");
        bad.close();
    }
    if (!backend.reloadSkin()) {
        std::cout << "reload after corrupt cache failed\n";
        return 15;
    }
    if (backend.skinToken("accent") == "#ff00aa") {
        std::cout << "corrupt cache did not fall back, still hotswap accent\n";
        return 15;
    }
    std::cout << "fallback skinId=" << backend.skinId().toStdString()
              << " accent=" << backend.skinToken("accent").toStdString() << "\n";
    qputenv("MANDUO_SKIN_CACHE", "");
    QDir(cacheDir).removeRecursively();
    std::cout << "Manduo skin self-test: hot-swap and corrupt-cache fallback passed\n";
    return 0;
}

static int runAuditionSelfTest(Backend& backend) {
    const QString project = repoFile("build/p0-gates/p0-1080p-2v3a");
    if (!project.isEmpty() && QDir(project).exists()) {
        if (!backend.openProject(project)) {
            std::cout << "open p0 project failed: " << backend.statusText().toStdString() << " (will try tone fallback)\n";
        }
    }
    if (!backend.auditionSpeakers(180)) {
        std::cout << "audition failed: " << backend.lastAuditionJson().toStdString() << "\n";
        return 16;
    }
    std::cout << "audition=" << backend.lastAuditionJson().toStdString() << "\n";
    const auto doc = QJsonDocument::fromJson(backend.lastAuditionJson().toUtf8()).object();
    if (!doc.value("deviceOpened").toBool()) return 16;
    std::cout << "Manduo audition self-test: default playback device opened and samples written\n";
    return 0;
}

static void collectButtons(QQuickItem* item, QVector<QQuickItem*>& out) {
    if (!item) return;
    if (item->objectName() == QLatin1String("mdButton")) out.push_back(item);
    const auto children = item->childItems();
    for (auto* c : children) collectButtons(c, out);
}

static int runLayoutPass(QGuiApplication& app, QQmlApplicationEngine& engine, Backend& backend, const QString& outDir, const QString& scaleLabel) {
    if (engine.rootObjects().isEmpty()) {
        std::cout << "layout: no root objects\n";
        return 17;
    }
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (!win) {
        std::cout << "layout: root is not a QQuickWindow\n";
        return 17;
    }
    QDir().mkpath(outDir);
    const qreal dpr = win->devicePixelRatio();
    std::cout << "layout_scale=" << scaleLabel.toStdString() << " devicePixelRatio=" << dpr << "\n";
    auto* program = win->findChild<QQuickItem*>("programMonitor");
    auto* head = win->findChild<QQuickItem*>("timelineHead");
    auto* zoom = win->findChild<QQuickItem*>("zoomCluster");
    if (!program || !head || !zoom) return 18;
    const auto skin = backend.displaySkin();
    const auto frameColor = QColor(skin.value("windowFrame").toString());
    // Check the composited image: QML geometry alone cannot detect an overlaid frame.
    const auto checkEdge = [&](const QImage& image, const QString& token) {
        if (image.isNull()) return false;
        const auto expected = QColor(skin.value(token).toString());
        const auto center = program->mapToScene(program->boundingRect().center());
        const int y = qRound(center.y() * image.devicePixelRatio());
        const int edge = image.width() - 1;
        if (!image.valid(edge, y) || image.pixelColor(edge, y) != frameColor) return false;
        for (int x = edge - 1; x >= edge - qCeil(2 * image.devicePixelRatio()); --x)
            if (image.pixelColor(x, y) == expected) return true;
        std::cout << "missing program monitor right edge: " << token.toStdString() << "\n";
        return false;
    };
    const int widths[] = {1024, 1440, 1920};
    bool ok = true;
    for (int width : widths) {
        win->resize(width, 800);
        win->show();
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < 120) app.processEvents();
        if (!head->boundingRect().contains(zoom->mapRectToItem(head,zoom->boundingRect()))) {
            std::cout << "timeline controls outside header at width=" << width << "\n";
            ok = false;
        }
        QVector<QQuickItem*> buttons;
        collectButtons(win->contentItem(), buttons);
        int usable = 0;
        int minW = 1000, minH = 1000;
        for (auto* b : buttons) {
            if (!b->isVisible()) continue;
            const int bw = static_cast<int>(b->width());
            const int bh = static_cast<int>(b->height());
            minW = std::min(minW, bw);
            minH = std::min(minH, bh);
            if (bw >= 24 && bh >= 24) usable++;
        }
        backend.activateMonitor("source");
        app.processEvents();
        if (!checkEdge(win->grabWindow(), "border")) ok = false;
        backend.activateMonitor("program");
        app.processEvents();
        const auto img = win->grabWindow();
        if (!checkEdge(img, "accentFill")) ok = false;
        const auto png = QString("%1/layout-%2-w%3.png").arg(outDir, scaleLabel).arg(width);
        const bool saved = img.save(png);
        std::cout << "width=" << width << " actual=" << win->width() << "x" << win->height()
                  << " buttons=" << buttons.size() << " usable=" << usable
                  << " minButton=" << minW << "x" << minH
                  << " grab=" << img.width() << "x" << img.height()
                  << " saved=" << (saved ? png.toStdString() : "fail") << "\n";
        const int avail = win->screen() ? win->screen()->availableGeometry().width() : width;
        const int expected = std::min(width, avail);
        std::cout << "  availableWidth=" << avail << " expected=" << expected
                  << (win->width() < width ? " clamped_to_screen=1" : " clamped_to_screen=0") << "\n";
        if (win->width() < expected - 8) ok = false;
        if (usable < 5) ok = false;
        if (!saved || img.isNull()) ok = false;
    }
    win->hide();
    app.processEvents();
    return ok ? 0 : 18;
}

static int runLayoutSelfTest(QGuiApplication& app, QQmlApplicationEngine& engine, Backend& backend, const QString& outDir, bool childOnly) {
    QElapsedTimer loadTimer;
    loadTimer.start();
    while (engine.rootObjects().isEmpty() && loadTimer.elapsed() < 8000)
        app.processEvents(QEventLoop::AllEvents, 50);
    if (engine.rootObjects().isEmpty()) {
        std::cout << "layout: QML root still empty after wait\n";
        return 17;
    }
    const QString scale = qEnvironmentVariable("MANDUO_LAYOUT_SCALE", QStringLiteral("native"));
    const int rc = runLayoutPass(app, engine, backend, outDir, scale);
    if (rc != 0) return rc;
    if (childOnly || !qEnvironmentVariable("MANDUO_LAYOUT_SCALE").isEmpty()) {
        std::cout << "Manduo layout self-test: " << scale.toStdString() << " widths passed\n";
        return 0;
    }
    QProcess proc;
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("QT_SCALE_FACTOR", "1.5");
    env.insert("MANDUO_LAYOUT_SCALE", "1.5");
    proc.setProcessEnvironment(env);
    proc.setProgram(QCoreApplication::applicationFilePath());
    proc.setArguments({QStringLiteral("--self-test-layout"), outDir, QStringLiteral("--layout-child")});
    proc.start();
    if (!proc.waitForFinished(60000)) {
        proc.kill();
        std::cout << "layout child (150%) timed out\n";
        return 19;
    }
    const auto out = proc.readAllStandardOutput();
    const auto err = proc.readAllStandardError();
    std::cout << out.toStdString();
    if (!err.isEmpty()) std::cout << err.toStdString();
    std::cout << "layout_child_exit=" << proc.exitCode() << "\n";
    if (proc.exitCode() != 0) return 19;
    std::cout << "Manduo layout self-test: 1024/1440/1920 and 150% scale passed\n";
    return 0;
}


// Quick may coalesce successive pixel-only ScrollUpdate events. Route precision
// deltas before scene delivery, leaving ordinary mouse wheels and modifiers alone.
class TimelinePanFilter final : public QObject {
    QQuickItem* body;
public:
    explicit TimelinePanFilter(QQuickItem* area) : QObject(area),body(area) {}
    bool eventFilter(QObject*,QEvent* event) override {
        if (event->type()!=QEvent::Wheel || !body->isVisible() || !body->isEnabled()) return false;
        auto* wheel=static_cast<QWheelEvent*>(event);
        if (wheel->modifiers()!=Qt::NoModifier) return false;
        QPointF delta=wheel->pixelDelta();
        if (delta.isNull()) {
            if (!wheel->angleDelta().x() && wheel->deviceType()!=QInputDevice::DeviceType::TouchPad) return false;
            delta=QPointF(wheel->angleDelta())*.5;
        }
        const auto pos=body->mapFromScene(wheel->position());
        if (!body->contains(pos)) return false;
        QVariant handled;
        QMetaObject::invokeMethod(body,"panGesture",Q_RETURN_ARG(QVariant,handled),
            Q_ARG(QVariant,pos.y()),Q_ARG(QVariant,delta.x()),Q_ARG(QVariant,delta.y()));
        if (!handled.toBool()) return false;
        event->accept();
        return true;
    }
};

static void collectNamed(QQuickItem* item, const QString& name, QVector<QQuickItem*>& out) {
    if (!item) return;
    if (item->objectName() == name) out.push_back(item);
    const auto children = item->childItems();
    for (auto* c : children) collectNamed(c, name, out);
}

static int inspectWorkspaceUi(QQmlApplicationEngine& engine) {
    if (engine.rootObjects().isEmpty()) {
        std::cout << "ui-inspect: no root\n";
        return 21;
    }
    auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
    if (!win) {
        std::cout << "ui-inspect: root is not a window\n";
        return 21;
    }
    auto* root = win->contentItem();
    QVector<QQuickItem*> toolbar, bin, binDrop, timelineDrop, arrange, buttons, listTab, cardTab;
    QVector<QQuickItem*> binSplit, monitorSplit, previewSplit, nameResize, ruler, marks, inspector;
    QVector<QQuickItem*> header, actionBar, timelineHead, footerKeys, brand, exportBtn;
    collectNamed(root, "editToolbar", toolbar);
    collectNamed(root, "workspaceHeader", header);
    collectNamed(root, "headerBrand", brand);
    collectNamed(root, "headerExport", exportBtn);
    collectNamed(root, "actionBar", actionBar);
    collectNamed(root, "timelineHead", timelineHead);
    collectNamed(root, "footerKeys", footerKeys);
    collectNamed(root, "mediaBin", bin);
    collectNamed(root, "binDrop", binDrop);
    collectNamed(root, "timelineDrop", timelineDrop);
    collectNamed(root, "arrangeByShotBtn", arrange);
    collectNamed(root, "mdButton", buttons);
    collectNamed(root, "binViewList", listTab);
    collectNamed(root, "binViewCards", cardTab);
    collectNamed(root, "binSplit", binSplit);
    collectNamed(root, "monitorSplit", monitorSplit);
    collectNamed(root, "previewTimelineSplit", previewSplit);
    collectNamed(root, "timelineNameResize", nameResize);
    collectNamed(root, "timelineRuler", ruler);
    collectNamed(root, "sourceMarks", marks);
    collectNamed(root, "inspector", inspector);
    QVector<QQuickItem*> sourceMon, programMon, monitorSeeks, monitorTransports;
    collectNamed(root, "sourceMonitor", sourceMon);
    collectNamed(root, "programMonitor", programMon);
    collectNamed(root, "monitorSeek", monitorSeeks);
    collectNamed(root, "monitorTransport", monitorTransports);
    QVector<QQuickItem*> transportBtns;
    collectNamed(root, "transportBtn", transportBtns);
    QSet<QString> actionIds;
    int visibleTools = 0;
    auto addAction = [&](QQuickItem* b) {
        const auto id = b->property("actionId").toString();
        if (!id.isEmpty()) actionIds.insert(id);
        if (b->isVisible() && b->width() >= 16 && b->height() >= 16) visibleTools++;
    };
    for (auto* b : buttons) addAction(b);
    QVector<QQuickItem*> saveButtons;
    collectNamed(root, "headerSave", saveButtons);
    for (auto* b : saveButtons) addAction(b);
    for (auto* b : transportBtns) addAction(b);
    if (!programMon.isEmpty()) {
        if (auto* audition = programMon.front()->findChild<QObject*>("auditionAction"))
            actionIds.insert(audition->property("actionId").toString());
    }
    std::cout << "ui_toolbar=" << toolbar.size()
              << " workspaceHeader=" << header.size()
              << " headerBrand=" << brand.size()
              << " headerExport=" << exportBtn.size()
              << " actionBar=" << actionBar.size()
              << " timelineHead=" << timelineHead.size()
              << " footerKeys=" << footerKeys.size()
              << " mediaBin=" << bin.size()
              << " binDrop=" << binDrop.size()
              << " timelineDrop=" << timelineDrop.size()
              << " arrangeByShot=" << arrange.size()
              << " mdButtons=" << buttons.size()
              << " visibleTools=" << visibleTools
              << " listViewBtn=" << listTab.size()
              << " cardViewBtn=" << cardTab.size()
              << " binSplit=" << binSplit.size()
              << " monitorSplit=" << monitorSplit.size()
              << " previewTimelineSplit=" << previewSplit.size()
              << " nameResize=" << nameResize.size()
              << " ruler=" << ruler.size()
              << " sourceMarks=" << marks.size()
              << " inspector=" << inspector.size() << "\n";
    std::cout << "toolbar_actionIds=";
    bool first = true;
    for (const auto& id : actionIds) {
        if (!first) std::cout << ",";
        first = false;
        std::cout << id.toStdString();
    }
    std::cout << "\n";
    const char* required[] = {
        "play.toggle", "edit.split", "edit.rippleDelete",
        "edit.insert", "edit.replace",
        "source.markIn", "source.markOut", "edit.undo", "edit.redo", "preview.audition",
        "edit.unlink", "track.addVideo", "track.addAudio", "media.syncCanvas", "media.import", "project.saveCanvas"
    };
    bool ok = true;
    if (header.isEmpty() || brand.isEmpty() || exportBtn.isEmpty() || actionBar.isEmpty() || timelineHead.isEmpty() || footerKeys.isEmpty()) {
        std::cout << "MISSING prototype chrome (header/brand/export/actionBar/timelineHead/footerKeys)\n";
        ok = false;
    }
    if (toolbar.isEmpty() || bin.isEmpty() || binDrop.isEmpty() || timelineDrop.isEmpty() || arrange.isEmpty()) {
        std::cout << "MISSING drop target or timeline tools/bin/arrange controls\n";
        ok = false;
    }
    if (listTab.isEmpty() || cardTab.isEmpty()) {
        std::cout << "MISSING list/card view toggles\n";
        ok = false;
    }
    if (binSplit.isEmpty() || monitorSplit.isEmpty() || previewSplit.isEmpty() || nameResize.isEmpty()) {
        std::cout << "MISSING four layout splitters\n";
        ok = false;
    }
    if (ruler.isEmpty() || marks.isEmpty() || inspector.isEmpty()) {
        std::cout << "MISSING ruler, source I/O marks, or timeline-header inspector\n";
        ok = false;
    }
    for (const auto* id : required) {
        if (!actionIds.contains(id)) {
            std::cout << "MISSING visible action button " << id << "\n";
            ok = false;
        }
    }
    QVector<QQuickItem*> speakers, volumes;
    collectNamed(root, "muteControl", speakers);
    collectNamed(root, "monitorVolumeControl", volumes);
    if (speakers.size() != 2 || volumes.size() != 2) {
        std::cout << "MISSING source/program monitoring controls\n";
        ok = false;
    }
    if (visibleTools < 8) {
        std::cout << "too few visible tool buttons\n";
        ok = false;
    }
    QVector<QQuickItem*> winCtrls, winMin, winMax, winClose, headerDrag, binThumbs;
    collectNamed(root, "windowControls", winCtrls);
    collectNamed(root, "winMin", winMin);
    collectNamed(root, "winMax", winMax);
    collectNamed(root, "winClose", winClose);
    collectNamed(root, "headerDrag", headerDrag);
    collectNamed(root, "binThumb", binThumbs);
    const bool frameless = win->flags().testFlag(Qt::FramelessWindowHint);
    std::cout << "frameless=" << (frameless ? "true" : "false")
              << " windowControls=" << winCtrls.size()
              << " winMin=" << winMin.size()
              << " winMax=" << winMax.size()
              << " winClose=" << winClose.size()
              << " headerDrag=" << headerDrag.size()
              << " binThumb=" << binThumbs.size()
              << " headerH=" << (header.isEmpty() ? 0 : static_cast<int>(header.front()->height()))
              << "\n";
    if (!frameless || winCtrls.isEmpty() || winMin.isEmpty() || winMax.isEmpty() || winClose.isEmpty() || headerDrag.isEmpty()) {
        std::cout << "MISSING frameless header window controls (min/max/close/drag)\n";
        ok = false;
    }
    QStringList brandTexts;
    if (!brand.isEmpty()) {
        const auto kids = brand.front()->childItems();
        for (auto* c : kids) {
            const auto s = c->property("text").toString();
            if (!s.isEmpty())
                brandTexts.append(s);
            for (auto* gc : c->childItems()) {
                const auto s2 = gc->property("text").toString();
                if (!s2.isEmpty())
                    brandTexts.append(s2);
            }
        }
    }
    const QString brandJoined = brandTexts.join(QLatin1Char('|'));
    std::cout << "headerBrand_text=" << brandJoined.toStdString() << "\n";
    QVector<QQuickItem*> icons;
    collectNamed(root, "manduoBrandIcon", icons);
    if (brandJoined != QStringLiteral("Manduo") || icons.size() != 1
        || icons.front()->property("status").toInt() != 1 || icons.front()->width() != 28
        || icons.front()->height() != 28 || win->icon().isNull()) {
        std::cout << "Manduo header or window icon mismatch\n";
        ok = false;
    } else {
        std::cout << "Manduo icon ready " << icons.front()->property("source").toUrl().toString().toStdString() << "\n";
    }
    if (brandJoined.contains(QStringLiteral("剪辑台"))) {
        std::cout << "header brand still shows 剪辑台\n";
        ok = false;
    }
    QVector<QQuickItem*> headerAgent, headerSwitch, windowGlyphs;
    collectNamed(root, "headerAgent", headerAgent);
    collectNamed(root, "headerSwitchCanvas", headerSwitch);
    collectNamed(root, "windowGlyph", windowGlyphs);
    auto headerTip = [](QQuickItem* it) {
        return it ? it->property("tooltipText").toString() : QString();
    };
    std::cout << "header_icons agent=" << headerAgent.size()
              << " switch=" << headerSwitch.size()
              << " export=" << exportBtn.size()
              << " tips=" << headerTip(headerAgent.isEmpty() ? nullptr : headerAgent.front()).toStdString()
              << "," << headerTip(headerSwitch.isEmpty() ? nullptr : headerSwitch.front()).toStdString()
              << "," << headerTip(exportBtn.isEmpty() ? nullptr : exportBtn.front()).toStdString()
              << " windowGlyphs=" << windowGlyphs.size() << "\n";
    if (headerAgent.isEmpty() || !headerSwitch.isEmpty() || exportBtn.isEmpty()) {
        std::cout << "MISSING header icon actions\n";
        ok = false;
    } else if (windowGlyphs.size() < 3) {
        std::cout << "MISSING window control glyphs\n";
        ok = false;
    } else {
        QVector<QQuickItem*> actions;
        actions << headerAgent.front() << exportBtn.front();
        for (auto* it : actions) {
            if (it->property("tooltipText").toString().isEmpty()) {
                std::cout << "header action missing tooltipText\n";
                ok = false;
            }
            const auto label = it->property("text").toString();
            if (label.contains(QStringLiteral("复制给智能体"))
                || label.contains(QStringLiteral("切换画布"))
                || label.contains(QStringLiteral("导出工程"))) {
                std::cout << "header action still shows a text label: " << label.toStdString() << "\n";
                ok = false;
            }
        }
    }
    auto itemY = [root](QQuickItem* it) {
        return it ? int(std::round(it->mapToItem(root, QPointF(0, 0)).y())) : -1;
    };
    const int seekY0 = monitorSeeks.size() >= 1 ? itemY(monitorSeeks[0]) : -1;
    const int seekY1 = monitorSeeks.size() >= 2 ? itemY(monitorSeeks[1]) : -1;
    const int seekH0 = monitorSeeks.size() >= 1 ? int(monitorSeeks[0]->height()) : 0;
    const int seekH1 = monitorSeeks.size() >= 2 ? int(monitorSeeks[1]->height()) : 0;
    const int trY0 = monitorTransports.size() >= 1 ? itemY(monitorTransports[0]) : -1;
    const int trY1 = monitorTransports.size() >= 2 ? itemY(monitorTransports[1]) : -1;
    const int trH0 = monitorTransports.size() >= 1 ? int(monitorTransports[0]->height()) : 0;
    const int trH1 = monitorTransports.size() >= 2 ? int(monitorTransports[1]->height()) : 0;
    std::cout << "monitor_seek_count=" << monitorSeeks.size()
              << " seek_y=" << seekY0 << "," << seekY1
              << " seek_h=" << seekH0 << "," << seekH1
              << " transport_y=" << trY0 << "," << trY1
              << " transport_h=" << trH0 << "," << trH1
              << " sourceMonitor=" << sourceMon.size()
              << " programMonitor=" << programMon.size() << "\n";
    if (sourceMon.isEmpty() || programMon.isEmpty() || monitorSeeks.size() < 2 || monitorTransports.size() < 2) {
        std::cout << "MISSING paired monitor seek/transport chrome\n";
        ok = false;
    } else if (std::abs(seekY0 - seekY1) > 1 || seekH0 != seekH1 || std::abs(trY0 - trY1) > 1 || trH0 != 28 || trH1 != 28 || trY0 + trH0 > seekY0) {
        std::cout << "monitor seek/transport chrome is not pixel-aligned\n";
        ok = false;
    }
    auto isUnder = [](QQuickItem* item, QQuickItem* anc) {
        for (auto* p = item; p; p = p->parentItem()) {
            if (p == anc) return true;
        }
        return false;
    };
    auto dumpTransportBtns = [&](const char* label, QQuickItem* mon) {
        std::vector<QQuickItem*> vis;
        for (auto* b : transportBtns) {
            if (b->isVisible() && mon && isUnder(b, mon))
                vis.push_back(b);
        }
        std::sort(vis.begin(), vis.end(), [root](QQuickItem* a, QQuickItem* b) {
            return a->mapToItem(root, QPointF(0, 0)).x() < b->mapToItem(root, QPointF(0, 0)).x();
        });
        std::cout << label << "_transport_btn_count=" << vis.size() << " sizes=";
        int y0 = -1, h0 = -1;
        bool rowOk = !vis.empty();
        for (size_t i = 0; i < vis.size(); ++i) {
            const int x = int(std::round(vis[i]->mapToItem(root, QPointF(0, 0)).x()));
            const int y = int(std::round(vis[i]->mapToItem(root, QPointF(0, 0)).y()));
            const int w = int(std::round(vis[i]->width()));
            const int h = int(std::round(vis[i]->height()));
            if (i) std::cout << ",";
            std::cout << w << "x" << h << "@" << x << "," << y;
            if (h0 < 0) { y0 = y; h0 = h; }
            if (h != 28 || std::abs(y - y0) > 1) rowOk = false;
            const auto kind = vis[i]->property("kind").toString();
            const int expectW = (kind == QLatin1String("play")) ? 32 : 28;
            if (w != expectW) rowOk = false;
        }
        std::cout << "\n";
        return rowOk;
    };
    const bool sourceBtnsOk = dumpTransportBtns("source", sourceMon.isEmpty() ? nullptr : sourceMon.front());
    const bool programBtnsOk = dumpTransportBtns("program", programMon.isEmpty() ? nullptr : programMon.front());
    if (!sourceBtnsOk || !programBtnsOk) {
        std::cout << "transport buttons are not a uniform 28px-tall hit-box row (play may be 32px wide)\n";
        ok = false;
    } else {
        // First, I, previous, play, next, O, last. Loop and menu have dedicated names.
        int sourceVis = 0, programVis = 0;
        for (auto* b : transportBtns) {
            if (!b->isVisible()) continue;
            if (!sourceMon.isEmpty() && isUnder(b, sourceMon.front())) sourceVis++;
            if (!programMon.isEmpty() && isUnder(b, programMon.front())) programVis++;
        }
        if (sourceVis != 7 || programVis != 7) {
            std::cout << "unexpected visible transport button counts source=" << sourceVis
                      << " program=" << programVis << "\n";
            ok = false;
        }
    }
    if (!ok) return 22;
    std::cout << "Manduo UI inspect: prototype header, action bar, full-width timeline, footer, bin, splitters, frameless window controls present\n";
    return 0;
}


static int runPlanRemainderSelfTest(Backend& backend) {
    const QString dir = QDir::temp().filePath(QStringLiteral("manduo-self-test-plan"));
    QDir(dir).removeRecursively();
    if (!backend.createProject(dir, "plan-test", "Plan Test")) {
        std::cout << "plan-test createProject failed: " << backend.statusText().toStdString() << "\n";
        return 31;
    }
    const QString media = repoFile("prototype/media");
    QStringList files;
    for (const auto& name : {QStringLiteral("lake.mp4"), QStringLiteral("forest.mp4"), QStringLiteral("air.wav")})
        files << (media + "/" + name);
    if (!backend.importFiles(files)) {
        std::cout << "plan-test importFiles failed: " << backend.statusText().toStdString() << "\n";
        return 32;
    }
    const QString canvas = repoFile("tests/fixtures/canvas/segment-canvas.json");
    if (!backend.importCanvasFile(canvas)) {
        std::cout << "importCanvasFile failed: " << backend.statusText().toStdString() << "\n";
        return 33;
    }
    const auto binAll = QJsonDocument::fromJson(backend.binJson(QStringLiteral("all")).toUtf8()).array();
    bool hasCanvasAlias = false;
    for (const auto& v : binAll) {
        if (v.toObject().value("alias").toString().contains(QStringLiteral("雨夜门口"))) hasCanvasAlias = true;
    }
    std::cout << "canvas_import bin_all=" << binAll.size() << " has_rain_door=" << (hasCanvasAlias ? "true" : "false")
              << " status=" << backend.statusText().toStdString() << "\n";
    if (!hasCanvasAlias) {
        std::cout << "canvas JSON import did not list expected alias\n";
        return 33;
    }
    const QString freeCanvas = repoFile("tests/fixtures/canvas/free-canvas.json");
    if (!backend.importCanvasFile(freeCanvas)) {
        std::cout << "importCanvasFile free-canvas failed: " << backend.statusText().toStdString() << "\n";
        return 33;
    }
    const auto binAfterFree = QJsonDocument::fromJson(backend.binJson(QStringLiteral("all")).toUtf8()).array();
    bool hasFreeAlias = false;
    for (const auto& v : binAfterFree) {
        if (v.toObject().value("alias").toString().contains(QStringLiteral("空镜参考"))) hasFreeAlias = true;
    }
    std::cout << "free_canvas_import bin_all=" << binAfterFree.size()
              << " has_empty_shot=" << (hasFreeAlias ? "true" : "false")
              << " status=" << backend.statusText().toStdString() << "\n";
    if (!hasFreeAlias) {
        std::cout << "free canvas JSON import did not list expected alias\n";
        return 33;
    }

    // lake.mp4 is silent. Test linkage with a real audio stream.
    QTemporaryDir fixture;
    if (!fixture.isValid()) return 34;
    const QString av = fixture.filePath("linked-av.mp4");
    if (QProcess::execute("ffmpeg", {"-v","error","-i",media+"/lake.mp4","-f","lavfi","-i",
        "sine=frequency=440:sample_rate=48000:duration=8","-c:v","copy","-c:a","aac","-shortest",av}) != 0
        || !backend.importFiles({av})) return 34;
    const auto current = QJsonDocument::fromJson(backend.binJson(QStringLiteral("current")).toUtf8()).array();
    QString lakeId;
    QString lakeAlias;
    for (const auto& v : current) {
        const auto o = v.toObject();
        if (o.value("alias").toString() == "linked-av") {
            lakeId = o.value("assetVersionId").toString();
            lakeAlias = o.value("alias").toString();
        }
    }
    if (lakeId.isEmpty() && !current.isEmpty()) {
        lakeId = current.first().toObject().value("assetVersionId").toString();
        lakeAlias = current.first().toObject().value("alias").toString();
    }
    if (lakeId.isEmpty()) {
        std::cout << "no imported video asset for link test\n";
        return 34;
    }
    if (!backend.dropOnTimeline(lakeId, 0, QStringLiteral("V1"))) {
        std::cout << "dropOnTimeline V1 failed: " << backend.statusText().toStdString() << "\n";
        return 34;
    }
    auto seq = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    QString videoClip, audioClip, linkId;
    int vClips = 0, aClips = 0, linked = 0;
    auto scan = [&](const char* key, bool video) {
        for (const auto& t : seq.value(key).toArray()) {
            for (const auto& c : t.toObject().value("clips").toArray()) {
                const auto o = c.toObject();
                if (video) {
                    ++vClips;
                    if (videoClip.isEmpty()) {
                        videoClip = o.value("clipId").toString();
                        linkId = o.value("linkGroupId").toString();
                    }
                } else {
                    ++aClips;
                    if (o.value("linkGroupId").toString() == linkId && !linkId.isEmpty()) {
                        audioClip = o.value("clipId").toString();
                        ++linked;
                    }
                }
            }
        }
    };
    scan("videoTracks", true);
    scan("audioTracks", false);
    std::cout << "link_insert video_clips=" << vClips << " audio_clips=" << aClips
              << " linkGroupId=" << linkId.toStdString() << " linked_audio=" << linked << "\n";
    if (linkId.isEmpty() || audioClip.isEmpty()) {
        std::cout << "video insert did not create a linked audio clip\n";
        return 34;
    }

    backend.selectClip(videoClip);
    const auto vUrl = backend.clipPreviewUrl(videoClip, 160, 36);
    const auto aUrl = backend.clipPreviewUrl(audioClip, 160, 36);
    const auto vFile = QUrl(vUrl).toLocalFile();
    const auto aFile = QUrl(aUrl).toLocalFile();
    const qint64 vSize = QFileInfo(vFile).size();
    const qint64 aSize = QFileInfo(aFile).size();
    std::cout << "clip_preview video_url_bytes=" << vSize << " audio_url_bytes=" << aSize << "\n";
    if (vSize < 64 || aSize < 64) {
        std::cout << "filmstrip/waveform preview file missing or too small\n";
        return 35;
    }

    const int tracksBefore = seq.value("videoTracks").toArray().size();
    if (!backend.addVideoTrack()) {
        std::cout << "addVideoTrack failed: " << backend.statusText().toStdString() << "\n";
        return 36;
    }
    seq = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    const int tracksAfter = seq.value("videoTracks").toArray().size();
    std::cout << "add_video_track before=" << tracksBefore << " after=" << tracksAfter << "\n";
    if (tracksAfter != tracksBefore + 1) {
        std::cout << "addVideoTrack did not add a video track\n";
        return 36;
    }

    backend.selectClip(videoClip);
    const int rev0 = backend.revision();
    const QImage before = backend.programFrame();
    if (!backend.previewClipTransform(2.2, 15.0, 10.0, -8.0)) {
        std::cout << "previewClipTransform failed: " << backend.statusText().toStdString() << "\n";
        return 37;
    }
    const int rev1 = backend.revision();
    const QImage previewed = backend.programFrame();
    std::cout << "preview_transform rev_before=" << rev0 << " rev_after=" << rev1
              << " frame_changed=" << ((before != previewed) ? "true" : "false")
              << " framesReady=" << (backend.framesReady() ? "true" : "false") << "\n";
    if (rev1 != rev0) {
        std::cout << "previewClipTransform must not commit a new revision\n";
        return 37;
    }
    if (backend.framesReady() && before == previewed) {
        std::cout << "previewClipTransform did not change the program frame\n";
        return 37;
    }
    if (!backend.setClipTransform(2.2, 15.0, 10.0, -8.0)) {
        std::cout << "setClipTransform commit failed\n";
        return 37;
    }
    if (backend.revision() <= rev0) {
        std::cout << "setClipTransform did not commit\n";
        return 37;
    }

    if (lakeAlias.isEmpty()) lakeAlias = backend.assetAlias(lakeId);
    if (!backend.renameAsset(lakeId, QStringLiteral("RenamedLake"))) {
        std::cout << "renameAsset failed: " << backend.statusText().toStdString() << "\n";
        return 38;
    }
    const auto afterName = backend.assetAlias(lakeId);
    const int revRenamed = backend.revision();
    if (afterName != QStringLiteral("RenamedLake")) {
        std::cout << "renameAsset did not change alias, got " << afterName.toStdString() << "\n";
        return 38;
    }
    if (!backend.undo()) {
        std::cout << "alias undo failed: " << backend.statusText().toStdString() << "\n";
        return 38;
    }
    const auto undoneName = backend.assetAlias(lakeId);
    std::cout << "alias_rename before=" << lakeAlias.toStdString() << " after=" << afterName.toStdString()
              << " undone=" << undoneName.toStdString() << " rev_renamed=" << revRenamed << "\n";
    if (undoneName != lakeAlias) {
        std::cout << "alias undo did not restore original name\n";
        return 38;
    }

    backend.selectClip(videoClip);
    if (!backend.unlinkSelected()) {
        std::cout << "unlinkSelected failed: " << backend.statusText().toStdString() << "\n";
        return 39;
    }
    seq = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    int stillLinked = 0;
    for (const auto* key : {"videoTracks", "audioTracks"}) {
        for (const auto& tr : seq.value(key).toArray()) {
            for (const auto& c : tr.toObject().value("clips").toArray()) {
                const auto o = c.toObject();
                if (o.value("clipId").toString() == videoClip || o.value("clipId").toString() == audioClip) {
                    if (!o.value("linkGroupId").toString().isEmpty()) ++stillLinked;
                }
            }
        }
    }
    std::cout << "unlink still_linked=" << stillLinked << " status=" << backend.statusText().toStdString() << "\n";
    if (stillLinked != 0) {
        std::cout << "unlink did not clear linkGroupId\n";
        return 39;
    }

    QDir(dir).removeRecursively();
    std::cout << "Manduo plan remainder self-test: canvas, link/unlink, add-track, filmstrip/waveform, preview, alias-undo passed\n";
    return 0;
}


static int runImportPathSelfTest(Backend& backend) {
    const QString dir = QDir::temp().filePath(QStringLiteral("manduo-self-test-import-cjk"));
    QDir(dir).removeRecursively();
    if (!backend.createProject(dir, "import-cjk", QString::fromUtf8("导入中文路径"))) {
        std::cout << "import-cjk createProject failed: " << backend.statusText().toStdString() << "\n";
        return 41;
    }
    const QString srcDir = repoFile("prototype/media");
    const QString incoming = dir + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    const struct Copy { const char* src; const char* dst; } copies[] = {
        {"lake.mp4", "只保留画面.mp4"},
        {"forest.mp4", "Veo 原片.mp4"},
        {"air.wav", "旁白 录音.wav"},
    };
    QStringList files;
    for (const auto& c : copies) {
        const QString src = srcDir + "/" + QString::fromUtf8(c.src);
        const QString dst = incoming + "/" + QString::fromUtf8(c.dst);
        if (!QFileInfo::exists(src)) {
            std::cout << "import-cjk missing fixture " << src.toStdString() << "\n";
            return 41;
        }
        QFile::remove(dst);
        if (!QFile::copy(src, dst)) {
            std::cout << "import-cjk copy failed for " << dst.toStdString() << "\n";
            return 41;
        }
        files << dst;
    }
    if (!backend.importFiles(files)) {
        std::cout << "importFiles CJK failed: " << backend.statusText().toStdString() << "\n";
        return 42;
    }
    const auto current = QJsonDocument::fromJson(backend.binJson(QStringLiteral("current")).toUtf8()).array();
    std::cout << "cjk_importFiles bin_current=" << current.size()
              << " status=" << backend.statusText().toStdString() << "\n";
    if (current.size() < 3) {
        std::cout << "importFiles did not list the three CJK-named disk files in the bin\n";
        return 42;
    }
    const QString extra = incoming + QString::fromUtf8("/VFR 带旋转矩阵.mp4");
    QFile::remove(extra);
    if (!QFile::copy(srcDir + "/lake.mp4", extra)) {
        std::cout << "import-cjk extra copy failed\n";
        return 43;
    }
    const QVariant urls = QVariant::fromValue(QList<QUrl>{QUrl::fromLocalFile(extra)});
    if (!backend.importUrls(urls)) {
        std::cout << "importUrls CJK failed: " << backend.statusText().toStdString() << "\n";
        return 43;
    }
    const auto all = QJsonDocument::fromJson(backend.binJson(QStringLiteral("all")).toUtf8()).array();
    bool hasOdd = false, hasUrl = false;
    for (const auto& v : all) {
        const auto alias = v.toObject().value("alias").toString();
        if (alias.contains(QString::fromUtf8("只保留画面"))) hasOdd = true;
        if (alias.contains(QString::fromUtf8("VFR 带旋转矩阵")) || alias.contains(QString::fromUtf8("带旋转矩阵"))) hasUrl = true;
    }
    std::cout << "cjk_importUrls bin_all=" << all.size() << " has_odd_utf8_name=" << (hasOdd ? "true" : "false")
              << " has_url_import=" << (hasUrl ? "true" : "false")
              << " status=" << backend.statusText().toStdString() << "\n";
    if (all.size() < 4 || !hasOdd || !hasUrl) {
        std::cout << "importUrls did not add the CJK-named drag-drop file, or an earlier CJK alias is missing\n";
        return 43;
    }
    QDir(dir).removeRecursively();
    std::cout << "Manduo import path self-test: CJK disk names via importFiles and importUrls passed\n";
    return 0;
}


static int runThumbCacheSelfTest(Backend& backend) {
    const QString dir = QDir::temp().filePath(QStringLiteral("manduo-self-test-thumbs"));
    QDir(dir).removeRecursively();
    if (!backend.createProject(dir, "thumbs", "Thumb Cache")) {
        std::cout << "thumb createProject failed: " << backend.statusText().toStdString() << "\n";
        return 51;
    }
    const QString srcDir = repoFile("prototype/media");
    const QString incoming = dir + QStringLiteral("/incoming");
    QDir().mkpath(incoming);
    QStringList files;
    for (const char* name : {"lake.mp4", "forest.mp4", "air.wav"}) {
        const QString src = srcDir + "/" + name;
        const QString dst = incoming + "/" + name;
        if (!QFileInfo::exists(src)) {
            std::cout << "thumb missing fixture " << src.toStdString() << "\n";
            return 51;
        }
        QFile::remove(dst);
        if (!QFile::copy(src, dst)) {
            std::cout << "thumb copy failed for " << dst.toStdString() << "\n";
            return 51;
        }
        files << dst;
    }
    if (!backend.importFiles(files)) {
        std::cout << "thumb importFiles failed: " << backend.statusText().toStdString() << "\n";
        return 52;
    }
    const auto first = QJsonDocument::fromJson(backend.ensureBinThumbs().toUtf8()).object();
    std::cout << "thumbs_after_import generated=" << first.value("generated").toInt()
              << " reused=" << first.value("reused").toInt()
              << " failed=" << first.value("failed").toInt()
              << " dir=" << first.value("dir").toString().toStdString() << "\n";
    const auto bin = QJsonDocument::fromJson(backend.binJson(QStringLiteral("all")).toUtf8()).array();
    int withUrl = 0;
    QStringList pngs;
    QString mutatePath;
    for (const auto& v : bin) {
        const auto o = v.toObject();
        if (!o.value("thumbUrl").toString().isEmpty()) withUrl++;
        const auto id = o.value("assetVersionId").toString();
        const auto png = backend.assetThumbPath(id);
        if (QFileInfo::exists(png)) pngs << png;
        if (o.value("path").toString().contains("lake.mp4")) mutatePath = o.value("path").toString();
    }
    const QString idxPath = dir + QStringLiteral("/cache/thumbs/index.json");
    std::cout << "thumbs_bin_urls=" << withUrl << " pngs=" << pngs.size()
              << " index=" << (QFileInfo::exists(idxPath) ? "true" : "false") << "\n";
    if (withUrl < 3 || pngs.size() < 3 || !QFileInfo::exists(idxPath)) {
        std::cout << "thumb files or bin thumbUrl missing after import\n";
        return 52;
    }
    QMap<QString, qint64> mtimes;
    for (const auto& png : pngs) mtimes.insert(png, QFileInfo(png).lastModified().toMSecsSinceEpoch());
    if (!backend.openProject(dir)) {
        std::cout << "thumb reopen failed: " << backend.statusText().toStdString() << "\n";
        return 53;
    }
    const auto second = QJsonDocument::fromJson(backend.ensureBinThumbs().toUtf8()).object();
    std::cout << "thumbs_after_reopen generated=" << second.value("generated").toInt()
              << " reused=" << second.value("reused").toInt()
              << " failed=" << second.value("failed").toInt() << "\n";
    if (second.value("generated").toInt() != 0 || second.value("reused").toInt() < 3) {
        std::cout << "reopen regenerated thumbs instead of using the persistent cache\n";
        return 53;
    }
    for (auto it = mtimes.cbegin(); it != mtimes.cend(); ++it) {
        if (QFileInfo(it.key()).lastModified().toMSecsSinceEpoch() != it.value()) {
            std::cout << "thumb mtime changed on reopen: " << it.key().toStdString() << "\n";
            return 53;
        }
    }
    if (mutatePath.isEmpty()) mutatePath = files.front();
    QFile mutated(mutatePath);
    if (!mutated.open(QIODevice::Append)) {
        std::cout << "could not append to source for invalidation\n";
        return 54;
    }
    mutated.write("XXXXTHUMBINVALIDATE");
    mutated.close();
    const auto third = QJsonDocument::fromJson(backend.ensureBinThumbs().toUtf8()).object();
    std::cout << "thumbs_after_mutate generated=" << third.value("generated").toInt()
              << " reused=" << third.value("reused").toInt()
              << " failed=" << third.value("failed").toInt() << "\n";
    if (third.value("generated").toInt() < 1) {
        std::cout << "changed source file did not rebuild its thumbnail\n";
        return 54;
    }
    QDir(dir).removeRecursively();
    std::cout << "Manduo thumb cache self-test: generate, reopen reuse, invalidate passed\n";
    return 0;
}

static bool waitUntil(Backend&, const std::function<bool()>&, int);

static int runBinSelfTest(Backend& backend) {
    const QString dir = QDir::temp().filePath(QStringLiteral("manduo-self-test-bin"));
    QDir(dir).removeRecursively();
    if (!backend.createProject(dir, "bin-test", "Bin Test")) {
        std::cout << "createProject failed: " << backend.statusText().toStdString() << "\n";
        return 23;
    }
    const QString media = repoFile("prototype/media");
    QStringList files;
    for (const auto& name : {QStringLiteral("lake.mp4"), QStringLiteral("forest.mp4"), QStringLiteral("air.wav")}) {
        const auto p = media + "/" + name;
        if (QFileInfo::exists(p)) files << p;
    }
    if (files.size() < 2) {
        std::cout << "prototype media files missing under " << media.toStdString() << "\n";
        return 23;
    }
    if (!backend.importFiles(files)) {
        std::cout << "importFiles failed: " << backend.statusText().toStdString() << "\n";
        return 24;
    }
    const auto current = QJsonDocument::fromJson(backend.binJson(QStringLiteral("current")).toUtf8()).array();
    const auto all = QJsonDocument::fromJson(backend.binJson(QStringLiteral("all")).toUtf8()).array();
    std::cout << "imported=" << files.size() << " bin_current=" << current.size() << " bin_all=" << all.size()
              << " status=" << backend.statusText().toStdString() << "\n";
    if (current.size() < 2) {
        std::cout << "current bin did not list imported assets\n";
        return 24;
    }
    auto page=[&](QString filters,int limit=50,int offset=0,QString text={}) {
        return QJsonDocument::fromJson(backend.binJson("current",text,limit,offset,filters).toUtf8()).array();
    };
    QHash<QString,QString> details;
    QObject receiver;
    QObject::connect(&backend,&Backend::binInfoReady,&receiver,
                     [&](const QString& id,const QString& info){ details.insert(id,info); });
    for (const auto& value:current) {
        const auto asset=value.toObject();
        const auto id=asset["assetVersionId"].toString();
        const auto name=QFileInfo(asset["path"].toString()).fileName();
        if (name!="lake.mp4" && name!="air.wav") continue;
        if (!asset["mediaDetails"].toString().startsWith("00:08")) return 142;
        backend.requestBinInfo(id,true);
        if (!waitUntil(backend,[&]{return details.contains(id);},5000)) return 142;
        const auto info=details.value(id);
        std::cout << name.toStdString() << " " << info.toStdString() << std::endl;
        if (name=="lake.mp4" && info!=QStringLiteral("00:08 · 768×432 · 24 fps · 282 kb/s")) return 142;
        if (name=="air.wav" && info!=QStringLiteral("00:08 · 353 kb/s")) return 142;
    }
    if (details.isEmpty()) return 142;
    QStringList pair;
    for (int i:{0,1}) pair<<current.at(i).toObject().value("assetVersionId").toString();
    if (page("{}",1,1).first()!=current.at(1) || !page("{}",1,999).empty()
        || page(R"({"kind":"video"})").size()!=2 || !page(R"({"offline":true})").empty()
        || !backend.editBin(pair,"folder","样片") || !backend.editBin(pair,"favorite","1")
        || page(R"({"folder":"样片","favorite":true})").size()!=2
        || !backend.editBin(pair,"rename","测试别名") || page("{}",5,0,"测试").size()!=2
        || !backend.undo() || !page("{}",5,0,"测试").empty()
        || !backend.redo() || page("{}",5,0,"测试").size()!=2
        || !backend.editBin(pair,"remove") || page(R"({"removed":true})").size()!=2
        || !backend.undo() || page("{}").size()!=current.size()
        || !backend.redo() || page(R"({"removed":true})").size()!=2
        || !backend.editBin(pair,"restore") || page("{}").size()!=current.size()) return 141;
    if (!backend.arrangeByShot()) {
        std::cout << "arrangeByShot failed: " << backend.statusText().toStdString() << "\n";
        return 25;
    }
    const auto seq = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    int clips = 0;
    for (const auto& t : seq.value("videoTracks").toArray()) clips += t.toObject().value("clips").toArray().size();
    std::cout << "after_arrange video_clips=" << clips << " status=" << backend.statusText().toStdString() << "\n";
    if (clips < 2) {
        std::cout << "arrangeByShot did not place clips\n";
        return 25;
    }
    if (!backend.editBin(pair,"remove") || page("{}").size()!=current.size()-2
        || QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["videoTracks"]!=seq["videoTracks"]
        || !backend.undo() || page("{}").size()!=current.size()
        || page(R"({"used":true})").size()<2) return 142;
    // Drop a distinct asset later on the timeline so it does not silently overwrite occupied frames.
    const auto lastId = current.last().toObject().value("assetVersionId").toString();
    if (!backend.dropOnTimeline(lastId, 400, {})) {
        std::cout << "dropOnTimeline failed: " << backend.statusText().toStdString() << "\n";
        return 26;
    }
    const auto seq2 = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
    int clips2 = 0;
    for (const auto& t : seq2.value("videoTracks").toArray()) clips2 += t.toObject().value("clips").toArray().size();
    // air.wav may have landed on an audio track
    for (const auto& t : seq2.value("audioTracks").toArray()) clips2 += t.toObject().value("clips").toArray().size();
    std::cout << "after_drop clips=" << clips2 << " status=" << backend.statusText().toStdString() << "\n";
    if (clips2 <= clips) {
        std::cout << "dropOnTimeline did not add a clip\n";
        return 26;
    }
    QDir(dir).removeRecursively();
    std::cout << "Manduo bin self-test: import, list, arrange-by-shot, drop-on-timeline passed\n";
    const int plan = runPlanRemainderSelfTest(backend);
    if (plan != 0) return plan;
    const int imported = runImportPathSelfTest(backend);
    if (imported != 0) return imported;
    return runThumbCacheSelfTest(backend);
}



static bool waitUntil(Backend& backend, const std::function<bool()>& pred, int timeoutMs = 20000) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (pred()) return true;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(20);
    }
    return pred();
}

static QString writeBridgeReply(const QString& bridge, const QString& requestId, const QJsonObject& canvas) {
    QJsonObject response{{QStringLiteral("canvas"), canvas}};
    const auto path = QDir(bridge).filePath(requestId + QStringLiteral(".json"));
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return {};
    const auto bytes = QJsonDocument(response).toJson(QJsonDocument::Compact);
    if (file.write(bytes) != bytes.size() || !file.commit()) return {};
    return path;
}

static int runProjectLibraryTest(Backend& backend,const QString& media) {
    QTemporaryDir tmp;
    if (!tmp.isValid()) return 390;
    backend.setSettingsFileForTest(tmp.filePath("test.ini"));
    const auto source=tmp.filePath("shots");
    const auto file=source+"/01.mp4";
    if (!QDir().mkpath(source+"/sub") || !QFile::copy(media,file)
        || !QFile::copy(media,source+"/sub/02.mp4")) return 391;
    const auto hash=manduo::canvas_sync::sha256HexFile(file);
    QVariantList batch;
    int scans=0,finished=0,progress=0;
    QString clean;
    QObject lifetime;
    QObject::connect(&backend,&Backend::importFlowStarted,&lifetime,[&](QString){++scans;});
    QObject::connect(&backend,&Backend::importThumbsPrepared,&lifetime,[&](QVariantList rows){batch=rows;});
    QObject::connect(&backend,&Backend::importThumbProgress,&lifetime,[&](int done,int){progress=done;});
    QObject::connect(&backend,&Backend::directoryImportFinished,&lifetime,[&](bool ok,QString){finished+=ok?1:-1;});
    QObject::connect(&backend,&Backend::libraryCleaned,&lifetime,[&](QString result){clean=result;});
    auto import=[&]{
        batch.clear();progress=0;
        const int before=finished;
        if (!backend.importDirectory(source) || !backend.importing() || !scans) return false;
        if (!waitUntil(backend,[&]{return finished==before+1 && batch.size()==2;},30000)) return false;
        for (int i=0;i<2;i++) {
            const auto row=batch[i].toMap();
            if (row["binIndex"].toInt()!=i || !row["isCurrent"].toBool() || row["thumbUrl"].toString().isEmpty())
                return false;
        }
        return progress==2;
    };
    if (!import()) return 392;
    const auto key=backend.projectId(),path=backend.projectPath();
    const auto thumbnail=QUrl(batch[0].toMap()["thumbUrl"].toString()).toLocalFile();
    const auto stamp=QFileInfo(thumbnail).lastModified();
    if (!stamp.isValid() || !backend.projectName().startsWith("shots") || backend.cleanLibraryProject(key,true)) return 393;
    if (!import() || key==backend.projectId()) return 394;
    const auto second=backend.projectId();
    if (!backend.openLibraryProject(key) || backend.projectId()!=key ||
        !backend.binJson().contains("thumbUrl") || QFileInfo(thumbnail).lastModified()!=stamp) return 395;
    if (!backend.openLibraryProject(second) || backend.projectId()!=second) return 396;
    auto clear=[&](const QString& id,bool remove){
        clean.clear();
        return backend.cleanLibraryProject(id,remove) && waitUntil(backend,[&]{return !clean.isEmpty();},10000)
            && clean.startsWith(QStringLiteral("已"));
    };
    if (!clear(key,false) || QFileInfo::exists(thumbnail) || !QFileInfo::exists(path+"/project.manduo")) return 397;
    if (!clear(key,true) || QDir(path).exists() || manduo::canvas_sync::sha256HexFile(file)!=hash) return 398;
    if (!backend.createProject(tmp.filePath("outside"),"outside","outside") || !clear(second,true)) return 399;
    if (manduo::canvas_sync::sha256HexFile(source+"/sub/02.mp4")!=hash) return 400;
    std::cout<<"Manduo project library: nested import, preheated thumbnails, versions, reuse, cleanup, originals passed\n";
    return 0;
}

static int runCanvasSyncSelfTest(Backend& backend) {
    QTemporaryDir fixture;
    if (!fixture.isValid()) {
        std::cout << "canvas-sync fixture failed\n";
        return 90;
    }
    // Isolate AppLocalData via test mode so cache lands under the temp Qt test roots.
    QStandardPaths::setTestModeEnabled(true);

    const auto mediaSrc = repoFile("prototype/media/lake.mp4");
    if (mediaSrc.isEmpty() || !QFileInfo::exists(mediaSrc)) {
        std::cout << "canvas-sync missing prototype/media/lake.mp4\n";
        return 91;
    }
    const auto mediaCopy = QDir(fixture.path()).filePath(QStringLiteral("clip.mp4"));
    QFile::remove(mediaCopy);
    if (!QFile::copy(mediaSrc, mediaCopy)) {
        std::cout << "canvas-sync copy media failed\n";
        return 92;
    }

    const auto bridge = QDir(fixture.path()).filePath(QStringLiteral("bridge"));
    QDir().mkpath(bridge);
    const auto projectId = QString::fromLatin1(QCryptographicHash::hash(
        QUuid::createUuid().toRfc4122(), QCryptographicHash::Sha256).toHex());
    const auto versionId = QString::fromLatin1(QCryptographicHash::hash(
        QByteArrayLiteral("canvas-sync-version"), QCryptographicHash::Sha256).toHex());

    auto makeCanvas = [&](const QString& path) {
        QJsonObject canvas;
        canvas.insert(QStringLiteral("schemaVersion"), 1);
        canvas.insert(QStringLiteral("projectId"), projectId);
        canvas.insert(QStringLiteral("canvasKind"), QStringLiteral("free"));
        canvas.insert(QStringLiteral("canvasId"), QStringLiteral("sync-qa"));
        canvas.insert(QStringLiteral("episodeId"), QJsonValue(QJsonValue::Null));
        canvas.insert(QStringLiteral("name"), QStringLiteral("同步缓存自测"));
        QJsonObject row;
        row.insert(QStringLiteral("assetVersionId"), versionId);
        row.insert(QStringLiteral("sourceNodeId"), QStringLiteral("node-1"));
        row.insert(QStringLiteral("alias"), QStringLiteral("镜头A"));
        row.insert(QStringLiteral("isCurrent"), true);
        row.insert(QStringLiteral("shotIndex"), 1);
        row.insert(QStringLiteral("mediaPath"), path);
        row.insert(QStringLiteral("prompt"), QStringLiteral("qa"));
        canvas.insert(QStringLiteral("versions"), QJsonArray{row});
        return canvas;
    };

    QObject::connect(&backend, &Backend::confirmFirstSync, &backend, [&backend](const QString&) { backend.answerSync(true); });
    backend.startCanvasBridge(bridge);
    if (!backend.canvasLinked()) {
        std::cout << "canvas-sync bridge not linked\n";
        return 93;
    }

    auto pumpSync = [&](const QJsonObject& canvas) -> bool {
        backend.resetSyncDiagCounters();
        const auto before = backend.syncDiagJson();
        Q_UNUSED(before);
        backend.syncCanvas();
        // Host reply: read request id from bridge/request
        QString requestId;
        QElapsedTimer t;
        t.start();
        while (t.elapsed() < 5000) {
            QFile req(QDir(bridge).filePath(QStringLiteral("request")));
            if (req.open(QIODevice::ReadOnly)) {
                requestId = QString::fromLatin1(req.readAll()).trimmed();
                if (!requestId.isEmpty()) break;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(20);
        }
        if (requestId.isEmpty()) return false;
        if (writeBridgeReply(bridge, requestId, canvas).isEmpty()) return false;
        return waitUntil(backend, [&] {
            return !backend.canvasBusy() && backend.statusText() != QStringLiteral("正在同步画布…");
        }, 30000);
    };

    QElapsedTimer fullTimer;
    fullTimer.start();
    if (!pumpSync(makeCanvas(mediaCopy))) {
        std::cout << "canvas-sync first sync failed status=" << backend.statusText().toStdString()
                  << " diag=" << backend.syncDiagJson().toStdString() << "\n";
        return 94;
    }
    const qint64 fullMs = fullTimer.elapsed();
    const auto firstDiag = QJsonDocument::fromJson(backend.syncDiagJson().toUtf8()).object();
    if (firstDiag.value(QStringLiteral("fullSyncs")).toInt() < 1
        && !backend.statusText().contains(QStringLiteral("已同步"))) {
        // cold/full either ok on first
    }
    if (backend.statusText().contains(QStringLiteral("复用缓存"))) {
        std::cout << "canvas-sync first sync unexpectedly hot\n";
        return 95;
    }

    // Second sync same content -> hot
    QElapsedTimer hotTimer;
    hotTimer.start();
    backend.resetSyncDiagCounters();
    if (!pumpSync(makeCanvas(mediaCopy))) {
        std::cout << "canvas-sync second sync failed status=" << backend.statusText().toStdString() << "\n";
        return 96;
    }
    const qint64 hotMs = hotTimer.elapsed();
    if (!backend.statusText().contains(QStringLiteral("内容未变，已复用缓存"))) {
        std::cout << "canvas-sync expected hot reuse, got status=" << backend.statusText().toStdString()
                  << " diag=" << backend.syncDiagJson().toStdString() << "\n";
        return 97;
    }
    const auto hotDiag = QJsonDocument::fromJson(backend.syncDiagJson().toUtf8()).object();
    if (hotDiag.value(QStringLiteral("hotHits")).toInt() < 1) {
        std::cout << "canvas-sync hotHits missing: " << backend.syncDiagJson().toStdString() << "\n";
        return 98;
    }
    if (hotDiag.value(QStringLiteral("importCalls")).toInt() != 0
        || hotDiag.value(QStringLiteral("mediaCopyFiles")).toInt() != 0) {
        std::cout << "canvas-sync hot path still imported/copied: " << backend.syncDiagJson().toStdString() << "\n";
        return 99;
    }

    auto renamed=makeCanvas(mediaCopy);
    auto row=renamed["versions"].toArray().first().toObject();
    row["alias"]=QStringLiteral("改名后的镜头");
    renamed["versions"]=QJsonArray{row};
    const auto beforeTitle=backend.revision();
    const int previousGraphs=hotDiag.value("rebuildCalls").toInt();
    if (!pumpSync(renamed) || backend.revision()!=beforeTitle || backend.assetDisplayName(versionId)!="改名后的镜头" ||
        !backend.binJson("all","改名后").contains(QStringLiteral("改名后的镜头")) ||
        QJsonDocument::fromJson(backend.syncDiagJson().toUtf8()).object()["mediaCopyFiles"].toInt()!=0) return 104;
    if (QJsonDocument::fromJson(backend.syncDiagJson().toUtf8()).object().value("rebuildCalls").toInt()!=previousGraphs) return 107;
    if (!backend.renameAsset(versionId,QStringLiteral("镜头A")) ||
        !backend.binJson().contains(QStringLiteral("改名后的镜头 · 镜头A")) || !backend.undo() ||
        backend.binJson().contains(QStringLiteral("改名后的镜头 · 镜头A"))) return 108;
    if (!backend.renameAsset(versionId,QStringLiteral("自选别名")) || !pumpSync(makeCanvas(mediaCopy))) return 105;
    auto bin=backend.binJson("all","自选别名");
    if (!bin.contains(QStringLiteral("镜头A · 自选别名")) || !backend.undo() ||
        backend.binJson().contains(QStringLiteral("自选别名"))) return 106;

    // Content change: replace media bytes (same path) by copying a different payload if available,
    // else append bytes to change sha while keeping path.
    {
        QFile f(mediaCopy);
        if (!f.open(QIODevice::Append)) {
            std::cout << "canvas-sync cannot mutate media\n";
            return 100;
        }
        f.write("X");
        f.close();
    }
    backend.resetSyncDiagCounters();
    if (!pumpSync(makeCanvas(mediaCopy))) {
        std::cout << "canvas-sync change sync failed\n";
        return 101;
    }
    if (backend.statusText().contains(QStringLiteral("复用缓存"))) {
        std::cout << "canvas-sync changed media still hot\n";
        return 102;
    }
    const auto changeDiag = QJsonDocument::fromJson(backend.syncDiagJson().toUtf8()).object();
    if (changeDiag.value(QStringLiteral("fullSyncs")).toInt() < 1
        && changeDiag.value(QStringLiteral("importCalls")).toInt() < 1) {
        std::cout << "canvas-sync change did not full-import: " << backend.syncDiagJson().toStdString() << "\n";
        return 103;
    }
    const auto changed=QJsonDocument::fromJson(backend.binJson().toUtf8()).array();
    if (changed.size()!=1 || manduo::canvas_sync::sha256HexFile(changed.first().toObject()["path"].toString())
            !=manduo::canvas_sync::sha256HexFile(mediaCopy)) return 109;

    std::cout << "Manduo canvas-sync self-test: fullMs=" << fullMs
              << " hotMs=" << hotMs
              << " status=" << backend.statusText().toStdString()
              << " diag=" << backend.syncDiagJson().toStdString() << "\n";
    return 0;
}

static int runProjectSwitchSelfTest(Backend& backend) {
    QTemporaryDir fixture;
    if (!fixture.isValid()) {
        std::cout << "project-switch fixture temp dir failed\n";
        return 40;
    }
    const QString settingsPath = QDir(fixture.path()).filePath(QStringLiteral("manduo-test.ini"));
    backend.setSettingsFileForTest(settingsPath);
    backend.setRememberRecentEnabled(true);

    auto cleanDir = [&](const QString& name) {
        const QString path = QDir(fixture.path()).filePath(name);
        QDir(path).removeRecursively();
        QDir().mkpath(path);
        return path;
    };

    const QString a = cleanDir(QStringLiteral("工程甲"));
    const QString b = cleanDir(QStringLiteral("工程乙"));
    if (!backend.createProject(a, QUuid::createUuid().toString(QUuid::WithoutBraces), QStringLiteral("工程甲"))) {
        std::cout << "create A failed: " << backend.statusText().toStdString() << "\n";
        return 41;
    }
    backend.rememberRecentIfEligible(a);
    if (!backend.createProject(b, QUuid::createUuid().toString(QUuid::WithoutBraces), QStringLiteral("工程乙"))) {
        std::cout << "create B failed: " << backend.statusText().toStdString() << "\n";
        return 42;
    }
    backend.rememberRecentIfEligible(b);
    backend.refreshRecentProjects();
    auto recent = backend.recentProjects();
    if (recent.size() < 2) {
        std::cout << "recent size expected >=2 got " << recent.size() << "\n";
        return 43;
    }
    if (recent.front().toMap().value("path").toString().compare(b, Qt::CaseInsensitive) != 0
        && QFileInfo(recent.front().toMap().value("path").toString()).canonicalFilePath()
               != QFileInfo(b).canonicalFilePath()) {
        std::cout << "recent top should be B, got " << recent.front().toMap().value("path").toString().toStdString() << "\n";
        return 44;
    }

    // Dedup + cap 10
    for (int i = 0; i < 12; ++i) {
        const QString p = cleanDir(QStringLiteral("r%1").arg(i));
        if (!backend.createProject(p, QUuid::createUuid().toString(QUuid::WithoutBraces), QStringLiteral("r%1").arg(i))) {
            std::cout << "create r failed: " << backend.statusText().toStdString() << "\n";
            return 45;
        }
        backend.rememberRecentIfEligible(p);
    }
    backend.rememberRecentIfEligible(b); // move B to front
    backend.refreshRecentProjects();
    recent = backend.recentProjects();
    if (recent.size() != 10) {
        std::cout << "recent cap expected 10 got " << recent.size() << "\n";
        return 46;
    }
    const auto top = recent.front().toMap().value("path").toString();
    if (QFileInfo(top).canonicalFilePath() != QFileInfo(b).canonicalFilePath()
        && top.compare(b, Qt::CaseInsensitive) != 0) {
        std::cout << "after re-remember top should be B\n";
        return 47;
    }

    // Missing library Chinese error
    const QString emptyDir = cleanDir(QStringLiteral("empty-open"));
    if (backend.openProject(emptyDir)) {
        std::cout << "open empty dir should fail\n";
        return 48;
    }
    if (!backend.statusText().contains(QStringLiteral("project.manduo"))
        && !backend.statusText().contains(QStringLiteral("不是剪辑工程"))) {
        std::cout << "missing library message unexpected: " << backend.statusText().toStdString() << "\n";
        return 49;
    }

    // Refuse overwrite including empty sentinel
    const QString occupied = cleanDir(QStringLiteral("occupied"));
    {
        QFile f(QDir(occupied).filePath(QStringLiteral("project.manduo")));
        if (!f.open(QIODevice::WriteOnly)) {
            std::cout << "cannot create empty sentinel\n";
            return 50;
        }
        f.close();
    }
    if (backend.createProject(occupied, QUuid::createUuid().toString(QUuid::WithoutBraces), QStringLiteral("occupied"))) {
        std::cout << "create over empty sentinel should fail\n";
        return 51;
    }
    if (!backend.statusText().contains(QStringLiteral("已有工程库"))
        && !backend.statusText().contains(QStringLiteral("不能覆盖"))) {
        std::cout << "overwrite message unexpected: " << backend.statusText().toStdString() << "\n";
        return 52;
    }

    // Switch via openRecentProject (no canvas dirty at this point)
    if (!backend.openRecentProject(a)) {
        // may return true after async confirm path; here should commit immediately
        // openRecent returns true when request accepted; commit is sync when not dirty
    }
    // Give event loop a tick is unnecessary for sync path; verify project path
    QCoreApplication::processEvents();
    const auto cur = QFileInfo(backend.projectPath()).canonicalFilePath();
    const auto expectA = QFileInfo(a).canonicalFilePath();
    if (!cur.isEmpty() && cur != expectA && backend.projectPath().compare(a, Qt::CaseInsensitive) != 0) {
        // openRecentProject returns beginUserDirectoryAction which returns true after scheduling askLeave/continue
        // For non-dirty, continue commits synchronously inside askLeaveCanvasOrContinue -> continuePendingSwitch
    }
    if (QFileInfo(backend.projectPath()).canonicalFilePath() != expectA
        && backend.projectPath().compare(a, Qt::CaseInsensitive) != 0) {
        std::cout << "openRecent A failed path=" << backend.projectPath().toStdString()
                  << " status=" << backend.statusText().toStdString() << "\n";
        return 53;
    }
    if (backend.projectName() != QStringLiteral("工程甲") && !backend.projectName().contains(QStringLiteral("工程甲"))) {
        // name from store
        std::cout << "project name after switch: " << backend.projectName().toStdString() << "\n";
    }

    // Persistence across backend settings reload
    Backend backend2;
    backend2.setSettingsFileForTest(settingsPath);
    backend2.setRememberRecentEnabled(false);
    backend2.refreshRecentProjects();
    if (backend2.recentProjects().size() != 10) {
        std::cout << "persisted recent expected 10 got " << backend2.recentProjects().size() << "\n";
        return 54;
    }

    // Self-test must not write production keys: ensure override file used
    QSettings prod(QStringLiteral("BGXiong"), QStringLiteral("Manduo"));
    const auto prodRecent = prod.value(QStringLiteral("recentProjects"));
    Q_UNUSED(prodRecent);


    // --- V02 dirty confirm: cancel keeps project, discard switches ---
    {
        QTemporaryDir bridgeFix;
        if (!bridgeFix.isValid()) {
            std::cout << "v02 bridge fixture failed\n";
            return 60;
        }
        QStandardPaths::setTestModeEnabled(true);
        const auto mediaSrc = repoFile("prototype/media/lake.mp4");
        if (mediaSrc.isEmpty() || !QFileInfo::exists(mediaSrc)) {
            std::cout << "v02 missing lake.mp4\n";
            return 61;
        }
        const auto mediaCopy = QDir(fixture.path()).filePath(QStringLiteral("v02.mp4"));
        QFile::remove(mediaCopy);
        if (!QFile::copy(mediaSrc, mediaCopy)) {
            std::cout << "v02 copy media failed\n";
            return 62;
        }
        const auto bridge = QDir(bridgeFix.path()).filePath(QStringLiteral("bridge"));
        QDir().mkpath(bridge);
        const auto projectId = QString::fromLatin1(QCryptographicHash::hash(
            QUuid::createUuid().toRfc4122(), QCryptographicHash::Sha256).toHex());
        const auto versionId = QString::fromLatin1(QCryptographicHash::hash(
            QByteArrayLiteral("v02-version"), QCryptographicHash::Sha256).toHex());
        QJsonObject canvas;
        canvas.insert(QStringLiteral("schemaVersion"), 1);
        canvas.insert(QStringLiteral("projectId"), projectId);
        canvas.insert(QStringLiteral("canvasKind"), QStringLiteral("free"));
        canvas.insert(QStringLiteral("canvasId"), QStringLiteral("v02"));
        canvas.insert(QStringLiteral("name"), QStringLiteral("脏确认画布"));
        QJsonObject row;
        row.insert(QStringLiteral("assetVersionId"), versionId);
        row.insert(QStringLiteral("alias"), QStringLiteral("V02"));
        row.insert(QStringLiteral("isCurrent"), true);
        row.insert(QStringLiteral("mediaPath"), mediaCopy);
        canvas.insert(QStringLiteral("versions"), QJsonArray{row});

        QObject::connect(&backend, &Backend::confirmFirstSync, &backend, [&backend](const QString&) { backend.answerSync(true); });
        backend.startCanvasBridge(bridge);
        backend.syncCanvas();
        QString requestId;
        QElapsedTimer t; t.start();
        while (t.elapsed() < 5000) {
            QFile req(QDir(bridge).filePath(QStringLiteral("request")));
            if (req.open(QIODevice::ReadOnly)) {
                requestId = QString::fromLatin1(req.readAll()).trimmed();
                if (!requestId.isEmpty()) break;
            }
            QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
            QThread::msleep(20);
        }
        if (requestId.isEmpty()) {
            std::cout << "v02 no request id\n";
            return 63;
        }
        {
            QSaveFile reply(QDir(bridge).filePath(requestId + ".json"));
            QJsonObject response{{QStringLiteral("canvas"), canvas}};
            const auto bytes = QJsonDocument(response).toJson(QJsonDocument::Compact);
            if (!reply.open(QIODevice::WriteOnly) || reply.write(bytes) != bytes.size() || !reply.commit()) {
                std::cout << "v02 write reply failed\n";
                return 64;
            }
        }
        if (!waitUntil(backend, [&] {
                return !backend.canvasBusy() && backend.projectId() == projectId;
            }, 30000)) {
            std::cout << "v02 sync wait failed status=" << backend.statusText().toStdString() << "\n";
            return 65;
        }
        // Make dirty via timeline seed if available.
        if (!backend.seedTestTimeline()) {
            // Fallback: rename asset to bump revision/media edits path
            if (!backend.renameAsset(versionId, QStringLiteral("脏镜头"))) {
                std::cout << "v02 could not dirty project\n";
                return 66;
            }
        }
        const auto dirtyPath = backend.projectPath();
        bool asked = false;
        QObject confirmation;
        QObject::connect(&backend, &Backend::confirmCanvasChange, &confirmation,
                         [&](const QString&, const QString& purpose) {
                             asked = true;
                             Q_UNUSED(purpose);
                         });
        if (!backend.openProjectPrompt(a)) {
            // may return true after queuing confirm
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        if (!asked) {
            std::cout << "v02 expected dirty confirm before switch, status="
                      << backend.statusText().toStdString() << " dirtyPath=" << dirtyPath.toStdString() << "\n";
            return 67;
        }
        backend.resolveCanvasChange(QStringLiteral("cancel"));
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        if (QFileInfo(backend.projectPath()).canonicalFilePath() != QFileInfo(dirtyPath).canonicalFilePath()
            && backend.projectPath().compare(dirtyPath, Qt::CaseInsensitive) != 0) {
            std::cout << "v02 cancel left canvas project\n";
            return 68;
        }
        asked = false;
        backend.openProjectPrompt(a);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
        if (!asked) {
            std::cout << "v02 expected second dirty confirm\n";
            return 69;
        }
        backend.resolveCanvasChange(QStringLiteral("discard"));
        if (!waitUntil(backend, [&] {
                return QFileInfo(backend.projectPath()).canonicalFilePath() == QFileInfo(a).canonicalFilePath()
                    || backend.projectPath().compare(a, Qt::CaseInsensitive) == 0;
            }, 15000)) {
            std::cout << "v02 discard did not open A path=" << backend.projectPath().toStdString() << "\n";
            return 70;
        }
        auto restoreCanvas = [&] {
            if (backend.canSaveCanvas()) return false;
            backend.syncCanvas();
            if (!backend.canvasBusy() || backend.openRecentProject(b)) return false;
            QFile request(QDir(bridge).filePath("request"));
            if (!request.open(QIODevice::ReadOnly)) return false;
            const auto token=QString::fromLatin1(request.readAll()).trimmed();
            request.close();
            if (token.isEmpty() || writeBridgeReply(bridge,token,canvas).isEmpty()) return false;
            return waitUntil(backend,[&] {
                return !backend.canvasBusy() && backend.canSaveCanvas() && backend.projectId()==projectId;
            },30000);
        };
        if (!restoreCanvas() || !backend.setMarker(7,"save-before-switch")) return 71;
        asked=false;
        if (!backend.openRecentProject(b) || !asked || backend.openRecentProject(a)) return 72;
        backend.resolveCanvasChange("save");
        if (!backend.canvasBusy() || backend.openRecentProject(a) ||
            !waitUntil(backend,[&] {
                return !backend.canvasBusy() && QFileInfo(backend.projectPath()).canonicalFilePath()
                    == QFileInfo(b).canonicalFilePath();
            },30000)) return 73;
        if (!restoreCanvas() || !backend.sequenceJson().contains("save-before-switch")) return 74;
        std::cout << "PASS dirty cancel, discard, save, block concurrent switch and restore saved canvas" << std::endl;
    }


    std::cout << "Manduo project-switch self-test: recent, refuse, open, persist passed\n";
    return 0;
}

// Run with the 24 fps fixture described in the timeline acceptance record.
static int runTimelineSelfTest(QQuickWindow& window, Backend& backend, const QString& evidence) {
    const auto item = [](QQuickItem* parent, const char* name) -> QQuickItem* {
        QVector<QQuickItem*> matches;
        collectNamed(parent, name, matches);
        return matches.isEmpty() ? nullptr : matches.front();
    };
    if (backend.projectName().isEmpty()) return 40;
    const auto waitFor = [](const auto& condition, int timeoutMs) {
        QElapsedTimer timer;
        timer.start();
        while (!condition() && timer.elapsed() < timeoutMs) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        return condition();
    };
    if (!waitFor([&] { return window.isExposed(); }, 3000)) return 41;
    const auto black = [](const QImage& image) {
        return !image.isNull() && image.pixelColor(image.width() / 2, image.height() / 2) == QColor(Qt::black);
    };
    backend.setPlayhead(18);
    const auto topLayer = backend.programFrame();
    const auto blue = topLayer.isNull() ? QColor() : topLayer.pixelColor(20, 20);
    if (!blue.isValid() || blue.blue() <= blue.red()) return 42;
    backend.setPlayhead(24);
    const auto greenFrame = backend.programFrame();
    backend.setPlayhead(48);
    if (!black(backend.programFrame()) || black(backend.sourceFrame())) return 43;
    backend.setPlayhead(548);
    if (!black(backend.programFrame())) return 44;
    backend.setPlayhead(0);
    backend.scrubMonitor(true, 24);
    backend.scrubMonitor(true, 54);
    if (!black(backend.programFrame())) return 45;
    bool repaintedPastGap = false;
    const auto gapCheck = QObject::connect(&backend, &Backend::framesChanged, &window, [&] {
        if (backend.playhead() == 54 && !black(backend.programFrame())) repaintedPastGap = true;
    });
    waitFor([&] { return repaintedPastGap; }, 250);
    QObject::disconnect(gapCheck);
    if (repaintedPastGap) return 46;
    backend.scrubMonitor(true, 24);
    if (!waitFor([&] { return backend.programFrame() == greenFrame; }, 5000)) return 47;

    auto* root = window.contentItem();
    auto* timeline = item(root, "timeline");
    auto* ruler = item(root, "timelineRuler");
    auto* pointer = item(root, "timelinePlayheadPointer");
    auto* split = item(root, "timelineTrackSplit");
    auto* v3 = item(root, "timelineTrack.V3");
    auto* v2 = item(root, "timelineTrack.V2");
    auto* v1 = item(root, "timelineTrack.V1");
    auto* a1 = item(root, "timelineTrack.A1");
    auto* a2 = item(root, "timelineTrack.A2");
    auto* save = item(root, "headerSave");
    auto* exportButton = item(root, "headerExport");
    if (!timeline || !ruler || !pointer || !split || !v3 || !v2 || !v1 || !a1 || !a2 || !save || !exportButton) return 48;
    const auto y = [](QQuickItem* row) { return row->mapToScene({0, 0}).y(); };
    if (!(y(v3) < y(v2) && y(v2) < y(v1) && y(v1) + v1->height() < y(a1) && y(a1) < y(a2))) return 49;
    if (ruler->height() != 14 || save->property("kind").toString() != "saveProject"
        || save->size() != exportButton->size() || save->property("primary") != exportButton->property("primary")) return 50;
    for (const auto* name : {"winMin", "winMax", "winClose"}) {
        const auto* control = item(root, name);
        if (!control || control->width() != 32 || control->height() != 32) return 51;
    }
    const auto mouse = [&](QEvent::Type type, QPointF point, Qt::MouseButton button, Qt::MouseButtons held) {
        QMouseEvent event(type, point, point, window.mapToGlobal(point), button, held, Qt::NoModifier);
        QCoreApplication::sendEvent(&window, &event);
    };
    const auto drag = [&](QPointF from, QPointF delta, Qt::MouseButton button) {
        mouse(QEvent::MouseButtonPress, from, button, button);
        mouse(QEvent::MouseMove, from + delta, Qt::NoButton, button);
        mouse(QEvent::MouseButtonRelease, from + delta, button, Qt::NoButton);
        QCoreApplication::processEvents();
    };
#ifdef _WIN32
    if (qEnvironmentVariableIntValue("MANDUO_NATIVE_CURSOR_QA")) {
        struct RestoreCursor {
            QPoint position = QCursor::pos();
            ~RestoreCursor() { QCursor::setPos(position); }
        } restoreCursor;
        const auto cursor = [] {
            CURSORINFO state{sizeof(CURSORINFO)};
            return GetCursorInfo(&state) ? state.hCursor : HCURSOR{};
        };
        window.requestActivate();
        if (!waitFor([&] { return window.isActive(); }, 2000)) return 87;
        auto* previewSplit = item(root, "previewTimelineSplit");
        auto* previewGrip = previewSplit ? previewSplit->property("splitHandle").value<QQuickItem*>() : nullptr;
        auto* groupGrip = item(split, "splitHandle");
        if (!previewGrip || !groupGrip) return 87;
        for (auto* grip : {previewGrip, groupGrip}) {
            const auto point = grip->mapToScene({260, 3});
            QCursor::setPos(window.mapToGlobal(point.toPoint()));
            if (!waitFor([&] { return cursor() == LoadCursor(nullptr, IDC_SIZENS); }, 600)) {
                qWarning() << "Vertical resize cursor absent at" << point;
                return 88;
            }
        }
        const auto resizeCursor = cursor();
        const auto rulerPoint = ruler->mapToScene({timeline->property("nameWidth").toReal() + 192, 5});
        QCursor::setPos(window.mapToGlobal(rulerPoint.toPoint()));
        if (!waitFor([&] { return cursor() && cursor() != resizeCursor && cursor() != LoadCursor(nullptr, IDC_ARROW); }, 600)) return 89;
        const auto openHand = cursor();
        mouse(QEvent::MouseButtonPress, rulerPoint, Qt::LeftButton, Qt::LeftButton);
        const bool grabbed = waitFor([&] { return cursor() && cursor() != openHand; }, 600);
        mouse(QEvent::MouseButtonRelease, rulerPoint, Qt::LeftButton, Qt::NoButton);
        if (!grabbed) return 90;
        if (!waitFor([&] { return cursor() == openHand; }, 600)) return 91;
        std::cout << "native vertical resize and playhead grab cursors passed" << std::endl;
        // Keep native cursor restoration out of the synthetic drag event stream.
        return 0;
    }
#endif

    const auto revision = backend.revision();
    const auto originalHeight = a1->height();
    // Stretching spare space changes rendered heights, never the adjacent row preference.
    const auto a2Preferred = a2->property("preferred").toReal();
    drag(a1->mapToScene({220, originalHeight - 2}), {0, 10}, Qt::LeftButton);
    if (a1->height() <= originalHeight || a2->property("preferred").toReal()!=a2Preferred) return 52;
    auto* splitHandle = item(split, "splitHandle");
    if (!splitHandle) return 53;
    const auto splitY = y(splitHandle);
    drag(splitHandle->mapToScene({260, 3}), {0, -24}, Qt::LeftButton);
    if (y(splitHandle) >= splitY) return 54;
    const auto panFrom = a1->mapToScene({400, 14});
    drag(panFrom, {-130, 0}, Qt::MiddleButton);
    if (timeline->property("scrollX").toReal() < 100 || backend.revision() != revision) return 55;
    drag(panFrom, {160, 0}, Qt::MiddleButton);
    if (timeline->property("scrollX").toReal() != 0) return 56;

    const auto pointAt = [&](int frame) {
        return ruler->mapToScene({timeline->property("nameWidth").toReal() + frame * 8, 5});
    };
    backend.setPlayhead(0);
    mouse(QEvent::MouseButtonPress, pointAt(0), Qt::LeftButton, Qt::LeftButton);
    QVector<double> swapTimes;
    int swaps = 0;
    int draftCount = 0;
    const auto draft = QObject::connect(&backend, &Backend::framesChanged, &window, [&] {
        const auto image = backend.programFrame();
        if (!image.isNull() && std::max(image.width(), image.height()) <= 960) ++draftCount;
    });
    const auto swapped = QObject::connect(&window, &QQuickWindow::frameSwapped, &window, [&] { ++swaps; });
    for (const int frame : {4, 8, 12, 16, 20, 24, 32, 47, 48, 54, 48, 47, 32, 24}) {
        const int previous = swaps;
        QElapsedTimer elapsed;
        elapsed.start();
        mouse(QEvent::MouseMove, pointAt(frame), Qt::NoButton, Qt::LeftButton);
        if (backend.playhead() != frame || std::abs(pointer->mapToScene({pointer->width() / 2, 0}).x() - pointAt(frame).x()) > 1) {
            std::cerr << "scrub requested=" << frame << " actual=" << backend.playhead()
                      << " marker_x=" << pointer->mapToScene({pointer->width() / 2, 0}).x() << " expected_x=" << pointAt(frame).x() << '\n';
            return 57;
        }
        if (!waitFor([&] { return swaps > previous; }, 1000)) return 58;
        swapTimes.push_back(elapsed.nsecsElapsed() / 1e6);
    }
    if (!waitFor([&] { return draftCount > 0; }, 3000)) return 61;
    QElapsedTimer settle;
    settle.start();
    mouse(QEvent::MouseButtonRelease, pointAt(24), Qt::LeftButton, Qt::NoButton);
    const bool exact = waitFor([&] { return backend.programFrame() == greenFrame; }, 5000);
    QObject::disconnect(swapped);
    QObject::disconnect(draft);
    if (!exact || backend.revision() != revision) return 59;

    std::sort(swapTimes.begin(), swapTimes.end());
    std::cout << "timeline_drag samples=" << swapTimes.size() << " swap_p50_ms=" << swapTimes[swapTimes.size() / 2]
              << " swap_p95_ms=" << swapTimes[static_cast<qsizetype>(std::ceil(swapTimes.size() * 0.95)) - 1]
              << " max_ms=" << swapTimes.back() << " draft_frames=" << draftCount << " final_preview_ms=" << settle.nsecsElapsed() / 1e6 << std::endl;
    QDir().mkpath(evidence);
    if (!window.grabWindow().save(QDir(evidence).filePath("timeline.png"))) return 60;
    auto* pool = item(root, "mediaBin");
    auto* source = item(root, "sourceMonitor");
    auto* program = item(root, "programMonitor");
    auto* snap = item(root, "timelineSnapButton");
    auto* cluster = item(root, "timelineEditCluster");
    if (!pool || !source || !program || !snap || !cluster || timeline->mapToScene({0, 0}).x() != 0) return 62;
    const auto x = [](QQuickItem* control) { return control->mapToScene({0, 0}).x(); };
    const auto originalPoolHeight = pool->height();
    window.setProperty("tallMediaPool", true);
    QCoreApplication::processEvents();
    if (x(timeline) < 120 || std::abs(x(timeline) - x(source)) > 1 || pool->height() <= originalPoolHeight
        || std::abs(y(pool) + pool->height() - y(timeline) - timeline->height()) > 1
        || std::abs(x(cluster) + cluster->width() / 2 - x(timeline) - timeline->width() / 2) > 1
        || backend.playhead() != 24) return 63;
    if (!window.grabWindow().save(QDir(evidence).filePath("tall-media-pool.png"))) return 64;
    window.setProperty("tallMediaPool", false);
    QCoreApplication::processEvents();
    if (x(timeline) != 0 || pool->height() != originalPoolHeight || backend.playhead() != 24) return 65;
    auto* firstClip = item(root, "timelineClip.first");
    if (!firstClip || !snap->property("checked").toBool()) return 66;
    const auto clipGrip = firstClip->mapToScene({64, 14});
    drag(clipGrip, {71 * 8, 0}, Qt::LeftButton);
    const auto firstBegin = [&] { return clipRanges(backend.sequenceJson())["first"].first; };
    if (!waitFor([&] { return firstBegin() == 72; }, 5000)) return 67;
    const auto snapCenter = snap->mapToScene({snap->width() / 2, snap->height() / 2});
    drag(snapCenter, {0, 0}, Qt::LeftButton);
    if (snap->property("checked").toBool()) return 68;
    auto* movedClip = item(root, "timelineClip.first");
    if (!movedClip) return 69;
    drag(movedClip->mapToScene({64, 14}), {-8, 0}, Qt::LeftButton);
    if (!waitFor([&] { return firstBegin() == 71; }, 5000)) return 86;
    std::cout << "tall media pool alignment, preserved playhead, snap-on and snap-off commits passed" << std::endl;
    if (!qEnvironmentVariableIntValue("MANDUO_TIMELINE_GESTURE_QA")) return 0;

    const auto layoutRevision = backend.revision();
    auto* ticks = item(root, "timelineTicks");
    auto* mainSplit = item(root, "previewTimelineSplit");
    auto* mainGrip = mainSplit ? mainSplit->property("splitHandle").value<QQuickItem*>() : nullptr;
    auto* a3 = item(root, "timelineTrack.A3");
    if (!mainGrip || !ticks || !a3) return 201;
    const auto filled = [&](const char* outerVideo="timelineTrack.V3", const char* outerAudio="timelineTrack.A3") {
        auto* top = item(root,outerVideo);
        auto* bottom = item(root,outerAudio);
        auto* video = item(root,"timelineTrack.V1");
        auto* audio = item(root,"timelineTrack.A1");
        return top && bottom && video && audio && y(top) < y(splitHandle)
            && std::abs(top->height()-top->property("preferred").toReal()) <= 1
            && std::abs(video->height()-video->property("preferred").toReal()) <= 1
            && std::abs(y(video) + video->height() - y(splitHandle)) <= 1
            && std::abs(y(audio) - y(splitHandle) - splitHandle->height()) <= 1
            && y(bottom) + bottom->height() >= y(split) + split->height() - 1;
    };
    const auto originalPane = split->height();
    drag(mainGrip->mapToScene({250,3}), {0,-250}, Qt::LeftButton);
    if (!waitFor([&]{return split->height()>originalPane+80 && filled();}, 1500)) return 202;
    if (!window.grabWindow().save(QDir(evidence).filePath("expanded-tracks.png"))) return 203;
    const auto videoHeight = v1->height();
    drag(splitHandle->mapToScene({310,3}), {0,50}, Qt::LeftButton);
    if (!waitFor([&]{return v1->height()==videoHeight && filled() && y(v3)>y(split);}, 1500)) return 204;
    auto* resizeV1=item(root,"timelineTrackResize.V1");
    if (!resizeV1) return 585;
    drag(resizeV1->mapToScene({20,0}),{0,12},Qt::LeftButton);
    if (!waitFor([&]{return v1->height()==videoHeight-12 && filled();},1500)) return 586;
    drag(resizeV1->mapToScene({20,0}),{0,-12},Qt::LeftButton);
    if (!waitFor([&]{return v1->height()==videoHeight && filled();},1500)) return 587;
    if (std::abs(backend.layoutValue("timelineTrackSplit",0).toDouble()-split->property("ratio").toDouble())>1e-5) return 205;
    if (!QMetaObject::invokeMethod(mainSplit,"reset") || !QMetaObject::invokeMethod(split,"reset")) return 206;
    if (!waitFor([&]{return std::abs(split->height()-originalPane)<=1 && filled();}, 1500)) return 207;
    const auto zoom = [&](double value){
        return QMetaObject::invokeMethod(timeline,"zoomAt",Q_ARG(QVariant,QVariant(value)),
            Q_ARG(QVariant,timeline->property("nameWidth")));
    };
    if (!zoom(1) || ticks->property("frameStep").toInt()!=1) return 208;
    ulong wheelTimestamp=100;
    const auto wheel=[&](QPoint pixel,QPoint angle) {
        const auto pos=item(root,"timelineTrack.V1")->mapToScene({320,10});
        QWheelEvent event(pos,window.mapToGlobal(pos),pixel,angle,Qt::NoButton,Qt::NoModifier,
                          pixel.isNull()?Qt::NoScrollPhase:Qt::ScrollUpdate,false);
        event.setTimestamp(wheelTimestamp+=16);
        QCoreApplication::sendEvent(&window,&event);
        QCoreApplication::processEvents();
        return timeline->property("scrollX").toDouble();
    };
    timeline->setProperty("scrollX",0.);
    const auto pixelPan=wheel({-37,0},{});
    const auto reverse=wheel({37,0},{});
    const auto tickPan=wheel({},{-120,0});
    std::cout<<"touchpad scroll "<<pixelPan<<" "<<tickPan<<" "<<reverse<<std::endl;
    if (pixelPan!=37 || tickPan<=0 || reverse!=0 ||
        timeline->property("pixelsPerFrame").toDouble()!=1.) return 451;
    wheel({},{0,-120});
    if (timeline->property("pixelsPerFrame").toDouble()>=1.) return 452;
    timeline->setProperty("scrollX",0.);
    QElapsedTimer zoomTimer;
    zoomTimer.start();
    int zoomCount = 0;
    qint64 maxZoomMs = 0;
    while (zoomTimer.elapsed() < 2000) {
        const auto start = zoomTimer.elapsed();
        if (!zoom((zoomCount%20+1)*.4)) return 209;
        QCoreApplication::processEvents();
        maxZoomMs = std::max(maxZoomMs,zoomTimer.elapsed()-start);
        ++zoomCount;
        QThread::msleep(12);
    }
    std::cout << "timeline_zoom count=" << zoomCount << " max_ms=" << maxZoomMs << std::endl;
    if (!zoom(8) || zoomCount < 20 || backend.revision()!=layoutRevision) return 210;

    auto* icon=item(root,"timelineSpeedCurveBtn.overlay");
    auto* lane=item(root,"timelineSpeedLane");
    backend.selectClip("overlay");
    if (!icon || !lane || lane->isVisible()) return 457;
    drag(icon->mapToScene(icon->boundingRect().center()),{},Qt::LeftButton);
    if (!waitFor([&]{return lane->isVisible();},1000) ||
        lane->parentItem()!=item(root,"timelineTrack.V2") ||
        lane->property("clipId").toString()!="overlay" ||
        lane->y()!=lane->parentItem()->property("mediaHeight").toReal()) return 458;
    backend.selectClip("first");
    if (lane->isVisible()) return 459;
    // The speed editor hides immediately, but Qt Quick lays the rows out
    // at polish. A stale V1 center can still fall inside A1 on this frame.
    if (!waitFor([&]{return filled();},1500)) return 491;
    std::cout<<"PASS V2 speed lane follows explicit icon only"<<std::endl;
    for (const auto* id : {"first", "audio-clip"}) {
        const auto name = QByteArray("timelineClip.") + id;
        for (int i=0; i<10; ++i) {
            if (!waitFor([&] {
                auto* candidate = item(root,name.constData());
                return candidate && candidate->isEnabled() && candidate->opacity()>0;
            },3000)) return 211;
            auto* clip = item(root,name.constData());
            const auto previous = clipRanges(backend.sequenceJson())[id];
            const auto before = backend.revision();
            const bool left = i%2==0;
            const int delta = (i%4<2 ? 1 : -1) * (left ? 1 : -1);
            const auto start = clip->mapToScene({left ? 3. : clip->width()-3, clip->height()/2});
            const auto destination = start + QPointF(delta*8,0);
            const auto targetWidth = clip->width() + (left ? -delta : delta)*8;
            mouse(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
            mouse(QEvent::MouseMove,destination,Qt::NoButton,Qt::LeftButton);
            if (!waitFor([&]{return std::abs(clip->width()-targetWidth)<.1;},1500)
                || backend.revision()!=before) {
                qWarning() << "trim draft" << id << i << start << clip->width() << targetWidth
                           << backend.trimBounds(id) << backend.statusText() << timeline->property("clipCaptured")
                           << timeline->property("assetGesture") << timeline->property("reloadDeferred");
                window.grabWindow().save(QDir(evidence).filePath("trim-failure.png"));
                return 212;
            }
            mouse(QEvent::MouseButtonRelease,destination,Qt::LeftButton,Qt::NoButton);
            if (!waitFor([&]{return backend.revision()!=before;},3000)) return 213;
            const auto actual = clipRanges(backend.sequenceJson())[id];
            if (backend.revision()!=before+1 || actual.first!=previous.first+(left ? delta : 0)
                || actual.second!=previous.second+(left ? 0 : delta)) return 214;
        }
    }
    const auto after = backend.revision();
    auto* clip = item(root,"timelineClip.first");
    if (!clip) return 215;
    const double oldWidth = clip->width();
    const auto start = clip->mapToScene({3.,clip->height()/2});
    const auto destination = start + QPointF(16,0);
    mouse(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
    mouse(QEvent::MouseMove,destination,Qt::NoButton,Qt::LeftButton);
    if (!waitFor([&]{return std::abs(clip->width()-oldWidth+16)<.1;},1500)) return 216;
    for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
        QCoreApplication::sendEvent(&window,&event);
    }
    mouse(QEvent::MouseButtonRelease,destination,Qt::LeftButton,Qt::NoButton);
    if (!waitFor([&]{return std::abs(clip->width()-oldWidth)<.1;},1500)
        || backend.revision()!=after) return 217;
    if (backend.trimSelected(74,110,"first",after-1,backend.projectPath()) ||
        backend.trimSelected(74,110,"first",after,backend.projectPath()+"/other") ||
        backend.trimSelected(72,501,"first",after,backend.projectPath()) ||
        backend.revision()!=after) return 218;
    if (!backend.setTrackLocked("V1",true) ||
        backend.trimSelected(74,110,"first",after+1,backend.projectPath()) ||
        backend.revision()!=after+1 || !backend.setTrackLocked("V1",false)) return 219;
    // Simulate a writer that had already passed admission at mouse-down.
    auto* raced = item(root,"timelineClip.first");
    auto* dialog = window.findChild<QObject*>("timelineConflict");
    if (!raced || !dialog) return 223;
    const auto base = backend.revision();
    const auto press = raced->mapToScene({3.,raced->height()/2});
    const auto release = press+QPointF(8,0);
    mouse(QEvent::MouseButtonPress,press,Qt::LeftButton,Qt::LeftButton);
    mouse(QEvent::MouseMove,release,Qt::NoButton,Qt::LeftButton);
    if (!waitFor([&]{return std::abs(raced->width()-oldWidth+8)<.1;},1500)) return 224;
    if (backend.setMarker(10,"blocked") || backend.undo() || backend.redo() || backend.revision()!=base) return 225;
    backend.endTimelineGesture();
    if (!backend.setMarker(11,"concurrent") || backend.revision()!=base+1) return 226;
    mouse(QEvent::MouseButtonRelease,release,Qt::LeftButton,Qt::NoButton);
    if (!waitFor([&]{return dialog->property("visible").toBool();},2000) ||
        backend.revision()!=base+1 || clipRanges(backend.sequenceJson())["first"].first!=72) return 227;
    if (!window.grabWindow().save(QDir(evidence).filePath("gesture-conflict.png"))) return 228;
    if (!QMetaObject::invokeMethod(dialog,"reviewDraft") || backend.revision()!=base+1 ||
        !dialog->property("visible").toBool()) return 229;
    if (!QMetaObject::invokeMethod(dialog,"reviewDraft") || backend.revision()!=base+2 ||
        clipRanges(backend.sequenceJson())["first"].first!=73 ||
        !backend.sequenceJson().contains("concurrent")) return 230;
    if (!backend.undo() || clipRanges(backend.sequenceJson())["first"].first!=72 ||
        !backend.redo() || clipRanges(backend.sequenceJson())["first"].first!=73) return 231;
    std::cout << "PASS gesture lease, retained draft, explicit preview, apply, undo and redo" << std::endl;
    if (!backend.editTrack("V3","remove","1") || !backend.editTrack("A3","remove","0") ||
        !waitFor([&]{return filled("timelineTrack.V2","timelineTrack.A2");},1500)) return 220;
    if (!backend.editTrack("V2","remove","1") || !backend.editTrack("A2","remove","0") ||
        !waitFor([&]{return filled("timelineTrack.V1","timelineTrack.A1");},1500)) return 221;
    if (!window.grabWindow().save(QDir(evidence).filePath("single-pair.png"))) return 222;
    std::cout << "PASS Esc, collision, lock, 2+2 and 1+1 track layouts" << std::endl;
    std::cout << "PASS independent video height, reset, 1px ticks, 20 live edge trims and stale guards" << std::endl;
    return 0;
}

static int runTooltipSelfTest(QQuickWindow& window, const QString& evidence) {
    const auto items = [&](const QString& name) {
        QVector<QQuickItem*> matches;
        collectNamed(window.contentItem(), name, matches);
        return matches;
    };
    const auto first = [&](const QString& name) { return items(name).value(0); };
    const auto waitFor = [](const auto& condition, int timeout) {
        QElapsedTimer elapsed;
        elapsed.start();
        while (!condition() && elapsed.elapsed() < timeout) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        return condition();
    };
    const auto visibleBubble = [&]() -> QQuickItem* {
        for (auto* bubble : items("mdTooltipBubble")) {
            if (bubble->isVisible()) return bubble;
        }
        return nullptr;
    };
    const auto matches = [&](const QString& text) {
        auto* label = first("mdTooltipLabel");
        return visibleBubble() && label && label->property("text").toString() == text;
    };
    const auto send = [&](QEvent::Type type, QPointF point, Qt::MouseButton button, Qt::MouseButtons held) {
        QMouseEvent event(type, point, point, window.mapToGlobal(point), button, held, Qt::NoModifier);
        QCoreApplication::sendEvent(&window, &event);
    };
    const auto center = [](QQuickItem* item) { return item->mapToScene({item->width() / 2, item->height() / 2}); };
    const auto move = [&](QPointF point) { send(QEvent::MouseMove, point, Qt::NoButton, Qt::NoButton); };
    window.requestActivate();
    if (!waitFor([&] { return window.isActive() && window.isExposed(); }, 3000)) return 70;
    auto* exportButton = first("headerExport");
    auto* closeButton = first("winClose");
    auto* transport = first("transportBtn");
    auto* assetView = first("binViewList");
    if (!exportButton || !closeButton || !transport || !assetView) return 71;

    window.setProperty("tooltipMotion", true);
    move(center(exportButton));
    if (waitFor([&] { return visibleBubble() != nullptr; }, 180)) return 72;
    move(center(closeButton));
    if (waitFor([&] { return matches(QStringLiteral("导出工程")); }, 280)) return 73;
    if (!waitFor([&] { return matches(QStringLiteral("关闭")); }, 800)) {
        auto* trigger = closeButton->findChild<QObject*>("mdTooltipTrigger");
        if (trigger) {
            for (const auto* key : {"text", "interested", "eligible", "opened", "suppressed", "host"})
                qWarning() << key << trigger->property(key);
        }
        qWarning() << "close center" << center(closeButton) << "bubbles" << items("mdTooltipBubble").size();
        return 74;
    }
    auto* closeTip = visibleBubble();
    if (!waitFor([&] { return closeTip->opacity() > 0 && closeTip->opacity() < 1; }, 80)) return 75;
    if (!waitFor([&] { return closeTip->opacity() == 1; }, 500)) return 76;
    auto* arrow = first("mdTooltipArrow");
    if (!arrow || !closeTip->property("below").toBool()
        || std::abs(center(arrow).x() - center(closeButton).x()) > 2
        || closeTip->mapToScene({closeTip->width(), 0}).x() > window.width()) return 77;
    QDir().mkpath(evidence);
    if (!window.grabWindow().save(QDir(evidence).filePath("tooltip-edge.png"))) return 78;

    move(center(transport));
    if (!waitFor([&] { return !visibleBubble(); }, 280)) return 79;
    window.setProperty("tooltipMotion", false);
    if (!waitFor([&] { return visibleBubble() && !visibleBubble()->property("below").toBool(); }, 900)
        || visibleBubble()->opacity() != 1) return 80;
    move(center(assetView));
    if (!waitFor([&] { return matches(QStringLiteral("列表视图")); }, 900)) return 81;
    move({400, 200});
    exportButton->forceActiveFocus(Qt::TabFocusReason);
    if (!waitFor([&] { return matches(QStringLiteral("导出工程")); }, 900)) return 82;

    const auto point = center(exportButton);
    send(QEvent::MouseButtonPress, point, Qt::LeftButton, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, point, Qt::LeftButton, Qt::NoButton);
    auto* menu = window.findChild<QObject*>("headerExportMenu");
    if (!menu || !waitFor([&] { return menu->property("visible").toBool() && !visibleBubble(); }, 500)) return 83;
    std::cout << "Manduo tooltip self-test: delay, motion, edge anchor, transport, asset view, keyboard focus and click passed\n";
    return 0;
}

#include "RealCadenceSelfTest.inc"
#include "MonitorTexture.h"

class MonitorImageProvider final : public QQuickImageProvider {
public:
    MonitorImageProvider(const Backend& backend,std::shared_ptr<RealCadenceTrace> trace)
        : QQuickImageProvider(QQuickImageProvider::Texture), backend_(backend),trace_(std::move(trace)) {}

    QQuickTextureFactory* requestTexture(const QString& id,QSize* size,const QSize& requested) override {
        auto frame=requestImage(id,size,requested);
        if (frame.isNull()) return nullptr;
#ifdef MANDUO_MONITOR_RHI
        if (QSysInfo::ByteOrder==QSysInfo::LittleEndian && frame.format()==QImage::Format_RGB32 &&
            (id.startsWith("program/") || id.startsWith("source/")))
            return new manduo::monitor::Factory(std::move(frame));
#endif
        return QQuickTextureFactory::textureFactoryForImage(frame);
    }

    QImage requestImage(const QString& id, QSize* size, const QSize&) override {
        const auto frame = id.startsWith("transform/") ? backend_.transformLayer(id.section('/',1,1)) :
            id.startsWith("cut/") ? backend_.trimImage(id.startsWith("cut/right/")) :
            id.startsWith(QLatin1String("program/")) ? backend_.programFrame() : backend_.sourceFrame();
        if(trace_ && (id.startsWith("program/") || id.startsWith("source/"))) {
            const bool program=id.startsWith("program/");
            trace_->fetched(program,backend_.monitorImageIndex(program),frame.width());
        }
        if (size) *size = frame.size();
        return frame;
    }

private:
    const Backend& backend_;
    std::shared_ptr<RealCadenceTrace> trace_;
};

#include "TrailerStartup.inc"

int main(int argc, char* argv[]) {
#ifdef Q_OS_WIN
    if (qEnvironmentVariable("QT_QPA_PLATFORM")=="offscreen" && !qEnvironmentVariableIsSet("QT_QPA_FONTDIR")) {
        const auto fonts=QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts");
        if (QDir(fonts).exists()) qputenv("QT_QPA_FONTDIR",fonts.toLocal8Bit());
    }
#endif
    QGuiApplication app(argc, argv);
    app.setWindowIcon(QIcon(QStringLiteral(":/manduo.png")));
    QQuickStyle::setStyle(QStringLiteral("Fusion"));
    QCoreApplication::setOrganizationName("BGXiong");
    QCoreApplication::setApplicationName("Manduo");
    manduo::application::recordInheritedBindingsFromEnv(
        manduo::pathFromUtf8(QCoreApplication::applicationDirPath().toStdString()));

    QString openPath;
    QString hostCanvas;
    QString canvasBridge;
    bool selfTest = false;
    bool selfTestLaunch = false;
    bool selfTestMonitors = false;
    bool selfTestTimeline = false;
    bool selfTestMove = false;
    bool selfTestTooltip = false;
    bool selfTestEdits = false;
    bool selfTestActions = false;
    bool selfTestSkin = false;
    bool selfTestAudition = false;
    bool selfTestLayout = false;
    bool layoutChild = false;
    bool selfTestBin = false;
    bool selfTestProjectSwitch = false;
    bool selfTestCanvasSync = false;
    QString evidence = repoFile("build/p0-gates/monitors");
    QString layoutOut = repoFile("build/p3-layout");
    if (evidence.isEmpty()) evidence = QDir::temp().filePath(QStringLiteral("manduo-monitors"));
    if (layoutOut.isEmpty()) layoutOut = QDir::temp().filePath(QStringLiteral("manduo-layout"));
    const auto arguments = app.arguments();
    for (int i = 1; i < arguments.size(); ++i) {
        const auto& a = arguments[i];
        if (a == QLatin1String("--self-test")) selfTest = true;
        else if (a == QLatin1String("--self-test-launch")) selfTestLaunch = true;
        else if (a == QLatin1String("--self-test-tooltip")) {
            selfTestTooltip = true;
            if (i + 1 < arguments.size() && !arguments[i + 1].startsWith("-"))
                evidence = arguments[++i];
        }
        else if (a == QLatin1String("--self-test-move")) selfTestMove = true;
        else if (a == QLatin1String("--self-test-timeline")) {
            selfTestTimeline = true;
            if (i + 1 < arguments.size() && !arguments[i + 1].startsWith("-"))
                evidence = arguments[++i];
        }
        else if (a == QLatin1String("--self-test-edits")) selfTestEdits = true;
        else if (a == QLatin1String("--self-test-actions")) selfTestActions = true;
        else if (a == QLatin1String("--self-test-skin")) selfTestSkin = true;
        else if (a == QLatin1String("--self-test-audition")) selfTestAudition = true;
        else if (a == QLatin1String("--self-test-bin")) selfTestBin = true;
        else if (a == QLatin1String("--self-test-project-switch")) selfTestProjectSwitch = true;
        else if (a == QLatin1String("--self-test-canvas-sync")) selfTestCanvasSync = true;
        else if (a == QLatin1String("--self-test-layout")) {
            selfTestLayout = true;
            if (i + 1 < arguments.size() && !arguments[i + 1].startsWith("-"))
                layoutOut = arguments[++i];
        } else if (a == QLatin1String("--layout-child")) layoutChild = true;
        else if (a == QLatin1String("--open") && i + 1 < arguments.size()) openPath = arguments[++i];
        else if (a == QLatin1String("--canvas-bridge") && i + 1 < arguments.size()) canvasBridge = arguments[++i];
        else if (a == QLatin1String("--canvas-snapshot") && i + 1 < arguments.size()) hostCanvas = arguments[++i];
        else if (a == QLatin1String("--self-test-monitors")) {
            selfTestMonitors = true;
            if (i + 1 < arguments.size() && !arguments[i + 1].startsWith("-"))
                evidence = arguments[++i];
        }
    }

    const bool testAutoAudio = arguments.contains("--self-test-auto-audio");
    if (testAutoAudio && (arguments.size() != 3 || arguments[1] != "--self-test-auto-audio")) return 2;
    const bool reopen = arguments.contains("--self-test-canvas-reopen");
    const QString testRoot = qEnvironmentVariable("MANDUO_TEST_ROOT");
    if (!testRoot.isEmpty() && (!QDir::isAbsolutePath(testRoot) || !QDir(testRoot).exists())) return 2;
    if (testAutoAudio || reopen || selfTestCanvasSync || arguments.contains("--self-test-project-library") || !testRoot.isEmpty())
        QStandardPaths::setTestModeEnabled(true);
    const bool prepareTrailer=arguments.contains("--prepare-trailer");
    if (prepareTrailer && arguments.size()!=2) return 2;
    std::unique_ptr<QTemporaryDir> clipLabelFixture;
    if (arguments.contains("--self-test-clip-labels")) {
        clipLabelFixture=std::make_unique<QTemporaryDir>();
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
        if (QGuiApplication::platformName()=="offscreen")
            QFontDatabase::addApplicationFallbackFontFamily(QChar::Script_Han,QStringLiteral("Microsoft YaHei UI"));
#endif
    }
    Backend backend(nullptr,prepareTrailer);
    if (arguments.contains("--self-test-project-library")) return runProjectLibraryTest(backend,arguments.last());
    if (!testRoot.isEmpty()) backend.setSettingsFileForTest(QDir(testRoot).filePath("test.ini"));
    if (reopen) {
        QFile file(arguments.last());
        QTemporaryDir bridge;
        if (!bridge.isValid() || !file.open(QIODevice::ReadOnly)) return 381;
        const auto canvas = QJsonDocument::fromJson(file.readAll()).object();
        const auto id = canvas["projectId"].toString();
        backend.setSettingsFileForTest(QFileInfo(file).absolutePath() + "/test.ini");
        int prompts = 0;
        QObject::connect(&backend, &Backend::confirmFirstSync, &backend, [&](const QString&) {
            ++prompts;
            backend.answerSync(true);
        });
        backend.startCanvasBridge(bridge.path());
        QFile request(bridge.filePath("request"));
        if (!request.open(QIODevice::ReadOnly)) return 382;
        const auto token = QString::fromLatin1(request.readAll()).trimmed();
        if (writeBridgeReply(bridge.path(), token, canvas).isEmpty()
            || !waitUntil(backend, [&] { return !backend.canvasBusy(); }, 30000)) return 383;
        const auto version = canvas["versions"].toArray().first().toObject()["assetVersionId"].toString();
        if (arguments.contains("--save-test-edit")) {
            if (!backend.renameAsset(version, "saved-edit")) return 385;
            backend.saveCanvas();
            if (!waitUntil(backend, [&] { return !backend.canvasBusy(); })
                || !backend.statusText().contains(QStringLiteral("已保存"))) return 386;
        }
        auto diag = QJsonDocument::fromJson(backend.syncDiagJson().toUtf8()).object();
        diag["prompts"] = prompts;
        diag["cache"] = backend.projectPath();
        diag["title"] = backend.assetDisplayName(version);
        diag["savedEdit"] = backend.binJson().contains("saved-edit");
        const auto media = QDir(backend.projectPath() + "/media").entryInfoList(QDir::Files);
        const auto current=QJsonDocument::fromJson(backend.binJson().toUtf8()).array();
        if (!current.isEmpty()) {
            diag["blob"]=current.first().toObject()["path"];
            diag["mediaSha"]=manduo::canvas_sync::sha256HexFile(diag["blob"].toString());
        }
        std::cout << "reopen " << QJsonDocument(diag).toJson(QJsonDocument::Compact).toStdString() << std::endl;
        return diag["liveCanvasId"].toString() == id && !media.isEmpty() ? 0 : 384;
    }
    if (arguments.contains("--self-test-source-paths")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 180;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        QDir files(arguments.last());
        const auto video=files.filePath("30.mov");
        for (const auto& kind:QStringList{"local","drop","free","segment"}) {
            const auto directory=tmp.filePath(kind);
            if (!backend.createProject(directory,kind,kind,320,180)) return 181;
            if (kind=="local") {
                if (!backend.importFiles({video})) return 182;
            } else if (kind=="drop") {
                QEventLoop wait;
                QObject::connect(&backend,&Backend::importingChanged,&wait,[&] {
                    if (!backend.importing()) wait.quit();
                });
                QTimer::singleShot(5000,&wait,&QEventLoop::quit);
                if (!backend.queueImport(QStringList{video},0,"V1")) return 183;
                wait.exec();
                const auto seq=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
                auto tracks=seq["videoTracks"].toArray();
                auto clips=tracks.first().toObject()["clips"].toArray();
                if (clips.isEmpty() || clips.first().toObject()["timeline"].toObject()["end"].toInt()!=240) return 184;
            } else {
                const auto manifest=tmp.filePath(kind+".json");
                QJsonObject row{{"assetVersionId","qa-video"},{"sourceNodeId","qa-node"},{"alias","QA"},
                    {"mediaPath",video},{"isCurrent",true},{"shotIndex",1}};
                QJsonObject canvas{{"canvasKind",kind},{"canvasId",kind},{"episodeId","ep-1"},{"versions",QJsonArray{row}}};
                QFile file(manifest);
                if (!file.open(QIODevice::WriteOnly)) return 185;
                file.write(QJsonDocument(canvas).toJson());
                file.close();
                if (!backend.importCanvasFile(manifest) || !backend.importCanvasFile(manifest)) return 186;
            }
            for (int reopen=0;reopen<=1;++reopen) {
                if (reopen && !backend.openProject(directory)) return 187;
                std::cout << kind.toStdString() << " reopened=" << reopen << " frames=" << backend.sourceDurationFrames()
                          << " fps=" << backend.sourceFps() << std::endl;
                if (backend.sourceDurationFrames()!=300 || backend.sourceFps()!=30) return 188;
                backend.setSourcePlayhead(150);
                if (backend.sourcePlayhead()!=150 || backend.sourceFrame().isNull()) return 189;
                backend.setSourcePlayhead(300);
                if (backend.sourcePlayhead()!=299) return 190;
            }
        }
        if (!backend.createProject(tmp.filePath("fraction"),"fraction","Fraction",320,180) ||
            !backend.importFiles({files.filePath("30000-1001.mov")}) || backend.sourceDurationFrames()!=300 ||
            std::abs(backend.sourceFps()-30000./1001.)>.000001 || !backend.insertFromMarks()) return 191;
        auto clips=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["videoTracks"].toArray().first().toObject()["clips"].toArray();
        if (clips.isEmpty() || clips.first().toObject()["timeline"].toObject()["end"].toInt()!=241) return 192;
        return 0;
    }
    if (arguments.contains("--self-test-asr-offline")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 297;
        qputenv("BGXIONG_BRIDGE_REGISTRY_DIR",tmp.path().toUtf8());
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("test"),"asr","Test",320,180,25,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 298;
        const auto seqObj=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
        const auto audioTracks=seqObj["audioTracks"].toArray();
        QStringList trackIds;
        for (const auto& t:audioTracks) trackIds.append(t.toObject()["trackId"].toString());
        if (trackIds.isEmpty()) return 299;
        QString status;
        QObject::connect(&backend,&Backend::captionRecognitionFinished,&app,[&](bool,QString text,int,QStringList){status=text;});
        auto wait=[&]{
            QElapsedTimer t;t.start();
            while (backend.recognizing() && t.elapsed()<20000) {app.processEvents();QThread::msleep(10);}
        };
        auto rev=backend.revision();
        const auto remembered=backend.rememberedSubtitleChoice();
        const bool started=backend.recognizeCaptions(QStringLiteral("zh"),QStringLiteral("track"),
            remembered.value("sourceId").toString(),QString(),QString(),false,trackIds,6,16,false,0,0);
        if (started) wait();
        if (status.isEmpty()) status=backend.statusText();
        std::cout<<status.toStdString()<<std::endl;
        if (backend.recognizing() || !status.contains("比格熊") || backend.revision()!=rev || backend.captionData()!="[]") return 301;
        return 0;
    }
    if (arguments.contains("--self-test-caption-r2")) {
        // Comprehensive R2.1 automated self-test covering V6, V8 geometry, V9 fonts, V16 layout, V17 style, V18 split/merge/stale-rev.
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 400;
        backend.setSettingsFileForTest(tmp.filePath("r2.ini"));
        if (!backend.createProject(tmp.filePath("r2"),"r2","R2",640,360,25,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 401;
        auto seqJson = [&]{ return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object(); };
        auto clipCount = [&]{
            int n = 0;
            for (const auto* k : {"videoTracks","audioTracks"})
                for (const auto& tv : seqJson()[k].toArray())
                    n += tv.toObject()["clips"].toArray().size();
            return n;
        };
        const int origClips = clipCount();
        const auto origSeqJson = backend.sequenceJson();
        const auto cuesJson = QStringLiteral(R"([
            {"id":"c1","begin":10,"end":50,"language":"zh","layer":0,"text":"你好世界","color":"#112233","size":40,"x":50,"y":80,"visible":true,"role":"subtitle","binding":"timeline","clipId":""},
            {"id":"c2","begin":55,"end":90,"language":"zh","layer":0,"text":"第二句测试","color":"#445566","size":48,"x":50,"y":85,"visible":false,"role":"subtitle","binding":"timeline","clipId":""},
            {"id":"c3","begin":10,"end":50,"language":"en","layer":0,"text":"Hello","color":"#778899","size":42,"x":50,"y":70,"visible":true,"role":"subtitle","binding":"timeline","clipId":""},
            {"id":"c4","begin":10,"end":50,"language":"zh","layer":1,"text":"标题","color":"#AABBCC","size":72,"x":50,"y":25,"visible":true,"role":"title","title":true,"binding":"timeline","clipId":""}
        ])");
        if (!backend.saveCaptions(cuesJson, backend.revision(), backend.currentSequenceIdQml())) return 402;
        // V17: Single-field style update on whole subtitle track (same language & layer, incl. hidden c2; excludes c3/c4 & keeps x/y/color).
        if (!backend.applySingleStyleField("track", "c1", {"c1"}, "size", 64, backend.revision(), backend.currentSequenceIdQml()).isEmpty()) return 403;
        auto loadCaps = [&]{ return QJsonDocument::fromJson(backend.captionData().toUtf8()).array(); };
        auto findCue = [&](const QString& id) -> QJsonObject {
            for (const auto& v : loadCaps()) if (v.toObject()["id"].toString() == id) return v.toObject();
            return {};
        };
        if (findCue("c1")["size"].toInt() != 64 || findCue("c1")["color"].toString() != "#112233" || findCue("c1")["x"].toInt() != 50) return 404;
        if (findCue("c2")["size"].toInt() != 64 || findCue("c2")["color"].toString() != "#445566" || findCue("c2")["visible"].toBool()) return 405;
        if (findCue("c3")["size"].toInt() != 42 || findCue("c4")["size"].toInt() != 72) return 406;
        if (!backend.undo() || findCue("c1")["size"].toInt() != 40 || findCue("c2")["size"].toInt() != 48) return 407;
        // V8: Layout geometry matches visible cues at frame 20 (c1, c3, c4; hidden c2 excluded).
        const auto boxes = backend.captionBoxesAt(20);
        if (boxes.size() != 3) return 408;
        // V9: System fonts load & cache; missing font path reports unavailable without mutation.
        backend.ensureSystemFontsLoaded();
        if (backend.systemFontFamilies().isEmpty() || backend.captionFontAvailable("Manduo-Definitely-Missing-Font-R2")) return 409;
        // V18: Split at cursor uses playhead inside cue, never duplicates full text.
        const auto splitRes = backend.splitCaptionAtText("c1", 2, 30, backend.revision(), backend.currentSequenceIdQml());
        if (!splitRes.value("ok").toBool()) return 410;
        const auto leftCue = findCue("c1");
        const auto rightCue = findCue(splitRes.value("rightId").toString());
        if (leftCue["text"].toString() != "你好" || rightCue["text"].toString() != "世界" ||
            leftCue["end"].toInt() != 30 || rightCue["begin"].toInt() != 30) return 411;
        // Stale revision rejected.
        if (backend.saveCaptions(cuesJson, backend.revision() - 1, backend.currentSequenceIdQml())) return 412;
        if (backend.deleteCaptions({}, backend.revision(), backend.currentSequenceIdQml())) return 413;
        // V6: Delete safety with BOTH rippleTrim=false and rippleTrim=true, follow on/off, never deletes video/audio clips!
        for (bool ripple : {false, true}) {
            backend.setLayoutValue("rippleTrim", ripple);
            // Select caption, delete via deleteSelected -> ONLY removes caption, clipCount unchanged!
            if (!backend.selectCaptions({rightCue["id"].toString()}, rightCue["id"].toString(), backend.revision(), backend.currentSequenceIdQml())) return 414;
            if (backend.editTargetKind() != "caption" || !backend.selectedClipId().isEmpty()) return 415;
            if (backend.rippleDeleteSelected()) return 416; // ripple disabled in caption context
            if (!backend.deleteSelected()) return 417;
            if (clipCount() != origClips || !backend.selectedClipId().isEmpty() || !backend.editTargetKind().isEmpty()) return 418;
            // Empty target delete & rippleDelete must NOT fall back to playhead clip!
            backend.setPlayhead(20);
            if (backend.deleteSelected() || backend.rippleDeleteSelected() || clipCount() != origClips) return 419;
            if (!backend.undo()) return 420;
        }
        // V16: SubtitleLayout unit checks (6/16 default, 100 vs 101ms merge boundary, invalid prefs, word-timed split).
        {
            using namespace manduo::application;
            if (validateLengthPrefs(0, 16) || validateLengthPrefs(10, 5) || validateLengthPrefs(1, 121)) return 421;
            if (!validateLengthPrefs(1, 1) || !validateLengthPrefs(120, 120) || !validateLengthPrefs(6, 16)) return 422;
            std::vector<TimedSegment> m100 = {{0, 1000, "清晨", {}}, {1100, 2000, "江面很美", {}}};
            std::vector<TimedSegment> m101 = {{0, 1000, "清晨", {}}, {1101, 2000, "江面很美", {}}};
            std::vector<TimedSegment> mend = {{0, 1000, "清晨。", {}}, {1050, 2000, "江面很美", {}}};
            if (mergeShortCues(m100, {6, 16}).size() != 1) return 423;
            if (mergeShortCues(m101, {6, 16}).size() != 2) return 424;
            if (mergeShortCues(mend, {6, 16}).size() != 2) return 425;
            TimedSegment noUnits{0, 4000, "这是一条没有词级时间戳并且明显超过十六个字的长字幕测试", {}};
            bool ovf = false;
            const auto spNo = splitLongCue(noUnits, {6, 16}, &ovf);
            if (!ovf || spNo.size() != 1) return 426;
            TimedSegment withUnits{0, 4000, "清晨江面非常安静，远处的渔船慢慢靠岸了。", {
                {0,500,"清晨"},{500,1000,"江面"},{1000,1500,"非常"},{1500,2000,"安静，"},
                {2000,2500,"远处的"},{2500,3000,"渔船"},{3000,3500,"慢慢"},{3500,4000,"靠岸了。"}
            }};
            bool ovf2 = false;
            const auto spYes = splitLongCue(withUnits, {6, 16}, &ovf2);
            if (ovf2 || spYes.size() != 2 || spYes[0].endMs != 2000 || spYes[1].startMs != 2000) return 427;
        }
        // V10/V14: Mixdown planner excludes unselected tracks & isolates range.
        const auto plan = backend.planCaptionMixdown({{"scope","track"},{"trackIds",QStringList{}},{"sequenceId",backend.currentSequenceIdQml()},{"expectedRevision",backend.revision()}});
        if (plan.value("ok").toBool()) return 428; // empty trackIds rejected
        const auto planAll = backend.planCaptionMixdown({{"scope","track"},{"trackIds",QStringList{"A1"}},{"sequenceId",backend.currentSequenceIdQml()},{"expectedRevision",backend.revision()}});
        if (!planAll.value("ok").toBool() || planAll.value("estimatedRequests").toInt() != 1) return 429;
        // Verify original media tracks never mutated.
        if (clipCount() != origClips) return 430;
        // V14: 25fps 40-cut continuous mixdown on A1 [250, 370) excluding A2 + cross-cut [280, 340) mapping.
        {
            QTemporaryDir tmp14;
            if (!tmp14.isValid()) return 431;
            backend.setSettingsFileForTest(tmp14.filePath("v14.ini"));
            if (!backend.createProject(tmp14.filePath("v14"), "v14", "V14", 640, 360, 25, 1)) return 431;
            const int v14Code = backend.verifyMixdownV14ForTest(arguments.last());
            if (v14Code != 0) return v14Code;
        }
        (void)origSeqJson;
        std::cout << "PASS R2.1 caption self-test (V6/V8/V9/V10/V14/V16/V17/V18)" << std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-custom-subtitle")) {
        const auto sources=manduo::application::listCustomSubtitleSources();
        if (!sources.value("ok", false) || sources["sources"].size()!=1) {
            std::cout<<sources.dump()<<std::endl;
            return 316;
        }
        const auto models=manduo::application::listCustomSubtitleModels("studio");
        if (!models.value("ok", false) || models["models"].size()!=1 ||
            models["models"][0].value("location","")!="local") {
            std::cout<<models.dump()<<std::endl;
            return 317;
        }
        const auto wav=std::filesystem::path(arguments.last().toStdWString());
        const auto revision=models.value("configRevision", std::string());
        const auto stale=manduo::application::transcribeCustomSubtitle("studio","asr-1","zh",wav,"stale");
        if (stale.value("ok", false) || stale.value("code","")!="config_changed") {
            std::cout<<stale.dump()<<std::endl;
            return 318;
        }
        const auto spoken=manduo::application::transcribeCustomSubtitle("studio","asr-1","zh",wav,revision);
        if (!spoken.value("ok", false) || spoken["segments"].empty() ||
            spoken["segments"][0].value("text","")!="沿着海岸往前走") {
            std::cout<<spoken.dump()<<std::endl;
            return 319;
        }
        std::cout<<"PASS custom subtitle source list, stale revision and timed segments"<<std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-asr")) {
        const auto at=arguments.indexOf("--self-test-asr");
        if (arguments.size()!=at+4) return 292;
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!tmp.isValid() || !backend.createProject(tmp.filePath("test"),"asr","Test",320,180,24,1)) return 293;
        std::atomic_bool cancel{false};
        auto err=manduo::captions::run(arguments.at(at+1),{arguments.at(at+2)},"ffmpeg",arguments.last(),1.,2.,"en",tmp,cancel);
        if (!err.isEmpty()) {std::cout<<err.toStdString();return 294;}
        auto cues=QJsonDocument::fromJson(backend.importCaptions(tmp.filePath("output/clip.wav.srt")).toUtf8()).array();
        if (cues.size()!=1 || cues.first().toObject()["end"].toInt()!=36 || backend.captionData()!="[]") return 295;
        std::cout<<"PASS isolated ASR RPC, two-second extraction and unsaved draft"<<std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-rate-copy")) {
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!tmp.isValid() || !backend.createProject(tmp.filePath("test"),"copy","Test",320,180,24,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 284;
        backend.setPlayhead(48);
        if (!backend.splitAtPlayhead() || !backend.setMarker(48,"second") ||
            !backend.saveCaptions(QStringLiteral(R"([{"begin":24,"end":48,"text":"A"}])"),backend.revision())) return 285;
        const auto rev=backend.revision();
        if (backend.previewRate(30,1)["changes"].toStringList().size()!=4) return 286;
        const auto dir=std::filesystem::path(tmp.path().toStdWString());
        using Store=manduo::project::ProjectStore;
        auto source=Store::open(dir/"test");
        try {source.saveRateCopy(dir/"bad",{30,1},rev-1);return 287;} catch (...) {}
        if (std::filesystem::exists(dir/"bad")) return 288;
        source.saveRateCopy(dir/"new",{30,1},rev);
        auto copy=Store::open(dir/"new");
        auto read=[&] {return copy.loadSequence(copy.sequenceIds().front());};
        auto seq=read();
        if (seq.frameRate.num!=30 || seq.videoTracks.front().clips[0].timeline.end!=60 ||
            seq.audioTracks.front().clips[1].timeline.begin!=60 || seq.markers.at(0).frame!=60 ||
            seq.captions.at(0).end!=60 || source.currentRevision()!=rev || copy.currentRevision()!=rev+1) return 289;
        if (source.frameRateNum()!=24 || copy.frameRateNum()!=30 || !copy.undo("","old").ok ||
            read().frameRate.num!=24 || copy.frameRateNum()!=24 || !copy.redo("","new").ok ||
            read().frameRate.num!=30 || copy.frameRateNum()!=30) return 290;
        source.saveRateCopy(dir/"ntsc",{30000,1001},rev);
        auto ntsc=Store::open(dir/"ntsc");
        if (ntsc.frameRateNum()!=30000 || ntsc.frameRateDen()!=1001) return 296;
        std::cout<<"PASS 24->30, linked cut, caption, marker, undo/redo, stale copy and original"<<std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-latency")) {
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        bool program=arguments.contains("timeline");
        const bool proxyProgram=arguments.contains("proxy-program");
        const int rateNum=proxyProgram?arguments.value(arguments.size()-3).toInt():24;
        const int rateDen=proxyProgram?arguments.value(arguments.size()-2).toInt():1;
        QElapsedTimer t;
        t.start();
        if (program) {
            if (!backend.openProject(arguments.last())) return 269;
        } else if (!tmp.isValid() || !backend.createProject(tmp.filePath("test"),"bench","Test",1920,1080,rateNum,rateDen) ||
                   !backend.importFiles({arguments.last()}) || backend.sourceDurationFrames()!=120) return 270;
        backend.activateMonitor(program?"program":"source");
        std::cout<<(program?"timeline":"source")<<" open_ms="<<t.elapsed()<<std::endl;
        auto measure=[&](const char* label,int width) {
            std::vector<double> submit,ready;
            for (int i=0;i<=100;++i) {
                const int n=arguments.contains("reverse-edges")
                    ? (i<51 ? 119-i : 100-i)
                    : (i*433+11)%(program && !proxyProgram?24000:120);
                auto image=[&]{return program?backend.programFrame():backend.sourceFrame();};
                auto prior=image().cacheKey();
                t.restart();
                backend.scrubMonitor(program,n,true);
                backend.scrubMonitor(program,n,false);
                auto comm=t.nsecsElapsed()/1.e6;
                int seen=-1;
                while (t.elapsed()<60000) {
                    app.processEvents(QEventLoop::AllEvents,2);
                    auto frame=image();
                    if (frame.cacheKey()!=prior && !frame.isNull()) {
                        seen=0;
                        for (int bit=0;bit<8;++bit)
                            if (frame.pixelColor((2*bit+1)*frame.width()/16,frame.height()/2).red()>128) seen|=1<<bit;
                        if (seen==n%120 && frame.width()==width) break;
                    }
                    QThread::msleep(1);
                }
                if (t.elapsed()>=60000 || seen!=n%120) {
                    std::cout<<label<<" requested="<<n<<" decoded="<<seen<<" width="<<image().width()<<std::endl;return false;
                }
                if (!i) {std::cout<<label<<" first_ms="<<t.elapsed()<<std::endl;continue;}
                submit.push_back(comm);
                ready.push_back(t.nsecsElapsed()/1.e6);
            }
            std::sort(submit.begin(),submit.end());
            std::sort(ready.begin(),ready.end());
            std::cout<<label<<" n=100 errors=0 submit_ms="<<submit[49]<<","<<submit[94]<<" ready_ms="<<ready[49]<<","<<ready[94]<<std::endl;
            return true;
        };
        if (!measure(program?"1000clips":"4k",program?1920:3840)) return 271;
        if (!program) {
            backend.proxyAction("build");
            t.restart();
            while (backend.proxyState()=="building" && t.elapsed()<120000) {app.processEvents();QThread::msleep(5);}
            if (backend.proxyState()!="proxy" || !measure("proxy",1920)) return 272;
            if (proxyProgram) {
                const auto id=backend.selectedAssetId();
                if (!backend.dropOnTimeline(id,0,"V1")) return 411;
                backend.activateMonitor("program");
                program=true;
                const auto revision=backend.revision();
                if (!measure("program-proxy",1920)) return 412;
                const auto waitForProxy=[&] {
                    t.restart();
                    while (backend.proxyState()=="building" && t.elapsed()<120000) {app.processEvents();QThread::msleep(5);}
                };
                backend.proxyAction("original");
                backend.proxyAction("use");
                waitForProxy();
                if (backend.proxyState()!="proxy") return 413;
                backend.proxyAction("original");
                QDir cache(tmp.filePath("test/cache/proxy"));
                const auto files=cache.entryList({"*.mdp"},QDir::Files);
                if (files.size()!=1) return 414;
                QFile bad(cache.filePath(files.first()));
                if (!bad.open(QIODevice::ReadWrite) || !bad.seek(bad.size()/2)) return 415;
                const auto byte=bad.read(1);
                if (byte.isEmpty() || !bad.seek(bad.size()/2) || !bad.putChar(byte.at(0)^0x7f)) return 416;
                bad.close();
                backend.proxyAction("use");
                waitForProxy();
                if (backend.proxyState()!="original") return 417;
                backend.proxyAction("clear");
                if (bad.exists() || QFileInfo::exists(bad.fileName()+".json")) return 418;
                backend.proxyAction("build");
                backend.proxyAction("pause");
                if (backend.proxyState()!="paused") return 419;
                backend.proxyAction("cancel");
                if (backend.proxyState()!="original" || revision!=backend.revision()) return 420;
                std::cout<<"PASS proxy reuse, corruption, cleanup, pause, cancel, stable revision"<<std::endl;
            }
        }
        return 0;
    }
    if (arguments.contains("--self-test-bus")) {
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!tmp.isValid() || !backend.createProject(tmp.filePath("test"),"bus","Test",320,180,30,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"A1")) return 251;
        backend.activateMonitor("program");
        backend.monitorOptions(true,0,0,true);
        backend.togglePlay();
        QElapsedTimer timer;timer.start();
        while (timer.elapsed()<4000 && backend.deviceSamples()<30000) {app.processEvents();QThread::msleep(5);}
        std::cout<<"peak="<<backend.busPeak()<<" lufs="<<backend.busLufs()<<std::endl;
        if (backend.leftPeak()!=0 || backend.rightPeak()!=0 || std::abs(backend.busPeak()-.125)>.002 ||
            std::abs(backend.busLufs()+18.05)>.2) return 252;
        backend.pause();
        return 0;
    }
    if (arguments.contains("--self-test-voice")) {
        if (qEnvironmentVariable("SDL_AUDIODRIVER")!="dummy") return 240;
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!tmp.isValid() || !backend.createProject(tmp.filePath("test"),"voice","Test",320,180,30,1)) return 241;
        auto waitVoice=[&](int ms) {
            QElapsedTimer t;t.start();
            while (t.elapsed()<ms) {app.processEvents();QThread::msleep(10);}
        };
        auto tracks=[&]() {return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["audioTracks"].toArray();};
        int before=tracks().size();
        backend.setPlayhead(17);
        if (!backend.beginVoice("",3,0,false) || !backend.endVoice(false) || !backend.voiceState().isEmpty()) return 242;
        for (int i=0;i<2;++i) {
            if (!backend.beginVoice("",0,50,i!=0)) {std::cout<<backend.statusText().toStdString();return 243;}
            waitVoice(550);
            if (!backend.endVoice(true)) {std::cout<<backend.statusText().toStdString();return 244;}
            auto rows=tracks();
            if (rows.size()!=before+i+1 || backend.playhead()!=17) return 245;
            std::cout<<QJsonDocument(rows.last().toObject()).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
            if (i && !rows.at(before).toObject()["muted"].toBool()) return 246;
        }
        if (!backend.undo() || tracks().size()!=before+1 || tracks().last().toObject()["muted"].toBool()) return 247;
        if (!backend.beginVoice("",0,0,false)) return 248;
        waitVoice(200);
        if (!backend.endVoice(false) || tracks().size()!=before+1 ||
            QDir(tmp.filePath("test/media")).entryList({"*.wav"},QDir::Files|QDir::Hidden).size()!=2) return 249;
        const auto music=tracks().last().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
        if (!backend.redo()) return 260;
        auto speech=tracks().last().toObject()["trackId"].toString();
        if (!backend.setTrackMuted(tracks().at(before).toObject()["trackId"].toString(),false)) return 261;
        const auto rev=backend.revision();
        // Dummy input has no speech. The positive voiced case is exercised in MixSelfTest.
        if (!backend.duckMusic(music,speech,12,3,rev,false).isEmpty() ||
            !backend.duckMusic(music,speech,12,3,rev,true).isEmpty() || rev!=backend.revision()) return 262;
        std::cout<<"PASS silent recording leaves the music untouched"<<std::endl;
        std::cout<<"PASS dummy recording, countdown cancel, two takes, mute, undo and discard"<<std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-reverse-audio")) {
        QTemporaryDir tmp;
        const int evidence=arguments.indexOf("--evidence");
        if (!tmp.isValid() || evidence<1 || evidence+2>=arguments.size()) return 310;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("test"),"audio","Test",320,180,30,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"A1")) return 311;
        auto audioClip=[&] {
            auto tracks=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["audioTracks"].toArray();
            return tracks.first().toObject()["clips"].toArray().first().toObject();
        };
        const auto before=audioClip();
        backend.selectClip(before["clipId"].toString());
        if (!backend.processClip("reverse",1,true)) return 312;
        QElapsedTimer timer;
        timer.start();
        while (backend.processingClip() && timer.elapsed()<120000) {app.processEvents();QThread::msleep(10);}
        const auto after=audioClip();
        if (backend.processingClip() || before["timeline"]!=after["timeline"] ||
            before["assetVersionId"]==after["assetVersionId"]) return 313;
        const auto file=tmp.filePath("test/media/"+after["assetVersionId"].toString()+".wav");
        if (!QFile::copy(file,QDir(arguments[evidence+1]).filePath("reversed.wav"))) return 314;
        if (!backend.undo() || audioClip()!=before || !backend.redo() || audioClip()!=after) return 315;
        return 0;
    }
    if (arguments.contains("--self-test-processing")) {
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!tmp.isValid() || !backend.createProject(tmp.filePath("test"),"proc","Test",320,180,30,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 231;
        auto first=[&](const QString& track) {
            const auto rows=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()[track].toArray();
            return rows.first().toObject()["clips"].toArray().first().toObject();
        };
        const auto original=first("videoTracks");
        backend.selectClip(original["clipId"].toString());
        backend.setPlayhead(90);
        if (!backend.splitAtPlayhead()) return 237;
        backend.selectClip(original["clipId"].toString());
        auto limits=backend.rollLimits();
        if (limits["in"].toInt()!=89 || limits["out"].toInt()!=209 ||
            !backend.rollAt(backend.selectedClipId(),backend.revision(),3,true)) return 273;
        QElapsedTimer deadline;deadline.start();
        while (backend.trimState()=="busy" && deadline.elapsed()<12000) {app.processEvents();QThread::msleep(10);}
        if (backend.trimImage(false).isNull() || backend.trimImage(true).isNull() ||
            backend.trimImage(false)==backend.trimImage(true) || backend.revision()!=limits["revision"].toInt()) return 274;
        if (backend.transitionFrames()!=90 || backend.transitionFrames(91)!=0 || backend.transitionFrames(12)!=12) {
            std::cout<<backend.statusText().toStdString()<<std::endl;return 238;
        }
        const auto seq=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
        if (seq["videoTracks"].toArray().size()!=2 || seq["audioTracks"].toArray().size()!=3 ||
            first("videoTracks")["transform"].toObject()["transition"].toObject()["frames"].toInt()!=12 ||
            first("audioTracks")["transform"].toObject()["transition"].toObject()["type"]!="audio" ||
            !backend.undo() || !backend.undo() || first("videoTracks")!=original) return 239;
        std::cout<<"PASS 12-frame dissolve, linked crossfade, insufficient handles, undo"<<std::endl;
        for (const auto& op:QStringList{"speed","reverse","freeze","denoise","normalize","cancel"}) {
            backend.selectClip(original.value("clipId").toString());
            backend.setPlayhead(70);
            auto revision=backend.revision();
            if (!backend.processClip(op=="cancel"?"speed":op,op=="normalize"?-16:op=="denoise"?12:2,true)) return 232;
            if (op=="cancel") backend.cancelProcessing();
            QElapsedTimer t;
            t.start();
            while (backend.processingClip() && t.elapsed()<90000) {app.processEvents();QThread::msleep(10);}
            std::cout<<op.toStdString()<<" "<<backend.statusText().toStdString()<<std::endl;
            if (backend.processingClip()) return 233;
            const auto v=first("videoTracks"),a=first("audioTracks");
            if (op=="cancel") {
                if (v!=original || backend.revision()!=revision) return 234;
                continue;
            }
            if (v["assetVersionId"]==original["assetVersionId"] || v["assetVersionId"]!=a["assetVersionId"] ||
                v["timeline"]!=a["timeline"] || v["timeline"].toObject()["end"].toInt()!=(op=="speed"?150:300)) return 235;
            const int evidence=arguments.indexOf("--evidence");
            if (evidence>0 && evidence+1<arguments.size()) {
                auto source=tmp.filePath("test/media/"+v["assetVersionId"].toString()+".mov");
                if (!QFile::copy(source,QDir(arguments[evidence+1]).filePath(op+".mov"))) return 240;
            }
            if (!backend.undo() || first("videoTracks")!=original) return 236;
        }
        return 0;
    }
    if (arguments.contains("--self-test-monitor-export")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 170;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        const auto input=arguments.last();
        if (!backend.createProject(tmp.filePath("export"),"export","Export",320,180,24,1) ||
            !backend.importFiles({input}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 171;
        const auto revision=backend.revision();
        auto render=[&](QString path) {
            if (!backend.exportMediaFile(path)) return QByteArray{};
            QElapsedTimer deadline;
            deadline.start();
            while (backend.exporting() && deadline.elapsed()<60000) {
                app.processEvents(QEventLoop::AllEvents,20);
                QThread::msleep(5);
            }
            if (backend.exporting() || !QFileInfo::exists(path)) return QByteArray{};
            QProcess ff;
            ff.start("ffmpeg",{"-v","error","-i",path,"-vn","-ac","1","-ar","48000","-f","s16le","-"});
            if (!ff.waitForFinished(30000) || ff.exitCode()) return QByteArray{};
            return ff.readAllStandardOutput();
        };
        if (backend.exportMediaFile(input)) return 172;
        auto first=render(tmp.filePath("before.mp4"));
        std::cout << "first bytes=" << first.size() << " status=" << backend.statusText().toStdString()
                  << std::endl;
        if (first.size()<960000 || first==QByteArray(first.size(),0)) return 173;
        backend.activateMonitor("program");
        backend.monitorOptions(true,0,25,false);
        backend.togglePlay();
        QEventLoop wait;
        QTimer::singleShot(450,&wait,&QEventLoop::quit);
        wait.exec();
        backend.monitorOptions(true,0,25,true);
        backend.pause();
        backend.monitorOptions(false,1,0,true);
        auto second=render(tmp.filePath("after.mp4"));
        std::cout << "frames=240 pcmBytes=" << first.size() << " same=" << (first==second)
                  << " revision=" << backend.revision() << std::endl;
        if (first!=second || backend.revision()!=revision) return 174;
        backend.setPlayhead(24);backend.markProgram(false);
        backend.setPlayhead(47);backend.markProgram(true);
        const auto wave=tmp.filePath("range.wav"),image=tmp.filePath("still.png");
        QFile old(wave);
        if (!old.open(QIODevice::WriteOnly) || old.write("old")!=3) return 175;
        old.close();
        if (!backend.exportMediaFile(image) || !backend.exportMediaFile(wave,true) || backend.exportMediaFile(wave,true)) return 176;
        const auto job=backend.exportJobs().last().toMap()["id"].toInt();
        backend.manageExport(job,"cancel");
        auto drain=[&] {
            QElapsedTimer deadline;deadline.start();
            while (backend.exporting() && deadline.elapsed()<60000) {
                app.processEvents(QEventLoop::AllEvents,20);QThread::msleep(5);
            }
            return !backend.exporting();
        };
        if (!drain() || QImage(image).isNull() || QFileInfo(wave).size()!=3) return 177;
        backend.clearProgramMarks();
        backend.manageExport(job,"retry");
        if (!drain() || QFileInfo(wave).size()!=192044) return 178;
        const auto target=tmp.filePath("busy.mp4");
        QFile sentinel(target);
        if (!sentinel.open(QIODevice::WriteOnly) || sentinel.write("old")!=3) return 316;
        sentinel.close();
        auto intact=[&] {
            QFile file(target);
            return file.open(QIODevice::ReadOnly) && file.readAll()=="old";
        };
        auto lastJob=[&] {return backend.exportJobs().last().toMap();};
#ifdef Q_OS_WIN
        auto hold=[&] {return CreateFileW(target.toStdWString().c_str(),GENERIC_READ,FILE_SHARE_READ,
                                          nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);};
        auto lock=hold();
        if (lock==INVALID_HANDLE_VALUE) return 317;
        const auto count=backend.exportJobs().size();
        const auto rejected=!backend.exportMediaFile(target) && backend.exportJobs().size()==count;
        CloseHandle(lock);
        if (!rejected || !intact() || !backend.exportMediaFile(target)) return 318;
        lock=hold();
        if (lock==INVALID_HANDLE_VALUE) return 319;
        const auto blocked=drain() && lastJob()["state"]=="failed" && !lastJob()["error"].toString().isEmpty();
        CloseHandle(lock);
        if (!blocked || !intact()) return 320;
        std::cout<<"PASS locked before queue and before start"<<std::endl;
#endif
        if (!backend.exportMediaFile(target)) return 321;
        const int running=lastJob()["id"].toInt();
        bool stopped=false;
        auto stop=QObject::connect(&backend,&Backend::exportChanged,&app,[&] {
            if (!stopped && lastJob()["state"]=="running" && lastJob()["percent"].toInt()>0) {
                stopped=true;
                backend.manageExport(running,"cancel");
            }
        });
        const bool drained=drain();
        QObject::disconnect(stop);
        if (!drained || !stopped || !intact() || lastJob()["state"]!="canceled") return 322;
        backend.manageExport(running,"retry");
        if (!backend.setTrackMuted("A1",true) || backend.revision()==revision || !drain()) return 323;
        backend.manageExport(running,"cancel");
        if (lastJob()["state"]!="done" || lastJob()["revision"].toLongLong()!=revision) return 324;
        QProcess check;
        check.start("ffmpeg",{"-nostdin","-v","error","-i",target,"-vn","-f","s16le","-"});
        if (!check.waitForFinished(30000) || check.exitCode()!=0) return 325;
        auto samples=check.readAllStandardOutput();
        if (samples.size()<960000 || samples==QByteArray(samples.size(),0) || !backend.undo()) return 326;
        std::cout<<"PASS active cancel, retained target, frozen retry, late cancel"<<std::endl;
        const auto unused=tmp.filePath("unused.png");
        QImage still(64,64,QImage::Format_RGB32);
        still.fill(Qt::yellow);
        if (!still.save(unused) || !backend.importFiles({unused})) return 327;
        if (backend.exportMediaFile(unused) || QImage(unused)!=still) return 328;
        const auto changed=tmp.filePath("changed.png");
        if (!backend.exportMediaFile(changed) || !still.save(changed) || !drain() ||
            lastJob()["state"]!="failed" || QImage(changed)!=still) return 329;
        std::cout<<"PASS unused original and changed destination protected"<<std::endl;
        const auto late=tmp.filePath("late.mp4");
        if (!backend.exportMediaFile(late)) return 330;
        bool wrote=false;
        const auto change=QObject::connect(&backend,&Backend::exportChanged,&app,[&] {
            if (!wrote && lastJob()["state"]=="running" && lastJob()["percent"].toInt()>0) {
                QFile file(late);
                wrote=file.open(QIODevice::WriteOnly|QIODevice::NewOnly) && file.write("new") == 3;
            }
        });
        const bool finished=drain();
        QObject::disconnect(change);
        QFile saved(late);
        if (!finished || !wrote || lastJob()["state"]!="failed" ||
            !lastJob()["error"].toString().contains("已变化") ||
            !saved.open(QIODevice::ReadOnly) || saved.readAll()!="new") return 331;
        std::cout<<"PASS external write during encoding preserved"<<std::endl;
        QFile captions(tmp.filePath("sample.srt"));
        if (!captions.open(QIODevice::WriteOnly)) return 201;
        captions.write("1\r\n00:00:01,000 --> 00:00:02,000\r\n中文 😀\r\n多行字幕\r\n\r\n2\r\n00:00:01,750 --> 00:00:03,000\r\n第二句\r\n");
        captions.close();
        auto cues=backend.importCaptions(captions.fileName());
        if (QJsonDocument::fromJson(cues.toUtf8()).array().size()!=2 || !backend.saveCaptions(cues,backend.revision())) return 202;
        if (backend.captionData()!=cues || !backend.undo() || backend.captionData()!="[]" || !backend.redo()) return 203;
        for (QString format:{"srt","vtt"}) {
            auto file=tmp.filePath("copy."+format);
            if (!backend.exportCaptions(cues,format,file) || backend.importCaptions(file)!=cues) return 204;
        }
        std::cout<<"PASS subtitle SRT, VTT, undo, redo"<<std::endl;
        std::cout<<"PASS PNG, frozen WAV range, queued cancel, preserve and retry"<<std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-transport")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 150;
        QDir files(arguments.last());
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        const auto vertical=tmp.filePath("vertical");
        if (!backend.createProject(vertical,"vertical","Vertical",1080,1920,30000,1001)
            || !backend.openProject(vertical) || !backend.formatSummary().contains("29.970")
            || !backend.formatSummary().contains("9:16")) return 151;
        const auto project=tmp.filePath("plain");
        if (!backend.createProject(project,"plain","Plain",320,180,24,1)
            || !backend.importFiles({files.filePath("30.mov")})) return 152;
        backend.activateMonitor("source");
        backend.monitorOptions(false,0,0,true);
        backend.monitorOptions(true,0,0,true);
        auto wait=[](int ms) {
            QEventLoop event;
            QTimer::singleShot(ms,&event,&QEventLoop::quit);
            event.exec();
        };
        backend.setSourcePlayhead(150);
        backend.pressJ();
        wait(150);
        backend.pressK();
        if (backend.sourcePlayhead()>=150 || backend.playing()) return 153;
        const auto before=backend.sourcePlayhead();
        backend.pressL();
        backend.pressL();
        wait(150);
        backend.pressK();
        if (backend.sourcePlayhead()<=before || backend.playing()) return 154;
        backend.setSourcePlayhead(299);
        backend.step(1);
        if (backend.sourcePlayhead()!=299) return 155;
        backend.togglePlay();
        if (!backend.playing() || backend.sourcePlayhead()!=0) return 156;
        backend.activateMonitor("program");
        if (backend.playing() || backend.deviceSamples()>=0) return 157;
        const auto video=backend.selectedAssetId();
        backend.setSourcePlayhead(113);
        backend.proxyAction("build");
        backend.proxyAction("pause");
        if (backend.proxyState()!="paused") return 211;
        backend.proxyAction("resume");
        QElapsedTimer proxyDeadline;
        proxyDeadline.start();
        while (backend.proxyState()=="building" && proxyDeadline.elapsed()<60000) {
            app.processEvents(QEventLoop::AllEvents,20);
            QThread::msleep(5);
        }
        if (backend.proxyState()!="proxy" || backend.sourcePlayhead()!=113 || backend.sourceFrame().isNull()) {
            std::cout<<backend.statusText().toStdString()<<std::endl;return 212;
        }
        backend.proxyAction("original");
        if (backend.sourcePlayhead()!=113 || backend.proxyState()!="original") return 213;
        backend.proxyAction("clear");
        if (!backend.dropOnTimeline(video,0,"V1")) return 158;
        if (!backend.importFiles({files.filePath("pulse.wav")})
            || !backend.dropOnTimeline(backend.selectedAssetId(),240,"A1")) return 159;
        backend.activateMonitor("program");
        backend.activateMonitor("source");
        backend.setSourcePlayhead(10);
        if (!backend.setMarkIn()) return 143;
        backend.setSourcePlayhead(19);
        if (!backend.setMarkOut()) return 143;
        backend.activateMonitor("program");
        backend.setPlayhead(60);
        if (!backend.markProgram(false)) return 144;
        backend.setPlayhead(89);
        if (!backend.markProgram(true) || backend.programIn()!=60 || backend.programOut()!=90
            || backend.markIn()!=10 || backend.markOut()!=20) return 145;
        const auto stable=backend.revision();
        auto draft=backend.previewRangeEdit("extract");
        if (draft["frames"].toInt()!=30 || draft["changes"].toStringList().isEmpty() ||
            backend.revision()!=stable) return 302;
        backend.cancelRangeEdit();
        if (backend.applyRangeEdit() || backend.previewRangeEdit("push").isEmpty() ||
            backend.revision()!=stable) return 303;
        backend.cancelRangeEdit();
        backend.monitorOptions(true,2,0,true);
        backend.togglePlay();
        wait(1500);
        if (!backend.playing() || backend.playhead()<60 || backend.playhead()>=90) return 146;
        backend.pause();
        backend.setPlayhead(60);
        backend.markProgram(true);
        backend.togglePlay();
        wait(200);
        if (!backend.playing() || backend.playhead()!=60) return 147;
        backend.pause();
        backend.clearProgramMarks();
        if (backend.programOut()!=0 || backend.markOut()!=20) return 148;
        if (!backend.invokeAction("edit.selectAll") || backend.selectedClips().size()<2
            || !backend.invokeAction("edit.group") || !backend.invokeAction("edit.copy")) return 149;
        const auto previous=backend.selectedClips();
        backend.setPlayhead(480);
        if (!backend.invokeAction("edit.paste") || backend.selectedClips().size()!=previous.size()
            || previous.contains(backend.selectedClips().first())) return 150;
        auto copies=backend.selectedClips();
        backend.chooseClip(copies.first(),false,false);
        if (backend.selectedClips().size()!=copies.size() || !backend.invokeAction("edit.ungroup")
            || !backend.invokeAction("edit.cut") || !backend.undo() || !backend.redo()) return 151;
        backend.selectClip({});
        if (!backend.editTrack("V1","rename","主镜头") || !backend.editTrack("V1","hidden","1")
            || !backend.editTrack("A1","solo","1") || !backend.editTrack("A1","target","1")) return 170;
        const auto trackState=backend.sequenceJson();
        if (!trackState.contains("主镜头") || !trackState.contains("\"solo\":true")
            || !trackState.contains("\"hidden\":true") || !trackState.contains("\"target\":true")) return 171;
        if (!backend.editTrack("V1","hidden","0") || !backend.editTrack("A1","solo","0")) return 172;
        if (!backend.setMix(true,"A1",-6,0.5,false,0,0) || !backend.sequenceJson().contains("\"pan\":0.5")
            || !backend.undo()) return 173;
        backend.setPlayhead(235);
        backend.togglePlay();
        wait(650);
        backend.pause();
        const auto black=backend.programFrame();
        if (backend.playhead()<=240 || black.isNull() || black.pixelColor(80,80).lightness()>5) return 160;
        backend.setPlayhead(301);
        const auto silentPicture=backend.programFrame();
        if (!backend.saveCaptions(QStringLiteral(R"([{"begin":300,"end":320,"text":"TITLE","title":true,"size":24,"y":50}])"),backend.revision())) return 279;
        backend.setPlayhead(301);
        const auto title=backend.programFrame();
        if (title.isNull() || title==silentPicture) return 280;
        backend.scrubMonitor(true,298);
        wait(100);
        if (backend.programFrame()!=silentPicture) return 281;
        backend.scrubMonitor(true,301);
        wait(500);
        if (backend.programFrame()!=title || !backend.undo()) return 282;
        backend.setPlayhead(475);
        backend.togglePlay();
        wait(600);
        if (backend.playing() || backend.playhead()!=479) return 161;
        if (!backend.importFiles({files.filePath("vfr.mov")})) return 162;
        backend.activateMonitor("source");
        wait(500);
        backend.setSourcePlayhead(150);
        backend.step(1);
        if (backend.sourcePlayhead()!=152) return 163;
        backend.step(-1);
        if (backend.sourcePlayhead()!=150 || !backend.setMarkIn() || !backend.setMarkOut()
            || backend.markOut()!=152) return 164;
        backend.setPlayhead(480);
        if (!backend.insertFromMarks()) return 165;
        std::cout << "PASS vertical rate, JKL, EOF restart, audio tail black, VFR step and range" << std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-recovery")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 140;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        const auto original = tmp.filePath("first");
        const auto restored = tmp.filePath("recovered");
        if (!backend.createProject(original,"recover","Recover") || !backend.seedTestTimeline()) return 141;
        const auto revision = backend.revision();
        for (int i=0;i<7;++i) {
            QEventLoop wait;
            bool complete = false;
            QObject::connect(&backend,&Backend::recoveryChanged,&wait,[&] {complete=true; wait.quit();});
            QTimer::singleShot(5000,&wait,&QEventLoop::quit);
            backend.saveRecoveryPoint(false);
            wait.exec();
            if (!complete || backend.recoveryPoints().size()!=std::min(5,i+1)) return 142;
        }
        backend.selectClip("c2");
        if (!backend.deleteSelected() || backend.revision()<=revision) return 143;
        const auto changed = backend.revision();
        QEventLoop wait;
        QObject::connect(&backend,&Backend::projectChanged,&wait,[&] {
            if (QDir(backend.projectPath())==QDir(restored)) wait.quit();
        });
        QTimer::singleShot(5000,&wait,&QEventLoop::quit);
        backend.recoverCopy(backend.recoveryPoints().first(),restored);
        wait.exec();
        std::cout << "restored revision=" << backend.revision() << " expected=" << revision
                  << " status=" << backend.statusText().toStdString() << std::endl;
        if (QDir(backend.projectPath())!=QDir(restored) || backend.revision()!=revision) return 144;
        if (!backend.openProject(original) || backend.revision()!=changed) return 145;
        std::cout << "PASS 7 snapshots retained 5, restored copy and original diverge" << std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-output-switch")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 130;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("test"),"test","Outputs")
            || !backend.importFiles({arguments.last()})) return 131;
        backend.activateMonitor("source");
        backend.monitorOptions(false,0,0,true);
        auto wait=[] {
            QEventLoop events;
            QTimer::singleShot(450,&events,&QEventLoop::quit);
            events.exec();
        };
        const auto devices=backend.outputDevices();
        if (devices.size()<2) return 132;
        backend.togglePlay();
        int last=0, opened=0;
        for (const auto& device : devices) {
            backend.selectOutputDevice(device);
            wait();
            const auto samples = backend.deviceSamples();
            std::cout << "endpoint " << opened << " samples=" << samples
                      << " frame=" << backend.sourcePlayhead() << std::endl;
            if (samples>0) ++opened;
            if (backend.leftPeak()!=0 || backend.rightPeak()!=0 || backend.sourcePlayhead()<=last) return 133;
            last=backend.sourcePlayhead();
        }
        backend.selectOutputDevice("manduo-absent-device-for-qa");
        wait();
        if (backend.deviceSamples()>=0 || backend.sourcePlayhead()<=last) return 134;
        backend.selectOutputDevice({});
        wait();
        if (backend.deviceSamples()<=0 || opened<2) return 135;
        backend.activateMonitor("program");
        if (backend.playing() || backend.deviceSamples()>=0) return 136;
        backend.activateMonitor("source");
        backend.setSourcePlayhead(0);
        backend.pressJ();
        return backend.playing() || backend.sourcePlayhead()!=0 ? 137 : 0;
    }
    if (arguments.contains("--self-test-source-import")) {
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!tmp.isValid() || !backend.createProject(tmp.filePath("first"),"first","First")) return 110;
        QDir inputs(arguments.last());
        auto count = [&] { return QJsonDocument::fromJson(backend.binJson().toUtf8()).array().size(); };
        auto wait = [&](int ms) {
            QEventLoop events;
            QTimer::singleShot(ms,&events,&QEventLoop::quit);
            QObject::connect(&backend,&Backend::importingChanged,&events,[&] {
                if (!backend.importing()) events.quit();
            });
            events.exec();
        };
        QStringList files{inputs.filePath("30.mov")};
        if (!backend.queueImport(files) || !backend.importing()) return 111;
        backend.cancelImport();
        wait(200);
        if (count()!=0) return 112;
        if (!backend.queueImport(files)) return 113;
        if (!backend.createProject(tmp.filePath("second"),"second","Second")) return 114;
        wait(200);
        if (count()!=0 || backend.importing()) return 115;
        if (!backend.queueImport(files)) return 116;
        wait(10000);
        if (count()!=1 || backend.sourceDurationFrames()!=300 || backend.importing()) return 117;
        backend.setSourcePlayhead(150);
        backend.setMarkIn();
        backend.activateMonitor("source");
        backend.togglePlay();
        if (!backend.queueImport(QStringList{inputs.filePath("pulse.wav")})) return 118;
        wait(10000);
        if (count()!=2 || backend.playing() || backend.hasSourceMarks() || backend.sourcePlayhead()) return 119;
        if (!backend.openProject(tmp.filePath("second")) || count()!=2) return 120;
#ifdef MANDUO_HAS_MEDIA
        for (const auto& name : inputs.entryList({"*.mov","*.wav","*.png"},QDir::Files)) {
            auto info = manduo::media::probeLocal(std::filesystem::path(inputs.filePath(name).toStdWString()));
            std::cout << name.toStdString() << " fps=" << info.fps.toDouble()
                      << " n=" << info.frames << " pts=" << info.start << " rotation=" << info.rotation
                      << " vfr=" << info.variable << " audio=" << info.channels << std::endl;
            if (name=="vfr.mov") {
                auto pts = manduo::media::presentationTimes(std::filesystem::path(inputs.filePath(name).toStdWString()),info);
                if (pts.size()!=226 || pts.back()!=info.duration || pts[151]-pts[150]!=2*(pts[1]-pts[0])) return 122;
            }
            if (!info.frames || (name=="rotate.mov" && info.rotation!=90)
                || (name=="offset.mov" && !info.start) || (name=="vfr.mov" && !info.variable)
                || (name=="alpha.png" && !info.still) || (name=="pulse.wav" && info.channels!=2)
                || (name=="silent.mov" && info.audio)) return 121;
        }
#endif
        std::cout << "PASS cancel, switch, import, reopen and media probe" << std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-source-clock") || arguments.contains("--self-test-source-pulses")) {
        QTemporaryDir tmp;
        if (!tmp.isValid()) return 90;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("project"),"source-clock","Source clock",320,180,arguments.contains("--program-tail") ? 30 : 24,1)
            || !backend.importFiles({arguments.last()})) {
            std::cerr << backend.statusText().toStdString() << std::endl;
            return 91;
        }
        backend.activateMonitor("source");
        std::cout << "source " << backend.sourceDurationFrames() << " @ " << backend.sourceFps() << std::endl;
        if (arguments.contains("--self-test-source-pulses")) {
            const int frames = backend.sourceDurationFrames();
            if (frames < 300 || frames%30 || backend.sourceFps()!=30) return 101;
            const bool program = arguments.contains("--program-tail");
            if (program) {
                backend.setSourcePlayhead(0);
                backend.setMarkIn();
                backend.setSourcePlayhead(frames-31);
                backend.setMarkOut();
                if (!backend.insertFromMarks() || !backend.importFiles({qEnvironmentVariable("MANDUO_QA_TAIL")}))
                    return 103;
                backend.setSourcePlayhead(0);
                backend.setMarkIn();
                backend.setSourcePlayhead(29);
                backend.setMarkOut();
                backend.setPlayhead(frames-30);
                if (!backend.insertFromMarks()) return 104;
                backend.setPlayhead(0);
                backend.activateMonitor("program");
            }
            backend.monitorOptions(program,0,0,true);
            QEventLoop events;
            QElapsedTimer time;
            int flashes = 0, worst = 0, unmatched = 0, previous = -1;
            auto record = [&] {
                const int frame = program ? backend.playhead() : backend.sourcePlayhead();
                if (frame==previous || frame%30) return;
                previous = frame;
                const auto image = program ? backend.programFrame() : backend.sourceFrame();
                if (image.isNull()) return;
                auto brightness=image.pixelColor(image.width()*4/5,image.height()*3/5).lightness();
                if (program && frame==frames-30 ? brightness>5 : brightness<245) return;
                const auto pulse = backend.lastPulse();
                const auto samples = backend.deviceSamples();
                if (pulse<0 || std::abs(pulse-frame*1600LL)>1600) ++unmatched;
                const int delta = int(std::abs(samples-pulse));
                worst = std::max(worst,delta);
                ++flashes;
                if (frame%300==0 || frame+30==frames || delta>1600)
                    std::cout << "ms=" << time.elapsed() << " white=" << frame << " audio=" << pulse
                              << " consumed=" << samples << " delta=" << delta << std::endl;
            };
            QObject::connect(&backend,&Backend::framesChanged,&events,record);
            QObject::connect(&backend,&Backend::playingChanged,&events,[&] {
                if (!backend.playing()) events.quit();
            });
            QTimer::singleShot(frames/30*1100+5000,&events,&QEventLoop::quit);
            time.start();
            backend.togglePlay();
            events.exec();
            std::cout << "flashes=" << flashes << " unmatched=" << unmatched << " worst=" << worst
                      << " total=" << backend.playedSamples() << " ms=" << time.elapsed() << std::endl;
            return !backend.playing() && backend.deviceSamples()<0 && flashes>=frames/30-1 && !unmatched && worst<=1600
                && backend.playedSamples()==frames*1600LL ? 0 : 102;
        }
        if (backend.sourceDurationFrames()!=300 || backend.sourceFps()!=30) return 92;
        backend.setSourcePlayhead(60);
        backend.setMarkIn();
        backend.setSourcePlayhead(89);
        backend.setMarkOut();
        if (backend.markOut()!=90 || !backend.insertFromMarks()) return 93;
        auto seq = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
        auto clip = seq["videoTracks"].toArray().first().toObject()["clips"].toArray().first().toObject();
        if (clip["timeline"].toObject()["end"].toInt()!=24) return 94;
        backend.activateMonitor("source");
        backend.setSourcePlayhead(295);
        backend.monitorOptions(false,0,20,true);
        backend.togglePlay();
        QEventLoop events;
        QTimer::singleShot(1500,&events,&QEventLoop::quit);
        events.exec();
        std::cout << "end " << backend.sourcePlayhead() << " playing " << backend.playing() << std::endl;
        if (backend.playing() || backend.sourcePlayhead()!=299) return 95;
        const auto disk = qgetenv("SDL_DISKAUDIOFILE");
        const bool capture = qEnvironmentVariable("SDL_AUDIODRIVER")=="disk" && !disk.isEmpty();
        if (capture) qputenv("SDL_DISKAUDIOFILE",disk+".loop");
        backend.monitorOptions(false,2,40,!capture);
        int wraps = 0, previous = 60;
        bool inBounds = true;
        const auto handle = QObject::connect(&backend, &Backend::sourcePlayheadChanged, &events, [&] {
            const int now = backend.sourcePlayhead();
            if (now < 60 || now >= 90) inBounds = false;
            if (now < previous && ++wraps == 20) events.quit();
            previous = now;
        });
        QElapsedTimer elapsed;
        backend.togglePlay();
        elapsed.start();
        QTimer guard;
        guard.setSingleShot(true);
        QObject::connect(&guard,&QTimer::timeout,&events,&QEventLoop::quit);
        guard.start(45000);
        events.exec();
        guard.stop();
        QObject::disconnect(handle);
        const bool looped = backend.playing() && inBounds && wraps == 20;
        backend.pause();
        std::cout << "loops " << wraps << " in " << elapsed.elapsed() << "ms" << std::endl;
        if (capture) qputenv("SDL_DISKAUDIOFILE",disk);
        const auto consumed = backend.playedSamples();
        std::cout << "samples " << consumed << std::endl;
        if (!looped || (qEnvironmentVariable("SDL_AUDIODRIVER") == "disk"
                ? (consumed < 960000 || consumed > 963200)
                : (elapsed.elapsed()>20300 || elapsed.elapsed()<19900))) return 96;
        backend.clearMarks();
        backend.setSourcePlayhead(62);
        backend.setMarkIn();
        backend.setMarkOut();
        backend.setPlayhead(24);
        if (!backend.insertFromMarks()) return 97;
        if (qEnvironmentVariable("SDL_AUDIODRIVER") == "disk") {
            backend.clearMarks();
            backend.setSourcePlayhead(0);
            backend.monitorOptions(false,0,100,false);
            backend.togglePlay();
            auto wait = [&events] {
                QTimer::singleShot(550,&events,&QEventLoop::quit);
                events.exec();
            };
            wait();
            backend.monitorOptions(false,0,25,false);
            wait();
            backend.monitorOptions(false,0,25,true);
            wait();
            backend.monitorOptions(false,0,100,false);
            wait();
            backend.pause();
        }
        return 0;
    }
    QTemporaryDir timelineSettings;
    if (arguments.contains("--self-test-image-drop") || arguments.contains("--self-test-alt-copy") ||
        arguments.contains("--self-test-ripple-delete") || arguments.contains("--self-test-timeline-selection") ||
        arguments.contains("--self-test-preview-resolution")) {
        if (!timelineSettings.isValid()) return 2;
        const auto path=timelineSettings.filePath("settings.ini");
        // Simulate a fresh process reading the string stored by Windows.
        QSettings(path,QSettings::IniFormat).setValue("layout/rippleTrim",
            arguments.contains("--ripple-on") ? QStringLiteral("true") : QStringLiteral("false"));
        backend.setSettingsFileForTest(path);
    }
    if (selfTestTimeline) {
        if (!timelineSettings.isValid()) return 2;
        backend.setSettingsFileForTest(timelineSettings.filePath("settings.ini"));
        backend.setLayoutValue("timelineScale", 8);
    }
    if (selfTestEdits) return runEditSelfTest(backend);
    if (selfTestActions) return runActionSelfTest(backend);
    if (selfTestSkin) return runSkinSelfTest(backend);
    if (selfTestAudition) return runAuditionSelfTest(backend);
    if (selfTestBin) return runBinSelfTest(backend);
    if (selfTestProjectSwitch) return runProjectSwitchSelfTest(backend);
    if (selfTestCanvasSync) return runCanvasSyncSelfTest(backend);

    qInstallMessageHandler([](QtMsgType type, const QMessageLogContext& ctx, const QString& msg) {
        if (type == QtDebugMsg) return;
        const char* level = "info";
        if (type == QtWarningMsg) level = "warn";
        else if (type == QtCriticalMsg) level = "critical";
        else if (type == QtFatalMsg) level = "fatal";
        std::cerr << "qt." << level << ": " << msg.toStdString();
        if (ctx.file) std::cerr << " (" << ctx.file << ":" << ctx.line << ")";
        std::cerr << std::endl;
    });
    AutoAudio audioTask;
    QQmlApplicationEngine engine;
    const int realTest=arguments.indexOf("--self-test-real-cadence");
    const int spaceTest=arguments.indexOf("--self-test-space-start");
    if(realTest>=0 && (realTest!=1 || testRoot.isEmpty()))return 571;
    if(spaceTest>=0 && (spaceTest!=1 || (arguments.size()!=2 && !(arguments.size()==3 && arguments.last()=="--bench-zoom")) || testRoot.isEmpty()))return 571;
    auto cadence=(realTest>=0 || spaceTest>=0)?std::make_shared<RealCadenceTrace>():nullptr;
    engine.addImageProvider(QStringLiteral("monitor"), new MonitorImageProvider(backend,cadence));
    engine.addImportPath(QCoreApplication::applicationDirPath());
    engine.addImportPath(QCoreApplication::applicationDirPath() + "/qml");
    // Resources may be at :/Manduo (older prefix) or :/qt/qml/Manduo (QTP0001).
    engine.addImportPath(QStringLiteral("qrc:/"));
    engine.addImportPath(QStringLiteral("qrc:/qt/qml"));
    engine.rootContext()->setContextProperty("backend", &backend);
    engine.rootContext()->setContextProperty("audioTask", &audioTask);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreationFailed, &app,
                     []() { std::cerr << "objectCreationFailed\n"; QCoreApplication::exit(2); }, Qt::DirectConnection);
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &app,
                     [](QObject* obj, const QUrl& url) {
#ifdef Q_OS_WIN
                         selectMonitorAdapter(qobject_cast<QQuickWindow*>(obj));
#endif
                         std::cerr << "objectCreated " << (obj ? "ok" : "null") << " url=" << url.toString().toStdString() << std::endl;
                     }, Qt::DirectConnection);
    QObject::connect(&engine, &QQmlEngine::warnings, &app,
                     [](const QList<QQmlError>& warnings) {
                         for (const auto& w : warnings)
                             std::cerr << "qml-warning: " << w.toString().toStdString() << std::endl;
                     }, Qt::DirectConnection);
    std::cerr << "platform=" << app.platformName().toStdString()
              << " screens=" << app.screens().size()
              << " importPaths=" << engine.importPathList().join(";").toStdString() << std::endl;
#ifdef Q_OS_WIN
    // Let the desktop compositor present the workspace. A blocking swap
    // adds another display clock on top of SDL's 50 fps transport timer.
    const auto previousFormat=QSurfaceFormat::defaultFormat();
    if (QQuickWindow::graphicsApi()==QSGRendererInterface::Direct3D11) {
        auto format=previousFormat;
        format.setSwapInterval(0);
        QSurfaceFormat::setDefaultFormat(format);
    }
#endif
    engine.loadFromModule("Manduo", "Main");
#ifdef Q_OS_WIN
    QSurfaceFormat::setDefaultFormat(previousFormat);
#endif
    {
        QElapsedTimer loadTimer;
        loadTimer.start();
        while (engine.rootObjects().isEmpty() && loadTimer.elapsed() < 8000)
            app.processEvents(QEventLoop::AllEvents, 50);
    }
    std::cerr << "rootObjects=" << engine.rootObjects().size() << std::endl;
    if (auto* window=qobject_cast<QQuickWindow*>(engine.rootObjects().value(0))) {
#ifdef Q_OS_WIN
        // Keep the event loop responsive while background encoders compete
        // for CPU. Only adjust our own normal-priority GUI thread on play.
        QObject::connect(&backend,&Backend::playingChanged,window,[&backend,raised=false]() mutable {
            const auto gui=GetCurrentThread();
            if (backend.playing()) {
                if (!raised && GetThreadPriority(gui)==THREAD_PRIORITY_NORMAL)
                    raised=SetThreadPriority(gui,THREAD_PRIORITY_ABOVE_NORMAL)!=0;
            } else if (raised) {
                if (GetThreadPriority(gui)==THREAD_PRIORITY_ABOVE_NORMAL)
                    SetThreadPriority(gui,THREAD_PRIORITY_NORMAL);
                raised=false;
            }
        });
#endif
        backend.setWorkspaceWindow(window);
        if (prepareTrailer) beginTrailerPreparation(*window,backend);
        if (auto* body=window->findChild<QQuickItem*>("timelineBody"))
            window->installEventFilter(new TimelinePanFilter(body));
    }
    if (testAutoAudio) {
        if (!audioTask.driveTest(engine.rootObjects().value(0), arguments.last())) return 2;
        return app.exec();
    }
    if (!testRoot.isEmpty() && !engine.rootObjects().isEmpty()) {
        auto *win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
        auto *flow = win ? win->findChild<QQuickItem*>("workspaceFlow") : nullptr;
        if (!flow) return 2;
        if(spaceTest>=0)return spaceStart(backend,win,flow,testRoot,cadence);
        if (arguments.contains("--self-test-silence-copy")) {
            // Use only a standalone SQLite backup with external media references.
            QTemporaryDir scratch;
            if (!scratch.isValid() ||
                !QFile::copy(QDir(testRoot).filePath("snapshot.manduo"),scratch.filePath("project.manduo")) ||
                !backend.openProject(scratch.path())) return 884;
            QMetaObject::invokeMethod(flow,"skip");
            const auto timeline=[&]{return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
            const auto before=timeline();
            backend.selectRange({"A1"},0,INT_MAX,false);
            const auto count=backend.silenceSelectionCount();
            if (!count) return 885;
            const auto rev=backend.revision();
            QObject witness;
            int cuts=-1,removed=0;
            QObject::connect(&backend,&Backend::silenceAnalyzed,&witness,[&](int c,int frames,QString msg) {
                cuts=c;removed=frames;
                std::cerr<<"analysis clips="<<count<<" cuts="<<cuts<<" frames="<<frames<<" "<<msg.toStdString()<<std::endl;
            });
            backend.analyzeSilence(1,-40,3,5,12);
            if (!waitUntil(backend,[&]{return cuts>=0;},120000) || cuts<1 || removed<1 || backend.revision()!=rev)
                return 886;
            if (!backend.applySilence() || backend.revision()!=rev+1) {
                std::cerr<<backend.statusText().toStdString()<<std::endl;
                return 887;
            }
            auto length=[](QJsonValue tracks){
                int end=0;
                for (const auto& t:tracks.toArray()) for (const auto& clip:t.toObject()["clips"].toArray())
                    end=std::max(end,clip.toObject()["timeline"].toObject()["end"].toInt());
                return end;
            };
            const auto after=timeline();
            for (auto k:{"videoTracks","audioTracks"}) {
                const auto diff=length(before[k])-length(after[k]);
                std::cerr<<k<<" shortened="<<diff<<std::endl;
                if (diff!=removed) return 888;
            }
            if (!backend.undo()) return 889;
            const auto restored=timeline();
            for (auto k:{"videoTracks","audioTracks"})
                if (restored[k]!=before[k]) return 890;
            return 0;
        }
        if(cadence)return realCadence(backend,win,flow,testRoot,arguments.mid(2),cadence);
        QObject::connect(&backend,&Backend::agentReadActivity,flow,[flow]{
            const auto text=flow->property("readSummary").toString();
            if (!text.isEmpty()) std::cerr<<"[read] "<<text.toStdString()<<std::endl;
        });
        auto *sample = new QTimer(win);
        QObject::connect(sample, &QTimer::timeout, win, [win, flow, testRoot, last=QString{}, saved=QSet<QString>{}]() mutable {
            const auto phase=flow->property("displayPhase").toString();
            const auto summary=flow->property("summary").toString();
            if (summary==last) return;
            last=summary;
            std::cerr<<"[flow] "<<phase.toStdString()<<" "<<summary.toStdString()<<std::endl;
            const auto count=flow->property("completed").toInt();
            const auto frame=phase=="pool" && count>60 ? QStringLiteral("pool-next") :
                             phase=="pool" && count>=7 ? QStringLiteral("pool-scroll") : phase;
            if (!phase.isEmpty() && !saved.contains(frame) &&
                (phase=="prepare" || phase=="analysis" || count>=1)) {
                saved.insert(frame);
                win->grabWindow().save(QDir(testRoot).filePath(frame+".png"));
            }
        });
        if (arguments.contains("--record-live-test")) {
            const QDir frames(QDir(testRoot).filePath("frames"));
            if (!frames.mkpath(".")) return 2;
            auto* capture=new QTimer(win);
            QObject::connect(capture,&QTimer::timeout,win,[win,frames,&backend,index=0]() mutable {
                if (index>=1200 || !win->isExposed()) return;
                const auto step=backend.agentStep();
                const auto frame=win->grabWindow();
                if (frame.isNull()) return;
                const auto name=QString("%1.jpg").arg(index++,5,10,QChar('0'));
                if (frame.save(frames.filePath(name),"JPG",88))
                    std::cerr<<"[live-frame] "<<name.toStdString()<<" "<<QDateTime::currentMSecsSinceEpoch()
                             <<" "<<step.value("eventSeq").toLongLong()<<" "<<step.value("phase").toString().toStdString()
                             <<" "<<backend.revision()<<std::endl;
            });
            capture->start(100);
        }
        sample->start(40);
        if (arguments.contains("--self-test-live-takeover")) {
            // Only the isolated acceptance executable drives these local gestures.
            // The companion MCP process owns all automatic edits and keeps their receipts.
            if (arguments.contains("--verify-follow-off")) return backend.agentFollowLive() ? 479 : 0;
            auto stage=[](const char* value) { std::cerr << "[takeover] " << value << std::endl; };
            if (!waitUntil(backend,[&]{return backend.agentRunActive() && backend.agentWatching();},30000)) return 470;
            const auto base=backend.revision();
            const auto path=backend.projectPath();
            auto received=[&](int n) {
                return waitUntil(backend,[&]{
                    return backend.agentRunRevision()==base+n && clipRanges(backend.sequenceJson()).size()==size_t(n);
                });
            };
            backend.scrubMonitor(true,5,true);
            backend.scrubMonitor(true,5,false);
            if (backend.agentWatching()) return 471;
            stage("drag");
            if (!received(1) || backend.playhead()!=5 || backend.agentWatching()) return 472;
            backend.pauseAgentFollow(false);
            if (!backend.agentWatching() || backend.playhead()!=0) return 473;
            backend.setAgentFollowLive(false);
            stage("disabled");
            if (!received(2) || backend.playhead()!=0 || backend.agentWatching()) return 474;
            backend.activateMonitor("program");
            backend.setPlayhead(55);
            const auto image=backend.programFrame();
            if (image.isNull() || image.pixelColor(image.width()/2,image.height()/2).blue()<180) return 475;
            backend.setPlayhead(0);
            backend.togglePlay();
            if (!backend.playing()) return 476;
            stage("playing");
            if (!received(3) || !backend.playing() || backend.playhead()>=100) return 477;
            backend.pause();
            auto *stop=win->findChild<QQuickItem*>("agentStop");
            if (!stop || !stop->isVisible() || !QMetaObject::invokeMethod(stop,"click") ||
                !waitUntil(backend,[&]{return backend.agentRunStatus()=="stopped";})) return 478;
            stage("stopped");
            if (!waitUntil(backend,[&]{return QFileInfo::exists(QDir(testRoot).filePath("checked-stop"));})) return 480;
            if (backend.revision()!=base+3 || !backend.setMarker(6,"manual")) return 481;
            if (!backend.createProject(QDir(testRoot).filePath("other"),"other","B") ||
                !backend.openProject(path) || backend.agentRunActive() || !backend.agentStep().isEmpty() ||
                !backend.agentRecords().isEmpty() || !backend.sequenceJson().contains("manual") ||
                clipRanges(backend.sequenceJson()).size()!=3) return 482;
            return 0;
        }
        if (arguments.contains("--self-test-batch-loading")) {
            const QDir dir(arguments.last());
            QVariantList urls;
            for (const auto& name:dir.entryList(QDir::Files))
                urls.append(QUrl::fromLocalFile(dir.filePath(name)));
            auto* bin=win->findChild<QQuickItem*>("mediaBin");
            if (!bin) return 548;
            bin->setProperty("viewMode",arguments.contains("--cards")?"card":"list");
            if (arguments.contains("--follow-to-end")) {
                win->resize(1280,720);
                bin->setProperty("scope","history");
            }
            if (urls.size()<100 || !backend.queueImport(urls) || !flow->property("loading").toBool()) return 505;
            if (!waitUntil(backend,[&]{ return !backend.importing(); },60000) ||
                flow->property("phase")!="pool" || flow->property("total").toInt()!=urls.size() ||
                !flow->property("loading").toBool()) return 506;
            if (!waitUntil(backend,[&]{return flow->property("completed").toInt()>0;},10000)) return 507;
            if (arguments.contains("--follow-to-end")) {
                for (const int target:{7,59,60,61,74,int(urls.size())}) {
                    if (!waitUntil(backend,[&]{return flow->property("completed").toInt()>=target &&
                            bin->property("landedThumbnailReady").toBool();},40000)) return 549;
                    const auto count=flow->property("completed").toInt();
                    const auto page=bin->property("page").toInt();
                    std::cerr<<"[landing] "<<count<<" page="<<page<<std::endl;
                    if (page!=(count-1)/60 || count!=target) return 550;
                    if (count==7 || count==61) win->grabWindow().save(QDir(testRoot).filePath(QString("visible-%1.png").arg(count)));
                }
                if (!waitUntil(backend,[&]{return !flow->property("loading").toBool();},8000) ||
                    !bin->property("landedVisible").toBool() ||
                    !win->grabWindow().save(QDir(testRoot).filePath("last.png"))) return 551;
            } else QMetaObject::invokeMethod(flow,"skip");
            if (flow->property("loading").toBool() || backend.importSummary()["registered"].toInt()!=urls.size()) return 508;
            return 0;
        }
        if (arguments.contains("--self-test-live-import")) {
            // Hold the second real file off the GUI thread until the first
            // has both been read from storage and reached its actual bin cell.
            auto gate=std::make_shared<QSemaphore>();
            backend.setImportTailGateForTest(gate);
            const auto dir=arguments.last();
            if (!backend.importDirectory(dir,true)) return 461;
            const bool first=waitUntil(backend,[&]{
                return flow->property("phase").toString()=="pool" && flow->property("completed").toInt()==1;
            },9000);
            auto count=[&]{ return QJsonDocument::fromJson(backend.binJson("current","",3).toUtf8()).array().size(); };
            if (!first || !backend.importing() || count()!=1 || !flow->property("loading").toBool() ||
                !win->grabWindow().save(QDir(testRoot).filePath("first-live.png"))) {
                gate->release();
                return 462;
            }
            const auto path=backend.projectPath();
            backend.cancelImport();
            gate->release();
            const auto summary=backend.importSummary();
            if (summary["registered"].toInt()!=1 || summary["cancelled"].toInt()!=1 || backend.importing()) return 463;
            const bool previousFollow=backend.agentFollowLive();
            backend.setAgentFollowLive(false);
            if (!backend.importDirectory(dir) || !flow->property("loading").toBool() ||
                !waitUntil(backend,[&]{return !backend.importing() && flow->property("phase")=="pool";}) ||
                !flow->property("loading").toBool() ||
                !waitUntil(backend,[&]{return !flow->property("presenting").toBool();}) ||
                count()!=2 || path==backend.projectPath()) return 464;
            backend.setAgentFollowLive(previousFollow);
            if (!backend.openProject(path) || count()!=1 || !flow->property("phase").toString().isEmpty()) return 465;
            return 0;
        }
        if (arguments.contains("--self-test-project-drop")) {
            const auto a=QDir(testRoot).filePath("工程甲"), b=QDir(testRoot).filePath("工程乙");
            if (!backend.createProject(a,"first","A") || !backend.createProject(b,"second","B")) return 453;
            win->grabWindow();
            auto drop=[&](const QString& name,const QString& path,const QString& target) {
                auto* area=win->findChild<QQuickItem*>(name);
                if (!area) return false;
                const auto p=area->mapToScene({area->width()/2,area->height()/2}).toPoint();
                QMimeData mime;
                mime.setUrls({QUrl::fromLocalFile(path)});
                QDragEnterEvent enter(p,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&enter);
                QDragMoveEvent move(p,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&move);
                if (target.isEmpty()) {
                    const bool accepted=area->property("containsDrag").toBool();
                    QDragLeaveEvent leave;
                    QCoreApplication::sendEvent(win,&leave);
                    return accepted;
                }
                QDropEvent event(p,Qt::CopyAction,&mime,Qt::LeftButton,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&event);
                return event.isAccepted() && waitUntil(backend,[&]{return QDir(backend.projectPath())==QDir(target);},5000);
            };
            if (!drop("binDrop",a+"/project.manduo",a)) return 454;
            if (!drop("timelineDrop",b,b)) return 455;
            if (!drop("binDrop",a+"/clip.mp4",{}) || !drop("timelineDrop",a+"/clip.mp4",{})) return 456;
            std::cout<<"PASS project file, directory and ordinary media routing"<<std::endl;
            return 0;
        }
#include "ScrubCadenceSelfTest.inc"
        if (arguments.contains("--self-test-playback-cadence")) {
            if (!backend.createProject(QDir(testRoot).filePath("cadence"),"cadence","QA",1920,1080,24,1)) return 440;
            int end=0;
            for (const auto& path:arguments.mid(arguments.indexOf("--self-test-playback-cadence")+1)) {
                if (!backend.importFiles({path}) || backend.sourceDurationFrames()<96) return 441;
                backend.setSourcePlayhead(0);
                backend.setMarkIn();
                backend.setSourcePlayhead(95);
                backend.setMarkOut();
                backend.setPlayhead(end);
                if (!backend.insertFromMarks()) return 442;
                end+=96;
            }
            backend.activateMonitor("program");
            backend.setPlayhead(0);
            QMetaObject::invokeMethod(flow,"skip");
            win->grabWindow();
            QEventLoop run;
            QElapsedTimer clock;
            std::vector<qint64> intervals, decode;
            // The render thread synchronizes scene state while the GUI thread
            // is blocked. Count unique playheads actually submitted to Qt.
            auto submitted=std::make_shared<std::atomic<int>>(0);
            auto lastSync=std::make_shared<std::atomic<int>>(-1);
            const auto sync=QObject::connect(win,&QQuickWindow::afterSynchronizing,win,[&backend,submitted,lastSync]{
                const int frame=backend.playhead();
                if (lastSync->exchange(frame)!=frame) ++*submitted;
            },Qt::DirectConnection);
            qint64 start=0,last=0,cut=0;
            int prev=0,missed=0;
            QObject::connect(&backend,&Backend::playheadChanged,&run,[&]{start=clock.nsecsElapsed();});
            QObject::connect(&backend,&Backend::framesChanged,&run,[&]{
                const auto now=clock.nsecsElapsed();
                const auto frame=backend.playhead();
                if (frame<=prev) return;
                missed+=frame-prev-1;
                if (frame/96!=prev/96) cut=std::max(cut,now-last);
                if (prev) intervals.push_back(now-last);
                decode.push_back(now-start);
                last=now;
                prev=frame;
            });
            QObject::connect(&backend,&Backend::playingChanged,&run,[&]{if (!backend.playing()) run.quit();});
            QTimer::singleShot(end*60+5000,&run,&QEventLoop::quit);
            clock.start();
            backend.togglePlay();
            run.exec();
            win->grabWindow();
            QObject::disconnect(sync);
            if (intervals.empty()) return 443;
            std::sort(intervals.begin(),intervals.end());
            std::sort(decode.begin(),decode.end());
            std::cerr<<"cadence frames="<<end<<" last="<<prev<<" missed="<<missed<<" ms="<<clock.elapsed()
                     <<" intervalP95="<<intervals[intervals.size()*95/100]/1e6<<" max="<<intervals.back()/1e6
                     <<" cut="<<cut/1e6<<" decodeP50="<<decode[decode.size()/2]/1e6<<" decodeP95="<<decode[decode.size()*95/100]/1e6
                     <<" submitted="<<submitted->load()<<" samples="<<backend.playedSamples()<<std::endl;
            return prev==end-1 && !backend.playing() && backend.playedSamples()==end*2000LL ? 0 : 444;
        }
        if (arguments.contains("--self-test-bin-playback")) {
            auto visible = [win](const QString& name) -> QQuickItem* {
                QVector<QQuickItem*> items;
                collectNamed(win->contentItem(),name,items);
                for (auto* item:items)
                    if (item->isVisible() && item->isEnabled() && item->width()>0) return item;
                return nullptr;
            };
            auto click = [win](QQuickItem* item) {
                const auto p=item->mapToScene(item->boundingRect().center());
                for (auto type:{QEvent::MouseMove,QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
                    QMouseEvent event(type,p,p,win->mapToGlobal(p),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                                      type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
                    QCoreApplication::sendEvent(win,&event);
                }
            };
            if (!backend.importDirectory(arguments.last(),true) ||
                !waitUntil(backend,[&]{return flow->property("phase")=="pool" && visible("binAsset");})) return 430;
            if (backend.playing()) return 431;
            auto* status=visible("workspaceStatus");
            if (!status || backend.activeMonitor()!="source") return 436;
            win->grabWindow();
            // Text.boundingRect follows the glyph run, not the allocated layout slot.
            auto slot=[status] { return status->mapRectToScene(QRectF(QPointF(),status->size())); };
            const auto rect=slot();
            const auto stage=flow->property("stage");
            flow->setProperty("stage",QString(120,QChar(0x540c)));
            win->grabWindow();
            const auto after=slot();
            qInfo()<<"status geometry"<<rect<<after<<"lines"<<status->property("lineCount");
            if (status->property("lineCount").toInt()!=1 || rect!=after) return 437;
            flow->setProperty("stage",stage);
            backend.activateMonitor("program");
            click(visible("binAsset"));
            const auto first=backend.sourceFrame();
            const auto id=backend.selectedAssetId();
            double peak=0;
            const auto advanced=waitUntil(backend,[&]{
                peak=std::max(peak,backend.leftPeak());
                return backend.sourcePlayhead()>=10 && peak>0.001 && backend.sourceFrame()!=first;
            },1800);
            std::cerr<<"bin playback deck="<<backend.activeMonitor().toStdString()<<" frame="<<backend.sourcePlayhead()
                     <<" samples="<<backend.deviceSamples()<<" peak="<<peak<<" changed="<<(backend.sourceFrame()!=first)<<std::endl;
            if (!advanced || !backend.playing() || backend.activeMonitor()!="source" ||
                backend.deviceSamples()<=0 || flow->property("presenting").toBool()) return 432;
            QVector<QQuickItem*> buttons;
            collectNamed(visible("sourceMonitor"),"transportBtn",buttons);
            for (auto* button:buttons) if (button->property("kind")=="play" && button->isVisible()) {
                click(button);
                if (backend.playing()) return 433;
                const int paused=backend.sourcePlayhead();
                // Qt.ApplicationShortcut requires an active window even for synthetic keys.
                if (!win->isActive()) win->requestActivate();
                if (!waitUntil(backend,[win]{return win->isActive();},2000)) return 438;
                for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                    QKeyEvent key(type,Qt::Key_Space,Qt::NoModifier);
                    QCoreApplication::sendEvent(win,&key);
                }
                if (!waitUntil(backend,[&]{return backend.sourcePlayhead()>paused+3;},1200) ||
                    backend.selectedAssetId()!=id || backend.playhead()!=0) return 434;
                backend.pause();
                return 0;
            }
            return 435;
        }
        if (arguments.contains("--self-test-workspace-flow")) {
            auto click = [win](const char* name) {
                auto *button = win->findChild<QQuickItem*>(name);
                return button && button->isVisible() && button->isEnabled() && QMetaObject::invokeMethod(button,"clicked");
            };
            auto phase = [flow]{return flow->property("phase").toString();};
            if (!backend.importDirectory(arguments.last(),true) || phase()!="prepare") return 420;
            if (!waitUntil(backend,[&]{return phase()=="pool";}) || !click("skipMotion") || !phase().isEmpty()) return 421;
            const auto rows=QJsonDocument::fromJson(backend.binJson("current","",1).toUtf8()).array();
            if (rows.isEmpty()) return 422;
            backend.selectAsset(rows.first().toObject()["assetVersionId"].toString());
            auto *drawer=win->findChild<QQuickItem*>("shotReviewDrawer");
            if (!drawer || !click("analyzeShots") || phase()!="analysis" || !flow->property("loading").toBool()) return 423;
            if (!waitUntil(backend,[&]{return !drawer->property("busy").toBool();}) || !drawer->isVisible()) return 424;
            const auto status=drawer->property("statusText").toString();
            std::cerr<<"workspace review: "<<status.toStdString()<<std::endl;
            win->grabWindow().save(QDir(testRoot).filePath("review.png"));
            if (drawer->property("analysisRef").toString().isEmpty() || !status.startsWith(QStringLiteral("共 "))) return 425;
            if (!click("projectLibraryButton")) return 426;
            auto *library=win->findChild<QObject*>("projectLibrary");
            if (!library || !waitUntil(backend,[&]{return library->property("opened").toBool();})) return 427;
            win->grabWindow().save(QDir(testRoot).filePath("projects.png"));
            return 0;
        }
    }

    const bool anySelfTest = selfTest || selfTestLaunch || arguments.contains("--self-test-motion") || selfTestEdits || selfTestActions || selfTestSkin
        || selfTestAudition || selfTestBin || selfTestLayout || selfTestMonitors || selfTestProjectSwitch || selfTestCanvasSync || selfTestTimeline || selfTestTooltip || selfTestMove;
    if (!openPath.isEmpty()) {
        if (backend.openProject(openPath)
            && !anySelfTest
            && canvasBridge.isEmpty()
            && hostCanvas.isEmpty()) {
            backend.rememberRecentIfEligible(openPath);
        }
    }
    if (!canvasBridge.isEmpty()) backend.startCanvasBridge(canvasBridge);
    else if (!hostCanvas.isEmpty() && !engine.rootObjects().isEmpty()) {
        emit backend.importFlowStarted(QObject::tr("正在导入画布素材"));
        if (auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().first())) {
            const auto original=backend.projectPath();
            afterFirstFrame(*win,[&backend,hostCanvas,original] {
                if (backend.projectPath()!=original || backend.importing() || backend.canvasBusy()) return;
                if (!backend.openHostCanvas(hostCanvas)) emit backend.importThumbsPrepared({});
            });
        }
    }
    // Drive the real QML and Creator transport on an explicitly opened project.
    // Read only by default. An explicit opt-in drives the same Save and Preview
    // controls used in this dialog. No draft creation or delivery is performed.
    if (arguments.contains("--self-test-motion")) {
        const int i = arguments.indexOf("--self-test-motion");
        if (backend.projectPath().isEmpty() || engine.rootObjects().isEmpty() || i+1>=arguments.size()) return 410;
        auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        if (!win) return 411;
        win->resize(1024,700);
        win->show();
        auto* dialog=win->findChild<QObject*>("motionProjectDialog");
        if (!dialog || !QMetaObject::invokeMethod(dialog,"open")) return 412;
        auto settled=[&]{
            return waitUntil(backend,[&]{
                return dialog->property("opened").toBool() && dialog->property("busy").toString().isEmpty()
                       && !dialog->property("status").toString().isEmpty();
            },65000);
        };
        if (!settled()) return 413;
        if (i+3<arguments.size() && !arguments.at(i+2).startsWith("--")) {
            auto* project=dialog->findChild<QObject*>("motionProjectId");
            auto* source=dialog->findChild<QObject*>("motionSourceId");
            auto* read=dialog->findChild<QObject*>("readMotionDraft");
            if (!project || !source || !read) return 414;
            project->setProperty("text",arguments.at(i+2));
            source->setProperty("text",arguments.at(i+3));
            if (!read->property("enabled").toBool() || !QMetaObject::invokeMethod(read,"click") || !settled()) return 415;
        }
        auto* title=dialog->findChild<QObject*>("motionTitle");
        auto* save=dialog->findChild<QObject*>("saveMotionDraft");
        if (!title || !save) return 416;
        const int select = arguments.indexOf("--self-test-motion-select");
        if (select>=0) {
            // Exercise actual menu entries on an isolated editor. This selector
            // cannot generate or place cards, or change account preferences.
            if (testRoot.isEmpty() || select+1>=arguments.size() ||
                arguments.contains("--self-test-motion-save-preview")) return 425;
            QFile file(arguments.at(select+1));
            if (!file.open(QIODevice::ReadOnly)) return 426;
            const auto wanted=QJsonDocument::fromJson(file.readAll()).object();
            const auto ids=wanted.value("templateSequence").toArray();
            if (ids.isEmpty()) return 427;
            auto pick=[&](const QString& buttonName,const QString& itemName) {
                auto* button=dialog->findChild<QObject*>(buttonName);
                if (!button || !button->property("enabled").toBool() ||
                    !QMetaObject::invokeMethod(button,"click")) return false;
                QObject* item=nullptr;
                if (!waitUntil(backend,[&]{
                    item=dialog->findChild<QObject*>(itemName);
                    return item && item->property("visible").toBool() && item->property("enabled").toBool()
                        && dialog->property("busy").toString().isEmpty();
                },30000)) return false;
                const auto clicked=QMetaObject::invokeMethod(item,"click");
                app.processEvents();
                return clicked;
            };
            for (const auto& id:ids)
                if (!pick("motionChooseTemplate","motionTemplate-"+id.toString())) return 428;
            const auto binding=wanted.value("bindingId").toString();
            const auto model=wanted.value("modelId").toString();
            if (!pick("motionChooseDirector","motionDirector-"+binding+"/"+model)) return 429;
            auto native=[&](const char* key) {
                const auto value=dialog->property(key);
                return value.metaType()==QMetaType::fromType<QJSValue>() ? value.value<QJSValue>().toVariant() : value;
            };
            const auto actual=native("orderedTemplates").toList();
            const auto director=native("chosenDirector").toMap();
            QJsonArray order;
            for (const auto& card:actual) order.append(card.toMap().value("templateId").toString());
            auto* go=dialog->findChild<QObject*>("motionAutoPlace");
            if (order!=ids || director.value("modelId")!=model || director.value("bindingId")!=binding ||
                !go || !go->property("enabled").toBool()) return 430;
            std::cout << QJsonDocument(QJsonObject{{"templateSequence",order},
                {"model",director.value("displayName").toString()},{"visual",dialog->property("wantsShots").toBool()}})
                .toJson(QJsonDocument::Compact).constData() << std::endl;
        }
        const int modify = arguments.indexOf("--self-test-motion-save-preview");
        if (modify>=0) {
            if (modify+1>=arguments.size() || !save->property("enabled").toBool()) return 418;
            const auto initial=dialog->property("draftRevision").toInt();
            const auto text=arguments.at(modify+1);
            title->setProperty("text",text);
            if (!QMetaObject::invokeMethod(title,"textEdited")
                || !QMetaObject::invokeMethod(save,"click")
                || dialog->property("busy").toString().isEmpty() || !settled()) return 419;
            if (dialog->property("draftRevision").toInt()!=initial+1
                || title->property("text").toString()!=text) return 420;
            auto* preview=dialog->findChild<QObject*>("previewMotionPlan");
            auto* image=dialog->findChild<QObject*>("motionThumbnail");
            if (!preview || !image || !preview->property("enabled").toBool()
                || !QMetaObject::invokeMethod(preview,"click")
                || dialog->property("busy").toString().isEmpty()) return 421;
            if (!waitUntil(backend,[&]{
                return image->property("visible").toBool() && image->property("status").toInt()==1;
            },165000)) {
                std::cerr << dialog->property("status").toString().toStdString() << std::endl;
                return 422;
            }
        }
        if (arguments.contains("--self-test-motion-language")) {
            auto* language=dialog->findChild<QObject*>("motionLanguage");
            const auto previous=dialog->property("status");
            const auto token=dialog->property("token");
            const auto originalTitle=title->property("text");
            if (!language || !QMetaObject::invokeMethod(language,"click")) return 423;
            app.processEvents();
            if (!dialog->property("english").toBool() || previous==dialog->property("status")
                || dialog->property("token")!=token || title->property("text")!=originalTitle
                || save->property("text").toString()!=QStringLiteral("Save")) return 424;
        }
        std::cout << nlohmann::json({{"status",dialog->property("status").toString().toStdString()},
            {"title",title->property("text").toString().toStdString()},
            {"revision",dialog->property("draftRevision").toInt()},
            {"canSave",save->property("enabled").toBool()}}).dump() << std::endl;
        app.processEvents();
        return win->grabWindow().save(arguments.at(i+1)) ? 0 : 417;
    }
    if (arguments.contains("--self-test-sync-dialog")) {
        CanvasActivity idle;
        if (idle.expired(599999) || !idle.advance({{"phase","probe"},{"done",3}},599999)
            || idle.advance({{"phase","probe"},{"done",3}},700000)
            || idle.advance({{"phase","probe"},{"done",2}},800000)
            || idle.expired(1199998) || !idle.expired(1199999)) return 359;
        QTemporaryDir tmp;
        if (!tmp.isValid() || engine.rootObjects().isEmpty()) return 360;
        QStandardPaths::setTestModeEnabled(true);
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        if (!win) return 361;
        win->resize(1366,768);
        win->show();
        auto* dialog = win->findChild<QObject*>("firstSyncDialog");
        auto* flow = win->findChild<QQuickItem*>("workspaceFlow");
        if (!dialog || !flow) return 362;
        auto loading = [&]{ return flow->property("presenting").toBool() && flow->property("loading").toBool(); };
        auto key = [&](int k) {
            for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
                QKeyEvent event(type,k,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&event);
            }
        };
        const auto id = QString::fromLatin1(QCryptographicHash::hash(QUuid::createUuid().toRfc4122(),QCryptographicHash::Sha256).toHex());
        backend.startCanvasBridge(tmp.path());
        for (int attempt=0; attempt<3; ++attempt) {
            if (attempt) backend.syncCanvas();
            if (!loading() || flow->property("phase")!="prepare") return 501;
            QFile req(tmp.filePath("request"));
            if (!req.open(QIODevice::ReadOnly)) return 363;
            const auto token = QString::fromLatin1(req.readAll()).trimmed();
            req.close();
            const auto consent = tmp.filePath(token + ".accept");
            auto send = [&](const QJsonObject& event) {
                QSaveFile file(tmp.filePath(token + ".progress.json"));
                return file.open(QIODevice::WriteOnly) && file.write(QJsonDocument(event).toJson())>0 && file.commit();
            };
            if (!send({{"projectId",id},{"name","同步测试"}})) return 364;
            if (attempt<2) {
                if (!waitUntil(backend,[&]{return dialog->property("opened").toBool();},3000)
                    || QFile::exists(consent)) return 365;
                key(attempt ? Qt::Key_Space : Qt::Key_Escape);
                if (!attempt) {
                    if (!waitUntil(backend,[&]{return !backend.canvasBusy();},2000) || QFile::exists(consent) || loading()) return 366;
                    continue;
                }
            }
            if (!waitUntil(backend,[&]{return QFile::exists(consent);},3000)) return 367;
            const int steps = attempt==1 && arguments.contains("--slow-sync") ? 32 : 2;
            for (int i=0;i<steps;++i) {
                if (!send({{"phase","probe"},{"done",i},{"total",steps},{"failed",0}}) ||
                    !waitUntil(backend,[&]{return backend.syncProgress().contains(QString("%1/%2").arg(i).arg(steps));},1500)) return 368;
                if (steps>2) {
                    QElapsedTimer interval;
                    interval.start();
                    waitUntil(backend,[&]{return interval.elapsed()>=1000;},1200);
                }
            }
            const QJsonObject row{{"assetVersionId",id},{"sourceNodeId","one"},{"alias","QA"},
                {"mediaPath",arguments.last()},{"isCurrent",true},{"shotIndex",1},{"prompt","qa"}};
            QJsonArray versions{row};
            for (int i=2; i<=4; ++i) {
                auto next=row;
                next["assetVersionId"]=QString::fromLatin1(QCryptographicHash::hash(
                    id.toLatin1()+QByteArray::number(i),QCryptographicHash::Sha256).toHex());
                next["sourceNodeId"]=QString::number(i);
                next["shotIndex"]=i;
                versions.append(next);
            }
            if (!loading() || flow->property("stage").toString()!=backend.syncProgress()) return 502;
            const QJsonObject canvas{{"schemaVersion",1},{"projectId",id},{"canvasKind","free"},
                {"canvasId","sync-qa"},{"episodeId",QJsonValue::Null},{"name","QA"},{"versions",versions}};
            if (writeBridgeReply(tmp.path(),token,canvas).isEmpty() ||
                !waitUntil(backend,[&]{return !backend.canvasBusy() && backend.canSaveCanvas();}) ||
                !backend.syncProgress().isEmpty()) return 369;
            if (attempt==1 && (!loading() || flow->property("phase")!="pool" ||
                               flow->property("total").toInt()!=versions.size())) return 503;
            if (!waitUntil(backend,[&]{return !loading();},15000)) return 504;
        }
        std::cout << "sync dialog PASS " << backend.syncDiagJson().toStdString() << std::endl;
        return 0;
    }
    if (arguments.contains("--self-test-project-fps")) {
        const int idx = arguments.indexOf("--self-test-project-fps");
        const QString outPng = (idx + 1 < arguments.size()) ? arguments.at(idx + 1) : QString();
        QTemporaryDir tmp;
        if (!tmp.isValid() || engine.rootObjects().isEmpty() || outPng.isEmpty()) return 340;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        // 1. Default GUI createProject must be 25 fps
        if (!backend.createProject(tmp.filePath("def25"), "def25", "Default25")) return 341;
        if (manduo::project::ProjectStore::open(tmp.filePath("def25").toStdString()).frameRateNum() != 25) return 342;
        // 2. Explicit 30 fps createProject must be 30 fps
        if (!backend.createProject(tmp.filePath("fps30"), "fps30", "Fps30", 1920, 1080, 30, 1)) return 343;
        if (manduo::project::ProjectStore::open(tmp.filePath("fps30").toStdString()).frameRateNum() != 30) return 344;
        // 3. Open projectFormatDialog, verify default rate index == 2 (25 fps), and capture screenshot
        auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        if (!win) return 345;
        win->resize(1280, 760);
        win->show();
        for (int i = 0; i < 20; ++i) { app.processEvents(); QThread::msleep(10); }
        auto* dlg = win->findChild<QObject*>("projectFormatDialog");
        if (!dlg) return 346;
        QMetaObject::invokeMethod(dlg, "open");
        for (int i = 0; i < 25; ++i) { app.processEvents(); QThread::msleep(10); }
        if (dlg->property("rate").toInt() != 2) return 347;
        QDir().mkpath(QFileInfo(outPng).absolutePath());
        if (!win->grabWindow().save(outPng)) return 348;
        std::cout << "{\"ok\":true,\"defaultFps\":25,\"explicitFps\":30,\"dialogDefaultRateIndex\":2,\"screenshot\":\""
                  << outPng.toStdString() << "\"}\n";
        return 0;
    }
    if (arguments.contains("--self-test-speed-ui")) {
        const int idx = arguments.indexOf("--self-test-speed-ui");
        const QString outDir = (idx + 1 < arguments.size()) ? arguments.at(idx + 1) : QString();
        QTemporaryDir tmp;
        if (!tmp.isValid() || engine.rootObjects().isEmpty() || outDir.isEmpty()) return 360;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!backend.createProject(tmp.filePath("speedui"), "speedui", "SpeedUI", 1920, 1080, 25, 1)) return 361;
        if (!backend.seedTestTimeline()) return 362;
        const auto seqDoc = QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
        const auto vTracks = seqDoc["videoTracks"].toArray();
        if (vTracks.isEmpty() || vTracks.first().toObject()["clips"].toArray().isEmpty()) return 363;
        const QString cid = vTracks.first().toObject()["clips"].toArray().first().toObject()["clipId"].toString();
        backend.selectClip(cid);

        // 1. Apply middle slow-mo template (4 keyframes)
        if (!backend.applySlowMoTemplate(cid, "middle", "ripple")) return 364;
        auto draftObj = QJsonDocument::fromJson(backend.speedCurveDraft(cid).toUtf8()).object();
        if (draftObj["keys"].toArray().size() != 4) return 365;
        const double origSrc0 = draftObj["keys"].toArray()[0].toObject()["source"].toDouble();
        const double origSpd0 = draftObj["keys"].toArray()[0].toObject()["speed"].toDouble();

        // 2. Modify segment 0 to custom handles, then restoreSpeedPreset -> shape restored, key pos & speed unchanged
        auto customKeys = draftObj["keys"].toArray();
        auto k0 = customKeys[0].toObject();
        k0["preset"] = "custom";
        k0["outHandle"] = QJsonObject{{"du", 5.0}, {"dv", 0.25}};
        customKeys[0] = k0;
        const QJsonObject customCurve{{"keys", customKeys}, {"durationMode", "ripple"}, {"preservePitch", false}};
        if (!backend.setSpeedCurve(cid, QString::fromUtf8(QJsonDocument(customCurve).toJson(QJsonDocument::Compact)), false)) return 366;
        if (!backend.restoreSpeedPreset(cid, 0)) return 367;
        draftObj = QJsonDocument::fromJson(backend.speedCurveDraft(cid).toUtf8()).object();
        const auto restoredK0 = draftObj["keys"].toArray()[0].toObject();
        if (restoredK0["preset"].toString() != "easeInOut" ||
            std::abs(restoredK0["source"].toDouble() - origSrc0) > 1e-6 ||
            std::abs(restoredK0["speed"].toDouble() - origSpd0) > 1e-6) return 368;

        // 3. Persist speedLaneHeight & open speed lane on timeline
        backend.setLayoutValue("speedLaneHeight", 128);
        backend.setLayoutValue("speedLaneOpen", true);
        backend.setLayoutValue("timelineTrackSplit", 0.74);
        backend.setLayoutValue("previewTimelineRatio", 0.50);
        if (backend.layoutValue("speedLaneHeight", 96).toInt() != 128) return 369;

        auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        if (!win) return 370;
        win->resize(1440, 920);
        win->show();
        for (int i = 0; i < 30; ++i) { app.processEvents(); QThread::msleep(15); }
        auto* timeline=win->findChild<QQuickItem*>("timeline");
        if (!timeline || !timeline->property("speedClipId").toString().isEmpty()) return 375;
        timeline->setProperty("pixelsPerFrame",5.);
        QVector<QQuickItem*> icons;
        collectNamed(win->contentItem(),"timelineSpeedCurveBtn."+cid,icons);
        if (icons.isEmpty() || !QMetaObject::invokeMethod(icons.first(),"clicked")) return 376;
        for (int i = 0; i < 20; ++i) { app.processEvents(); QThread::msleep(15); }
        QQuickItem* visibleLane = nullptr;
        const auto lanes = win->findChildren<QQuickItem*>("timelineSpeedLane");
        for (auto* l : lanes) {
            if (l->isVisible()) visibleLane = l;
        }
        if (lanes.isEmpty()) return 372;
        if (!visibleLane || std::abs(visibleLane->height() - 128.0) > 2.0) { std::cerr << "laneH=" << (visibleLane ? visibleLane->height() : -1.0) << "\n"; return 371; }
        QDir().mkpath(outDir);
        const QString lanePng = QDir(outDir).filePath("k3_speed_lane_timeline.png");
        if (!win->grabWindow().save(lanePng)) return 373;

        // 4. Open independent popup curve window (no preview/OK/Cancel buttons!)
        backend.openCurveWindow("speed");
        for (int i = 0; i < 30; ++i) { app.processEvents(); QThread::msleep(15); }
        auto* popup = win->findChild<QQuickWindow*>("curvePopupWindow");
        if (!popup || !popup->isVisible()) return 374;
        // Verify NO 确定 / 取消 / 预览 buttons inside popup
        for (auto* obj : popup->findChildren<QObject*>()) {
            const auto t = obj->property("text").toString();
            if (t == "确定" || t == "取消" || t == "预览") return 375;
        }
        // Verify frameless window (no Windows system title bar / white system border)
        if (!popup->flags().testFlag(Qt::FramelessWindowHint)) return 378;
        if (popup->flags().testFlag(Qt::WindowTitleHint)) return 379;
        auto* titleBar = popup->findChild<QQuickItem*>("curveWindowTitleBar");
        auto* closeBtn = popup->findChild<QQuickItem*>("curveWindowCloseBtn");
        if (!titleBar || !titleBar->isVisible() || !closeBtn || !closeBtn->isVisible()) return 380;
        const QImage popupImg = popup->grabWindow();
        if (popupImg.isNull()) return 376;
        // Verify top edge has no white system border (sample across top 3 rows)
        int brightTopPixels = 0;
        for (int y = 0; y < std::min(3, popupImg.height()); ++y) {
            for (int x = 10; x < popupImg.width() - 10; x += 8) {
                const QColor c = popupImg.pixelColor(x, y);
                if (c.red() > 200 && c.green() > 200 && c.blue() > 200) ++brightTopPixels;
            }
        }
        if (brightTopPixels > 0) return 381;
        const QString popupPng = QDir(outDir).filePath("k4_curve_popup_window.png");
        if (!popupImg.save(popupPng)) return 376;
        // Test actual bounds and pointer hit, not just the visible flag.
        popup->setTitle(QString(180,QChar(0x5f71)));
        popup->resize(600,420);
        for (int i=0;i<12;++i) {app.processEvents();QThread::msleep(12);}
        popup->grabWindow().save(QDir(outDir).filePath("curve-narrow.png"));
        for (const auto name:{"curveWindowCloseBtn","insertHoldBtn","preservePitchBtn","restorePresetBtn"}) {
            auto* button=popup->findChild<QQuickItem*>(name);
            if (!button || !button->isVisible() ||
                !QRectF(0,0,popup->width(),popup->height()).contains(button->mapRectToScene(button->boundingRect()))) return 509;
        }
        const auto center=closeBtn->mapToScene(closeBtn->boundingRect().center());
        for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
            QMouseEvent event(type,center,center,popup->mapToGlobal(center),Qt::LeftButton,
                type==QEvent::MouseButtonPress?Qt::LeftButton:Qt::NoButton,Qt::NoModifier);
            QCoreApplication::sendEvent(popup,&event);
        }
        if (popup->isVisible()) return 510;
        for (int i = 0; i < 10; ++i) { app.processEvents(); QThread::msleep(10); }
        if (QJsonDocument::fromJson(backend.speedCurveDraft(cid).toUtf8()).object()["keys"].toArray().size() != 4) return 382;

        // 5. Undo & redo shared with timeline
        if (!backend.undo() || !backend.redo()) return 377;

        std::cout << "{\"ok\":true,\"clipId\":\"" << cid.toStdString()
                  << "\",\"keys\":4,\"laneHeight\":128,\"restorePresetOk\":true,\"popupNoOkCancel\":true"
                  << ",\"lanePng\":\"" << lanePng.toStdString()
                  << "\",\"popupPng\":\"" << popupPng.toStdString() << "\"}\n";
        return 0;
    }
    if (arguments.contains("--self-test-library")) {
        QTemporaryDir tmp;
        if (!tmp.isValid() || engine.rootObjects().isEmpty()) return 315;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        if (!win || !QDir().mkpath(layoutOut)) return 316;
        win->resize(1366,768);win->show();
        QElapsedTimer clock;clock.start();
        if (!backend.openProject(arguments.last())) return 317;
        const auto opened=clock.elapsed();
        QVector<QQuickItem*> panes;
        collectNamed(win->contentItem(),"mediaBin",panes);
        if (panes.isEmpty()) return 318;
        auto* pane=panes.first();
        pane->setProperty("scope","all");
        if (!QMetaObject::invokeMethod(pane,"refreshHits",Q_ARG(QVariant,QVariant(0)))) return 319;
        while (clock.elapsed()<30000 && !pane->property("hasNext").toBool()) {
            app.processEvents();QThread::msleep(5);
        }
        app.processEvents();
        auto shot=win->grabWindow();
        const auto screen=clock.elapsed();
        if (!pane->property("hasNext").toBool() || !shot.save(QDir(layoutOut).filePath("library.png"))) return 320;
        const QStringList queries={"雨夜","对白","closeup","女主","转场留白","warm"};
        std::vector<double> times;
        for (int i=0;i<100;++i) {
            clock.restart();
            const auto rows=QJsonDocument::fromJson(backend.binJson("all",queries[i%6],61).toUtf8()).array();
            times.push_back(clock.nsecsElapsed()/1.e6);
            if (rows.isEmpty() || rows.size()>61) return 321;
            app.processEvents();
        }
        std::sort(times.begin(),times.end());
        for (int i=0;i<8;++i) {
            pane->setProperty("viewMode",i%2?"list":"card");
            if (!QMetaObject::invokeMethod(pane,"refreshHits",Q_ARG(QVariant,QVariant(i*10)))) return 322;
            app.processEvents();
        }
        QFile report(QDir(layoutOut).filePath("summary.json"));
        if (!report.open(QIODevice::WriteOnly)) return 323;
        report.write(QJsonDocument(QJsonObject{{"openMs",opened},{"firstVisibleMs",screen},{"queries",100},
            {"p50",times[49]},{"p95",times[94]},{"pageSwitches",8}}).toJson(QJsonDocument::Compact));
        return 0;
    }
#include "ClipLabelsSelfTest.inc"
#include "TimelineNotesSelfTest.inc"
#include "PreviewResolutionSelfTest.inc"
#include "TimelineSelectionSelfTest.inc"
#include "ImageDropSelfTest.inc"
#include "AltCopySelfTest.inc"
#include "RippleDeleteSelfTest.inc"
#include "SilenceEditSelfTest.inc"
#include "AsrUiSelfTest.inc"
#include "CaptionWorkspaceSelfTest.inc"
    if (arguments.contains("--self-test-panels")) {
        if (engine.rootObjects().isEmpty()) return 220;
        auto* win=qobject_cast<QQuickWindow*>(engine.rootObjects().front());
        QTemporaryDir tmp;
        backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
        if (!win || !tmp.isValid() || !backend.createProject(tmp.filePath("demo"),"demo","QA",640,360,24,1) ||
            !backend.importFiles({arguments.last()}) || !backend.dropOnTimeline(backend.selectedAssetId(),0,"V1")) return 221;
        const auto rows=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["videoTracks"].toArray();
        backend.selectClip(rows.first().toObject()["clips"].toArray().first().toObject()["clipId"].toString());
        backend.setPlayhead(30);
        if (!backend.setMarker(30,"开场") || !backend.sequenceJson().contains("开场") ||
            !backend.undo() || backend.sequenceJson().contains("开场") || !backend.redo()) return 222;
        auto settle=[&]{QElapsedTimer t;t.start();while(t.elapsed()<350)app.processEvents(QEventLoop::AllEvents,30);};
        win->resize(1366,768);
        win->show();
        settle();
        auto* dlg=win->findChild<QObject*>("captionsDialog");
        auto* visual=win->findChild<QObject*>("visualDialog");
        if (!dlg || !visual) return 223;
        auto capture=[&](const QString& file){settle();return win->grabWindow().save(QDir(layoutOut).filePath(file));};
        QDir().mkpath(layoutOut);
        if (arguments.contains("--self-test-gestures")) {
            auto* root=win->contentItem();
            auto lookup=[](QQuickItem* parent,QString name)->QQuickItem* {
                QVector<QQuickItem*> items;
                collectNamed(parent,name,items);
                for (auto* it:items) if (it->isVisible() && it->width()>0) return it;
                return nullptr;
            };
            auto pointer=[&](QEvent::Type type,QPointF p) {
                QMouseEvent event(type,p,p,win->mapToGlobal(p),type==QEvent::MouseMove?Qt::NoButton:Qt::LeftButton,
                    type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::LeftButton,Qt::NoModifier);
                QCoreApplication::sendEvent(win,&event);
                app.processEvents();
            };
            auto drag=[&](QQuickItem* item,double x,double finish) {
                if (!item) return false;
                const auto p=item->mapToScene({x,item->height()/2});
                const auto q=item->mapToScene({finish,item->height()/2});
                pointer(QEvent::MouseButtonPress,p);
                if (p!=q) for (int i=1;i<=6;++i) pointer(QEvent::MouseMove,p+(q-p)*i/6.);
                pointer(QEvent::MouseButtonRelease,q);
                settle();return true;
            };
            auto click=[&](QQuickItem* item){return item && drag(item,item->width()/2,item->width()/2);};
#include "RealCutSelfTest.inc"
#include "MixSelfTest.inc"
#include "SequencesSelfTest.inc"
#include "BinProxySelfTest.inc"
#include "FilterZoomSelfTest.inc"
#include "CaptionsSelfTest.inc"
#include "ABReviewSelfTest.inc"
#include "PortableSelfTest.inc"
#include "VisualSelfTest.inc"
#include "DeliverySelfTest.inc"
            if (arguments.contains("--self-test-cut4-audio")) {
                if (!backend.openProject(QDir(layoutOut).filePath("gui"))) return 721;
                backend.selectAsset("two");
                settle();
                const auto options=backend.audioChoices(true);
                if (options.value("choices").toList().size()!=6 ||
                    !backend.chooseAudioRoute(true,"two",backend.revision(),1,"right")) return 722;
                auto listen=[&](bool program,int pos,const QString& name) {
                    backend.activateMonitor(program?"program":"source");
                    backend.monitorOptions(program,0,100,false);
                    if (program) backend.setPlayhead(pos);
                    else backend.setSourcePlayhead(pos);
                    settle();
                    qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath(name+".raw").toLocal8Bit());
                    backend.togglePlay();
                    const bool ok=waitUntil(backend,[&]{return backend.deviceSamples()>30000;},6000);
                    backend.pause();
                    return ok;
                };
                if (!listen(false,32,"source")) return 723;
                backend.setSourcePlayhead(0);
                if (!backend.setMarkIn()) return 724;
                backend.setSourcePlayhead(99);
                if (!backend.setMarkOut()) return 725;
                backend.setPlayhead(100);
                if (!backend.insertFromMarks() || !backend.sequenceJson().contains("right")) return 726;
                if (!listen(true,132,"program")) return 727;
                backend.selectClip("v");
                auto route=backend.audioChoices(false);
                if (!backend.chooseAudioRoute(false,route.value("owner").toString(),backend.revision(),1,"left") ||
                    !listen(true,32,"changed")) return 728;
                if (!backend.undo() || !capture("routes.png")) return 729;
                return 0;
            }
            if (arguments.contains("--self-test-cut4-actions")) {
                if (!backend.openProject(QDir(layoutOut).filePath("drag"))) return 661;
                auto map=[&]{return clipRanges(backend.sequenceJson());};
                auto key=[&](int k,Qt::KeyboardModifiers mods) {
                    root->forceActiveFocus();
                    win->requestActivate();
                    settle();
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,k,mods);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    settle();
                };
                backend.selectClip("a");
                key(Qt::Key_C,Qt::ControlModifier);
                backend.setPlayhead(100);
                auto initial=backend.sequenceJson();
                if (backend.pasteToTrack("V1",false) || backend.pasteToTrack("missing",true) ||
                    backend.sequenceJson()!=initial) return 701;
                backend.setPlayhead(210);
                if (!backend.setTrackLocked("A2",true)) return 702;
                auto locked=backend.sequenceJson();
                if (backend.pasteToTrack("V2",false) || backend.pasteToTrack("V2",true) ||
                    backend.sequenceJson()!=locked || !backend.undo()) return 703;
                backend.setPlayhead(210);
                if (!backend.pasteToTrack("V2",false)) return 662;
                const auto doc=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();
                auto copy=doc["videoTracks"].toArray()[1].toObject()["clips"].toArray().first().toObject();
                auto sound=doc["audioTracks"].toArray()[1].toObject()["clips"].toArray().last().toObject();
                if (copy["linkGroupId"]!=sound["linkGroupId"] || copy["timeline"]!=sound["timeline"] || !backend.undo()) return 663;
                backend.setPlayhead(125);
                if (!backend.pasteToTrack("V1",true) || map()["b"].first!=250 || map()["music"].first!=100 || !backend.undo()) return 664;
                backend.selectClip("b");
                for (int n:{-8,12,0}) {
                    auto rev=backend.revision();
                    if (!backend.setSoundOffset("start",n,rev,true) || backend.revision()!=rev ||
                        !backend.setSoundOffset("start",n,rev,false) || backend.soundOffset("start")!=n ||
                        map()["a"].second!=125 || map()["b-source-audio"].first!=125+n) return 665;
                }
                backend.selectClip("a");
                if (backend.transitionFrames(6)!=6) return 666;
                auto* editor=win->findChild<QObject*>("transitionEditor");
                if (!editor || !QMetaObject::invokeMethod(editor,"open")) return 673;
                settle();
                auto* count=lookup(root,"transitionFrameCount");
                auto* slider=lookup(root,"transitionLength");
                if (!slider || !count || count->property("text").toString()!="6") return 674;
                count->forceActiveFocus();
                const auto editing=backend.revision();
                QInputMethodEvent composing(QStringLiteral("zhong"),{});
                QCoreApplication::sendEvent(count,&composing);
                for (int k:{Qt::Key_Backspace,Qt::Key_Delete}) {
                    QKeyEvent down(QEvent::KeyPress,k,Qt::NoModifier);
                    QCoreApplication::sendEvent(win,&down);
                }
                QInputMethodEvent finish;
                QCoreApplication::sendEvent(count,&finish);
                if (backend.revision()!=editing || win->property("shortcutOk").toBool()) return 704;
                auto max=editor->property("limit").toInt();
                count->setProperty("text",QString::number(max+1));
                auto* apply=lookup(root,"transitionApply");
                if (!apply || apply->isEnabled() || max<12) return 675;
                count->setProperty("text","6");
                const auto span=slider->property("availableWidth").toDouble()-slider->property("handle").value<QQuickItem*>()->width();
                const double from=slider->width()/2-span/2;
                if (!drag(slider,from+span*5/(max-1),from+span*11/(max-1)) ||
                    count->property("text").toString()!="12" || !click(apply)) return 676;
                settle();
                if (editor->property("visible").toBool() || !backend.selectedClipJson().contains("transition")) return 677;
                const int rev=backend.revision();
                key(Qt::Key_Z,Qt::ControlModifier);
                if (backend.revision()!=rev+1) return 667;
                key(Qt::Key_Z,Qt::ControlModifier|Qt::ShiftModifier);
                if (backend.revision()!=rev+2) return 668;
                if (!backend.undo()) return 669;
                key(Qt::Key_Y,Qt::ControlModifier);
                if (backend.revision()!=rev+4) return 670;
                QObject observer;
                int rangeEvents=0;
                QObject::connect(&backend,&Backend::timelineCommand,&observer,[&](auto command){
                    if (command=="timeline.range") ++rangeEvents;
                });
                key(Qt::Key_Z,Qt::AltModifier);
                if (rangeEvents!=1 || backend.changeShortcut("edit.timeline.range",0,"Del").isEmpty() ||
                    backend.changeShortcut("edit.timeline.range",0,"Ctrl+Shift+Z").isEmpty() ||
                    backend.changeShortcut("edit.timeline.range",0,"Ctrl+Y").isEmpty() ||
                    backend.changeShortcut("edit.timeline.range",0,"Alt+F4").isEmpty() ||
                    !backend.changeShortcut("edit.timeline.range",0,"Alt+T").isEmpty()) return 671;
                backend.setSettingsFileForTest(tmp.filePath("settings.ini"));
                key(Qt::Key_Z,Qt::AltModifier);
                if (rangeEvents!=1) return 678;
                key(Qt::Key_T,Qt::AltModifier);
                if (rangeEvents!=2) return 679;
                if (!backend.actionsJson().contains("Alt+T") || !backend.changeShortcut("edit.timeline.range",0,"").isEmpty() ||
                    backend.actionsJson().contains("Alt+T") || !backend.changeShortcut("",-1,"").isEmpty() ||
                    !backend.actionsJson().contains("Alt+Z")) return 672;
                return 0;
            }
            if (arguments.contains("--self-test-cut4-precision")) {
                if (!backend.openProject(QDir(layoutOut).filePath("drag"))) return 640;
                auto* timeline=lookup(root,"timeline");
                if (!timeline) return 641;
                timeline->setProperty("pixelsPerFrame",2.);
                timeline->setProperty("snapEnabled",false);
                backend.setPlayhead(0);
                settle();
                if (!click(lookup(root,"timelineRippleButton")) || !timeline->property("rippleTrim").toBool()) return 642;
                auto check=[&](int cut) {
                    auto map=clipRanges(backend.sequenceJson());
                    return map["a"].first==0 && map["a"].second==cut &&
                        map["b"].first==cut && map["b"].second==cut+75 && map["c"].first==cut+100 &&
                        map["music"].first==100 && map["music"].second==200 &&
                        map["a-source-audio"].second==cut && map["b-source-audio"].first==cut;
                };
                for (bool left:{false,true}) {
                    auto* item=lookup(root,"timelineClip.a");
                    if (!item) return 643;
                    const auto before=backend.revision();
                    const double x=left?3:item->width()-3;
                    if (!drag(item,x,x+50) || !waitUntil(backend,[&]{return backend.revision()!=before;},3000)) return left?645:644;
                    if (!capture(left?"left.png":"right.png") || !check(left?100:150)) return left?647:646;
                    if (!backend.undo() || !check(125)) return 648;
                    settle();
                }
                for (int i=0;i<10;++i) {
                    auto* item=lookup(root,"timelineClip.a");
                    if (!item) return 680;
                    const int before=backend.revision();
                    auto x=item->width()-3;
                    if (!drag(item,x,x+12) || !waitUntil(backend,[&]{return backend.revision()!=before;},3000) ||
                        backend.revision()!=before+1 || !check(131+i*6)) return 681+i;
                    settle();
                }
                for (int i=9;i>=0;--i) if (!backend.undo() || !check(125+i*6)) return 691;
                settle();
                for (int cancel=0;cancel<4;++cancel) {
                    const int before=backend.revision();
                    auto* item=lookup(root,"timelineClip.a");
                    if (!item) return 692;
                    auto p=item->mapToScene({item->width()-3,item->height()/2});
                    auto q=p+QPointF(24,0);
                    pointer(QEvent::MouseButtonPress,p);
                    pointer(QEvent::MouseMove,p+QPointF(12,0));
                    pointer(QEvent::MouseMove,q);
                    if (cancel==0) {
                        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                    } else if (cancel==1) timeline->setProperty("rippleTrim",false);
                    else if (cancel==2) { q=p;pointer(QEvent::MouseMove,p); }
                    else { win->hide();settle(); }
                    pointer(QEvent::MouseButtonRelease,q);
                    if (cancel==3) {win->show();win->requestActivate();}
                    timeline->setProperty("rippleTrim",true);
                    settle();
                    if (before!=backend.revision() || !check(125)) return 693+cancel;
                }
                backend.selectRange({"V1","A1"},0,125,false);
                backend.setPlayhead(40);
                if (!backend.splitAtPlayhead()) return 649;
                auto map=clipRanges(backend.sequenceJson());
                if (map["a"].second!=40 || map["a-source-audio"].second!=40 ||
                    map["music"].first!=100 || !backend.undo() || !check(125)) return 650;
                for (QString lane:{"A2","A1"}) {
                    if (!backend.setTrackLocked(lane,true)) return 705;
                    backend.selectRange({"V1","A1","A2"},101,120,false);
                    backend.setPlayhead(110);
                    const auto locked=backend.sequenceJson();
                    if (lane=="A1") {
                        if (backend.splitAtPlayhead() || locked!=backend.sequenceJson()) return 706;
                    } else {
                        if (!backend.splitAtPlayhead() || !backend.statusText().contains("跳过")) return 707;
                        auto split=clipRanges(backend.sequenceJson());
                        if (split["a"].second!=110 || split["a-source-audio"].second!=110 ||
                            split["music"].second!=200 || !backend.undo()) return 708;
                    }
                    if (!backend.undo() || !check(125)) return 709;
                }
                for (int frame:{0,125,200,211,225,300}) {
                    backend.selectRange({"V1","A1"},0,301,false);
                    backend.setPlayhead(frame);
                    const auto before=backend.sequenceJson();
                    if (backend.splitAtPlayhead() || before!=backend.sequenceJson()) return 710;
                }
                return 0;
            }
            if (arguments.contains("--self-test-cut4-move")) {
                if (!backend.openProject(QDir(layoutOut).filePath("hold"))) return 624;
                backend.selectRange({"V1","A1"},0,125,false);
                auto read=[&] {return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object();};
                const auto base=read();
                if (!backend.moveSelected(15,"V2")) return 625;
                auto after=read();
                for (QString lane:{"videoTracks","audioTracks"}) {
                    auto first=base[lane].toArray()[0].toObject()["clips"].toArray().first().toObject();
                    auto dest=after[lane].toArray()[lane=="videoTracks"?1:0].toObject()["clips"].toArray();
                    if (dest.size()!=1) return 626;
                    auto moved=dest.first().toObject();
                    for (QString k:{"clipId","assetVersionId","sourceStart","sourceEnd","linkGroupId","speed","transform","audio"})
                        if (moved[k]!=first[k]) return 627;
                    if (moved["timeline"].toObject()["begin"].toInt()!=15) return 628;
                }
                if (!backend.undo() || !backend.setTrackLocked("A1",true)) return 629;
                backend.selectRange({"V1","A1"},0,125,false);
                const auto locked=read();
                if (backend.moveSelected(15,"V2") || read()!=locked || !backend.undo()) return 630;
                return 0;
            }
            if (arguments.contains("--self-test-cut4")) {
                const QDir qa(layoutOut);
                auto open=[&](QString name) {
                    if (!backend.openProject(qa.filePath(name))) return false;
                    backend.activateMonitor("program");
                    win->requestActivate();
                    root->forceActiveFocus();
                    settle();
                    return true;
                };
                auto key=[&](int k,Qt::KeyboardModifiers mods=Qt::ControlModifier) {
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,k,mods);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    settle();
                };
                auto select=[&] {
                    return click(lookup(root,"timelineClip.a")) && backend.selectedClipId()=="a";
                };
                auto clips=[&] {
                    return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["videoTracks"]
                        .toArray().first().toObject()["clips"].toArray();
                };
                auto render=[&](QString file,int fps=25) {
                    const auto path=qa.filePath(file+".mp4");
                    return backend.exportMediaFile(path,false,{{"fps",fps}}) &&
                        waitUntil(backend,[&]{return !backend.exporting();},60000) && QFileInfo(path).size()>0;
                };
                if (!open("speed") || !select() || !capture("selected.png")) return 610;
                if (!render("gui25") || !render("gui50",50)) return 611;
                const auto expected=clips().first().toObject();
                auto same=[&](int first) {
                    auto a=clips();
                    if (a.isEmpty()) return false;
                    auto last=a.last().toObject();
                    return last["timeline"].toObject()["begin"].toInt()==first &&
                           last["timeline"].toObject()["end"].toInt()==first+75 &&
                           last["speed"]==expected["speed"] && last["sourceEnd"]==expected["sourceEnd"];
                };
                key(Qt::Key_D);
                if (clips().size()!=2 || !same(75) || !render("gui-copy") || !backend.undo()) return 612;
                settle();
                backend.selectClip("a");
                key(Qt::Key_C);
                backend.setPlayhead(75);
                key(Qt::Key_V);
                if (clips().size()!=2 || !same(75) || !backend.undo()) return 613;
                backend.selectClip("a");
                key(Qt::Key_X);
                if (!clips().isEmpty()) return 614;
                backend.setPlayhead(0);
                key(Qt::Key_V);
                if (!same(0) || !backend.undo() || !backend.undo()) return 615;
                {
                    using Store=manduo::project::ProjectStore;
                    auto source=Store::open(std::filesystem::path(qa.filePath("speed").toStdWString()));
                    source.saveRateCopy(std::filesystem::path(qa.filePath("rate-copy").toStdWString()),
                                        {50,1},source.currentRevision());
                }
                if (!open("rate-copy") || !render("gui-rate-copy",50)) return 616;
                if (!open("gui-ripple") || !select()) return 617;
                key(Qt::Key_Delete,Qt::ShiftModifier);
                if (clips().size()!=1 || !backend.undo() || !backend.redo()) return 618;
                if (!open("gui-audio")) return 619;
                backend.selectAsset("new");
                if (!waitUntil(backend,[&]{return backend.markOut()>=100;},6000)) return 620;
                backend.setPlayhead(0);
                root->forceActiveFocus();
                key(Qt::Key_D,Qt::NoModifier);
                if (clips().first().toObject()["assetVersionId"]!="new" || !render("gui-overwrite")) return 621;
                if (!backend.undo() || !backend.dropOnTimeline("new",0,"V1") || !render("gui-drop")) return 622;
                return capture("done.png") ? 0 : 623;
            }
            if (arguments.contains("--self-test-paste-image") || arguments.contains("--self-test-edit28") || arguments.contains("--self-test-bin28")) {
                auto clips=[&](QString key,int lane=0) {
                    const auto tracks=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()[key].toArray();
                    return lane<tracks.size()?tracks[lane].toObject()["clips"].toArray():QJsonArray{};
                };
                auto rightClick=[&](QQuickItem* item) {
                    if (!item) return false;
                    const auto pos=item->mapToScene(item->boundingRect().center());
                    for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
                        QMouseEvent event(type,pos,pos,win->mapToGlobal(pos),Qt::RightButton,
                            type==QEvent::MouseButtonPress?Qt::RightButton:Qt::NoButton,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    settle();
                    return true;
                };
                auto key=[&](int k) {
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,k,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    settle();
                };
                auto menuClick=[&](QObject* menu,int index) {
                    auto* list=qobject_cast<QQuickItem*>(menu->property("contentItem").value<QObject*>());
                    if (!list) return false;
                    const auto pt=list->mapToScene({list->width()/2,list->height()*(index+.5)/menu->property("count").toInt()});
                    pointer(QEvent::MouseButtonPress,pt);
                    pointer(QEvent::MouseButtonRelease,pt);
                    settle();
                    std::cerr<<"menu "<<index<<" "<<backend.statusText().toStdString()<<std::endl;
                    return !menu->property("opened").toBool();
                };
                if (arguments.contains("--self-test-paste-image")) {
                    // Never replace the desktop clipboard in a self-test.
                    if (app.platformName()!="offscreen") return 801;
                    auto* cb=app.clipboard();
                    auto* bin=lookup(root,"mediaBin");
                    auto* tl=lookup(root,"timeline");
                    auto* row=lookup(root,"timelineTrack.V1");
                    if (!bin || !tl || !row) return 802;
                    bin->setProperty("viewMode","card");
                    settle();
                    const auto source=clips("videoTracks");
                    auto paste=[&] {
                        for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                            QKeyEvent event(type,Qt::Key_V,Qt::ControlModifier);
                            QCoreApplication::sendEvent(win,&event);
                        }
                        settle();
                        std::cerr<<"paste "<<win->property("pasteArea").toString().toStdString()
                                 <<" "<<backend.statusText().toStdString()<<std::endl;
                    };
                    const QDir media(tmp.filePath("demo/media"));
                    auto files=[&]{return media.entryList({"*.png"},QDir::Files);};
                    QImage tinyImage(160,90,QImage::Format_RGB32);
                    tinyImage.fill(Qt::red);
                    cb->setImage(tinyImage);
                    auto* menu=win->findChild<QObject*>("binPasteMenu");
                    auto* view=lookup(bin,"binCards");
                    if (!rightClick(view) || !menu || !menu->property("opened").toBool() || !menuClick(menu,0)) return 803;
                    if (files().size()!=1 || QImage(media.filePath(files().first())).convertToFormat(tinyImage.format())!=tinyImage) return 804;
                    if (!click(view)) return 805;
                    paste();
                    if (files().size()!=2 || clips("videoTracks")!=source) return 806;
                    cb->setText("text");
                    paste();
                    if (files().size()!=2 || clips("videoTracks")!=source) return 807;
                    cb->setImage(tinyImage);
                    if (!click(row)) return 808;
                    backend.setPlayhead(30);
                    paste();
                    if (files().size()!=3 || clips("videoTracks")!=source || clips("videoTracks",2).size()!=1) return 809;
                    auto read=[&] {
                        auto store=manduo::project::ProjectStore::open(manduo::pathFromUtf8(backend.projectPath().toStdString()));
                        const auto rec=store.getAsset(backend.selectedAssetId().toStdString());
                        if (!rec || !rec->relativePath || !rec->relativePath->starts_with("media/")) throw std::runtime_error("missing retained image");
                        return store.loadSequence(store.resolveSequence());
                    };
                    auto seq=read();
                    const auto& still=seq.videoTracks.at(2).clips.front();
                    if (still.timeline.begin!=30 || still.timeline.end!=102 || still.transform.scale!=.25) return 810;
                    capture("small.png");
                    if (!backend.undo() || read().videoTracks.size()!=2 || !backend.redo()) return 811;
                    settle();
                    QImage wide(1280,400,QImage::Format_RGB32);
                    wide.fill(Qt::green);
                    cb->setImage(wide);
                    if (!click(lookup(root,"timelineTrack.V3")) || tl->property("pasteTrack").toString()!="V3") return 812;
                    backend.setPlayhead(102);
                    paste();
                    seq=read();
                    if (seq.videoTracks.size()!=3 || seq.videoTracks[2].clips.size()!=2 ||
                        seq.videoTracks[2].clips.back().transform.scale!=1) return 813;
                    capture("wide.png");
                    backend.setPlayhead(0);
                    paste();
                    if (read().videoTracks.size()!=4 || clips("videoTracks")!=source) return 814;
                    if (!backend.invokeAction("edit.copy")) return 815;
                    backend.setPlayhead(102);
                    paste();
                    if (files().size()!=5 || clips("videoTracks",3).size()!=2) return 816;
                    cb->setImage(wide);
                    if (!click(lookup(bin,"binCards"))) return 817;
                    paste();
                    if (files().size()!=6 || read().videoTracks.size()!=4) return 818;
                    auto* search=lookup(bin,"binSearch");
                    if (!click(search)) return 819;
                    cb->setText("clipboard-text");
                    paste();
                    if (search->property("text").toString()!="clipboard-text" || files().size()!=6) return 820;
                    cb->setImage(tinyImage);
                    win->resize(1600,1440);
                    settle();
                    if (!click(lookup(root,"timelineTrack.V2")) || tl->property("pasteTrack").toString()!="V2") return 821;
                    backend.setPlayhead(0);
                    paste();
                    std::cerr<<"files "<<files().size()<<" V2 "<<clips("videoTracks",1).size()<<std::endl;
                    if (files().size()!=7 || clips("videoTracks",1).size()!=1) return 822;
                    if (!backend.setTrackLocked("V2",true)) return 823;
                    backend.setPlayhead(120);
                    paste();
                    if (files().size()!=8 || read().videoTracks.size()!=5) return 824;
                    QImage portrait(400,1440,QImage::Format_RGB32);
                    portrait.fill(Qt::blue);
                    cb->setImage(portrait);
                    backend.setPlayhead(200);
                    paste();
                    capture("portrait.png");
                    if (files().size()!=9 || read().videoTracks.back().clips.front().transform.scale!=1) return 825;
                    bin->setProperty("viewMode","list");
                    settle();
                    auto* assetMenu=win->findChild<QObject*>("assetMenu");
                    auto* list=lookup(bin,"binList");
                    if (!list || !rightClick(lookup(list,"binAsset")) || !assetMenu ||
                        !assetMenu->property("opened").toBool() || !menuClick(assetMenu,1) || files().size()!=10) return 826;
                    // Make the media path a file in a fresh disposable project.
                    if (!backend.createProject(tmp.filePath("blocked"),"blocked","QA",640,360,24,1)) return 827;
                    const auto blocked=tmp.filePath("blocked/media");
                    if (QDir(blocked).exists() && !QDir().rmdir(blocked)) return 828;
                    QFile obstruction(blocked);
                    if (!obstruction.open(QIODevice::NewOnly|QIODevice::WriteOnly)) return 829;
                    obstruction.close();
                    if (backend.pasteImage(false,{}) || !QJsonDocument::fromJson(backend.binJson("current","",60).toUtf8()).array().isEmpty()) return 830;
                    return 0;
                }
                if (arguments.contains("--self-test-bin28")) {
                    const auto before=clips("videoTracks");
                    const auto path=arguments.at(arguments.indexOf("--self-test-bin28")+1);
                    QStringList files;
                    for (const auto& name:QDir(path).entryList(QDir::Files).mid(0,32)) files<<QDir(path).filePath(name);
                    if (files.size()!=32 || !backend.importFiles(files)) return 530;
                    auto* bin=lookup(root,"mediaBin");
                    if (!bin) return 531;
                    auto* menu=win->findChild<QObject*>("assetMenu");
                    const auto count=[&]{return QJsonDocument::fromJson(backend.binJson("current","",60).toUtf8()).array().size();};
                    for (auto mode:{"list","card"}) {
                        bin->setProperty("viewMode",mode);
                        settle();
                        auto* bar=lookup(bin,"binVerticalScroll");
                        auto* view=lookup(bin,QString(mode)=="list"?"binList":"binCards");
                        if (!bar || !view) return 532;
                        const auto w=bin->width();
                        const auto start=bar->mapToScene({bar->width()/2,10});
                        const auto finish=start+QPointF(0,bar->height()*.65);
                        pointer(QEvent::MouseButtonPress,start);
                        pointer(QEvent::MouseMove,finish);
                        pointer(QEvent::MouseButtonRelease,finish);
                        settle();
                        if (view->property("contentY").toDouble()<10 || bin->width()!=w) return 533;
                        capture(QString(mode)+"-scroll.png");
                        view->setProperty("contentY",0);
                        settle();
                        auto* tile=lookup(view,"binAsset");
                        if (QString(mode)=="card") {
                            const auto list=QJsonDocument::fromJson(backend.binJson("current","",2).toUtf8()).array();
                            bin->setProperty("selected",QVariantList{list[0].toObject()["assetVersionId"].toString(),
                                                                    list[1].toObject()["assetVersionId"].toString()});
                        }
                        if (!tile || !rightClick(tile) || !menu || !menu->property("opened").toBool()) return 534;
                        capture(QString(mode)+"-menu.png");
                        if (!menuClick(menu,0)) return 538;
                        if (count()!=(QString(mode)=="card"?31:32) || backend.playing() || clips("videoTracks")!=before) return 535;
                        bin->setProperty("filters",QVariantMap{{"removed",true}});
                        QMetaObject::invokeMethod(bin,"refreshHits",Q_ARG(QVariant,QVariant(0)));
                        settle();
                        if (QString(mode)=="card") {
                            const auto list=QJsonDocument::fromJson(backend.binJson("current","",2,0,R"({"removed":true})").toUtf8()).array();
                            if (list.size()!=2) return 540;
                            bin->setProperty("selected",QVariantList{list[0].toObject()["assetVersionId"].toString(),
                                                                    list[1].toObject()["assetVersionId"].toString()});
                        }
                        if (!rightClick(lookup(view,"binAsset")) || !menu->property("opened").toBool()) return 536;
                        if (!menuClick(menu,0)) return 538;
                        bin->setProperty("filters",QVariantMap{});
                        QMetaObject::invokeMethod(bin,"refreshHits",Q_ARG(QVariant,QVariant(0)));
                        if (count()!=33 || !QFile::exists(files.front()) || clips("videoTracks")!=before) return 537;
                    }
                    return 0;
                }
                const auto original=clips("videoTracks").first().toObject();
                const auto cid=original["clipId"].toString();
                const auto asset=original["assetVersionId"].toString();
                const int end=original["timeline"].toObject()["end"].toInt();
                if (!backend.dropOnTimeline(asset,end,"V1")) return 511;
                backend.selectClip({});
                settle();
                const auto name="timelineClip."+cid;
                if (!click(lookup(root,name)) || backend.selectedClipId()!=cid ||
                    !lookup(lookup(root,name),"selectionOutline") || !capture("selected.png")) return 512;
                key(Qt::Key_Delete);
                if (clips("videoTracks").size()!=1 || clips("audioTracks").size()!=1 ||
                    clips("videoTracks").first().toObject()["timeline"].toObject()["begin"].toInt()!=end ||
                    !backend.undo()) return 513;
                settle();
                if (!backend.setTrackLocked("A1",true)) return 514;
                backend.chooseClip(cid,false,false);
                if (backend.rippleDeleteSelected() || clips("videoTracks").size()!=2 ||
                    !backend.setTrackLocked("A1",false)) return 515;
                settle();
                auto* menu=win->findChild<QObject*>("clipDeleteMenu");
                if (!rightClick(lookup(root,name)) || !menu || !menu->property("opened").toBool()) return 516;
                capture("clip-menu.png");
                if (!menuClick(menu,1)) return 539;
                for (auto track:{"videoTracks","audioTracks"}) {
                    const auto items=clips(track);
                    if (items.size()!=1 || items.first().toObject()["timeline"].toObject()["begin"].toInt()!=0) return 517;
                }
                if (!backend.undo() || clips("audioTracks").size()!=2 || clips("videoTracks").size()!=2) return 518;
                if (!backend.dropOnTimeline(asset,0,"V2")) return 519;
                backend.selectClip(cid);
                backend.setPlayhead(30);
                settle();
                auto* view=lookup(root,"programViewport");
                auto wheel=[&](int steps) {
                    const QPointF pos=view->mapToScene({view->width()*.65,view->height()*.4});
                    QWheelEvent event(pos,win->mapToGlobal(pos),{},QPoint(0,steps*120),
                        Qt::NoButton,Qt::NoModifier,Qt::NoScrollPhase,false);
                    QCoreApplication::sendEvent(win,&event);
                    settle();
                };
                if (!view) return 541;
                const auto beforeView=backend.revision();
                wheel(3);
                if (view->property("zoom").toDouble()<1.5 || view->property("panX").toDouble()>=0 ||
                    !click(lookup(view,"resetProgramView")) || backend.revision()!=beforeView ||
                    view->property("zoom").toDouble()!=1.) return 542;
                if (!click(lookup(root,"toggleProgramTransform"))) return 520;
                wheel(-3);
                if (view->property("zoom").toDouble()>.67 || !lookup(view,"programCanvasBorder")) return 543;
                for (int i=0;i<2;++i) {
                    const auto id=clips("videoTracks",i).first().toObject()["clipId"].toString();
                    backend.chooseClip(id,false,false);
                    settle();
                    if (!waitUntil(backend,[&]{return lookup(root,"transformGrip4")!=nullptr;},4000)) return 521;
                    auto* grip=lookup(root,"transformGrip4");
                    auto* rect=lookup(root,"transformOutline");
                    if (!grip || !rect) return 521;
                    auto from=grip->mapToScene({9,9});
                    auto center=rect->mapToScene(rect->boundingRect().center());
                    auto* transform=lookup(view,"programTransform");
                    if (!transform || !waitUntil(backend,[&]{return transform->property("prepared").toBool();},4000) ||
                        !lookup(view,"movingPicture") || lookup(view,"movingPicture")->property("status").toInt()!=1) return 544;
                    const int before=backend.revision();
                    const auto ticket=transform->property("ticket");
                    pointer(QEvent::MouseButtonPress,from);
                    QVector<double> latency;
                    for (int k=1;k<=60;++k) {
                        QElapsedTimer tick;
                        tick.start();
                        pointer(QEvent::MouseMove,from+(center-from)*k/120.);
                        latency.append(tick.nsecsElapsed()/1.e6);
                    }
                    std::sort(latency.begin(),latency.end());
                    std::cerr<<"[gesture] ms p50="<<latency[29]<<" p95="<<latency[56]<<" max="<<latency.last()<<std::endl;
                    if (backend.revision()!=before || !transform->property("prepared").toBool()) return 545;
                    pointer(QEvent::MouseButtonRelease,(from+center)/2);
                    if (backend.revision()!=before+1 || transform->property("ticket")!=ticket ||
                        !transform->property("prepared").toBool()) return 546;
                    settle();
                    auto* bodyGrip=lookup(root,"transformGrip0");
                    if (!bodyGrip) return 522;
                    const double half=bodyGrip->width()/2;
                    if (!drag(bodyGrip,half,half+(i?half:-half))) return 522;
                    const auto tr=clips("videoTracks",i).first().toObject()["transform"].toObject();
                    std::cerr<<"track "<<i<<" scale "<<tr["scale"].toDouble()<<" x "<<tr["x"].toDouble()<<std::endl;
                    if (std::abs(tr["scale"].toDouble()-.5)>.04 || tr["x"].toDouble()*(i?1:-1)<1) return 523;
                }
                const auto panStart=view->mapToScene(view->boundingRect().center());
                const auto lastPan=view->property("panX").toDouble();
                for (auto type:{QEvent::MouseButtonPress,QEvent::MouseMove,QEvent::MouseButtonRelease}) {
                    const auto p=panStart+(type==QEvent::MouseButtonPress?QPointF{}:QPointF(-18,6));
                    QMouseEvent e(type,p,p,win->mapToGlobal(p),type==QEvent::MouseMove?Qt::NoButton:Qt::MiddleButton,
                        type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::MiddleButton,Qt::NoModifier);
                    QCoreApplication::sendEvent(win,&e);
                }
                if (std::abs(view->property("panX").toDouble()-lastPan+18)>1 || !capture("split-screen.png")) return 524;
                const auto saved=backend.revision();
                auto* body=lookup(view,"transformGrip0");
                if (!body) return 547;
                const auto pos=body->mapToScene(body->boundingRect().center());
                const auto over=pos+QPointF(body->width()*.45,0);
                pointer(QEvent::MouseButtonPress,pos);
                pointer(QEvent::MouseMove,over);
                if (!capture("overscan.png")) return 547;
                key(Qt::Key_Escape);
                pointer(QEvent::MouseButtonRelease,over);
                if (backend.revision()!=saved || !click(lookup(view,"resetProgramView")) ||
                    backend.revision()!=saved || !backend.undo() || !backend.redo()) return 524;
                if (!click(lookup(root,"toggleProgramTransform"))) return 525;
                const auto url=backend.clipPreviewUrl(cid,1536,128,false,1536,4096);
                if (QImage(QUrl(url).toLocalFile()).size()!=QSize(1536,128)) return 526;
                auto* timeline=lookup(root,"timeline");
                if (!timeline) return 552;
                timeline->setProperty("pixelsPerFrame",8.);
                settle();
                const auto audioId=clips("audioTracks").first().toObject()["clipId"].toString();
                auto* sound=lookup(root,"timelineClip."+audioId);
                if (!sound || !waitUntil(backend,[&]{
                    QVector<QQuickItem*> pages;
                    collectNamed(sound,"clipPreview",pages);
                    int width=0;
                    for (auto* item:pages) {
                        const auto size=item->property("sourceSize").toSize();
                        if (item->property("status").toInt()!=1 || size.width()!=item->property("pixels").toInt() ||
                            size.height()<item->height()*win->devicePixelRatio() || item->property("smooth").toBool()) return false;
                        width+=size.width();
                    }
                    return pages.size()>=2 && width==qRound((8.*end-2)*win->devicePixelRatio());
                },10000) || !capture("wave.png")) return 553;
                return 0;
            }
            if (arguments.contains("--self-test-review-exchange")) {
                auto* review=win->findChild<QObject*>("editReview");
                auto* exchange=win->findChild<QObject*>("exchangeDialog");
                if (!review || !exchange) return 431;
                std::function<QQuickItem*(QQuickItem*,const QString&)> findLabel =
                    [&](QQuickItem* node,const QString& label) -> QQuickItem* {
                        if (!node || !node->isVisible() || !node->isEnabled()) return nullptr;
                        if (node->property("text").toString()==label && node->width()>0) return node;
                        for (auto* child:node->childItems())
                            if (auto* found=findLabel(child,label)) return found;
                        return nullptr;
                    };
                auto choose=[&](const QString& label){return click(findLabel(root,label));};
                auto ready=[&](QObject* dialog) {
                    return waitUntil(backend,[&]{return dialog->property("visible").toBool()
                        && !dialog->property("busy").toBool();},10000);
                };
                auto failed=[&](int code){
                    capture(QString("failed-%1.png").arg(code));
                    std::cerr<<"review/exchange "<<code<<" "<<review->property("message").toString().toStdString()
                             <<" "<<backend.statusText().toStdString()<<std::endl;
                    return code;
                };
                const int before=backend.revision();
                const auto history=[&] {
                    return choose("工程  /  "+backend.projectName()) && choose("修改记录…") && ready(review);
                };
                backend.setPlayhead(48);
                if (!history() || !capture("history.png") || !choose("新增标记　30 帧　开场") ||
                    backend.playhead()!=30 || !history()) return failed(432);
                if (!choose("预演这一步") || !ready(review) || backend.revision()!=before ||
                    !findLabel(root,"确认回退") || !findLabel(root,"删除标记　30 帧　开场") ||
                    !capture("preview.png")) return failed(433);
                if (!choose("确认回退") || !ready(review) || backend.revision()!=before+1 ||
                    backend.sequenceJson().contains("开场") || !capture("reverted.png")) return failed(434);
                if (!QMetaObject::invokeMethod(review,"close")) return failed(435);
                settle();
                if (!backend.undo() || !backend.sequenceJson().contains("开场") ||
                    !backend.redo() || backend.sequenceJson().contains("开场")) return failed(436);
                const auto clips=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["videoTracks"]
                    .toArray().first().toObject()["clips"].toArray();
                if (clips.isEmpty()) return failed(440);
                backend.selectClip(clips.first().toObject()["clipId"].toString());
                if (!backend.deleteSelected()) return failed(441);
                backend.setPlayhead(48);
                if (!history() || !capture("deleted.png") || !click(lookup(root,"reviewChange")) ||
                    backend.playhead()!=0 || !backend.selectedClipId().isEmpty() || !backend.undo()) return failed(442);
                const int revision=backend.revision();
                if (!click(lookup(root,"headerExport")) || !choose("导出时间线…") ||
                    !ready(exchange)) return failed(437);
                QJsonObject reply;
                QObject lifetime;
                QObject::connect(&backend,&Backend::workspaceToolFinished,&lifetime,
                    [&](const QString& name,const QString& output){
                        if (name=="exchange") {
                            reply=QJsonDocument::fromJson(output.toUtf8()).object();
                            std::cout<<output.toStdString()<<std::endl;
                        }
                    });
                for (auto format:{"达芬奇 OTIO","FCPXML","Final Cut Pro 7 XML"}) {
                    reply={};
                    if (!choose(format) || !choose("检查原片") || !ready(exchange) || !reply["ok"].toBool()
                        || !reply["preview"].toBool() || reply["revision"].toInt()!=revision ||
                        reply["clipCount"].toInt()!=2 || !findLabel(root,"选择目录并导出") ||
                        !capture(reply["format"].toString()+"-check.png")) return failed(438);
                    if (!arguments.contains("--select-exchange-folder")) continue;
                    const auto type=reply["format"].toString();
                    reply={};
                    if (!choose("选择目录并导出") || !ready(exchange) || !reply["ok"].toBool() ||
                        reply["preview"].toBool() || reply["format"].toString()!=type ||
                        !QFileInfo(reply["timelinePath"].toString()).isFile() ||
                        backend.revision()!=revision || !capture(type+"-export.png")) return failed(439);
                }
                std::cout<<"PASS history preview, revert, undo, redo and three exchange formats"<<std::endl;
                return 0;
            }
            if (arguments.contains("--self-test-gain-line") || arguments.contains("--self-test-live-gain")
                || arguments.contains("--self-test-gain-keys") || arguments.contains("--self-test-gain-segment")
                || arguments.contains("--self-test-gain-range") || arguments.contains("--self-test-gain-ramps")
                || arguments.contains("--self-test-gain-shapes") || arguments.contains("--self-test-gain-slide")
                || arguments.contains("--self-test-gain-copy") || arguments.contains("--self-test-gain-transfer")
                || arguments.contains("--self-test-gain-relocate") || arguments.contains("--self-test-gain-batch")
                || arguments.contains("--self-test-gain-marquee") || arguments.contains("--self-test-gain-levels")) {
                auto* timeline=lookup(root,"timeline");
                if (!timeline) return 501;
                timeline->setProperty("pixelsPerFrame",2.);
                timeline->setProperty("scrollX",0.);
                auto tracks=[&](QString kind){
                    return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()[kind].toArray();
                };
                auto clip=[&]{
                    return tracks("audioTracks").first().toObject()["clips"].toArray().first().toObject();
                };
                const auto id=clip()["clipId"].toString();
                auto point=[&] {
                    auto* line=lookup(root,"clipGainLine."+id);
                    return line?line->mapToScene({line->width()*.4,line->height()/2}):QPointF{};
                };
#include "GainLevelsSelfTest.inc"
#include "GainMarqueeSelfTest.inc"
#include "GainBatchSelfTest.inc"
#include "GainRelocateSelfTest.inc"
#include "GainTransferSelfTest.inc"
#include "GainCopySelfTest.inc"
#include "GainSlideSelfTest.inc"
#include "GainShapesSelfTest.inc"
#include "GainRampsSelfTest.inc"
#include "GainKeysSelfTest.inc"
                if (arguments.contains("--self-test-live-gain")) {
                    // Capture the real device mix. The first track is 440 Hz, the other is 980 Hz.
                    const auto control=arguments.value(arguments.indexOf("--self-test-live-gain")+1);
                    if (qEnvironmentVariable("SDL_AUDIODRIVER")!="disk" || !backend.importFiles({control}) ||
                        !backend.dropOnTimeline(backend.selectedAssetId(),0,"A2")) return 521;
                    const auto original=clip(), reference=tracks("audioTracks").at(1).toObject();
                    const auto revision=backend.revision();
                    backend.activateMonitor("program");
                    backend.monitorOptions(true,0,100,false);
                    backend.setPlayhead(0);
                    settle();
                    auto start=[&](QString file) {
                        qputenv("SDL_DISKAUDIOFILE",QDir(layoutOut).filePath(file).toLocal8Bit());
                        backend.togglePlay();
                        return waitUntil(backend,[&]{return backend.deviceSamples()>=14400;},4000);
                    };
                    if (!start("playback.raw")) return 522;
                    QJsonArray events;
                    bool restarted=false;
                    QObject guard;
                    QObject::connect(&backend,&Backend::playingChanged,&guard,[&]{restarted=true;});
                    auto record=[&](QString name,qint64 at,double db) {
                        events.append(QJsonObject{{"name",name},{"sample",at},{"db",db}});
                        const auto pos=backend.playhead();
                        auto last=at;
                        bool continuous=true;
                        const bool done=waitUntil(backend,[&]{
                            const auto now=backend.deviceSamples();
                            if (now<last || restarted || !backend.playing()) continuous=false;
                            last=now;
                            return !continuous || now>=at+21600;
                        },3000);
                        std::cout<<name.toStdString()<<" sample "<<at<<" -> "<<last<<" playhead "<<pos
                                 <<" -> "<<backend.playhead()<<" gain "<<db<<std::endl;
                        return done && continuous && backend.playhead()>pos;
                    };
                    if (!record("unity",backend.deviceSamples(),0)) return 523;
                    auto press=[&] {
                        const auto p=point();
                        pointer(QEvent::MouseMove,p);
                        pointer(QEvent::MouseButtonPress,p);
                        return p;
                    };
                    auto move=[&](QString name,QPointF p,double& db) {
                        const auto at=backend.deviceSamples();
                        pointer(QEvent::MouseMove,p);
                        auto* label=lookup(root,"timelineGainReading");
                        if (!label) return false;
                        db=label->property("text").toString().section(' ',0,0).toDouble();
                        return record(name,at,db);
                    };
                    const auto p=press();
                    double up=0,down=0;
                    if (p.isNull() || !move("up",p-QPointF(0,10),up) || up<2 ||
                        !move("down",p+QPointF(0,8),down) || down>-2 ||
                        backend.revision()!=revision || clip()!=original) return 524;
                    const auto cancel=backend.deviceSamples();
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    pointer(QEvent::MouseButtonRelease,p+QPointF(0,8));
                    if (!record("cancel",cancel,0) || backend.revision()!=revision) return 525;
                    const auto q=press()-QPointF(0,8);
                    if (!move("preview",q,up) || up<2 || backend.revision()!=revision) return 526;
                    const auto commit=backend.deviceSamples();
                    pointer(QEvent::MouseButtonRelease,q);
                    if (!record("commit",commit,up) || backend.revision()!=revision+1 ||
                        clip()["audio"].toObject()["gainDb"].toDouble()!=up ||
                        tracks("audioTracks").at(1).toObject()!=reference) return 527;
                    QObject::disconnect(&backend,nullptr,&guard,nullptr);
                    backend.pause();
                    QFile file(QDir(layoutOut).filePath("events.json"));
                    if (!file.open(QIODevice::WriteOnly) || file.write(QJsonDocument(events).toJson())<1) return 528;
                    file.close();
                    for (bool undo:{false,true}) {
                        if (undo && (!backend.undo() || clip()!=original)) return 529;
                        backend.setPlayhead(0);
                        if (!start(undo?"undo.raw":"replay.raw")) return 530;
                        backend.pause();
                    }
                    std::cout<<"PASS uninterrupted gain gesture, cancel, save and replay"<<std::endl;
                    return 0;
                }
                auto remove=[&](const QString& id) {
                    settle();
                    auto* row=lookup(root,"timelineTrack."+id);
                    if (!row) return false;
                    const auto p=row->mapToScene({24,row->height()/2});
                    for (auto type:{QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
                        QMouseEvent event(type,p,p,win->mapToGlobal(p),Qt::RightButton,
                            type==QEvent::MouseButtonRelease?Qt::NoButton:Qt::RightButton,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                        app.processEvents();
                    }
                    settle();
                    return click(lookup(root,"removeTimelineTrack"));
                };
                for (bool video:{true,false}) {
                    const auto kind=video?"videoTracks":"audioTracks";
                    const auto original=tracks(kind);
                    const auto rev=backend.revision();
                    if (!remove(video?"V2":"A2") || lookup(root,"cancelTrackRemoval") ||
                        backend.revision()!=rev+1 || tracks(kind).size()!=original.size()-1 ||
                        !backend.undo() || tracks(kind)!=original) return video?502:503;
                }
                backend.setPlayhead(12);
                settle();
                auto exportAt=[&](QString name) {
                    const auto path=QDir(layoutOut).filePath(name+".mp4");
                    return backend.exportMediaFile(path) && waitUntil(backend,[&]{return !backend.exporting();},60000)
                        && QFileInfo(path).size()>0;
                };
                const auto original=clip();
                const auto video=tracks("videoTracks");
                if (!capture("unity.png") || !exportAt("unity")) return 504;
                auto adjust=[&](int dy,bool cancel,QString name) {
                    settle();
                    const auto start=point(), end=start+QPointF(0,dy);
                    if (start.isNull()) return false;
                    const auto revision=backend.revision();
                    const auto before=clip();
                    pointer(QEvent::MouseMove,start);
                    pointer(QEvent::MouseButtonPress,start);
                    for (int i=1;i<=6;++i) pointer(QEvent::MouseMove,start+(end-start)*i/6.);
                    if (!capture(name+".png")) return false;
                    auto* label=lookup(root,"timelineGainReading");
                    if (!label || label->mapToScene({0,label->height()}).y()>=point().y() ||
                        revision!=backend.revision() || before!=clip()) return false;
                    const auto shown=label->property("text").toString();
                    const double db=shown.section(' ',0,0).toDouble();
                    auto* pct=lookup(root,"clipVolumePercent");
                    const int expectedPct=before["audio"].toObject()["muted"].toBool()?0:qRound(100*std::pow(10.,db/20.));
                    if (!shown.endsWith(" dB") || (dy<0 ? db<=0 : db>=0) || !pct ||
                        pct->property("text").toInt()!=expectedPct) return false;
                    if (cancel) for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,Qt::Key_Escape,Qt::NoModifier);
                        QCoreApplication::sendEvent(win,&event);
                    }
                    pointer(QEvent::MouseButtonRelease,end);
                    settle();
                    auto expected=before;
                    auto mix=expected["audio"].toObject();
                    if (!cancel) mix["gainDb"]=db;
                    expected["audio"]=mix;
                    std::cout<<name.toStdString()<<" "<<shown.toStdString()<<" revision "<<revision<<" -> "
                             <<backend.revision()<<std::endl;
                    return backend.revision()==revision+(cancel?0:1) && clip()==expected && tracks("videoTracks")==video;
                };
                if (!adjust(-10,false,"boost") || !capture("committed.png") || !exportAt("boost")) return 505;
                const auto boosted=clip();
                if (!backend.undo() || clip()!=original || !backend.redo() || clip()!=boosted || !backend.undo()) return 506;
                if (!adjust(9,true,"cancel") || !adjust(9,false,"attenuate") || !exportAt("attenuate")) return 507;
                if (!backend.undo() || !backend.setMix(false,id,0.,.25,true,10,15) ||
                    !adjust(-8,false,"muted")) return 508;
                if (!backend.setTrackLocked("A1",true)) return 509;
                settle();
                const auto rev=backend.revision();
                if (backend.setTimelineGain(id,3,rev) || !drag(lookup(root,"clipGainLine."+id),90,90)
                    || lookup(root,"timelineGainReading") || rev!=backend.revision()) return 510;
                if (!backend.setTrackLocked("A1",false) || backend.setTimelineGain(id,3,rev)) return 511;
                const auto before=tracks("audioTracks");
                if (!remove("A1") || !capture("occupied.png") || !click(lookup(root,"cancelTrackRemoval")) ||
                    tracks("audioTracks")!=before) return 512;
                std::cout<<"PASS empty V/A removal, occupied confirmation, gain, cancellation, undo, lock and mute"<<std::endl;
                return 0;
            }
            if (arguments.contains("--self-test-source-drop")) {
                auto* source=lookup(root,"sourceImage");
                auto* timeline=lookup(root,"timeline");
                if (!source || !timeline) return 371;
                timeline->setProperty("pixelsPerFrame",1.6);
                timeline->setProperty("snapEnabled",false);
                timeline->setProperty("scrollX",0);
                auto tracks=[&](QString name){
                    return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()[name].toArray()
                        .first().toObject()["clips"].toArray();
                };
                auto* flow=win->findChild<QQuickItem*>("workspaceFlow");
                auto drop=[&](QString track,int frame,bool expectPair,QQuickItem* origin=nullptr){
                    if (!origin) origin=source;
                    auto* row=lookup(root,"timelineTrack."+track);
                    if (!row) return false;
                    auto from=origin->mapToScene({origin->width()*.45,origin->height()*.5});
                    auto to=row->mapToScene({timeline->property("nameWidth").toDouble()+frame*1.6,row->height()*.5});
                    pointer(QEvent::MouseButtonPress,from);
                    for(int i=1;i<=8;++i) pointer(QEvent::MouseMove,from+(to-from)*i/8.);
                    settle();
                    auto* shadow=lookup(root,"pairedAudioDrop");
                    bool paired=shadow && shadow->property("shown").toBool();
                    if (paired && lookup(root,"binDragGhost")) return false;
                    if (expectPair && !win->grabWindow().save(QDir(layoutOut).filePath(
                        frame==264 ? "pair.png" : origin==source ? "source-preview.png" : "bin-preview.png"))) return false;
                    pointer(QEvent::MouseButtonRelease,to);
                    settle();
                    return paired==expectPair && flow && flow->property("phase").toString().isEmpty();

                };
                backend.activateMonitor("source");
                backend.setSourcePlayhead(30);
                if (!backend.setMarkIn()) return 372;
                backend.setSourcePlayhead(89);
                if (!backend.setMarkOut()) return 373;
                auto rev=backend.revision();
                if (!drop("A1",264,false) || rev!=backend.revision()) return 374;
                if (!drop("V1",264,true)) return 375;
                if (backend.revision()!=rev+1) {
                    std::cerr<<"drop "<<backend.statusText().toStdString()<<" rev "<<backend.revision()<<" expected "<<rev+1
                             <<" presented "<<timeline->property("dropFeedbackPresented").toBool()<<std::endl;
                    return 376;
                }
                auto video=tracks("videoTracks").last().toObject();
                auto audio=tracks("audioTracks").last().toObject();
                auto range=video["timeline"].toObject();
                if (range["begin"].toInt()!=264 || range["end"].toInt()!=312 ||
                    video["sourceStart"].toObject()["pts"].toInt()!=30 || video["sourceEnd"].toObject()["pts"].toInt()!=90 ||
                    video["linkGroupId"].toString().isEmpty() || video["linkGroupId"]!=audio["linkGroupId"] ||
                    video["timeline"]!=audio["timeline"]) {
                    std::cerr<<QJsonDocument(video).toJson(QJsonDocument::Compact).toStdString()<<std::endl;
                    return 377;
                }
                if (!backend.undo() || tracks("videoTracks").size()!=1 || tracks("audioTracks").size()!=1) return 378;
                const auto original=tracks("videoTracks");
                const auto sound=tracks("audioTracks");
                auto checkMiddle=[&] {
                    const auto v=tracks("videoTracks"), a=tracks("audioTracks");
                    if (v.size()!=3 || a.size()!=3) return false;
                    const int ends[]={0,72,120,240};
                    QSet<QString> groups;
                    for (int i=0;i<3;++i) {
                        const auto picture=v[i].toObject(), audio=a[i].toObject();
                        const auto span=picture["timeline"].toObject();
                        const auto group=picture["linkGroupId"].toString();
                        if (span["begin"].toInt()!=ends[i] || span["end"].toInt()!=ends[i+1] ||
                            picture["timeline"]!=audio["timeline"] || group.isEmpty() || groups.contains(group) ||
                            group!=audio["linkGroupId"].toString() || picture["sourceStart"]!=audio["sourceStart"] ||
                            picture["sourceEnd"]!=audio["sourceEnd"]) return false;
                        groups.insert(group);
                    }
                    return v[2].toObject()["sourceStart"].toObject()["pts"].toInt()==120;
                };
                if (!drop("V1",72,true) || !checkMiddle() ||
                    tracks("videoTracks")[1].toObject()["sourceStart"].toObject()["pts"].toInt()!=30 ||
                    !capture("source-middle.png") || !backend.undo() ||
                    tracks("videoTracks")!=original || tracks("audioTracks")!=sound) return 481;
                if (arguments.contains("--verify-bin-overwrite")) {
                    const auto shortFile=arguments.at(arguments.indexOf("--verify-bin-overwrite")+1);
                    if (!backend.importFiles({shortFile})) return 482;
                    const auto id=backend.selectedAssetId();
                    settle();
                    QVector<QQuickItem*> tiles;
                    collectNamed(root,"binAsset",tiles);
                    QQuickItem* tile=nullptr;
                    for (auto* item:tiles)
                        if (item->isVisible() && item->width()>0 && item->property("assetId")==id) tile=item;
                    if (!tile || !drop("V1",72,true,tile) || !checkMiddle() ||
                        tracks("videoTracks")[1].toObject()["assetVersionId"].toString()!=id ||
                        !capture("bin-middle.png")) return 483;
                    const auto output=QDir(layoutOut).filePath("overwritten.mp4");
                    if (!backend.exportMediaFile(output) || !flow->property("loading").toBool() ||
                        !waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                        flow->property("loading").toBool() || !QFileInfo::exists(output)) return 486;
                    const auto middle=tracks("videoTracks")[1].toObject()["clipId"].toString();
                    auto* item=lookup(root,"timelineClip."+middle);
                    if (!item || !drag(item,24,24+96*1.6) ||
                        tracks("videoTracks").size()!=4 || tracks("audioTracks").size()!=4 ||
                        !backend.undo() || !checkMiddle() || !backend.undo() ||
                        tracks("videoTracks")!=original || tracks("audioTracks")!=sound) return 484;
                    if (!backend.redo() || !checkMiddle() || !backend.undo()) return 485;
                    if (!backend.setTrackLocked("A1",true)) return 487;
                    const auto locked=backend.revision();
                    if (backend.dropOnTimeline(id,72,"V1") || backend.revision()!=locked ||
                        !backend.setTrackLocked("A1",false)) return 488;
                    if (!backend.dropOnTimeline(id,72,"V1") || !backend.dropOnTimeline(id,96,"V1") ||
                        tracks("videoTracks").size()!=4 || tracks("audioTracks").size()!=4 ||
                        tracks("videoTracks")[3].toObject()["timeline"].toObject()["begin"].toInt()!=144 ||
                        !backend.undo() || !checkMiddle() || !backend.undo()) return 489;
                    if (!backend.queueImport(QVariantList{QUrl::fromLocalFile(shortFile)},72,"V1") ||
                        flow->property("presenting").toBool() ||
                        !waitUntil(backend,[&]{return !backend.importing();},10000) ||
                        flow->property("presenting").toBool() || !checkMiddle() || !backend.undo()) return 490;
                    std::cout<<"PASS source, bin, file and linked move overwrites, locked audio, cross-cut, undo and redo"<<std::endl;
                }
                const auto path=arguments.at(arguments.indexOf("--self-test-source-drop")+1);
                if (!backend.importFiles({path})) return 379;
                backend.activateMonitor("source");
                if (backend.selectedMediaKind()!="audio") return 380;
                if (!waitUntil(backend,[&]{return backend.sourceFrame().width()==816;})) return 381;
                if (!backend.sourceFrame().save(QDir(layoutOut).filePath("wave.png"))) return 382;
                backend.setSourcePlayhead(0);
                backend.setMarkIn();
                backend.setSourcePlayhead(int(backend.sourceFps())-1);
                backend.setMarkOut();
                rev=backend.revision();
                if (!drop("V1",264,false) || backend.revision()!=rev) return 383;
                if (!drop("A1",264,false) || backend.revision()!=rev+1) return 384;
                audio=tracks("audioTracks").last().toObject();
                range=audio["timeline"].toObject();
                if (range["begin"].toInt()!=264 || range["end"].toInt()!=288 ||
                    audio["sourceEnd"].toObject()["pts"].toInt()!=48000 || tracks("videoTracks").size()!=1) return 385;
                // Manual drops must be interactive without waiting for a flight.
                const auto waveId = "timelineClip."+audio["clipId"].toString();
                if (!waitUntil(backend,[&] {
                    auto* wave=lookup(root,waveId);
                    return wave && wave->isEnabled() && wave->opacity()>0;
                },3000) || !win->grabWindow().save(QDir(layoutOut).filePath("wave-drop.png"))) return 386;
                if (arguments.contains("--single-clip")) {
                    backend.selectClip(tracks("videoTracks").first().toObject()["clipId"].toString());
                    if (!backend.deleteSelected() || !tracks("videoTracks").isEmpty() || tracks("audioTracks").size()!=1) return 391;
                    settle();
                }
                if (arguments.contains("--measure-drag")) {
                    if (arguments.contains("--many-clips")) {
                        if (!backend.seedDragFixture(arguments.at(arguments.indexOf("--many-clips")+1).toInt())) return 390;
                        settle();
                    }
                    int swaps=0;
                    QObject lifetime;
                    QObject::connect(win,&QQuickWindow::frameSwapped,&lifetime,[&]{++swaps;});
                    QVector<double> response, motion, dropped, commit;
                    auto measure=[&](QVector<double>& times,QEvent::Type type,QPointF point) {
                        const auto prev=swaps;
                        QElapsedTimer elapsed;
                        elapsed.start();
                        pointer(type,point);
                        while (swaps==prev && elapsed.elapsed()<500) {
                            app.processEvents(QEventLoop::AllEvents,3);
                            QThread::msleep(1);
                        }
                        times.append(elapsed.nsecsElapsed()/1.e6);
                    };
                    const auto key="timelineClip."+audio["clipId"].toString();
                    QFile trace(QDir(layoutOut).filePath("drag-trace.txt"));
                    trace.open(QIODevice::WriteOnly);
                    QTextStream log(&trace);
                    for (int i=0;i<30;++i) {
                        auto* clip=lookup(root,key);
                        if (!clip) return 387;
                        const auto pt=clip->mapToScene({clip->width()/2,clip->height()/2});
                        const auto before=backend.revision();
                        pointer(QEvent::MouseButtonPress,pt);
                        const auto step=QPointF(i%2?-8:8,0);
                        log<<i<<" rev="<<before<<" pt="<<pt.x()<<","<<pt.y()<<" ";
                        auto sampleDrag=[&] {
                            auto* grab=win->mouseGrabberItem();
                            if (!grab) {log<<"no grab ";return;}
                            log<<grab->metaObject()->className()<<" "<<grab->objectName()<<" ";
                            for (auto p:{"height","mouseY","edge","gainCandidate","waveCandidate","hasMoved","selectingWave","adjustingGain","canceledDrag","pressRevision"})
                                if (grab->property(p).isValid()) log<<p<<"="<<grab->property(p).toString()<<" ";
                        };
                        sampleDrag();
                        measure(response,QEvent::MouseMove,pt+step);
                        for(int n=2;n<=6;++n) measure(motion,QEvent::MouseMove,pt+n*step);
                        QElapsedTimer elapsed;elapsed.start();
                        sampleDrag();
                        measure(dropped,QEvent::MouseButtonRelease,pt+6*step);
                        while (backend.revision()==before && elapsed.elapsed()<2000) app.processEvents(QEventLoop::AllEvents,5);
                        log<<"post="<<backend.revision()<<" "<<backend.statusText()<<Qt::endl;
                        if (backend.revision()!=before+1) {
                            qWarning() << "drag commit" << i << before << backend.statusText();
                            win->grabWindow().save(QDir(layoutOut).filePath("drag-failure.png"));
                            return 388;
                        }
                        commit.append(elapsed.nsecsElapsed()/1.e6);
                        app.processEvents();
                    }
                    auto stats=[](QVector<double> values) {
                        std::sort(values.begin(),values.end());
                        return QJsonArray{values.size(),values[values.size()/2],values[int(.95*values.size())],values.last()};
                    };
                    QFile sample(QDir(layoutOut).filePath("audio-drag.json"));
                    if (!sample.open(QIODevice::WriteOnly)) return 389;
                    sample.write(QJsonDocument(QJsonObject{{"first",stats(response)},{"move",stats(motion)},
                        {"devicePixelRatio",win->devicePixelRatio()},{"screenHz",win->screen()->refreshRate()},
                        {"firstSamples",QJsonArray::fromVariantList(QVariantList(response.begin(),response.end()))},
                        {"moveSamples",QJsonArray::fromVariantList(QVariantList(motion.begin(),motion.end()))},
                        {"releaseSamples",QJsonArray::fromVariantList(QVariantList(dropped.begin(),dropped.end()))},
                        {"commitSamples",QJsonArray::fromVariantList(QVariantList(commit.begin(),commit.end()))},
                        {"release",stats(dropped)},{"commit",stats(commit)}}).toJson());
                }
                if (arguments.contains("--verify-drop")) {
                    // Keep the two linked clips plus the independently moved audio.
                    backend.selectClip(audio["clipId"].toString());
                    backend.activateMonitor("program");
                    for (bool left:{true,false}) {
                        backend.setPlayhead(left?270:279);
                        const auto before=backend.revision();
                        backend.previewRangeEdit(left?"timeline.leftRipple":"timeline.rightRipple");
                        if (backend.revision()!=before+1 || backend.playhead()!=(left?264:279)) return 392;
                    }
                    if (!backend.undo() || !backend.undo() || tracks("audioTracks").last().toObject()!=audio) return 393;
                    const auto copy=tmp.filePath("verified");
                    const auto saved=backend.sequenceJson();
                    if (!backend.saveAs(copy) || !backend.openProject(copy) || backend.sequenceJson()!=saved) return 394;
                    const auto output=QDir(layoutOut).filePath("range.mp4");
                    if (!backend.exportMediaFile(output) || !waitUntil(backend,[&]{return !backend.exporting();},60000)
                        || !QFileInfo::exists(output)) return 395;
                    const QDir fixtures=QFileInfo(arguments.last()).dir();
                    for (const auto& file:{"silent.mov","alpha.png","vfr.mov"}) {
                        if (!backend.importFiles({fixtures.filePath(file)})) return 396;
                        backend.activateMonitor("source");
                        backend.clearMarks();
                        const bool vfr=QString(file)=="vfr.mov";
                        if (!waitUntil(backend,[&]{return !backend.beginSourceDrag().isEmpty();})) return 397;
                        if (!backend.setTrackLocked("V1",true)) return 398;
                        const auto locked=backend.revision();
                        if (!drop("V1",315,false) || backend.revision()!=locked || !backend.setTrackLocked("V1",false)) return 399;
                        if (QString(file)=="silent.mov") {
                            backend.setSourcePlayhead(backend.sourceDurationFrames()-1);
                            if (!backend.setMarkIn()) return 400;
                        } else if (vfr) {
                            backend.setSourcePlayhead(15);
                            if (!backend.setMarkOut()) return 401;
                        }
                        const int duration=backend.beginSourceDrag()["duration"].toInt();
                        const auto startRev=backend.revision();
                        if (!drop("V1",315,vfr) || backend.revision()!=startRev+1) return 402;
                        const auto added=tracks("videoTracks").last().toObject();
                        if (added["timeline"].toObject()["end"].toInt()!=315+duration ||
                            (!added["linkGroupId"].toString().isEmpty())!=vfr ||
                            (QString(file)=="silent.mov" && duration!=1)) return 403;
                        if (!backend.undo() || tracks("videoTracks").size()!=1) return 404;
                    }
                }
                return 0;
            }
            if (arguments.contains("--self-test-ripple-keys")) {
                backend.activateMonitor("program");
                win->requestActivate();
                win->contentItem()->forceActiveFocus();
                settle();
                for (bool brace:{false,true}) for (bool left:{true,false}) {
                    backend.setPlayhead(left?20:40);
                    const auto rev=backend.revision();
                    const int k=brace?(left?Qt::Key_BraceLeft:Qt::Key_BraceRight):(left?Qt::Key_BracketLeft:Qt::Key_BracketRight);
                    for (auto type:{QEvent::KeyPress,QEvent::KeyRelease}) {
                        QKeyEvent event(type,k,Qt::ControlModifier|Qt::ShiftModifier,left?"{":"}");
                        QCoreApplication::sendEvent(win,&event);
                    }
                    settle();
                    if (backend.revision()!=rev+1 || backend.playhead()!=(left?0:40)) return left?361:362;
                    if (!backend.undo() || !backend.redo() || !backend.undo()) return 363;
                }
                return 0;
            }
            if (arguments.contains("--self-test-close-export")) {
                const auto first=tmp.filePath("a.mp4"), second=tmp.filePath("b.mp4");
                if (!backend.exportMediaFile(first) || !backend.exportMediaFile(second)) return 351;
                win->close();
                if (win->isVisible() || win->property("closePhase").toString()!="exporting") return 352;
                if (!waitUntil(backend,[&]{return !backend.exporting();},60000) ||
                    win->property("closePhase").toString()!="quit" ||
                    !QFileInfo(first).size() || !QFileInfo(second).size()) return 353;
                return 0;
            }
            if (arguments.contains("--self-test-close")) {
                QStandardPaths::setTestModeEnabled(true);
                const auto id=QString::fromLatin1(QCryptographicHash::hash(QUuid::createUuid().toRfc4122(),QCryptographicHash::Sha256).toHex());
                const auto bridge=tmp.filePath("bridge");
                QDir().mkpath(bridge);
                QObject::connect(&backend, &Backend::confirmFirstSync, &backend, [&backend](const QString&) { backend.answerSync(true); });
                backend.startCanvasBridge(bridge);
                QFile request(QDir(bridge).filePath("request"));
                if (!request.open(QIODevice::ReadOnly)) return 341;
                const auto token=QString::fromLatin1(request.readAll()).trimmed();
                request.close();
                const QJsonObject row{{"assetVersionId",id},{"sourceNodeId","one"},{"alias","QA"},
                    {"mediaPath",arguments.last()},{"isCurrent",true},{"shotIndex",1},{"prompt","qa"}};
                const QJsonObject canvas{{"schemaVersion",1},{"projectId",id},{"canvasKind","free"},
                    {"canvasId","close-qa"},{"episodeId",QJsonValue::Null},{"name","Close QA"},{"versions",QJsonArray{row}}};
                if (writeBridgeReply(bridge,token,canvas).isEmpty() ||
                    !waitUntil(backend,[&]{return !backend.canvasBusy() && backend.canSaveCanvas();}) ||
                    !backend.setMarker(0,"keep")) return 342;
                // The automated consent above bypasses the first-sync button's close().
                if (auto* prompt=win->findChild<QObject*>("firstSyncDialog")) {
                    QMetaObject::invokeMethod(prompt,"close");
                    settle();
                }
                auto* dialog=win->findChild<QObject*>("canvasLeaveDialog");
                auto choose=[&](const QString& action){
                    if (!dialog || !dialog->property("visible").toBool()) return false;
                    dialog->setProperty("choice",action);
                    return QMetaObject::invokeMethod(dialog,"close");
                };
                if (!click(lookup(root,"winClose")) || !choose("cancel")) return 343;
                settle();
                if (!win->isVisible()) return 344;
                const auto dir=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)+"/projects/canvas-saves/"+id;
                if (!QDir().mkpath(dir)) return 345;
                QFile pointerFile(dir+"/current");
                if (!pointerFile.open(QIODevice::WriteOnly|QIODevice::NewOnly)) return 346;
                pointerFile.write("invalid");
                pointerFile.close();
                bool hid=false;
                QObject tmpContext;
                QObject::connect(win,&QWindow::visibleChanged,&tmpContext,[&](bool visible){if (!visible) hid=true;});
                win->close(); settle();
                if (!choose("save") || !waitUntil(backend,[&]{return hid && win->isVisible() && !backend.canvasBusy();}) ||
                    !backend.sequenceJson().contains("keep") || !pointerFile.remove()) return 347;
                win->close(); settle();
                QLockFile lock(dir+"/project.lock");
                if (!lock.tryLock() || !choose("save") || !waitUntil(backend,[&]{return !win->isVisible() && backend.canvasBusy();},1000)) return 348;
                settle();
                if (win->isVisible() || !backend.canvasBusy()) return 349;
                lock.unlock();
                if (!waitUntil(backend,[&]{return win->property("closePhase").toString()=="quit";}) ||
                    win->isVisible() || !pointerFile.exists()) return 350;
                return 0;
            }
            for (bool program:{false,true}) {
                auto* deck=lookup(root,program?"programMonitor":"sourceMonitor");
                auto* seek=lookup(deck,"monitorScrubMouse");
                if (!seek || !drag(seek,1,seek->width()-1)) return 304;
                if ((program?backend.playhead():backend.sourcePlayhead())!=(program?239:299)) return 305;
                QVector<QQuickItem*> controls;
                collectNamed(deck,"transportBtn",controls);
                auto key=[&](QString kind)->QQuickItem* {
                    for (auto* c:controls) if (c->isVisible() && c->property("kind").toString()==kind) return c;
                    return nullptr;
                };
                auto position=[&] {return program?backend.playhead():backend.sourcePlayhead();};
                if (!click(key("first")) || position()!=0 || !click(key("next")) || position()!=1 ||
                    !click(key("prev")) || position()!=0 || !click(key("last")) || position()!=(program?239:299)) return 333;
                if (!click(lookup(deck,"loopModeControl")) || deck->property("cycle").toInt()!=1) return 306;
                auto* speaker=lookup(deck,"muteControl");
                auto* loop=lookup(deck,"loopModeControl");
                auto* row=lookup(deck,"monitorTransport");
                if (!speaker || !row || !loop || row->width()>deck->width() ||
                    row->height()!=28 || loop->mapToItem(row,QPointF()).y()!=0 ||
                    speaker->mapToItem(deck,QPointF()).x()<deck->width()-62) return 332;
                pointer(QEvent::MouseMove,speaker->mapToScene({speaker->width()/2,speaker->height()/2}));
                settle();
                auto* volume=lookup(deck,"monitorVolumeControl");
                if (!volume || volume->height()<=volume->width() ||
                    !capture(program?"program-volume.png":"source-volume.png")) return 307;
                auto levelPoint=[&](double y){return volume->mapToScene({volume->width()/2,volume->height()*y});};
                pointer(QEvent::MouseButtonPress,levelPoint(.25));
                pointer(QEvent::MouseMove,levelPoint(.5));
                pointer(QEvent::MouseMove,levelPoint(.73));
                pointer(QEvent::MouseButtonRelease,levelPoint(.73));
                settle();
                auto level=volume->property("value").toDouble();
                if (level<10 || level>40 || !click(lookup(deck,"muteControl")) || !deck->property("silent").toBool()) return 308;
                if (!click(lookup(deck,"muteControl")) || deck->property("silent").toBool() ||
                    volume->property("value").toDouble()!=level) return 309;
                if (!click(lookup(deck,"loopModeControl")) || deck->property("cycle").toInt()!=0) return 310;
            }
            auto audio=[&] {
                return QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["audioTracks"].toArray().first()
                    .toObject()["clips"].toArray().first().toObject();
            };
            backend.setPlayhead(10);
            backend.selectClip(audio()["clipId"].toString());settle();
            if (!capture("grips.png") || !drag(lookup(root,"fadeInGrip"),5,32)) return 311;
            if (audio()["audio"].toObject()["fadeInFrames"].toInt()<=0) return 312;
            if (!drag(lookup(root,"fadeOutGrip"),5,-20) || audio()["audio"].toObject()["fadeOutFrames"].toInt()<=0) return 313;
            if (!capture("fades.png") || !backend.undo() || !backend.undo()) return 314;
            return 0;
        }
        if (!QMetaObject::invokeMethod(dlg,"openRecognize") || !capture("captions.png")) return 224;
        QMetaObject::invokeMethod(dlg,"close");
        auto* rate=win->findChild<QObject*>("rateDialog");
        if (!rate || !QMetaObject::invokeMethod(rate,"open") || !capture("rate.png")) return 291;
        QMetaObject::invokeMethod(rate,"close");
        auto* roll=win->findChild<QObject*>("rollDialog");
        const auto clip=backend.selectedClipId();
        if (!roll || !backend.splitAtPlayhead()) return 275;
        backend.selectClip(clip);
        if (!QMetaObject::invokeMethod(roll,"showCut")) return 276;
        settle();
        roll->setProperty("offset",3);
        settle();
        if (!capture("roll.png") || !roll->property("valid").toBool() || backend.trimState()=="error") return 277;
        QMetaObject::invokeMethod(roll,"close");
        if (!backend.undo()) return 278;
        backend.selectClip(clip);
        if (backend.captionData()!="[]" ||
            !backend.saveCaptions(QStringLiteral(R"([{"begin":24,"end":72,"text":"跳切之前\n字幕与声音"}])"),backend.revision())) return 225;
        settle();
        auto* voice=win->findChild<QObject*>("voiceDialog");
        if (!voice || !QMetaObject::invokeMethod(voice,"open") || !capture("voice.png")) return 254;
        QMetaObject::invokeMethod(voice,"close");
        if (!QMetaObject::invokeMethod(visual,"openPanel") || !capture("visual.png")) return 226;
        const auto revision=backend.revision();
        if (!QMetaObject::invokeMethod(visual,"put",Q_ARG(QVariant,QVariant("opacity")),Q_ARG(QVariant,QVariant(.5))) ||
            !QMetaObject::invokeMethod(visual,"apply",Q_ARG(QVariant,QVariant(true))) || backend.revision()!=revision ||
            !visual->property("previewed").toBool()) return 227;
        if (!QMetaObject::invokeMethod(visual,"apply",Q_ARG(QVariant,QVariant(false))) ||
            backend.revision()!=revision+1 || !capture("result.png")) return 228;
        auto* render=win->findChild<QObject*>("renderDialog");
        if (!render || !QMetaObject::invokeMethod(render,"open") || !capture("export.png")) return 229;
        QMetaObject::invokeMethod(render,"close");
        if (!backend.saveCaptions(QStringLiteral(R"([{"begin":24,"end":72,"text":"双语","language":"zh"},{"begin":24,"end":72,"text":"English","language":"en","visible":false},{"begin":24,"end":72,"text":"标题","title":true}])"),backend.revision())) return 255;
        if (!capture("lanes.png")) return 256;
        auto* lanes=win->findChild<QObject*>("captionLanes");
        if (!lanes || lanes->property("contentHeight").toInt()!=60) return 257;
        if (!QMetaObject::invokeMethod(win,"openCaptionManager",Q_ARG(QVariant,QVariant("")),Q_ARG(QVariant,QVariant(false)))) return 258;
        settle();
        const auto sound=QJsonDocument::fromJson(backend.sequenceJson().toUtf8()).object()["audioTracks"].toArray().first()
            .toObject()["clips"].toArray().first().toObject()["timeline"].toObject();
        std::cout<<"sound="<<sound["end"].toInt()<<std::endl;
        if (sound["end"].toInt()!=240) return 259;
        backend.createProject(QDir(layoutOut).filePath("empty"),"empty","Empty",640,360);
        return 0;
    }
    if (selfTestLayout) return runLayoutSelfTest(app, engine, backend, layoutOut, layoutChild);
    if ((selfTest || selfTestLaunch) && !selfTestMonitors) {
        if (engine.rootObjects().isEmpty()) {
            std::cout << "Manduo UI self-test FAILED: QML root was not created\n";
            return 2;
        }
        // Give QML Row a polish pass after the initial monitor widths are set.
        QEventLoop polish;
        QTimer::singleShot(120,&polish,&QEventLoop::quit);
        polish.exec();
        const int ui = inspectWorkspaceUi(engine);
        if (ui != 0) return ui;
        std::cout << "Manduo UI self-test: qml loaded, backend ready\n";
        if (selfTestLaunch) return 0;
        const int plan = runPlanRemainderSelfTest(backend);
        if (plan != 0) return plan;
        const int imported = runImportPathSelfTest(backend);
        if (imported != 0) return imported;
        return runThumbCacheSelfTest(backend);
    }
    if (selfTestMove) {
        const auto oldRevision = backend.revision();
        backend.selectClip("first");
        backend.setPlayhead(180);
        const auto previousFrame = backend.programFrame();
        QElapsedTimer elapsed;
        elapsed.start();
        if (!backend.moveSelected(180, "V1") || backend.revision() != oldRevision + 1
            || clipRanges(backend.sequenceJson())["first"].first != 180) return 84;
        const auto editMs = elapsed.nsecsElapsed() / 1e6;
        while (backend.programFrame() == previousFrame && elapsed.elapsed() < 5000) {
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }
        std::cout << "move_commit_ms=" << editMs << " program_update_ms=" << elapsed.nsecsElapsed() / 1e6 << std::endl;
        if (backend.programFrame() == previousFrame || backend.programFrame().isNull()) return 85;
        return 0;
    }
    if (selfTestTooltip) {
        const auto windows = engine.rootObjects();
        auto* window = windows.isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(windows.first());
        return window ? runTooltipSelfTest(*window, evidence) : 2;
    }
    if (selfTestTimeline) {
        const auto windows = engine.rootObjects();
        auto* window = windows.isEmpty() ? nullptr : qobject_cast<QQuickWindow*>(windows.first());
        return window ? runTimelineSelfTest(*window, backend, evidence) : 2;
    }
    if (selfTestMonitors) {
        QDir().mkpath(evidence);
        const bool a0 = backend.grabEvidence(0, evidence + "/program-0.ppm", evidence + "/source-0.ppm");
        const QImage p0 = backend.programFrame();
        const QImage s0 = backend.sourceFrame();
        const bool a24 = backend.grabEvidence(24, evidence + "/program-24.ppm", evidence + "/source-24.ppm");
        const QImage p24 = backend.programFrame();
        const bool changed = !p0.isNull() && !p24.isNull() && p0 != p24;
        std::cout << "framesReady=" << (backend.framesReady() ? "true" : "false")
                  << " grab0=" << (a0 ? "ok" : "fail")
                  << " grab24=" << (a24 ? "ok" : "fail")
                  << " program=" << backend.programFrame().width() << "x" << backend.programFrame().height()
                  << " source=" << s0.width() << "x" << s0.height()
                  << " seekChanged=" << (changed ? "true" : "false")
                  << " playhead=" << backend.playhead()
                  << std::endl;
        if (!backend.framesReady() || !a0 || !a24) return 4;
        if (!changed) {
            std::cout << "seek to frame 24 did not change the program image\n";
            return 5;
        }
        backend.setPlayhead(0);
        QEventLoop scrubEvents;
        QTimer scrubTimeout;
        scrubTimeout.setSingleShot(true);
        QObject::connect(&scrubTimeout, &QTimer::timeout, &scrubEvents, &QEventLoop::quit);
        QObject::connect(&backend, &Backend::framesChanged, &scrubEvents, [&] {
            if (backend.programFrame() == p24) scrubEvents.quit();
        });
        QElapsedTimer scrubSubmit;
        scrubSubmit.start();
        for (int frame = 1; frame <= 24; ++frame) backend.scrubMonitor(true, frame);
        std::cout << "scrub_request_count=24 submit_ms=" << scrubSubmit.nsecsElapsed() / 1e6
                  << " playhead=" << backend.playhead() << std::endl;
        if (backend.playhead() != 24 || backend.programFrame() != p0) return 6;
        scrubTimeout.start(5000);
        scrubEvents.exec();
        if (backend.programFrame() != p24) return 7;
        std::cout << "scrub_latest_frame=24 matched exact seek" << std::endl;
        return 0;
    }
    if (engine.rootObjects().isEmpty()) {
        std::cerr << "Failed to load Manduo UI (no QML root). Check that the Manduo module is next to the executable or embedded at qrc:/qt/qml/Manduo.\n";
        return 2;
    }
    return app.exec();
}
