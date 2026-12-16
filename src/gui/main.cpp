#include "mainwindow.h"
#include "../core/config.hpp"
#include "../core/diagnostics.hpp"
#include "../core/network_guard.hpp"
#include "../core/util.hpp"

#include <QApplication>
#include <QMessageBox>
#include <QTimer>
#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    std::string data_dir;
    std::vector<std::string> extra_dirs;
    bool isolate = false;
    bool smoke_test = false;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--version") {
            std::printf("PROJECT DOOMSDAY GUI %s\n", dd::app_version_string().c_str());
            return 0;
        }
        if (a == "--help" || a == "-h") {
            std::printf("Usage: doomsday-gui [--data-dir <dir>] [--model-dir <dir>] [--isolate-network] [--smoke-test]\n");
            return 0;
        }
        if (a == "--smoke-test") { smoke_test = true; continue; }
        if (a == "--isolate-network") { isolate = true; continue; }
        if (a == "--data-dir" && i + 1 < argc) { data_dir = argv[++i]; continue; }
        if (a == "--model-dir" && i + 1 < argc) { extra_dirs.push_back(argv[++i]); continue; }
    }

    dd::Config cfg;
    if (!data_dir.empty()) {
        cfg.data_dir = dd::absolute_path(dd::expand_user(data_dir));
        cfg.file_path = dd::path_join(cfg.data_dir, "config.json");
    }
    std::string cfg_err;
    if (!cfg.load(&cfg_err)) {
        std::fprintf(stderr, "warning: %s (using defaults)\n", cfg_err.c_str());
    }
    if (isolate || cfg.network_isolation) {
        std::string err;
        if (!dd::install_network_block(&err)) {
            std::fprintf(stderr, "error: network isolation could not be enabled: %s\n", err.c_str());
            return 2;
        }
    }

    QApplication app(argc, argv);
    app.setApplicationName("PROJECT DOOMSDAY");
    app.setOrganizationName("Project Doomsday");
    app.setApplicationVersion(dd::kAppVersion);

    MainWindow win(cfg, extra_dirs);
    win.show();
    if (smoke_test) {
        QTimer::singleShot(400, &app, &QCoreApplication::quit);
    }
    return app.exec();
}
