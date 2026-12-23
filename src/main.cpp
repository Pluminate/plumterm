#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QJsonObject>
#include <QPixmap>
#include <QTimer>
#include <QSocketNotifier>
#ifdef Q_OS_UNIX
#include <csignal>
#include <unistd.h>
#endif
#include "CoreBridge.h"
#include "GlobalHotkey.h"
#include "MainWindow.h"
#include "MenuStyle.h"
#include "TerminalPane.h"
#include "TerminalView.h"

#ifdef Q_OS_LINUX
static QIcon resolveLinuxAppIcon() {
    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        appDir + QStringLiteral("/icon.png"),
        appDir + QStringLiteral("/../packaging/plumterm-512.png"),
        QStringLiteral("/usr/share/icons/hicolor/512x512/apps/plumterm.png"),
    };
    for (const QString &path : candidates) {
        if (QFile::exists(path)) {
            QPixmap px(path);
            if (!px.isNull()) {
                QIcon icon;
                for (const int sz : {16, 32, 48, 64, 128, 256}) {
                    icon.addPixmap(px.scaled(sz, sz, Qt::KeepAspectRatio, Qt::SmoothTransformation));
                }
                return icon;
            }
        }
    }
    return QIcon::fromTheme(QStringLiteral("plumterm"));
}
#endif

int main(int argc, char **argv) {
#ifdef Q_OS_WIN
    // Qt 6.8's modernwindows style crashes in QObject::inherits when combined
    // with QStyleSheetStyle and MenuStyle's QProxyStyle; prevent loading it.
    if (qEnvironmentVariableIsEmpty("QT_STYLE_OVERRIDE")) {
        qputenv("QT_STYLE_OVERRIDE", "Fusion");
    }
#endif
    QApplication app(argc, argv);
    QApplication::setApplicationName("PlumTerm");
#ifdef Q_OS_LINUX
    QGuiApplication::setDesktopFileName(QStringLiteral("plumterm"));
    const QIcon appIcon = resolveLinuxAppIcon();
    if (!appIcon.isNull()) {
        app.setWindowIcon(appIcon);
    }
#endif
    MenuStyle::installGlobalHook();

    QStringList args = app.arguments();
    const bool headless = !qEnvironmentVariableIsEmpty("TP_HEADLESS_EXIT");
    // `plumterm --toggle`: show/hide an already-running instance (bind this in
    // your desktop's keyboard settings where global hotkeys aren't possible,
    // e.g. Wayland). With no instance running, fall through and launch.
    if (args.removeAll(QStringLiteral("--toggle")) > 0 && GlobalHotkey::sendToggleToRunningInstance()) {
        return 0;
    }

    // Terminal-emulator CLI (so PlumTerm works as x-terminal-emulator / default terminal):
    //   -e/-x/--command/--execute CMD [ARGS...]   run CMD instead of the shell prompt (rest of argv)
    //   --working-directory[=]DIR, --cwd DIR      start directory
    //   -T/--title/-t TITLE, --class/--name X     accepted and ignored
    //   --                                        everything after is the command
    //   DIR                                       bare existing directory = start directory
    QString initCwd;
    QStringList command;
    for (int i = 1; i < args.size(); ++i) {
        const QString &a = args.at(i);
        auto takeValue = [&](const QString &opt, QString *out) {
            if (a == opt) { if (i + 1 < args.size()) *out = args.at(++i); return true; }
            if (a.startsWith(opt + QLatin1Char('='))) { *out = a.mid(opt.size() + 1); return true; }
            return false;
        };
        QString ignored;
        if (a == QLatin1String("-e") || a == QLatin1String("-x") || a == QLatin1String("--command")
            || a == QLatin1String("--execute") || a == QLatin1String("--")) {
            command = args.mid(i + 1);
            break;
        }
        if (takeValue(QStringLiteral("--working-directory"), &initCwd) || takeValue(QStringLiteral("--cwd"), &initCwd)
            || takeValue(QStringLiteral("--title"), &ignored) || takeValue(QStringLiteral("-T"), &ignored)
            || takeValue(QStringLiteral("-t"), &ignored) || takeValue(QStringLiteral("--class"), &ignored)
            || takeValue(QStringLiteral("--name"), &ignored)) {
            continue;
        }
        if (!a.startsWith(QLatin1Char('-')) && initCwd.isEmpty() && QFileInfo(a).isDir()) initCwd = a;
    }
    const bool explicitCwd = !initCwd.isEmpty();
    if (!explicitCwd) initCwd = QDir::currentPath();

    auto *w = new MainWindow();
    w->setAttribute(Qt::WA_DeleteOnClose);
    w->restoreWindowGeometry();
    if (!explicitCwd
        && (initCwd == QLatin1String("/")
            || QDir::cleanPath(initCwd).compare(QDir::cleanPath(QCoreApplication::applicationDirPath()), Qt::CaseInsensitive) == 0)) {
        initCwd = QDir::homePath();
    }
    if (!command.isEmpty() || !w->restoreSession()) {
        w->newTab(initCwd);
        if (!command.isEmpty() && w->activePane() && w->activePane()->view()) {
            QStringList quoted;
            for (const QString &c : command) {
                QString q = c;
                q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
                quoted << QLatin1Char('\'') + q + QLatin1Char('\'');
            }
            w->activePane()->view()->setStartupInput(QStringLiteral("exec ").toUtf8() + quoted.join(QLatin1Char(' ')).toUtf8() + "\n");
        }
    }

    if (!headless) {
        w->show();
        w->startAutosave();
        if (command.isEmpty()) w->showDefaultTerminalBannerIfNeeded();
#ifdef Q_OS_UNIX
        // SIGTERM/SIGHUP (logout, shutdown, reboot) -> quit cleanly so aboutToQuit saves the session.
        static int sigPipe[2];
        if (::pipe(sigPipe) == 0) {
            auto handler = [](int) { const char c = 1; (void)!::write(sigPipe[1], &c, 1); };
            struct sigaction sa {};
            sa.sa_handler = handler;
            sigemptyset(&sa.sa_mask);
            sigaction(SIGTERM, &sa, nullptr);
            sigaction(SIGHUP, &sa, nullptr);
            auto *notifier = new QSocketNotifier(sigPipe[0], QSocketNotifier::Read, &app);
            QObject::connect(notifier, &QSocketNotifier::activated, &app, [&app] {
                app.setProperty("tpSignalQuit", true);
                QCoreApplication::quit();
            });
        }
#endif

        GlobalHotkey *hotkey = GlobalHotkey::instance();
        hotkey->startToggleServer();
        QString hotkeyError;
        const QString hotkeyText = CoreBridge::settings().toObject().value(QStringLiteral("globalHotkey")).toString();
        if (!hotkey->setShortcut(hotkeyText, &hotkeyError)) {
            qWarning("Global hotkey \"%s\" not registered: %s", qPrintable(hotkeyText), qPrintable(hotkeyError));
        }

        if (!qEnvironmentVariableIsEmpty("TP_SPLIT_2X2")) {
            QTimer::singleShot(150, w, [w] {
                w->splitActivePane(true);  // split right
                QTimer::singleShot(150, w, [w] {
                    w->splitActivePane(false); // split down right
                    QTimer::singleShot(150, w, [w] {
                        w->splitPaneAt(0, false); // split down left
                    });
                });
            });
        }

        if (!qEnvironmentVariableIsEmpty("TP_OPEN_SEARCH")) {
            QTimer::singleShot(600, w, [w] {
                if (w->activePane()) w->activePane()->toggleSearch();
            });
        }

        if (!qEnvironmentVariableIsEmpty("TP_OPEN_AI")) {
            QTimer::singleShot(600, w, [w] {
                if (w->activePane()) w->activePane()->toggleAi();
            });
        }

        if (const QByteArray shot = qgetenv("TP_SHOT"); !shot.isEmpty()) {
            if (const QByteArray keys = qgetenv("TP_KEYS"); !keys.isEmpty()) {
                QTimer::singleShot(1000, w, [w, keys] {
                    if (w->activePane() && w->activePane()->view()) {
                        w->activePane()->view()->sendInput(QByteArray::fromPercentEncoding(keys));
                    }
                });
            }
            const int waitMs = qEnvironmentVariableIntValue("TP_SHOT_MS") ? qEnvironmentVariableIntValue("TP_SHOT_MS") : 2500;
            QTimer::singleShot(waitMs, &app, [&app, w, shot] {
                w->grab().save(QString::fromLocal8Bit(shot));
                app.quit();
            });
        }
    } else {
        delete w;
        return 0;
    }

        return app.exec();
}
