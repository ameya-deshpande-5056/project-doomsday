// PROJECT DOOMSDAY - Qt 6 Widgets desktop application (offline, no QtNetwork).
#pragma once

#include "../core/config.hpp"
#include "../core/conversation.hpp"
#include "../core/registry.hpp"

#include <QMainWindow>
#include <atomic>
#include <vector>

class QListWidget;
class QStackedWidget;
class QTableWidget;
class QComboBox;
class QPlainTextEdit;
class QTextBrowser;
class QLabel;
class QPushButton;
class QLineEdit;
class QCheckBox;
class QSpinBox;
class QDoubleSpinBox;
class QThread;
class ChatWorker;
class QFutureWatcherBase;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(const dd::Config& cfg, const std::vector<std::string>& extraModelDirs, QWidget* parent = nullptr);
    ~MainWindow() override;

private slots:
    // Chat
    void onSendClicked();
    void onStopClicked();
    void onChatPiece(const QString& text);
    void onChatFinished(bool ok, bool cancelled, const QString& text, const QString& error,
                        int promptTokens, int generatedTokens, double seconds, double tokensPerSecond,
                        bool usedTemplate);
    void onWorkerStatus(const QString& status);
    void onNewConversation();
    void onChatModelChanged(int index);

    // Models
    void refreshModels();
    void onInspectModel();
    void onVerifyModel();
    void onEditProfile();
    void onAddModelDir();

    // Conversations
    void refreshConversations();
    void onConvOpen();
    void onConvShow();
    void onConvExport();
    void onConvImport();
    void onConvDelete();

    // Configuration
    void saveRuntimeConfig();

    // Diagnostics / storage / docs
    void refreshDiagnostics();
    void refreshStorage();
    void refreshDocs();
    void onDocSelected(int row);
    void onRemoveModelDir();
    void onExportAllConversations();

private:
    void buildUi();
    QWidget* buildDashboard();
    QWidget* buildModelLibrary();
    QWidget* buildChat();
    QWidget* buildConversations();
    QWidget* buildConfig();
    QWidget* buildDiagnostics();
    QWidget* buildStorage();
    QWidget* buildDocs();
    QWidget* buildRecovery();

    double currentTemperature() const;
    QString selectedConvId() const;
    void loadConversationIntoChat(const QString& id);
    void appendTranscript(const QString& who, const QString& text);
    void setBusy(bool busy);
    void refreshDashboard();
    QString inspectText(const dd::ModelEntry& e, uint32_t nCtx) const;

    dd::Config cfg_;
    std::vector<std::string> extra_dirs_;
    std::vector<dd::ModelEntry> models_;
    std::vector<std::string> docs_;

    dd::Conversation conv_;
    bool conv_active_ = false;
    bool pending_new_conversation_ = false;
    bool busy_ = false;
    QString chat_model_path_;

    // Main widgets.
    QListWidget* nav_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    QLabel* status_label_ = nullptr;

    // Dashboard.
    QLabel* dash_info_ = nullptr;
    QLabel* dash_models_ = nullptr;

    // Model library.
    QTableWidget* model_table_ = nullptr;
    QLabel* model_dirs_label_ = nullptr;

    // Chat.
    QComboBox* chat_model_combo_ = nullptr;
    QPlainTextEdit* transcript_ = nullptr;
    QPlainTextEdit* chat_input_ = nullptr;
    QPushButton* send_btn_ = nullptr;
    QPushButton* stop_btn_ = nullptr;
    QLabel* chat_status_ = nullptr;
    QLabel* chat_conv_label_ = nullptr;

    // Conversations.
    QTableWidget* conv_table_ = nullptr;

    // Config.
    QSpinBox* cfg_n_ctx_ = nullptr;
    QSpinBox* cfg_threads_ = nullptr;
    QSpinBox* cfg_gpu_layers_ = nullptr;
    QSpinBox* cfg_max_tokens_ = nullptr;
    QDoubleSpinBox* cfg_temperature_ = nullptr;
    QSpinBox* cfg_top_k_ = nullptr;
    QDoubleSpinBox* cfg_top_p_ = nullptr;
    QDoubleSpinBox* cfg_min_p_ = nullptr;
    QDoubleSpinBox* cfg_repeat_penalty_ = nullptr;
    QSpinBox* cfg_repeat_last_n_ = nullptr;
    QLineEdit* cfg_seed_ = nullptr;
    QCheckBox* cfg_use_template_ = nullptr;
    QComboBox* cfg_context_strategy_ = nullptr;
    QPlainTextEdit* cfg_system_prompt_ = nullptr;
    QCheckBox* cfg_network_isolation_ = nullptr;
    QCheckBox* cfg_ram_overcommit_ = nullptr;

    // Diagnostics.
    QPlainTextEdit* diag_text_ = nullptr;

    // Storage.
    QListWidget* storage_dirs_ = nullptr;
    QLabel* storage_info_ = nullptr;

    // Docs.
    QListWidget* docs_list_ = nullptr;
    QTextBrowser* docs_view_ = nullptr;

    // Worker.
    QThread* worker_thread_ = nullptr;
    ChatWorker* worker_ = nullptr;
};
