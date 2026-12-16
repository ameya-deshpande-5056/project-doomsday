#include "mainwindow.h"
#include "chatworker.h"
#include "../core/diagnostics.hpp"
#include "../core/gguf.hpp"
#include "../core/inference.hpp"
#include "../core/network_guard.hpp"
#include "../core/sha256.hpp"
#include "../core/util.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QMessageBox>
#include <QMetaObject>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStatusBar>
#include <QTableWidget>
#include <QTextBrowser>
#include <QTextCursor>
#include <QThread>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>
#include <filesystem>

using namespace dd;

namespace {

QString qs(const std::string& s) { return QString::fromStdString(s); }

QPushButton* button(const QString& text, QWidget* parent = nullptr) {
    auto* b = new QPushButton(text, parent);
    b->setMinimumHeight(28);
    return b;
}

uint64_t dir_size(const std::string& dir) {
    std::error_code ec;
    uint64_t total = 0;
    if (!std::filesystem::is_directory(dir, ec)) return 0;
    for (auto it = std::filesystem::recursive_directory_iterator(dir, std::filesystem::directory_options::skip_permission_denied, ec);
         it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (it->is_regular_file(ec)) total += it->file_size(ec);
    }
    return total;
}

std::string find_docs_dir() {
    if (const char* e = std::getenv("DOOMSDAY_DOCS_DIR"); e && *e && is_directory(e)) return absolute_path(e);
    std::string exe = executable_dir();
    std::vector<std::string> cands = {
        path_join(path_join(exe, ".."), "documentation"),
        path_join(path_join(exe, ".."), "docs"),
        path_join(path_join(exe, "../.."), "documentation"),
        path_join(path_join(exe, "../.."), "docs"),
        path_join(exe, "docs"),
        "docs",
    };
    for (const auto& c : cands) if (is_directory(c)) return absolute_path(c);
    return "";
}

QString memory_estimate_text(const ModelEntry& e, uint32_t n_ctx, bool& fits) {
    MemoryEstimate est = estimate_memory(e.gguf, n_ctx, e.size_bytes);
    MemoryInfo mem = system_memory();
    fits = mem.available_bytes == 0 || est.total_bytes <= mem.available_bytes;
    QString s;
    s += QString("Memory estimate at n_ctx=%1:\n").arg(n_ctx);
    s += QString("  model file (mmap): %1\n").arg(qs(format_bytes(est.file_bytes)));
    s += QString("  KV cache (est.):   %1\n").arg(est.known ? qs(format_bytes(est.kv_cache_bytes)) : QString("unknown"));
    s += QString("  runtime overhead:  %1\n").arg(qs(format_bytes(est.overhead_bytes)));
    s += QString("  total (est.):      %1\n").arg(qs(format_bytes(est.total_bytes)));
    s += QString("  available RAM:     %1\n").arg(qs(format_bytes(mem.available_bytes)));
    s += QString("  fits available RAM: %1\n").arg(fits ? "yes" : "NO - loading may fail or exhaust memory");
    s += QString("  note: %1\n").arg(qs(est.note));
    return s;
}

} // namespace

MainWindow::MainWindow(const Config& cfg, const std::vector<std::string>& extraModelDirs, QWidget* parent)
    : QMainWindow(parent), cfg_(cfg), extra_dirs_(extraModelDirs) {
    setWindowTitle("PROJECT DOOMSDAY - offline AI preservation and inference");
    resize(1180, 780);

    buildUi();

    qRegisterMetaType<ChatRequest>("ChatRequest");
    worker_thread_ = new QThread(this);
    worker_ = new ChatWorker();
    worker_->moveToThread(worker_thread_);
    connect(worker_thread_, &QThread::finished, worker_, &QObject::deleteLater);
    connect(worker_, &ChatWorker::piece, this, &MainWindow::onChatPiece);
    connect(worker_, &ChatWorker::contextAction, this, [this](const QString& text) {
        appendTranscript("System", text);
        transcript_->moveCursor(QTextCursor::End);
    });
    connect(worker_, &ChatWorker::contextStrategyStartedNew, this, [this](bool started) {
        pending_new_conversation_ = started;
    });
    connect(worker_, &ChatWorker::generationFinished, this, &MainWindow::onChatFinished);
    connect(worker_, &ChatWorker::statusChanged, this, &MainWindow::onWorkerStatus);
    worker_thread_->start();

    refreshModels();
    refreshConversations();
    refreshDiagnostics();
    refreshStorage();
    refreshDocs();
    refreshDashboard();

    statusBar()->showMessage(QString("Offline mode. Data: %1").arg(qs(cfg_.data_dir)));
}

MainWindow::~MainWindow() {
    if (worker_) worker_->requestCancel();
    if (worker_thread_) {
        worker_thread_->quit();
        worker_thread_->wait(10000);
    }
    // The worker is deleted by the thread's finished -> deleteLater signal; process remaining deletes.
    QCoreApplication::processEvents();
}

void MainWindow::buildUi() {
    auto* central = new QWidget(this);
    auto* root = new QHBoxLayout(central);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    nav_ = new QListWidget(central);
    nav_->setFixedWidth(190);
    nav_->addItems({"Dashboard", "Model Library", "Chat", "Conversations", "Runtime Configuration",
                    "Diagnostics", "Storage", "Documentation", "Recovery"});
    nav_->setCurrentRow(0);
    root->addWidget(nav_);

    stack_ = new QStackedWidget(central);
    stack_->addWidget(buildDashboard());
    stack_->addWidget(buildModelLibrary());
    stack_->addWidget(buildChat());
    stack_->addWidget(buildConversations());
    stack_->addWidget(buildConfig());
    stack_->addWidget(buildDiagnostics());
    stack_->addWidget(buildStorage());
    stack_->addWidget(buildDocs());
    stack_->addWidget(buildRecovery());
    root->addWidget(stack_, 1);

    setCentralWidget(central);
    connect(nav_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row < 0) return;
        stack_->setCurrentIndex(row);
        switch (row) {
            case 0: refreshDashboard(); refreshModels(); break;
            case 1: refreshModels(); break;
            case 3: refreshConversations(); break;
            case 5: refreshDiagnostics(); break;
            case 6: refreshStorage(); break;
            case 7: refreshDocs(); break;
            default: break;
        }
    });

    auto* file_menu = menuBar()->addMenu("&File");
    file_menu->addAction("Export all conversations...", this, &MainWindow::onExportAllConversations);
    file_menu->addSeparator();
    file_menu->addAction("Quit", this, &QWidget::close);
    auto* help_menu = menuBar()->addMenu("&Help");
    help_menu->addAction("About", this, [this]() {
        QMessageBox::about(this, "PROJECT DOOMSDAY",
            QString("<b>PROJECT DOOMSDAY</b> %1<br><br>"
                    "Offline-first AI preservation and inference runtime.<br>"
                    "No telemetry. No network access in this application.<br><br>"
                    "Data directory: %2").arg(qs(app_version_string()), qs(cfg_.data_dir)));
    });
}

QWidget* MainWindow::buildDashboard() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(24, 24, 24, 24);
    auto* title = new QLabel("<h2>PROJECT DOOMSDAY</h2>");
    lay->addWidget(title);
    auto* sub = new QLabel("Local AI preservation and inference. Works without Internet access.");
    sub->setWordWrap(true);
    lay->addWidget(sub);
    lay->addSpacing(12);

    dash_models_ = new QLabel();
    dash_models_->setWordWrap(true);
    lay->addWidget(dash_models_);

    dash_info_ = new QLabel();
    dash_info_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    dash_info_->setWordWrap(true);
    lay->addWidget(dash_info_);
    lay->addSpacing(12);

    auto* row = new QHBoxLayout();
    auto* scan = button("Scan model directories");
    connect(scan, &QPushButton::clicked, this, [this]() { refreshModels(); refreshDashboard(); });
    row->addWidget(scan);
    auto* add = button("Add model directory...");
    connect(add, &QPushButton::clicked, this, &MainWindow::onAddModelDir);
    row->addWidget(add);
    auto* chat = button("Open Chat");
    connect(chat, &QPushButton::clicked, this, [this]() { nav_->setCurrentRow(2); });
    row->addWidget(chat);
    row->addStretch();
    lay->addLayout(row);

    lay->addSpacing(16);
    auto* guide = new QLabel(
        "<b>Quick start</b><br>"
        "1. Add the directory that holds your GGUF models on the Model Library page.<br>"
        "2. Press <i>Rescan</i>. Inspect and verify a model.<br>"
        "3. Open Chat, select the model and type a message.<br>"
        "4. Conversations save automatically. Export them from the Conversations page.<br>"
        "5. If the GUI fails, use the CLI: <code>doomsday run -m &lt;model&gt; -p \"hello\"</code>.");
    guide->setWordWrap(true);
    guide->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(guide);
    lay->addStretch();
    return w;
}

QWidget* MainWindow::buildModelLibrary() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->addWidget(new QLabel("<h2>Model Library</h2>"));
    model_dirs_label_ = new QLabel();
    model_dirs_label_->setWordWrap(true);
    model_dirs_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(model_dirs_label_);

    auto* row = new QHBoxLayout();
    auto* rescan = button("Rescan");
    connect(rescan, &QPushButton::clicked, this, &MainWindow::refreshModels);
    row->addWidget(rescan);
    auto* add = button("Add directory...");
    connect(add, &QPushButton::clicked, this, &MainWindow::onAddModelDir);
    row->addWidget(add);
    auto* inspect = button("Inspect");
    connect(inspect, &QPushButton::clicked, this, &MainWindow::onInspectModel);
    row->addWidget(inspect);
    auto* verify = button("Verify SHA-256");
    connect(verify, &QPushButton::clicked, this, &MainWindow::onVerifyModel);
    row->addWidget(verify);
    auto* profile = button("Model profile...");
    connect(profile, &QPushButton::clicked, this, &MainWindow::onEditProfile);
    row->addWidget(profile);
    auto* use = button("Open in Chat");
    connect(use, &QPushButton::clicked, this, [this]() {
        int r = model_table_->currentRow();
        if (r < 0) { QMessageBox::information(this, "Model Library", "Select a model first."); return; }
        chat_model_path_ = model_table_->item(r, 0)->data(Qt::UserRole).toString();
        int idx = chat_model_combo_->findData(chat_model_path_);
        if (idx >= 0) chat_model_combo_->setCurrentIndex(idx);
        nav_->setCurrentRow(2);
    });
    row->addWidget(use);
    row->addStretch();
    lay->addLayout(row);

    model_table_ = new QTableWidget(0, 7);
    model_table_->setHorizontalHeaderLabels({"Model file", "Architecture", "Quant", "Size", "Context", "Inputs", "Status"});
    model_table_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    model_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    model_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    model_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    model_table_->verticalHeader()->setVisible(false);
    model_table_->setAlternatingRowColors(true);
    lay->addWidget(model_table_, 1);
    auto* note = new QLabel("Model files are never modified. Model files stay where they are; only metadata is read.");
    note->setWordWrap(true);
    lay->addWidget(note);
    return w;
}

QWidget* MainWindow::buildChat() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);

    auto* top = new QHBoxLayout();
    top->addWidget(new QLabel("Model:"));
    chat_model_combo_ = new QComboBox();
    chat_model_combo_->setMinimumWidth(340);
    connect(chat_model_combo_, &QComboBox::currentIndexChanged, this, &MainWindow::onChatModelChanged);
    top->addWidget(chat_model_combo_);
    auto* reload = button("Rescan models");
    connect(reload, &QPushButton::clicked, this, &MainWindow::refreshModels);
    top->addWidget(reload);
    auto* newConv = button("New conversation");
    connect(newConv, &QPushButton::clicked, this, &MainWindow::onNewConversation);
    top->addWidget(newConv);
    top->addStretch();
    lay->addLayout(top);

    chat_conv_label_ = new QLabel("New conversation");
    chat_conv_label_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(chat_conv_label_);

    transcript_ = new QPlainTextEdit();
    transcript_->setReadOnly(true);
    transcript_->setPlaceholderText("Select a model, type a message below and press Send. Everything stays on this computer.");
    QFont mono("monospace");
    mono.setStyleHint(QFont::TypeWriter);
    transcript_->setFont(mono);
    lay->addWidget(transcript_, 1);

    chat_input_ = new QPlainTextEdit();
    chat_input_->setPlaceholderText("Type a message... (Ctrl+Enter to send)");
    chat_input_->setMaximumHeight(110);
    lay->addWidget(chat_input_);

    auto* bottom = new QHBoxLayout();
    send_btn_ = button("Send");
    connect(send_btn_, &QPushButton::clicked, this, &MainWindow::onSendClicked);
    bottom->addWidget(send_btn_);
    stop_btn_ = button("Stop");
    stop_btn_->setEnabled(false);
    connect(stop_btn_, &QPushButton::clicked, this, &MainWindow::onStopClicked);
    bottom->addWidget(stop_btn_);
    chat_status_ = new QLabel("Ready. Local inference only.");
    chat_status_->setWordWrap(true);
    bottom->addWidget(chat_status_, 1);
    lay->addLayout(bottom);
    return w;
}

QWidget* MainWindow::buildConversations() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->addWidget(new QLabel("<h2>Conversation Archive</h2>"));
    auto* row = new QHBoxLayout();
    auto* refresh = button("Refresh");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshConversations);
    row->addWidget(refresh);
    auto* open = button("Open in Chat");
    connect(open, &QPushButton::clicked, this, &MainWindow::onConvOpen);
    row->addWidget(open);
    auto* show = button("Show");
    connect(show, &QPushButton::clicked, this, &MainWindow::onConvShow);
    row->addWidget(show);
    auto* exp = button("Export...");
    connect(exp, &QPushButton::clicked, this, &MainWindow::onConvExport);
    row->addWidget(exp);
    auto* imp = button("Import...");
    connect(imp, &QPushButton::clicked, this, &MainWindow::onConvImport);
    row->addWidget(imp);
    auto* del = button("Delete");
    connect(del, &QPushButton::clicked, this, &MainWindow::onConvDelete);
    row->addWidget(del);
    row->addStretch();
    lay->addLayout(row);

    conv_table_ = new QTableWidget(0, 5);
    conv_table_->setHorizontalHeaderLabels({"Conversation ID", "Updated", "Model", "Messages", "Title"});
    conv_table_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
    conv_table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    conv_table_->setSelectionMode(QAbstractItemView::SingleSelection);
    conv_table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    conv_table_->verticalHeader()->setVisible(false);
    conv_table_->setAlternatingRowColors(true);
    lay->addWidget(conv_table_, 1);
    auto* note = new QLabel("Conversations are stored as JSON in the data directory. Exported Markdown and JSON are portable and human-readable.");
    note->setWordWrap(true);
    lay->addWidget(note);
    return w;
}

QWidget* MainWindow::buildConfig() {
    auto* w = new QWidget();
    auto* outer = new QVBoxLayout(w);
    outer->setContentsMargins(16, 16, 16, 16);
    outer->addWidget(new QLabel("<h2>Runtime Configuration</h2>"));

    auto* scroll = new QScrollArea();
    scroll->setWidgetResizable(true);
    auto* inner = new QWidget();
    auto* lay = new QVBoxLayout(inner);
    auto* form = new QFormLayout();
    const ModelProfile& p = cfg_.defaults;

    cfg_n_ctx_ = new QSpinBox(); cfg_n_ctx_->setRange(0, 1048576); cfg_n_ctx_->setSingleStep(512); cfg_n_ctx_->setValue(static_cast<int>(p.n_ctx));
    form->addRow("Context length (n_ctx, 0 = model default):", cfg_n_ctx_);
    cfg_threads_ = new QSpinBox(); cfg_threads_->setRange(0, 512); cfg_threads_->setValue(p.threads); cfg_threads_->setSpecialValueText("auto");
    form->addRow("CPU threads (0 = auto):", cfg_threads_);
    cfg_gpu_layers_ = new QSpinBox(); cfg_gpu_layers_->setRange(-1, 1000); cfg_gpu_layers_->setValue(p.gpu_layers); cfg_gpu_layers_->setSpecialValueText("-1 = all (needs GPU support)");
    form->addRow("GPU layers (0 = CPU only):", cfg_gpu_layers_);
    cfg_max_tokens_ = new QSpinBox(); cfg_max_tokens_->setRange(0, 1000000); cfg_max_tokens_->setValue(p.max_tokens);
    form->addRow("Max tokens to generate:", cfg_max_tokens_);
    cfg_temperature_ = new QDoubleSpinBox(); cfg_temperature_->setRange(0, 10); cfg_temperature_->setDecimals(2); cfg_temperature_->setSingleStep(0.05); cfg_temperature_->setValue(p.temperature);
    form->addRow("Temperature (0 = greedy):", cfg_temperature_);
    cfg_top_k_ = new QSpinBox(); cfg_top_k_->setRange(0, 10000); cfg_top_k_->setValue(p.top_k);
    form->addRow("Top-K:", cfg_top_k_);
    cfg_top_p_ = new QDoubleSpinBox(); cfg_top_p_->setRange(0, 1); cfg_top_p_->setDecimals(3); cfg_top_p_->setSingleStep(0.01); cfg_top_p_->setValue(p.top_p);
    form->addRow("Top-P:", cfg_top_p_);
    cfg_min_p_ = new QDoubleSpinBox(); cfg_min_p_->setRange(0, 1); cfg_min_p_->setDecimals(3); cfg_min_p_->setSingleStep(0.01); cfg_min_p_->setValue(p.min_p);
    form->addRow("Min-P:", cfg_min_p_);
    cfg_repeat_penalty_ = new QDoubleSpinBox(); cfg_repeat_penalty_->setRange(0.1, 10); cfg_repeat_penalty_->setDecimals(3); cfg_repeat_penalty_->setSingleStep(0.05); cfg_repeat_penalty_->setValue(p.repeat_penalty);
    form->addRow("Repeat penalty:", cfg_repeat_penalty_);
    cfg_repeat_last_n_ = new QSpinBox(); cfg_repeat_last_n_->setRange(0, 8192); cfg_repeat_last_n_->setValue(p.repeat_last_n);
    form->addRow("Repeat last N tokens:", cfg_repeat_last_n_);
    cfg_seed_ = new QLineEdit(QString::number(p.seed));
    form->addRow("Seed (4294967295 = random):", cfg_seed_);
    cfg_use_template_ = new QCheckBox("Apply model chat template");
    cfg_use_template_->setChecked(p.use_chat_template);
    form->addRow("", cfg_use_template_);
    cfg_context_strategy_ = new QComboBox();
    cfg_context_strategy_->addItems({"stop", "omit_older", "new_conversation"});
    QString csq = qs(cfg_.context_strategy.empty() ? std::string("stop") : cfg_.context_strategy);
    if (csq == "compact") csq = "omit_older";
    int csi = cfg_context_strategy_->findText(csq);
    if (csi >= 0) cfg_context_strategy_->setCurrentIndex(csi);
    form->addRow("Context strategy on exhaustion:", cfg_context_strategy_);
    cfg_system_prompt_ = new QPlainTextEdit(qs(p.system_prompt));
    cfg_system_prompt_->setMaximumHeight(90);
    form->addRow("System prompt:", cfg_system_prompt_);
    lay->addLayout(form);

    auto* safety = new QGroupBox("Operation");
    auto* sl = new QVBoxLayout(safety);
    cfg_network_isolation_ = new QCheckBox("Network isolation mode (block IP sockets with Linux seccomp; takes effect after restart)");
    cfg_network_isolation_->setChecked(cfg_.network_isolation);
    sl->addWidget(cfg_network_isolation_);
    cfg_ram_overcommit_ = new QCheckBox("Allow loading a model even when its estimated memory is larger than available RAM");
    cfg_ram_overcommit_->setChecked(cfg_.allow_ram_overcommit);
    sl->addWidget(cfg_ram_overcommit_);
    lay->addWidget(safety);

    auto* row = new QHBoxLayout();
    auto* save = button("Save configuration");
    connect(save, &QPushButton::clicked, this, &MainWindow::saveRuntimeConfig);
    row->addWidget(save);
    row->addWidget(new QLabel("Config file: " + qs(cfg_.file_path)));
    row->addStretch();
    lay->addLayout(row);
    auto* note = new QLabel("These are global defaults. Per-model overrides are stored with Model Library > Model profile.");
    note->setWordWrap(true);
    lay->addWidget(note);
    lay->addStretch();
    scroll->setWidget(inner);
    outer->addWidget(scroll, 1);
    return w;
}

QWidget* MainWindow::buildDiagnostics() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->addWidget(new QLabel("<h2>System Diagnostics</h2>"));
    auto* row = new QHBoxLayout();
    auto* refresh = button("Refresh");
    connect(refresh, &QPushButton::clicked, this, &MainWindow::refreshDiagnostics);
    row->addWidget(refresh);
    auto* copy = button("Copy to clipboard");
    diag_text_ = new QPlainTextEdit();
    connect(copy, &QPushButton::clicked, this, [this]() {
        if (QApplication::clipboard()) QApplication::clipboard()->setText(diag_text_->toPlainText());
    });
    row->addWidget(copy);
    row->addStretch();
    lay->addLayout(row);
    diag_text_->setReadOnly(true);
    QFont mono("monospace");
    mono.setStyleHint(QFont::TypeWriter);
    diag_text_->setFont(mono);
    lay->addWidget(diag_text_, 1);
    auto* note = new QLabel("Diagnostics only reads local system information. It never sends data anywhere.");
    note->setWordWrap(true);
    lay->addWidget(note);
    return w;
}

QWidget* MainWindow::buildStorage() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->addWidget(new QLabel("<h2>Storage Management</h2>"));
    storage_info_ = new QLabel();
    storage_info_->setWordWrap(true);
    storage_info_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(storage_info_);
    lay->addWidget(new QLabel("Configured model directories:"));
    storage_dirs_ = new QListWidget();
    lay->addWidget(storage_dirs_, 1);

    auto* row = new QHBoxLayout();
    auto* add = button("Add model directory...");
    connect(add, &QPushButton::clicked, this, &MainWindow::onAddModelDir);
    row->addWidget(add);
    auto* rem = button("Remove selected directory");
    connect(rem, &QPushButton::clicked, this, &MainWindow::onRemoveModelDir);
    row->addWidget(rem);
    auto* exp = button("Export all conversations...");
    connect(exp, &QPushButton::clicked, this, &MainWindow::onExportAllConversations);
    row->addWidget(exp);
    auto* open = button("Open data folder");
    connect(open, &QPushButton::clicked, this, [this]() {
        make_dirs(cfg_.data_dir);
        QDesktopServices::openUrl(QUrl::fromLocalFile(qs(cfg_.data_dir)));
    });
    row->addWidget(open);
    row->addStretch();
    lay->addLayout(row);
    auto* note = new QLabel("Removing a directory from this list never deletes files. Model files are read-only assets.");
    note->setWordWrap(true);
    lay->addWidget(note);
    return w;
}

QWidget* MainWindow::buildDocs() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->addWidget(new QLabel("<h2>Offline Documentation</h2>"));
    auto* split = new QSplitter();
    docs_list_ = new QListWidget();
    docs_list_->setMaximumWidth(260);
    connect(docs_list_, &QListWidget::currentRowChanged, this, &MainWindow::onDocSelected);
    split->addWidget(docs_list_);
    docs_view_ = new QTextBrowser();
    docs_view_->setOpenExternalLinks(false);
    docs_view_->setOpenLinks(false);
    split->addWidget(docs_view_);
    split->setStretchFactor(1, 1);
    lay->addWidget(split, 1);
    return w;
}

QWidget* MainWindow::buildRecovery() {
    auto* w = new QWidget();
    auto* lay = new QVBoxLayout(w);
    lay->setContentsMargins(16, 16, 16, 16);
    lay->addWidget(new QLabel("<h2>Recovery and Export Tools</h2>"));
    auto* text = new QLabel(
        "<b>Without Internet access:</b><br>"
        "1. Verify the preservation package: <code>doomsday verify-package /path/to/DOOMSDAY</code><br>"
        "2. Read <code>documentation/recovery.md</code> in the package (also in the Documentation page).<br>"
        "3. Start the CLI if the GUI cannot start: <code>DOOMSDAY/application/linux/doomsday models --model-dir /path/to/models</code><br>"
        "4. Run a model: <code>doomsday run -m /path/to/model.gguf -p \"hello\"</code><br><br>"
        "<b>Your data stays yours.</b> Conversations are JSON files; exports are Markdown or JSON.<br>"
        "Use the buttons below to export every conversation to a folder before moving data.");
    text->setWordWrap(true);
    text->setTextInteractionFlags(Qt::TextSelectableByMouse);
    lay->addWidget(text);
    lay->addSpacing(10);

    auto* row = new QHBoxLayout();
    auto* exp = button("Export all conversations to folder...");
    connect(exp, &QPushButton::clicked, this, &MainWindow::onExportAllConversations);
    row->addWidget(exp);
    auto* show_conv = button("Open conversation archive");
    connect(show_conv, &QPushButton::clicked, this, [this]() { nav_->setCurrentRow(3); });
    row->addWidget(show_conv);
    auto* docs = button("Read recovery guide");
    connect(docs, &QPushButton::clicked, this, [this]() {
        nav_->setCurrentRow(7);
        for (int i = 0; i < docs_list_->count(); ++i) {
            if (docs_list_->item(i)->text().contains("recovery", Qt::CaseInsensitive)) {
                docs_list_->setCurrentRow(i);
                break;
            }
        }
    });
    row->addWidget(docs);
    row->addStretch();
    lay->addLayout(row);

    auto* label = new QLabel(
        "For complete machine recovery from an external drive, follow documentation/recovery.md. "
        "The package includes the CLI binary, the GUI binary with bundled libraries where available, "
        "the pinned llama.cpp source archive, build scripts, and SHA256SUMS.");
    label->setWordWrap(true);
    lay->addWidget(label);
    lay->addStretch();
    return w;
}

// ---------------------------------------------------------------------------
// Chat
// ---------------------------------------------------------------------------
void MainWindow::setBusy(bool busy) {
    busy_ = busy;
    send_btn_->setEnabled(!busy);
    stop_btn_->setEnabled(busy);
    chat_input_->setEnabled(!busy);
}

void MainWindow::appendTranscript(const QString& who, const QString& text) {
    transcript_->moveCursor(QTextCursor::End);
    if (!transcript_->toPlainText().isEmpty()) transcript_->insertPlainText("\n\n");
    transcript_->insertPlainText(who + ":\n" + text);
    transcript_->moveCursor(QTextCursor::End);
}

void MainWindow::onChatModelChanged(int index) {
    chat_model_path_ = index >= 0 ? chat_model_combo_->itemData(index).toString() : QString();
}

void MainWindow::onNewConversation() {
    if (busy_) return;
    conv_ = Conversation();
    conv_active_ = false;
    transcript_->clear();
    chat_input_->clear();
    chat_conv_label_->setText("New conversation");
    chat_status_->setText("Ready. Local inference only.");
}

void MainWindow::onSendClicked() {
    if (busy_) return;
    QString text = chat_input_->toPlainText().trimmed();
    if (text.isEmpty()) return;
    if (chat_model_path_.isEmpty()) {
        QMessageBox::information(this, "Chat", "No model selected. Add a model directory and rescan on the Model Library page.");
        return;
    }
    const ModelEntry* entry = nullptr;
    for (const auto& m : models_) {
        if (qs(m.path) == chat_model_path_) { entry = &m; break; }
    }
    if (!entry) {
        QMessageBox::warning(this, "Chat", "The selected model is no longer available. Rescan models.");
        return;
    }
    if (!entry->gguf.valid) {
        QMessageBox::warning(this, "Chat", "The selected model is not a valid GGUF file:\n" + qs(entry->error));
        return;
    }
    ModelProfile profile = cfg_.profile_for(entry->path);
    uint32_t n_ctx = profile.n_ctx > 0 ? profile.n_ctx : static_cast<uint32_t>(entry->context_length() > 0 ? entry->context_length() : 4096);
    MemoryEstimate est = estimate_memory(entry->gguf, n_ctx, entry->size_bytes);
    MemoryInfo mem = system_memory();
    if (!cfg_.allow_ram_overcommit && mem.available_bytes > 0 && est.total_bytes > mem.available_bytes) {
        auto ret = QMessageBox::question(this, "Chat",
            QString("Estimated memory (%1) is larger than available RAM (%2) for n_ctx=%3.\n\n"
                    "Continue anyway? Loading may fail or exhaust memory.")
                .arg(qs(format_bytes(est.total_bytes)), qs(format_bytes(mem.available_bytes))).arg(n_ctx),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
        if (ret != QMessageBox::Yes) return;
    }

    if (!conv_active_ || conv_.id.empty()) {
        ConversationStore store(cfg_.conversations_dir());
        conv_ = Conversation();
        conv_.id = store.new_id();
        conv_.created_at = iso_utc_now();
        conv_active_ = true;
    }
    std::string now = iso_utc_now();
    conv_.messages.push_back(ChatMessage{"user", text.toStdString(), now});
    if (conv_.title.empty()) conv_.title = ConversationStore::title_from_text(text.toStdString());
    conv_.updated_at = now;
    conv_.model = entry->filename;

    std::vector<ChatMessage> msgs;
    std::vector<ChatMessage> history(conv_.messages.begin(),
        conv_.messages.empty() ? conv_.messages.end() : conv_.messages.end() - 1);

    appendTranscript("You", text);
    transcript_->insertPlainText("\n\nAssistant:\n");
    transcript_->moveCursor(QTextCursor::End);
    chat_input_->clear();
    chat_conv_label_->setText(QString("Conversation: %1 | %2 | ctx %3").arg(conv_.id.c_str(), qs(entry->filename)).arg(n_ctx));
    setBusy(true);
    chat_status_->setText("Loading model...");
    cfg_.last_model = entry->path;

    QString history_blob;
    for (const auto& m : history) {
        history_blob += qs(m.role) + QString::fromUtf8("\x1e") + qs(m.content) + QString::fromUtf8("\x1f");
    }
    std::string strategy = cfg_.context_strategy;
    if (strategy.empty()) strategy = "stop";
    pending_new_conversation_ = false;

    ChatRequest req;
    req.modelPath = qs(entry->path);
    req.dataDir = qs(cfg_.data_dir);
    req.nCtx = static_cast<int>(n_ctx);
    req.threads = profile.threads;
    req.gpuLayers = profile.gpu_layers;
    req.prompt = text;
    req.contextStrategy = qs(strategy);
    req.systemPrompt = qs(profile.system_prompt);
    req.userText = text;
    req.historyBlob = history_blob;
    req.useChatTemplate = profile.use_chat_template;
    req.maxTokens = profile.max_tokens;
    req.temperature = profile.temperature;
    req.topK = profile.top_k;
    req.topP = profile.top_p;
    req.minP = profile.min_p;
    req.repeatPenalty = profile.repeat_penalty;
    req.repeatLastN = profile.repeat_last_n;
    req.seed = profile.seed;
    QMetaObject::invokeMethod(worker_, "generate", Qt::QueuedConnection, Q_ARG(ChatRequest, req));
}

void MainWindow::onStopClicked() {
    if (!busy_) return;
    if (worker_) worker_->requestCancel();
    chat_status_->setText("Stopping...");
}

void MainWindow::onWorkerStatus(const QString& status) {
    if (busy_) chat_status_->setText(status);
}

void MainWindow::onChatPiece(const QString& text) {
    transcript_->moveCursor(QTextCursor::End);
    transcript_->insertPlainText(text);
    transcript_->moveCursor(QTextCursor::End);
}

void MainWindow::onChatFinished(bool ok, bool cancelled, const QString& text, const QString& error,
                                int promptTokens, int generatedTokens, double seconds, double tokensPerSecond,
                                bool /*usedTemplate*/) {
    setBusy(false);
    transcript_->moveCursor(QTextCursor::End);
    transcript_->insertPlainText("\n");
    transcript_->moveCursor(QTextCursor::End);

    if (ok || (cancelled && !text.isEmpty())) {
        std::string now = iso_utc_now();
        if (pending_new_conversation_) {
            // Start a new conversation so the previous one stays unchanged.
            ChatMessage user_msg;
            bool has_user = false;
            if (!conv_.messages.empty() && conv_.messages.back().role == "user") {
                user_msg = conv_.messages.back();
                has_user = true;
            }
            ConversationStore store(cfg_.conversations_dir());
            Conversation old_conv = conv_;
            Conversation new_conv;
            new_conv.id = store.new_id();
            new_conv.created_at = now;
            new_conv.updated_at = now;
            new_conv.title = old_conv.title.empty() ? ConversationStore::title_from_text(text.toStdString()) : old_conv.title;
            new_conv.model = old_conv.model;
            if (has_user) new_conv.messages.push_back(user_msg);
            new_conv.messages.push_back(ChatMessage{"assistant", text.toStdString(), now});
            std::string err;
            if (!store.save(new_conv, &err)) {
                chat_status_->setText("Reply received, but saving failed: " + qs(err));
                pending_new_conversation_ = false;
                return;
            }
            conv_ = new_conv;
            conv_active_ = true;
            pending_new_conversation_ = false;
            // Refresh transcript to show only the new conversation.
            transcript_->clear();
            transcript_->setPlainText(QString("Conversation: %1\nModel: %2\nTitle: %3\nCreated: %4\n")
                                          .arg(qs(conv_.id), qs(conv_.model), qs(conv_.title), qs(conv_.created_at)));
            for (const auto& m : conv_.messages) {
                QString who = m.role == "user" ? "You" : (m.role == "assistant" ? "Assistant" : "System");
                transcript_->moveCursor(QTextCursor::End);
                transcript_->insertPlainText(QString("\n%1:\n%2\n").arg(who, qs(m.content)));
            }
            transcript_->moveCursor(QTextCursor::End);
            chat_status_->setText(QString("%1 | prompt %2 tokens, generated %3 tokens in %4s (%5 tok/s) | saved new conversation")
                                      .arg(cancelled ? "Cancelled" : "Done")
                                      .arg(promptTokens).arg(generatedTokens)
                                      .arg(seconds, 0, 'f', 2).arg(tokensPerSecond, 0, 'f', 2));
            chat_conv_label_->setText(QString("Conversation: %1 | %2 messages").arg(conv_.id.c_str()).arg(conv_.messages.size()));
        } else {
            std::string now2 = iso_utc_now();
            conv_.messages.push_back(ChatMessage{"assistant", text.toStdString(), now2});
            conv_.updated_at = now2;
            ConversationStore store(cfg_.conversations_dir());
            std::string err;
            if (!store.save(conv_, &err)) {
                chat_status_->setText("Reply received, but saving failed: " + qs(err));
                return;
            }
            chat_status_->setText(QString("%1 | prompt %2 tokens, generated %3 tokens in %4s (%5 tok/s) | saved")
                                      .arg(cancelled ? "Cancelled" : "Done")
                                      .arg(promptTokens).arg(generatedTokens)
                                      .arg(seconds, 0, 'f', 2).arg(tokensPerSecond, 0, 'f', 2));
            chat_conv_label_->setText(QString("Conversation: %1 | %2 messages").arg(conv_.id.c_str()).arg(conv_.messages.size()));
        }
    } else {
        // Failed: remove the unanswered user turn so the conversation stays consistent.
        if (!conv_.messages.empty() && conv_.messages.back().role == "user") conv_.messages.pop_back();
        pending_new_conversation_ = false;
        if (cancelled) {
            if (!conv_.messages.empty() && conv_.messages.back().role == "user") conv_.messages.pop_back();
            transcript_->insertPlainText("[cancelled]\n");
            chat_status_->setText("Cancelled.");
        } else {
            transcript_->insertPlainText("[" + (error.isEmpty() ? QString("generation failed") : "error: " + error) + "]\n");
            chat_status_->setText(error.isEmpty() ? "Generation failed." : QString("Error: %1").arg(error));
        }
    }
}

void MainWindow::loadConversationIntoChat(const QString& id) {
    ConversationStore store(cfg_.conversations_dir());
    Conversation c;
    std::string err;
    if (!store.load(id.toStdString(), c, &err)) {
        QMessageBox::warning(this, "Conversations", "Could not load conversation: " + qs(err));
        return;
    }
    if (busy_) return;
    conv_ = c;
    conv_active_ = true;
    transcript_->clear();
    transcript_->setPlainText(QString("Conversation: %1\nModel: %2\nTitle: %3\nCreated: %4\n")
                                  .arg(qs(c.id), qs(c.model), qs(c.title), qs(c.created_at)));
    for (const auto& m : c.messages) {
        QString who = m.role == "user" ? "You" : (m.role == "assistant" ? "Assistant" : "System");
        transcript_->moveCursor(QTextCursor::End);
        transcript_->insertPlainText(QString("\n%1:\n%2\n").arg(who, qs(m.content)));
    }
    transcript_->moveCursor(QTextCursor::End);
    chat_conv_label_->setText(QString("Conversation: %1 | %2 messages").arg(qs(c.id)).arg(c.messages.size()));
    // Select the conversation's model if it is available.
    for (const auto& m : models_) {
        if (qs(m.filename) == qs(c.model)) {
            int idx = chat_model_combo_->findData(qs(m.path));
            if (idx >= 0) chat_model_combo_->setCurrentIndex(idx);
            break;
        }
    }
    chat_status_->setText("Conversation loaded.");
    nav_->setCurrentRow(2);
}

// ---------------------------------------------------------------------------
// Model library
// ---------------------------------------------------------------------------
void MainWindow::refreshModels() {
    ModelRegistry reg(cfg_.effective_model_dirs(extra_dirs_));
    models_ = reg.scan();

    if (model_dirs_label_) {
        QString s = "Model directories: ";
        for (size_t i = 0; i < reg.dirs().size(); ++i) {
            if (i) s += " | ";
            s += qs(reg.dirs()[i]);
            if (!is_directory(reg.dirs()[i])) s += " (missing)";
        }
        model_dirs_label_->setText(s);
    }

    if (model_table_) {
        int keep_row = model_table_->currentRow();
        model_table_->setRowCount(static_cast<int>(models_.size()));
        for (int r = 0; r < static_cast<int>(models_.size()); ++r) {
            const auto& e = models_[static_cast<size_t>(r)];
            QString status = !e.exists ? "missing" : (!e.gguf.valid ? "invalid GGUF" : (e.supported() ? "ready" : "architecture not supported"));
            auto* name_item = new QTableWidgetItem(qs(e.filename));
            name_item->setData(Qt::UserRole, qs(e.path));
            name_item->setToolTip(qs(e.path));
            model_table_->setItem(r, 0, name_item);
            model_table_->setItem(r, 1, new QTableWidgetItem(qs(e.arch().empty() ? "-" : e.arch())));
            model_table_->setItem(r, 2, new QTableWidgetItem(qs(e.quant().empty() ? "-" : e.quant())));
            model_table_->setItem(r, 3, new QTableWidgetItem(qs(format_bytes(e.size_bytes))));
            model_table_->setItem(r, 4, new QTableWidgetItem(QString::number(e.context_length())));
            ModelCapabilities caps = model_capabilities(e);
            QString inputs = caps.input_modalities.empty() ? "-" : qs(join(caps.input_modalities, ", "));
            auto* inputs_item = new QTableWidgetItem(inputs);
            inputs_item->setToolTip("Metadata-derived input modalities; not inferred from the file name.");
            model_table_->setItem(r, 5, inputs_item);
            model_table_->setItem(r, 6, new QTableWidgetItem(status));
        }
        if (keep_row >= 0 && keep_row < model_table_->rowCount()) model_table_->selectRow(keep_row);
    }

    if (chat_model_combo_) {
        QString keep = chat_model_path_;
        if (keep.isEmpty()) keep = qs(cfg_.last_model);
        chat_model_combo_->blockSignals(true);
        chat_model_combo_->clear();
        for (const auto& e : models_) {
            if (!e.exists || !e.gguf.valid) continue;
            QString label = qs(e.filename) + "  [" + qs(e.arch() + " " + e.quant()) + "]";
            if (!e.supported()) label += "  (architecture may not be supported)";
            chat_model_combo_->addItem(label, qs(e.path));
        }
        if (chat_model_path_.isEmpty() && chat_model_combo_->count() > 0) chat_model_path_ = chat_model_combo_->itemData(0).toString();
        int idx = chat_model_combo_->findData(keep);
        if (idx < 0) idx = chat_model_combo_->findData(chat_model_path_);
        if (idx >= 0) { chat_model_combo_->setCurrentIndex(idx); chat_model_path_ = chat_model_combo_->itemData(idx).toString(); }
        else if (chat_model_combo_->count() > 0) { chat_model_combo_->setCurrentIndex(0); chat_model_path_ = chat_model_combo_->itemData(0).toString(); }
        else chat_model_path_.clear();
        chat_model_combo_->blockSignals(false);
    }
    if (storage_dirs_) refreshStorage();
    refreshDashboard();
}

QString MainWindow::inspectText(const ModelEntry& e, uint32_t nCtx) const {
    QString s;
    s += QString("Path: %1\nName: %2\nArchitecture: %3%4\nQuantization: %5\n")
             .arg(qs(e.path), qs(e.name()), qs(e.arch()),
                  e.supported() ? " (supported by bundled llama.cpp)" : " (NOT in bundled llama.cpp architecture list)",
                  qs(e.quant()));
    s += QString("GGUF version: %1, tensors: %2, metadata entries: %3\n")
             .arg(e.gguf.version).arg(e.gguf.tensor_count).arg(e.gguf.kv_count);
    s += QString("File size: %1 (%2 bytes)\nParameters (tensor elements): %3\nMetadata context length: %4\n")
             .arg(qs(format_bytes(e.size_bytes))).arg(e.size_bytes)
             .arg(e.gguf.parameter_count()).arg(e.context_length());
    s += QString("Layers: %1, embedding: %2, heads: %3, KV heads: %4, key/value length: %5/%6\n\n")
             .arg(e.gguf.block_count()).arg(e.gguf.embedding_length()).arg(e.gguf.head_count())
             .arg(e.gguf.head_count_kv()).arg(e.gguf.key_length()).arg(e.gguf.value_length());
    ModelCapabilities caps = model_capabilities(e);
    s += "Capabilities (metadata-derived; not inferred from file name):\n";
    s += QString("  Architecture: %1\n").arg(qs(caps.architecture.empty() ? std::string("unknown") : caps.architecture));
    s += QString("  Name: %1\n").arg(qs(caps.name.empty() ? std::string("unknown") : caps.name));
    s += QString("  Total parameters: %1\n").arg(caps.total_parameters);
    s += QString("  Active parameters: %1\n").arg(caps.active_parameters > 0 ? QString::number(caps.active_parameters) : QString("unknown"));
    s += QString("  Context length: %1\n").arg(caps.context_length);
    s += QString("  Quantization: %1\n").arg(qs(caps.quantization.empty() ? std::string("unknown") : caps.quantization));
    s += QString("  Input modalities: %1\n").arg(qs(caps.input_modalities.empty() ? std::string("unknown") : join(caps.input_modalities, ", ")));
    s += QString("  Output modalities: %1\n").arg(qs(caps.output_modalities.empty() ? std::string("unknown") : join(caps.output_modalities, ", ")));
    s += QString("  Required backend: %1\n").arg(qs(caps.required_backend));
    s += QString("  Hardware acceleration: %1\n").arg(qs(caps.hardware_acceleration));
    s += QString("  Notes: %1\n").arg(qs(caps.notes.empty() ? std::string("none") : join(caps.notes, "; ")));
    s += "\n";
    ModelCapabilityRecord stored;
    std::string store_err;
    if (load_model_capability_record(cfg_.data_dir, e.path, &stored, &store_err)) {
        s += "Persisted capability record:\n";
        s += QString("  Stored at: %1\n").arg(qs(stored.stored_at.empty() ? std::string("unknown") : stored.stored_at));
        s += "  Measured resource usage:\n";
        s += QString("    load time: %1 ms\n").arg(stored.usage.load_time_ms);
        s += QString("    peak RSS: %1\n").arg(stored.usage.peak_rss_bytes == 0 ? QString("not measured") : qs(format_bytes(stored.usage.peak_rss_bytes)));
        s += QString("    available before: %1\n").arg(stored.usage.available_bytes_before == 0 ? QString("not measured") : qs(format_bytes(stored.usage.available_bytes_before)));
        s += QString("    available after: %1\n").arg(stored.usage.available_bytes_after == 0 ? QString("not measured") : qs(format_bytes(stored.usage.available_bytes_after)));
        s += QString("    measured at: %1\n").arg(qs(stored.usage.measured_at.empty() ? std::string("unknown") : stored.usage.measured_at));
        s += "\n";
    } else if (!store_err.empty()) {
        s += "Persisted capability record: none (" + qs(store_err) + ")\n\n";
    }
    bool fits = false;
    s += memory_estimate_text(e, nCtx, fits);
    s += "\nMetadata:\n";
    for (const auto& kv : e.gguf.kv) {
        QString val = qs(kv.second.to_string());
        if (kv.second.type == 8 && val.size() > 400) val = val.left(400) + "...";
        s += "  " + qs(kv.first) + " = " + val.replace("\n", "\n      ") + "\n";
    }
    return s;
}

void MainWindow::onInspectModel() {
    int r = model_table_->currentRow();
    if (r < 0 || r >= static_cast<int>(models_.size())) {
        QMessageBox::information(this, "Model Library", "Select a model first.");
        return;
    }
    const ModelEntry& e = models_[static_cast<size_t>(r)];
    if (!e.gguf.valid) {
        QMessageBox::warning(this, "Inspect", "Cannot read GGUF metadata:\n" + qs(e.error));
        return;
    }
    ModelProfile p = cfg_.profile_for(e.path);
    uint32_t nCtx = p.n_ctx > 0 ? p.n_ctx : static_cast<uint32_t>(e.context_length() > 0 ? e.context_length() : 4096);
    QDialog dlg(this);
    dlg.setWindowTitle("Model inspection - " + qs(e.filename));
    dlg.resize(920, 680);
    auto* lay = new QVBoxLayout(&dlg);
    auto* text = new QPlainTextEdit(inspectText(e, nCtx));
    text->setReadOnly(true);
    QFont mono("monospace");
    mono.setStyleHint(QFont::TypeWriter);
    text->setFont(mono);
    lay->addWidget(text);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    dlg.exec();
}

void MainWindow::onVerifyModel() {
    int r = model_table_->currentRow();
    if (r < 0 || r >= static_cast<int>(models_.size())) {
        QMessageBox::information(this, "Model Library", "Select a model first.");
        return;
    }
    const ModelEntry e = models_[static_cast<size_t>(r)];
    const std::string path = e.path;
    statusBar()->showMessage("Computing SHA-256 for " + qs(e.filename) + "...");
    auto* watcher = new QFutureWatcher<QString>(this);
    connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, path]() {
        QString result = watcher->result();
        watcher->deleteLater();
        statusBar()->showMessage("SHA-256 ready", 4000);
        QMessageBox::information(this, "SHA-256 verification",
            "File:\n" + qs(path) + "\n\nSHA-256:\n" + result +
            "\n\nCompare this value with a copy made when the model was obtained.");
    });
    watcher->setFuture(QtConcurrent::run([path]() -> QString {
        std::string hex, err;
        if (!Sha256::file_hex(path, hex, &err)) return "ERROR: " + qs(err);
        return qs(hex);
    }));
}

void MainWindow::onEditProfile() {
    int r = model_table_->currentRow();
    if (r < 0 || r >= static_cast<int>(models_.size())) {
        QMessageBox::information(this, "Model Library", "Select a model first.");
        return;
    }
    const ModelEntry e = models_[static_cast<size_t>(r)];
    ModelProfile p = cfg_.profile_for(e.path);
    QDialog dlg(this);
    dlg.setWindowTitle("Model profile - " + qs(e.filename));
    dlg.resize(620, 560);
    auto* lay = new QVBoxLayout(&dlg);
    auto* info = new QLabel("Overrides the global defaults for this model. Stored in " + qs(cfg_.profiles_dir()));
    info->setWordWrap(true);
    lay->addWidget(info);
    auto* form = new QFormLayout();
    auto* nctx = new QSpinBox(); nctx->setRange(0, 1048576); nctx->setSingleStep(512); nctx->setValue(static_cast<int>(p.n_ctx));
    form->addRow("Context length (0 = model default):", nctx);
    auto* threads = new QSpinBox(); threads->setRange(0, 512); threads->setValue(p.threads); threads->setSpecialValueText("auto");
    form->addRow("Threads (0 = auto):", threads);
    auto* gpu = new QSpinBox(); gpu->setRange(-1, 1000); gpu->setValue(p.gpu_layers); gpu->setSpecialValueText("-1 = all (GPU support needed)");
    form->addRow("GPU layers:", gpu);
    auto* maxtok = new QSpinBox(); maxtok->setRange(0, 1000000); maxtok->setValue(p.max_tokens);
    form->addRow("Max tokens:", maxtok);
    auto* temp = new QDoubleSpinBox(); temp->setRange(0, 10); temp->setDecimals(2); temp->setSingleStep(0.05); temp->setValue(p.temperature);
    form->addRow("Temperature:", temp);
    auto* topk = new QSpinBox(); topk->setRange(0, 10000); topk->setValue(p.top_k);
    form->addRow("Top-K:", topk);
    auto* topp = new QDoubleSpinBox(); topp->setRange(0, 1); topp->setDecimals(3); topp->setSingleStep(0.01); topp->setValue(p.top_p);
    form->addRow("Top-P:", topp);
    auto* minp = new QDoubleSpinBox(); minp->setRange(0, 1); minp->setDecimals(3); minp->setSingleStep(0.01); minp->setValue(p.min_p);
    form->addRow("Min-P:", minp);
    auto* rep = new QDoubleSpinBox(); rep->setRange(0.1, 10); rep->setDecimals(3); rep->setSingleStep(0.05); rep->setValue(p.repeat_penalty);
    form->addRow("Repeat penalty:", rep);
    auto* repn = new QSpinBox(); repn->setRange(0, 8192); repn->setValue(p.repeat_last_n);
    form->addRow("Repeat last N:", repn);
    auto* seed = new QLineEdit(QString::number(p.seed));
    form->addRow("Seed (4294967295 = random):", seed);
    auto* tmpl = new QCheckBox("Apply model chat template"); tmpl->setChecked(p.use_chat_template);
    form->addRow("", tmpl);
    auto* sys = new QPlainTextEdit(qs(p.system_prompt)); sys->setMaximumHeight(90);
    form->addRow("System prompt:", sys);
    lay->addLayout(form);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, [&]() {
        uint64_t seed_val = p.seed;
        if (!parse_u64(seed->text().trimmed().toStdString(), seed_val)) {
            QMessageBox::warning(&dlg, "Model profile", "Seed must be an unsigned integer.");
            return;
        }
        ModelProfile np;
        np.n_ctx = static_cast<uint32_t>(nctx->value());
        np.threads = threads->value();
        np.gpu_layers = gpu->value();
        np.max_tokens = maxtok->value();
        np.temperature = temp->value();
        np.top_k = topk->value();
        np.top_p = topp->value();
        np.min_p = minp->value();
        np.repeat_penalty = rep->value();
        np.repeat_last_n = repn->value();
        np.seed = static_cast<uint32_t>(seed_val);
        np.use_chat_template = tmpl->isChecked();
        np.system_prompt = sys->toPlainText().toStdString();
        std::string err;
        if (!cfg_.save_profile(e.path, np, &err)) {
            QMessageBox::warning(&dlg, "Model profile", "Could not save profile: " + qs(err));
            return;
        }
        dlg.accept();
        QMessageBox::information(this, "Model profile", "Profile saved for " + qs(e.filename) + ".");
    });
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    dlg.exec();
}

void MainWindow::onAddModelDir() {
    QString dir = QFileDialog::getExistingDirectory(this, "Select a directory that contains GGUF models", QString(), QFileDialog::ShowDirsOnly);
    if (dir.isEmpty()) return;
    std::string abs = absolute_path(dir.toStdString());
    bool found = false;
    for (const auto& d : cfg_.model_dirs) if (absolute_path(expand_user(d)) == abs) found = true;
    if (!found) cfg_.model_dirs.push_back(abs);
    std::string err;
    if (!cfg_.save(&err)) {
        QMessageBox::warning(this, "Add model directory", "Could not save configuration: " + qs(err));
        return;
    }
    refreshModels();
    statusBar()->showMessage("Added model directory: " + qs(abs), 5000);
}

// ---------------------------------------------------------------------------
// Conversations
// ---------------------------------------------------------------------------
void MainWindow::refreshConversations() {
    ConversationStore store(cfg_.conversations_dir());
    auto list = store.list();
    conv_table_->setRowCount(static_cast<int>(list.size()));
    for (int r = 0; r < static_cast<int>(list.size()); ++r) {
        const auto& c = list[static_cast<size_t>(r)];
        conv_table_->setItem(r, 0, new QTableWidgetItem(qs(c.id)));
        conv_table_->setItem(r, 1, new QTableWidgetItem(qs(c.updated_at)));
        conv_table_->setItem(r, 2, new QTableWidgetItem(qs(c.model)));
        conv_table_->setItem(r, 3, new QTableWidgetItem(QString::number(c.messages.size())));
        conv_table_->setItem(r, 4, new QTableWidgetItem(qs(c.title)));
        conv_table_->setRowHeight(r, 26);
    }
}

QString MainWindow::selectedConvId() const {
    int r = conv_table_->currentRow();
    if (r < 0 || !conv_table_->item(r, 0)) return QString();
    return conv_table_->item(r, 0)->text();
}

void MainWindow::onConvOpen() {
    QString id = selectedConvId();
    if (id.isEmpty()) { QMessageBox::information(this, "Conversations", "Select a conversation first."); return; }
    loadConversationIntoChat(id);
}

void MainWindow::onConvShow() {
    QString id = selectedConvId();
    if (id.isEmpty()) { QMessageBox::information(this, "Conversations", "Select a conversation first."); return; }
    ConversationStore store(cfg_.conversations_dir());
    Conversation c;
    std::string err;
    if (!store.load(id.toStdString(), c, &err)) {
        QMessageBox::warning(this, "Conversations", "Could not load conversation: " + qs(err));
        return;
    }
    QDialog dlg(this);
    dlg.setWindowTitle("Conversation - " + id);
    dlg.resize(860, 640);
    auto* lay = new QVBoxLayout(&dlg);
    auto* text = new QPlainTextEdit(qs(c.markdown()));
    text->setReadOnly(true);
    lay->addWidget(text);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    lay->addWidget(buttons);
    dlg.exec();
}

void MainWindow::onConvExport() {
    QString id = selectedConvId();
    if (id.isEmpty()) { QMessageBox::information(this, "Conversations", "Select a conversation first."); return; }
    QString path = QFileDialog::getSaveFileName(this, "Export conversation",
                                                qs(cfg_.data_dir) + "/" + id + ".md",
                                                "Markdown (*.md);;JSON (*.json)");
    if (path.isEmpty()) return;
    std::string format = path.endsWith(".json", Qt::CaseInsensitive) ? "json" : "md";
    if (!path.endsWith(".json", Qt::CaseInsensitive) && !path.endsWith(".md", Qt::CaseInsensitive)) path += ".md";
    ConversationStore store(cfg_.conversations_dir());
    std::string err;
    if (!store.export_to(id.toStdString(), format, path.toStdString(), &err)) {
        QMessageBox::warning(this, "Export", "Export failed: " + qs(err));
        return;
    }
    statusBar()->showMessage("Exported to " + path, 6000);
}

void MainWindow::onConvImport() {
    QString path = QFileDialog::getOpenFileName(this, "Import conversation JSON", qs(cfg_.data_dir), "JSON (*.json)");
    if (path.isEmpty()) return;
    ConversationStore store(cfg_.conversations_dir());
    Conversation c;
    std::string err;
    if (!store.import_file(path.toStdString(), c, &err)) {
        QMessageBox::warning(this, "Import", "Import failed: " + qs(err));
        return;
    }
    refreshConversations();
    QMessageBox::information(this, "Import", "Imported conversation as " + qs(c.id) + ".");
}

void MainWindow::onConvDelete() {
    QString id = selectedConvId();
    if (id.isEmpty()) { QMessageBox::information(this, "Conversations", "Select a conversation first."); return; }
    auto ret = QMessageBox::question(this, "Delete conversation",
                                     QString("Delete conversation %1 permanently?").arg(id),
                                     QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    if (ret != QMessageBox::Yes) return;
    ConversationStore store(cfg_.conversations_dir());
    std::string err;
    if (!store.remove(id.toStdString(), &err)) QMessageBox::warning(this, "Delete", "Delete failed: " + qs(err));
    if (conv_.id == id.toStdString()) {
        conv_ = Conversation();
        conv_active_ = false;
        transcript_->clear();
        chat_conv_label_->setText("New conversation");
    }
    refreshConversations();
}

void MainWindow::onExportAllConversations() {
    QString dir = QFileDialog::getExistingDirectory(this, "Select a folder for conversation exports");
    if (dir.isEmpty()) return;
    ConversationStore store(cfg_.conversations_dir());
    auto list = store.list();
    int count = 0;
    std::string err;
    for (const auto& c : list) {
        std::string base = path_join(dir.toStdString(), c.id);
        if (store.export_to(c.id, "json", base + ".json", &err)) ++count;
        store.export_to(c.id, "md", base + ".md", &err);
    }
    QMessageBox::information(this, "Export all conversations",
                             QString("Exported %1 conversations (JSON and Markdown) to:\n%2").arg(count).arg(dir));
}

// ---------------------------------------------------------------------------
// Configuration
// ---------------------------------------------------------------------------
void MainWindow::saveRuntimeConfig() {
    uint64_t seed_val = 0;
    if (!parse_u64(cfg_seed_->text().trimmed().toStdString(), seed_val)) {
        QMessageBox::warning(this, "Configuration", "Seed must be an unsigned integer (0 to 4294967295).");
        return;
    }
    cfg_.defaults.n_ctx = static_cast<uint32_t>(cfg_n_ctx_->value());
    cfg_.defaults.threads = cfg_threads_->value();
    cfg_.defaults.gpu_layers = cfg_gpu_layers_->value();
    cfg_.defaults.max_tokens = cfg_max_tokens_->value();
    cfg_.defaults.temperature = cfg_temperature_->value();
    cfg_.defaults.top_k = cfg_top_k_->value();
    cfg_.defaults.top_p = cfg_top_p_->value();
    cfg_.defaults.min_p = cfg_min_p_->value();
    cfg_.defaults.repeat_penalty = cfg_repeat_penalty_->value();
    cfg_.defaults.repeat_last_n = cfg_repeat_last_n_->value();
    cfg_.defaults.seed = static_cast<uint32_t>(seed_val);
    cfg_.defaults.use_chat_template = cfg_use_template_->isChecked();
    cfg_.defaults.system_prompt = cfg_system_prompt_->toPlainText().toStdString();
    std::string cs = cfg_context_strategy_->currentText().toStdString();
    if (cs != "stop" && cs != "omit_older" && cs != "new_conversation") cs = "stop";
    cfg_.context_strategy = cs;
    cfg_.network_isolation = cfg_network_isolation_->isChecked();
    cfg_.allow_ram_overcommit = cfg_ram_overcommit_->isChecked();
    std::string err;
    if (!cfg_.save(&err)) {
        QMessageBox::warning(this, "Configuration", "Could not save: " + qs(err));
        return;
    }
    refreshDiagnostics();
    statusBar()->showMessage("Configuration saved to " + qs(cfg_.file_path), 6000);
}

// ---------------------------------------------------------------------------
// Diagnostics / storage / docs
// ---------------------------------------------------------------------------
void MainWindow::refreshDiagnostics() {
    if (diag_text_) diag_text_->setPlainText(qs(diagnostics_text(cfg_)));
}

void MainWindow::refreshDashboard() {
    if (!dash_models_) return;
    int ready = 0;
    for (const auto& e : models_) if (e.exists && e.gguf.valid && e.supported()) ++ready;
    dash_models_->setText(QString("<b>%1 model(s) discovered</b>, %2 ready to use. Data directory: <code>%3</code>")
                              .arg(models_.size()).arg(ready).arg(qs(cfg_.data_dir)));
    MemoryInfo mem = system_memory();
    ConversationStore store(cfg_.conversations_dir());
    dash_info_->setText(
        QString("Application: %1\n"
                "Memory: %2 available of %3\n"
                "Network isolation: %4\n"
                "Network access: this application contains no network code; network isolation blocks IP sockets\n"
                "Conversations stored: %5\n"
                "Model directories: %6")
            .arg(qs(app_version_string()), qs(format_bytes(mem.available_bytes)), qs(format_bytes(mem.total_bytes)),
                 seccomp_filter_active() ? "active (seccomp)" : (cfg_.network_isolation ? "configured (restart to apply)" : "off (use --isolate-network or the Runtime Configuration page)"))
            .arg(store.list().size()).arg(cfg_.model_dirs.size()));
}

void MainWindow::refreshStorage() {
    if (!storage_dirs_) return;
    ConversationStore store(cfg_.conversations_dir());
    storage_dirs_->clear();
    for (const auto& d : cfg_.model_dirs) {
        std::string abs = absolute_path(expand_user(d));
        auto* item = new QListWidgetItem(qs(abs) + (is_directory(abs) ? "" : "  [missing]"));
        item->setData(Qt::UserRole, qs(d));
        storage_dirs_->addItem(item);
    }
    int conv_count = static_cast<int>(store.list().size());
    storage_info_->setText(
        QString("Data directory: %1\n"
                "  data size: %2\n"
                "  conversations: %3 (%4)\n"
                "  config file: %5\n"
                "  knowledge library: %6\n"
                "Model files are never copied or modified.")
            .arg(qs(cfg_.data_dir))
            .arg(qs(format_bytes(dir_size(cfg_.data_dir))))
            .arg(conv_count)
            .arg(qs(cfg_.conversations_dir()))
            .arg(qs(cfg_.file_path))
            .arg(qs(cfg_.knowledge_dir())));
}

void MainWindow::refreshDocs() {
    if (!docs_list_) return;
    docs_list_->clear();
    docs_.clear();
    std::string dir = find_docs_dir();
    if (dir.empty()) {
        docs_view_->setPlainText("No documentation directory found. Set DOOMSDAY_DOCS_DIR or place docs/ next to the application.");
        return;
    }
    std::error_code ec;
    std::vector<std::string> names;
    for (const auto& ent : std::filesystem::directory_iterator(dir, ec)) {
        if (ent.is_regular_file() && ent.path().extension() == ".md") names.push_back(ent.path().string());
    }
    std::sort(names.begin(), names.end());
    for (const auto& p : names) {
        docs_.push_back(p);
        docs_list_->addItem(qs(path_basename(p)));
    }
    if (!docs_.empty()) {
        docs_list_->setCurrentRow(0);
        onDocSelected(0);
    }
}

void MainWindow::onDocSelected(int row) {
    if (row < 0 || row >= static_cast<int>(docs_.size())) return;
    std::string text, err;
    if (!read_file(docs_[static_cast<size_t>(row)], text, &err)) {
        docs_view_->setPlainText("Could not read document: " + qs(err));
        return;
    }
    docs_view_->setMarkdown(qs(text));
}

void MainWindow::onRemoveModelDir() {
    auto* item = storage_dirs_->currentItem();
    if (!item) return;
    std::string raw = item->data(Qt::UserRole).toString().toStdString();
    std::string abs = absolute_path(expand_user(raw));
    std::vector<std::string> kept;
    for (const auto& d : cfg_.model_dirs) {
        if (absolute_path(expand_user(d)) != abs) kept.push_back(d);
    }
    cfg_.model_dirs = kept;
    std::string err;
    if (!cfg_.save(&err)) QMessageBox::warning(this, "Storage", "Could not save configuration: " + qs(err));
    refreshModels();
    refreshStorage();
}

