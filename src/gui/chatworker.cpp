#include "chatworker.h"
#include <chrono>
#include "../core/registry.hpp"
#include "../core/util.hpp"

ChatWorker::ChatWorker(QObject* parent) : QObject(parent) {}

ChatWorker::~ChatWorker() { engine_.unload(); }

void ChatWorker::requestCancel() { cancel_.store(true); }

void ChatWorker::unloadModel() {
    engine_.unload();
    has_loaded_ = false;
    loaded_path_.clear();
}

void ChatWorker::generate(const ChatRequest& req) {
    cancel_.store(false);
    const std::string path = req.modelPath.toStdString();
    dd::LoadOptions opts;
    opts.n_ctx = req.nCtx > 0 ? static_cast<uint32_t>(req.nCtx) : 4096;
    opts.threads = req.threads;
    opts.gpu_layers = req.gpuLayers;

    if (!has_loaded_ || loaded_path_ != path || loaded_opts_.n_ctx != opts.n_ctx ||
        loaded_opts_.threads != opts.threads || loaded_opts_.gpu_layers != opts.gpu_layers) {
        Q_EMIT statusChanged(QStringLiteral("Loading model..."));
        dd::MemoryInfo before_mem = dd::system_memory();
        auto load_start = std::chrono::steady_clock::now();
        std::string err;
        if (!engine_.load(path, opts, &err)) {
            has_loaded_ = false;
            Q_EMIT generationFinished(false, false, QString(), QString::fromStdString(err), 0, 0, 0.0, 0.0, false);
            return;
        }
        auto load_end = std::chrono::steady_clock::now();
        dd::MemoryInfo after_mem = dd::system_memory();
        loaded_path_ = path;
        loaded_opts_ = opts;
        has_loaded_ = true;
        if (!req.dataDir.isEmpty()) {
            dd::ModelEntry e = dd::ModelRegistry::inspect_file(path, true);
            dd::ModelCapabilities caps = dd::model_capabilities(e);
            dd::ModelCapabilityRecord record;
            record.model_path = path;
            record.capabilities = caps;
            record.usage.load_time_ms = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(load_end - load_start).count());
            record.usage.available_bytes_before = before_mem.available_bytes;
            record.usage.available_bytes_after = after_mem.available_bytes;
            std::string ts = std::to_string(
                std::chrono::system_clock::to_time_t(std::chrono::system_clock::now()));
            record.usage.measured_at = ts;
            record.stored_at = ts;
            std::string store_err;
            dd::save_model_capability_record(req.dataDir.toStdString(), record, &store_err);
        }
    }

    Q_EMIT statusChanged(QStringLiteral("Generating..."));

    dd::GenParams gp;
    gp.max_tokens = req.maxTokens;
    gp.temperature = req.temperature;
    gp.top_k = req.topK;
    gp.top_p = req.topP;
    gp.min_p = req.minP;
    gp.repeat_penalty = req.repeatPenalty;
    gp.repeat_last_n = req.repeatLastN;
    gp.seed = req.seed;

    std::vector<dd::ChatMessage> history;
    const QString sep = QStringLiteral("\x1f");
    const QString fieldSep = QStringLiteral("\x1e");
    for (const QString& entry : req.historyBlob.split(sep, Qt::SkipEmptyParts)) {
        int idx = entry.indexOf(fieldSep);
        if (idx < 0) continue;
        dd::ChatMessage m;
        m.role = entry.left(idx).toStdString();
        m.content = entry.mid(idx + 1).toStdString();
        history.push_back(m);
    }

    std::string strategy = req.contextStrategy.toStdString();
    if (strategy.empty()) strategy = "stop";
    std::string system = req.systemPrompt.toStdString();
    std::string user = req.userText.toStdString();
    if (user.empty()) user = req.prompt.toStdString();

    std::string tmpl = engine_.chat_template();
    bool used_template = req.useChatTemplate;
    std::string full_prompt;
    std::string report;
    bool started_new = false;
    std::string ctx_error;

    if (!history.empty() || !user.empty()) {
        if (!dd::prepare_prompt_with_context_strategy(engine_, tmpl, req.useChatTemplate, system, history, user,
                                                      strategy, used_template, full_prompt, report, started_new, ctx_error)) {
            Q_EMIT generationFinished(false, false, QString(), QString::fromStdString(ctx_error), 0, 0, 0.0, 0.0, used_template);
            return;
        }
    } else {
        full_prompt = req.prompt.toStdString();
    }

    if (!report.empty()) {
        Q_EMIT contextAction(QString::fromStdString(report));
        Q_EMIT statusChanged(QString::fromStdString(report));
    }
    Q_EMIT contextStrategyStartedNew(started_new);

    dd::GenerateOutput out = engine_.generate(full_prompt, gp, [this](const std::string& chunk) {
        if (!chunk.empty()) Q_EMIT piece(QString::fromStdString(chunk));
    }, &cancel_);

    Q_EMIT generationFinished(out.ok, out.cancelled, QString::fromStdString(out.text), QString::fromStdString(out.error),
                              out.prompt_tokens, out.generated_tokens, out.seconds, out.tokens_per_second, used_template);
}
