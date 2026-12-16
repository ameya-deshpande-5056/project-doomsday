// PROJECT DOOMSDAY - background inference worker for the Qt GUI.
#pragma once

#include "../core/inference.hpp"

#include <QMetaType>
#include <QString>
#include <QThread>
#include <atomic>

struct ChatRequest {
    QString modelPath;
    QString dataDir;
    int nCtx = 4096;
    int threads = 0;
    int gpuLayers = 0;
    QString prompt;
    QString contextStrategy = QStringLiteral("stop");
    QString systemPrompt;
    QString userText;
    QString historyBlob;
    bool useChatTemplate = true;
    int maxTokens = 0;
    double temperature = 0.7;
    int topK = 40;
    double topP = 0.95;
    double minP = 0.05;
    double repeatPenalty = 1.1;
    int repeatLastN = 64;
    uint seed = 0xFFFFFFFFu;
};
Q_DECLARE_METATYPE(ChatRequest)

class ChatWorker : public QObject {
    Q_OBJECT
public:
    explicit ChatWorker(QObject* parent = nullptr);
    ~ChatWorker() override;

    // Thread-safe: request cancellation of the current generation.
    void requestCancel();

public slots:
    // Runs in the worker thread (queued invocation from the GUI thread).
    void generate(const ChatRequest& req);
    void unloadModel();

signals:
    void statusChanged(const QString& status);
    void piece(const QString& text);
    void contextAction(const QString& text);
    void contextStrategyStartedNew(bool started);
    void generationFinished(bool ok, bool cancelled, const QString& text, const QString& error,
                            int promptTokens, int generatedTokens, double seconds, double tokensPerSecond,
                            bool usedTemplate);

private:
    dd::LlamaEngine engine_;
    std::string loaded_path_;
    dd::LoadOptions loaded_opts_{};
    bool has_loaded_ = false;
    std::atomic<bool> cancel_{false};
};
