#include "Voice.h"
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QVersionNumber>
#include <cmath>
#include <stdexcept>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo::agent {
namespace {
// CAMPPlus can live in an earlier installed environment independently of
// whichever full text-to-speech engine is currently active.
QString interpreter(const QString& data) {
    const auto base=QDir(data).canonicalPath();
    if(base.isEmpty())throw std::runtime_error("未找到本机数据目录");
    const QDir root(base+"/runtimes/tts/indextts");
    static const QRegularExpression version("^[0-9]+([.][0-9]+)+$");
    QVersionNumber latest;
    QString selected;
    for(const auto& name:root.entryList(QDir::Dirs|QDir::NoDotAndDotDot)) {
        if(!version.match(name).hasMatch())continue;
        const auto v=QVersionNumber::fromString(name);
        if(v<=latest)continue;
        const auto env=root.filePath(name+"/.venv/");
#ifdef Q_OS_WIN
        const QFileInfo exe(env+"Scripts/python.exe");
        const QFileInfo module(env+"Lib/site-packages/indextts/s2mel/modules/campplus/DTDNN.py");
#else
        const QFileInfo exe(env+"bin/python");
        const QFileInfo module(env+"lib");
#endif
        if(!exe.isFile() || !exe.isExecutable() || !module.exists() ||
           module.canonicalFilePath()!=module.absoluteFilePath() ||
           !exe.canonicalFilePath().startsWith(base+"/runtimes/"))continue;
        latest=v;
        selected=exe.absoluteFilePath();
    }
    if(selected.isEmpty())throw std::runtime_error("未找到可用的本机 CAMPPlus 声纹检测环境");
    return selected;
}
}

J compareVoices(const QString& data,const ListeningClip& anchor,const QList<ListeningClip>& candidates,
                const J& rules,std::function<bool()> cancel) {
    if(cancel && cancel())throw std::runtime_error("已停止");
    if(candidates.size()!=2)throw std::runtime_error("声纹检测需要两份旁白候选");
    const auto dir=QDir(QCoreApplication::applicationDirPath()).canonicalPath();
    const QFileInfo script(dir+"/speaker.py");
    if(dir.isEmpty() || !script.isFile() || script.canonicalFilePath()!=script.absoluteFilePath())
        throw std::runtime_error("缺少随包声纹检测程序");
    J wav=J::array({anchor.wav.toBase64().toStdString()});
    for(const auto& clip:candidates)wav.push_back(clip.wav.toBase64().toStdString());
    const auto input=QByteArray::fromStdString(J{{"rules",rules},{"wav",std::move(wav)}}.dump());
    QProcess p;
    p.setWorkingDirectory(dir);
    auto env=QProcessEnvironment::systemEnvironment();
    env.insert("HF_HUB_OFFLINE","1");
    env.insert("TRANSFORMERS_OFFLINE","1");
    env.insert("CUDA_VISIBLE_DEVICES","");
    p.setProcessEnvironment(env);
#ifdef Q_OS_WIN
    p.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a){a->flags|=CREATE_NO_WINDOW;});
#endif
    p.start(interpreter(data),{"-I","-B","-S",script.absoluteFilePath()});
    if(!p.waitForStarted(6000) || p.write(input)!=input.size())
        throw std::runtime_error("启动本机声纹检测失败");
    p.closeWriteChannel();
    QDeadlineTimer timeout(60000);
    while(!p.waitForFinished(150) && p.state()!=QProcess::NotRunning) {
        if((cancel && cancel()) || timeout.hasExpired()) {
            p.kill();p.waitForFinished(3000);
            throw std::runtime_error(timeout.hasExpired()?"声纹检测超时":"已停止");
        }
    }
    if(cancel && cancel())throw std::runtime_error("已停止");
    const auto reply=J::parse(p.readAllStandardOutput().toStdString(),nullptr,false);
    if(reply.is_object() && reply.value("error","")=="anchor_unusable")
        throw std::runtime_error("首句有效声音不足，无法核对旁白声线");
    if(reply.is_object() && reply.value("error","")=="weights_unavailable")
        throw std::runtime_error("缺少或无法核验本机 CAMPPlus 声纹模型");
    if(p.exitStatus()!=QProcess::NormalExit || p.exitCode()!=0 || !reply.is_object() ||
       reply.value("model","")!="CAMPPlus" || !reply.contains("scores") || !reply.contains("eligible") ||
       !reply.at("scores").is_array() || !reply.at("eligible").is_array() ||
       reply.at("scores").size()!=2 || reply.at("eligible").size()!=2)
        throw std::runtime_error("本机声纹检测失败");
    for(int i=0;i<2;++i) {
        const auto& score=reply.at("scores").at(i);
        if(!score.is_number() || !std::isfinite(score.get<double>()) || score< -1 || score>1 ||
            !reply.at("eligible").at(i).is_boolean())
            throw std::runtime_error("本机声纹检测结果无效");
    }
    return reply;
}
}
