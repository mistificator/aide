// src/main.cpp
#include <QApplication>
#include "core/ConfigManager.h"
#include "core/SystemProxyManager.h"
#include "syntax/ColorScheme.h"
#include "ui/AppIcon.h"
#include "ui/MainWindow.h"

#ifndef AIDE_VERSION_STRING
#define AIDE_VERSION_STRING "0.0.0.0"
#endif

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName("AIDE");
    QApplication::setOrganizationName("AIDE");
    QApplication::setApplicationVersion(QStringLiteral(AIDE_VERSION_STRING));
    app.setWindowIcon(AppIcon::appIcon());

    auto& cfg = ConfigManager::instance();
    cfg.initializeStorage();
    cfg.loadConfig();

    // Глобальная поддержка системных прокси (HTTP / HTTPS / SOCKS4 / SOCKS4a / SOCKS5 / SOCKS5h)
    SystemProxyManager::install();

    ColorScheme::installWindowThemeFilter(&app);
    ColorScheme::applyApplicationTheme(cfg.activeTheme());
    QObject::connect(&cfg, &ConfigManager::themeChanged, &app, [](const QString& themeName) {
        ColorScheme::applyApplicationTheme(themeName);
    });
    QObject::connect(&cfg, &ConfigManager::colorCodedButtonsChanged, &app, []() {
        ColorScheme::refreshActionButtons();
    });

    MainWindow win;
    win.show();
    ColorScheme::applyWindowDarkTitleBar(&win, ColorScheme::isDarkTheme(cfg.activeTheme()));

    return app.exec();
}
