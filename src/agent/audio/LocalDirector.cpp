#include "LocalDirector.h"
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QTcpServer>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <stdexcept>
#include <string_view>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace manduo::agent {
namespace {
using Json = nlohmann::json;

Json readSettings(const QString& path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly) || f.size() > 4*1024*1024)
        throw std::runtime_error("无法读取比格熊本机模型或运行时登记");
    auto data = Json::parse(f.readAll().toStdString(), nullptr, false);
    if (data.is_discarded()) throw std::runtime_error("比格熊本机模型或运行时登记格式错误");
    return data;
}

QString activeServer(const QDir& data) {
    const QDir base(data.filePath("runtimes"));
    const auto active = readSettings(base.filePath("active.json"));
    const auto version = QString::fromStdString(active.value("llama", std::string{}));
    static const QRegularExpression valid("^[A-Za-z0-9][A-Za-z0-9_.-]*$");
    if (!valid.match(version).hasMatch()) throw std::runtime_error("未启用本机多模态运行时");
    QString name = "llama/" + version + "/llama-server";
#ifdef Q_OS_WIN
    name += ".exe";
#endif
    const QFileInfo server(base.filePath(name));
    if (!server.isFile() || !server.isExecutable() ||
        QDir(data.canonicalPath()).relativeFilePath(server.canonicalFilePath()) != "runtimes/" + name)
        throw std::runtime_error("本机多模态运行时未就绪，请检查比格熊本地模型设置");
    return server.canonicalFilePath();
}

struct Model { QString name, weights, projection; };

Model findModel(const QDir& data, LocalDirector::Role role) {
    const auto records = readSettings(data.filePath("local_model_configs.json"));
    if (!records.is_array()) throw std::runtime_error("本机模型登记格式错误");
    Model shared;
    for (const auto& row : records) {
        if (!row.is_object() || row.value("modelType", Json{}) != "text_generation") continue;
        auto get = [&](const char* field) {
            const auto value = row.value(field, Json{});
            return value.is_string() ? QString::fromStdString(value.get<std::string>()) : QString{};
        };
        const QFileInfo main(get("modelPath")), proj(get("mmprojPath"));
        if (!main.isAbsolute() || !main.isFile() || !proj.isAbsolute() || !proj.isFile()) continue;
        QFile model(main.absoluteFilePath()), projector(proj.absoluteFilePath());
        if (!model.open(QIODevice::ReadOnly) || model.read(4) != "GGUF" ||
            !projector.open(QIODevice::ReadOnly)) continue;
        // A vision-only projection cannot listen to a take. GGUF type 7 is BOOL.
        // Check bounded metadata here, then require the loaded runtime's /props.
        const auto header = projector.read(1024*1024);
        const auto enabled = QByteArray::fromHex("0700000001");
        if (!header.startsWith("GGUF") || !header.contains("clip.has_vision_encoder" + enabled)) continue;
        const bool audio = header.contains("clip.has_audio_encoder" + enabled);
        if (role != LocalDirector::Role::Vision && !audio) continue;
        auto name = get("name");
        Model candidate{name.isEmpty() ? main.completeBaseName() : name,
                        main.canonicalFilePath(), proj.canonicalFilePath()};
        if (role != LocalDirector::Role::Vision || !audio) return candidate;
        // Prefer a separate visual reader. A registered audiovisual model
        // can read the same images when it is the only local option.
        if (shared.weights.isEmpty()) shared = candidate;
    }
    if (!shared.weights.isEmpty()) return shared;
    if (role == LocalDirector::Role::Vision)
        throw std::runtime_error("请在比格熊本地模型中配置支持画面理解的模型及配套投影");
    throw std::runtime_error("请在比格熊本地模型中配置同时支持画面和音频的模型及配套投影");
}

// The local server constrains decoding. Independently enforce our contract on
// the returned JSON because not every schema keyword constrains every backend.
bool conforms(const Json& v, const Json& rule) {
    if (rule.contains("enum") && std::find(rule.at("enum").begin(),rule.at("enum").end(),v)==rule.at("enum").end())
        return false;
    const auto type = rule.value("type", "");
    if (type == "object") {
        if (!v.is_object()) return false;
        if (rule.contains("required"))
            for (const auto& field : rule.at("required"))
                if (!v.contains(field.get<std::string>())) return false;
        const auto& props = rule.at("properties");
        for (const auto& [key, value] : v.items()) {
            if (!props.contains(key)) {
                if (!rule.value("additionalProperties", true)) return false;
            } else if (!conforms(value, props.at(key))) return false;
        }
        return true;
    }
    if (type == "array") {
        if (!v.is_array() || v.size() < rule.value("minItems", size_t{0}) ||
            v.size() > rule.value("maxItems", v.size())) return false;
        for (const auto& item : v)
            if (!conforms(item, rule.at("items"))) return false;
        return true;
    }
    if (type == "string") {
        if (!v.is_string()) return false;
        const auto length = QString::fromStdString(v.get<std::string>()).toUcs4().size();
        return length >= rule.value("minLength", 0) && length <= rule.value("maxLength", length);
    }
    if (type == "boolean") return v.is_boolean();
    if (type == "integer" || type == "number") {
        return (type == "integer" ? v.is_number_integer() : v.is_number()) &&
               (!rule.contains("minimum") || v >= rule.at("minimum")) &&
               (!rule.contains("maximum") || v <= rule.at("maximum"));
    }
    return type.empty() && rule.contains("enum");
}
}

struct LocalDirector::State {
    explicit State(std::function<bool()> stop,Role purpose) : cancelled(std::move(stop)), role(purpose) {
        http.setProxy(QNetworkProxy::NoProxy);
    }
    ~State() {
        if (process.state() != QProcess::NotRunning) {
            process.kill();
            process.waitForFinished(5000);
        }
#ifdef Q_OS_WIN
        if (job) CloseHandle(job);
#endif
    }
    std::function<bool()> cancelled;
    Role role;
    Model model;
    QNetworkAccessManager http;
    QProcess process;
    QString base, alias;
    QByteArray key;
#ifdef Q_OS_WIN
    HANDLE job{};
#endif

    void check() const {
        if (cancelled && cancelled()) throw std::runtime_error("cancelled");
    }

    Json request(const QString& path, const QByteArray& body, int timeout, bool loading = false, Json* metric = nullptr) {
        check();
        if (process.state() == QProcess::NotRunning) throw std::runtime_error("本机多模态服务已退出");
        QNetworkRequest req{QUrl(base + path)};
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setRawHeader("Authorization", "Bearer " + key);
        req.setRawHeader("Content-Type", "application/json");
        std::unique_ptr<QNetworkReply> reply(body.isEmpty() ? http.get(req) : http.post(req, body));
        if (metric) (*metric)["sent"]=true;
        QEventLoop loop;
        QTimer poll;
        QDeadlineTimer deadline(timeout);
        QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] {
            if (deadline.hasExpired() || (cancelled && cancelled()) || process.state()==QProcess::NotRunning)
                loop.quit();
        });
        poll.start(100);
        if (!reply->isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
        if (!reply->isFinished()) reply->abort();
        check();
        const auto code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (loading && (code == 0 || code == 503)) return nullptr;
        if (deadline.hasExpired()) throw std::runtime_error("本机多模态模型响应超时");
        if (code != 200 || reply->error()!=QNetworkReply::NoError)
            throw std::runtime_error("本机多模态服务拒绝请求 HTTP " + std::to_string(code));
        auto result = Json::parse(reply->readAll().toStdString(),nullptr,false);
        if (!result.is_object()) throw std::runtime_error("本机多模态服务响应无效");
        return result;
    }

    void start(const QString& dataRoot, bool accelerated) {
        check();
        if (!QCoreApplication::instance() || !QFileInfo(dataRoot).isAbsolute() || !QFileInfo(dataRoot).isDir())
            throw std::runtime_error("本地模型数据目录未绑定");
        const QDir data(dataRoot);
        const auto server = activeServer(data);
        model = findModel(data,role);
        QTcpServer port;
        if (!port.listen(QHostAddress::LocalHost, 0)) throw std::runtime_error("无法预留本机端口");
        const auto number = QString::number(port.serverPort());
        base = "http://127.0.0.1:" + number;
        alias = QUuid::createUuid().toString(QUuid::Id128);
        key = QUuid::createUuid().toByteArray(QUuid::Id128);
        auto env = QProcessEnvironment::systemEnvironment();
        // Ignore ambient llama.cpp overrides, including remote model URLs,
        // proxies, external API keys and alternative runtime configuration.
        for (const auto& name : env.keys())
            if (name.startsWith("LLAMA_", Qt::CaseInsensitive)) env.remove(name);
        env.insert("LLAMA_API_KEY", QString::fromLatin1(key));
        env.insert("HF_HUB_OFFLINE", "1");
        if(!accelerated)env.insert("CUDA_VISIBLE_DEVICES", "-1");
        process.setProcessEnvironment(env);
        process.setWorkingDirectory(QFileInfo(server).absolutePath());
        process.setStandardInputFile(QProcess::nullDevice());
        process.setStandardOutputFile(QProcess::nullDevice());
        process.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
        process.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments* a) {
            a->flags |= CREATE_NO_WINDOW;
        });
        // The desktop can also hard-stop the worker. Kill its server in that case.
        job = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info)))
            throw std::runtime_error("本地模型进程保护不可用");
#endif
        port.close();
        QStringList args={"--host","127.0.0.1","--port",number,"-m",model.weights,
                          "--mmproj",model.projection,"--offline","-ngl",accelerated?"12":"0",
                          "-np","1","-c","8192","-t","10","--no-warmup","--reasoning","off",
                          "--no-ui","--alias",alias,"--jinja"};
        if(!accelerated)args.append("--no-mmproj-offload");
        process.start(server,args);
        if (!process.waitForStarted(5000)) throw std::runtime_error("本机多模态运行时无法启动");
#ifdef Q_OS_WIN
        HANDLE child = OpenProcess(PROCESS_SET_QUOTA|PROCESS_TERMINATE, FALSE, DWORD(process.processId()));
        const bool owned = child && AssignProcessToJobObject(job, child);
        if (child) CloseHandle(child);
        if (!owned) throw std::runtime_error("无法托管本机多模态服务");
#endif
        QDeadlineTimer startup(120000);
        for (;;) {
            const auto health = request("/health", {}, 1000, true);
            if (health.is_object() && health.value("status", "") == "ok") break;
            if (startup.hasExpired()) throw std::runtime_error("本机多模态模型载入超时");
            QThread::msleep(120);
        }
        const auto props = request("/props", {}, 5000);
        const auto modes = props.value("modalities", Json::object());
        if (props.value("model_alias", "") != alias.toStdString() || !modes.value("vision", false))
            throw std::runtime_error("当前本机模型未能启用画面理解");
        if (role != Role::Vision && !modes.value("audio", false))
            throw std::runtime_error("当前本机模型未能启用画面和音频理解");
    }
};

LocalDirector::LocalDirector(const QString& dataRoot, std::function<bool()> cancelled,Role role)
    : state_(std::make_unique<State>(cancelled,role)) {
    // Visual checks finish before synthesis. Leave the GPU free while the
    // long-lived audio critic shares the machine with the generation engines.
    const bool visual=role!=Role::Sound;
    try { state_->start(dataRoot,visual); }
    catch(const std::runtime_error&) {
        if(!visual || cancelled())throw;
        state_.reset();
        state_=std::make_unique<State>(std::move(cancelled),role);
        state_->start(dataRoot,false);
    }
}

LocalDirector::~LocalDirector() = default;
QString LocalDirector::modelName() const { return state_->model.name; }

Json LocalDirector::promptSchema(const Json& schema) {
    const auto& fields=schema.at("properties");
    if (!fields.contains("reasonA") || !fields.contains("reasonB") ||
        fields.at("reasonA")!=fields.at("reasonB") || !fields.at("reasonA").contains("properties"))
        return schema;
    auto text=schema;
    text["properties"]["reasonB"]={{"$ref","#/properties/reasonA"}};
    return text;
}

Json LocalDirector::complete(const QString& prompt, const Json& schema, const QList<QByteArray>& images,
                             const QList<QByteArray>& wav, int maxTokens, const QStringList& imageLabels, const Observer& observe) {
    state_->check();
    Json content = Json::array();
    const bool visual = state_->role != Role::Sound;
    if (visual && !wav.isEmpty()) throw std::runtime_error("画面审稿不接收音频");
    if (visual && imageLabels.size()!=images.size()) throw std::runtime_error("时序画面与编号不匹配");
    int frameId = 0;
    for (const auto& bytes : images) {
        if (bytes.isEmpty()) throw std::runtime_error("空画面无法分析");
        if (visual) content.push_back({{"type","text"},{"text",imageLabels.at(frameId++).toStdString()}});
        content.push_back({{"type","image_url"},{"image_url",{{"url","data:image/jpeg;base64," + bytes.toBase64().toStdString()}}}});
    }
    for (const auto& bytes : wav) {
        if (!bytes.startsWith("RIFF") || bytes.mid(8,4)!="WAVE" || bytes.size()<=44)
            throw std::runtime_error("音频无效，未执行听评");
        content.push_back({{"type","input_audio"},{"input_audio",{{"format","wav"},{"data",bytes.toBase64().toStdString()}}}});
    }
    content.push_back({{"type","text"},{"text",prompt.toStdString()}});
    Json body = {
        {"model",state_->alias.toStdString()},
        {"messages",Json::array({{{"role","user"},{"content",content}}})},
        {"response_format",{{"type","json_schema"},{"json_schema",{{"name","director"},{"strict",true},{"schema",schema}}}}},
        {"temperature",visual?0.0:0.25},{"repeat_penalty",visual?1.02:1.1},{"max_tokens",maxTokens},{"stream",false}
    };
    // Only an incomplete local inference can be repeated. Never replay
    // generation, selection or writes, nor reinterpret a completed verdict.
    for (int attempt=0; attempt<2; ++attempt) {
        const auto wire=QByteArray::fromStdString(body.dump());
        Json metric={{"attempt",attempt+1},{"bytes",wire.size()},{"input",nullptr},{"output",nullptr},
                     {"model",modelName().toStdString()},{"sent",false},{"status","failed"}};
        Json result;
        bool valid=false;
        QElapsedTimer elapsed;
        elapsed.start();
        try {
            const auto response=state_->request("/v1/chat/completions",wire,300000,false,&metric);
            metric["elapsedMs"]=elapsed.elapsed();
            if (response.contains("usage") && response.at("usage").is_object()) {
                const auto& usage=response.at("usage");
                for (auto key:{"prompt_tokens","completion_tokens"}) {
                    if (usage.contains(key) && usage.at(key).is_number_unsigned())
                        metric[std::string_view(key)=="prompt_tokens"?"input":"output"]=usage.at(key);
                }
            }
            const auto& choice=response.at("choices").at(0);
            result=Json::parse(choice.at("message").at("content").get<std::string>(),nullptr,false);
            valid=choice.value("finish_reason","")=="stop" && result.is_object() && conforms(result,schema);
            metric["status"]=valid?"ok":"invalid";
        } catch (...) {
            if (!metric.contains("elapsedMs")) metric["elapsedMs"]=elapsed.elapsed();
            if (state_->cancelled && state_->cancelled()) metric["status"]="cancelled";
            observe(metric);
            throw;
        }
        observe(metric);
        if (valid) return result;
        if (attempt)break;
        state_->check();
        body["messages"][0]["content"].push_back({{"type","text"},
            {"text","上一次未能返回完整结构。保持原始要求，只按已给出的合同返回紧凑 JSON，理由只写一个短句。"}});
        body["temperature"]=0.35;
        body["repeat_penalty"]=1.1;
    }
    throw std::runtime_error("本机模型两次未能返回完整有效结果，已保留原件并停止后续操作");
}
}
