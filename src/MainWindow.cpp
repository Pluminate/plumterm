#include "MainWindow.h"
#include <QApplication>
#include <QSet>
#include <QRegularExpression>
#include <QCheckBox>
#include <QCloseEvent>
#include <QDir>
#include <QFrame>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QHBoxLayout>
#include <algorithm>
#include <QProcess>
#include <QStandardPaths>
#include <QFileInfo>
#include <QFile>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPushButton>
#include <QSettings>
#include <QPointer>
#include <QTimer>
#include <QShortcut>
#include <QStyleHints>
#include <QVBoxLayout>
#include <QWindow>
#include "CoreBridge.h"
#include "PaneSplitter.h"
#include "GlobalHotkey.h"
#include "MacWindow.h"
#include "MenuStyle.h"
#include "SettingsDialog.h"
#include "TabBar.h"
#include "TerminalPane.h"
#include "TerminalView.h"
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#endif

namespace {

bool isSystemDark() {
    if (auto *hints = QGuiApplication::styleHints()) {
        if (hints->colorScheme() == Qt::ColorScheme::Dark) return true;
        if (hints->colorScheme() == Qt::ColorScheme::Light) return false;
    }
#ifdef Q_OS_WIN
    QSettings reg(QStringLiteral("HKEY_CURRENT_USER\\Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize"),
                  QSettings::NativeFormat);
    return reg.value(QStringLiteral("AppsUseLightTheme"), 1).toInt() == 0;
#else
    return true;
#endif
}

#ifdef Q_OS_WIN
void applyWindowsTitleBarTheme(QWidget *w, bool dark) {
    if (!w) return;
    HWND hwnd = reinterpret_cast<HWND>(w->winId());
    if (!hwnd) return;
    const MARGINS margins = {0, 0, 1, 0};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
    const DWORD cornerPref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd, 33, &cornerPref, sizeof(cornerPref));
    const COLORREF borderColor = dark ? RGB(0x2e, 0x32, 0x3b) : RGB(0xcb, 0xd5, 0xe1);
    DwmSetWindowAttribute(hwnd, 34, &borderColor, sizeof(borderColor));
    BOOL val = dark ? TRUE : FALSE;
    constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
    if (FAILED(DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &val, sizeof(val)))) {
        DwmSetWindowAttribute(hwnd, 19, &val, sizeof(val));
    }
    constexpr DWORD kDwmwaCaptionColor = 35;
    COLORREF captionColor = dark ? RGB(0x11, 0x11, 0x11) : RGB(0xf3, 0xf4, 0xf6);
    DwmSetWindowAttribute(hwnd, kDwmwaCaptionColor, &captionColor, sizeof(captionColor));
}
#endif

QJsonObject serializeNode(QWidget *w, bool refreshAi) {
    if (auto *pane = qobject_cast<TerminalPane *>(w)) {
        QJsonObject o;
        o[QStringLiteral("type")] = QStringLiteral("pane");
        o[QStringLiteral("savedCwd")] = pane->currentDirectory();
        const QString ai = pane->view()->aiRestoreCommand(refreshAi);
        if (!ai.isEmpty()) o[QStringLiteral("savedLastCommand")] = ai;
        return o;
    }
    if (auto *splitter = qobject_cast<QSplitter *>(w)) {
        QJsonObject o;
        o[QStringLiteral("type")] = QStringLiteral("split");
        o[QStringLiteral("direction")] = (splitter->orientation() == Qt::Horizontal ? QStringLiteral("vertical") : QStringLiteral("horizontal"));
        QJsonArray children;
        for (int i = 0; i < splitter->count(); ++i) {
            children.append(serializeNode(splitter->widget(i), refreshAi));
        }
        o[QStringLiteral("children")] = children;
        QJsonArray sizes;
        for (int sz : splitter->sizes()) sizes.append(sz);
        o[QStringLiteral("sizes")] = sizes;
        return o;
    }
    return QJsonObject();
}

} // namespace

MainWindow::MainWindow(QWidget *parent) : QMainWindow(parent) {
    setWindowTitle(QStringLiteral("Terminal"));
    resize(1000, 650);
#ifdef Q_OS_MACOS
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    setWindowFlag(Qt::ExpandedClientAreaHint, true);
    setWindowFlag(Qt::NoTitleBarBackgroundHint, true);
    setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
#endif
#elif !defined(Q_OS_WIN)
    setWindowFlag(Qt::FramelessWindowHint, true);
    setAttribute(Qt::WA_Hover, true);
    if (qApp) {
        qApp->installEventFilter(this);
    }
#endif

    // Dark window styling
    setStyleSheet(QStringLiteral(
        "QMainWindow { background-color: #000000; }"
        "QMenuBar { background-color: #111111; color: #dfe1e5; border-bottom: 1px solid #222222; }"
        "QMenuBar::item { background-color: transparent; padding: 4px 10px; }"
        "QMenuBar::item:selected { background-color: #2e436e; color: #ffffff; }"
        "QMenuBar::item:pressed { background-color: #3574f0; color: #ffffff; }"
        "QSplitter::handle { background-color: #222222; }"
        "QSplitter::handle:hover { background-color: #38bdf8; }"
    ));

    auto *central = new QFrame(this);
    central->setObjectName(QStringLiteral("tpCentral"));
    central->setFrameShape(QFrame::NoFrame);
#ifdef Q_OS_MACOS
#if QT_VERSION >= QT_VERSION_CHECK(6, 9, 0)
    central->setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
#endif
#endif
    auto *rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);
    m_rootLayout = rootLayout;

    m_tabBar = new TabBar(central);
    rootLayout->addWidget(m_tabBar);

    m_stack = new QStackedWidget(central);
    rootLayout->addWidget(m_stack);

    setCentralWidget(central);

    connect(m_tabBar, &TabBar::currentChanged, this, [this](int id) {
        if (auto *t = tabInfoForId(id)) {
            // Land on the split that asked for attention, if any. Pick it before
            // showing the tab: Qt's focus restore can clear another pane's flag.
            TerminalPane *target = t->panes.isEmpty() ? nullptr : t->panes.first().data();
            for (const auto &p : std::as_const(t->panes)) {
                if (p && p->needsAttention()) { target = p; break; }
            }
            m_stack->setCurrentWidget(t->container);
            if (target) setActivePane(target);
        }
    });

    connect(m_tabBar, &TabBar::tabMoved, this, [this](int fromIndex, int toIndex) {
        if (fromIndex >= 0 && fromIndex < m_tabs.size() && toIndex >= 0 && toIndex < m_tabs.size()) {
            m_tabs.move(fromIndex, toIndex);
        }
    });
    connect(m_tabBar, &TabBar::tabCloseRequested, this, &MainWindow::closeTab);
    connect(m_tabBar, &TabBar::newTabRequested, this, [this] { newTab(); });
    connect(m_tabBar, &TabBar::newWindowRequested, this, [this] { newWindow(); });
    connect(m_tabBar, &TabBar::duplicateTabRequested, this, &MainWindow::duplicateTab);
    connect(m_tabBar, &TabBar::closeOtherTabsRequested, this, &MainWindow::closeOtherTabs);
    connect(m_tabBar, &TabBar::closeAllTabsRequested, this, &MainWindow::closeAllTabs);
    connect(m_tabBar, &TabBar::splitRequested, this, &MainWindow::splitActivePane);
    connect(m_tabBar, &TabBar::settingsRequested, this, &MainWindow::openSettings);
    connect(m_tabBar, &TabBar::minimizeRequested, this, &QWidget::showMinimized);
    connect(m_tabBar, &TabBar::maximizeRestoreRequested, this, [this] {
        if (isMaximized()) showNormal(); else showMaximized();
    });
    connect(m_tabBar, &TabBar::windowCloseRequested, this, &QWidget::close);

    m_dark = isSystemDark();
    MenuStyle::instance()->setProperty("dark", m_dark);

    setupMenuBar();
    setupShortcuts();
    applyTheme(m_dark);
    if (auto *hints = QGuiApplication::styleHints()) {
        connect(hints, &QStyleHints::colorSchemeChanged, this, [this](Qt::ColorScheme) {
            applyTheme(isSystemDark());
        });
    }
}

MainWindow::~MainWindow() {
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    updateResizeCursor({});
#endif
}

void MainWindow::setupMenuBar() {
#ifndef Q_OS_MACOS
    auto *chevronMenu = new QMenu(this);
    auto *bar = chevronMenu;
    menuBar()->hide();
#else
    auto *bar = menuBar();
#endif

    // 1. Shell menu
    auto *shellMenu = bar->addMenu(tr("&Shell"));

    auto *newTabAct = shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kAdd, m_dark), tr("New Tab\t⌘T"), this, [this] { newTab(); });
    newTabAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+T")));

    auto *newWinAct = shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kWindow, m_dark), tr("New Window\t⌘N"), this, [this] { newWindow(); });
    newWinAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+N")));

    shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kCopy, m_dark), tr("Duplicate Tab"), this, [this] {
        if (m_tabBar) duplicateTab(m_tabBar->activeTabId());
    });

    shellMenu->addSeparator();

    auto *splitRightAct = shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kSplitRight, m_dark), tr("Split Right\t⌘⇧R"), this, [this] { splitActivePane(true); });
    splitRightAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+R")));

    auto *splitDownAct = shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kSplitDown, m_dark), tr("Split Down\t⌘⇧D"), this, [this] { splitActivePane(false); });
    splitDownAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+D")));

    auto *moveMenu = shellMenu->addMenu(tr("Move Pane"));
    const std::tuple<QString, Qt::Edge, const char *> moves[] = {
        {tr("Left"), Qt::LeftEdge, "Left"}, {tr("Right"), Qt::RightEdge, "Right"},
        {tr("Up"), Qt::TopEdge, "Up"}, {tr("Down"), Qt::BottomEdge, "Down"}};
    for (const auto &[label, side, key] : moves) {
        auto *act = moveMenu->addAction(label, this, [this, side = side] { moveActivePane(side); });
        act->setShortcut(QKeySequence(QStringLiteral("Ctrl+Alt+Shift+") + QLatin1String(key)));
#ifndef Q_OS_MACOS
        addAction(act);  // submenu actions aren't covered by addActions() below
#endif
    }

    shellMenu->addSeparator();

    auto *closePaneAct = shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kClose, m_dark), tr("Close Pane\t⌘W"), this, &MainWindow::closeActivePane);
    closePaneAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+W")));

    auto *closeTabAct = shellMenu->addAction(tr("Close Tab\t⌘⇧W"), this, &MainWindow::closeActiveTab);
    closeTabAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+W")));

    shellMenu->addAction(tr("Close Other Tabs"), this, [this] {
        if (m_tabBar) closeOtherTabs(m_tabBar->activeTabId());
    });

    shellMenu->addAction(tr("Close All Tabs"), this, &MainWindow::closeAllTabs);

#ifdef Q_OS_MACOS
    shellMenu->addSeparator();

    auto *settingsAct = shellMenu->addAction(MenuStyle::makeIcon(MenuIcons::kSettings, m_dark), tr("Settings…\t⌘,"), this, &MainWindow::openSettings);
    settingsAct->setShortcut(QKeySequence::Preferences);
    settingsAct->setMenuRole(QAction::PreferencesRole);
#endif

    // 2. Edit menu
    auto *editMenu = bar->addMenu(tr("&Edit"));

    auto *copyAct = editMenu->addAction(MenuStyle::makeIcon(MenuIcons::kCopy, m_dark), tr("Copy\t⌘C"), this, [this] {
        if (m_activePane && m_activePane->view()) m_activePane->view()->copySelection();
    });
#ifdef Q_OS_MACOS
    copyAct->setShortcut(QKeySequence::Copy);
#else
    copyAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+C")));  // plain Ctrl+C must reach the shell (SIGINT)
#endif

    auto *pasteAct = editMenu->addAction(MenuStyle::makeIcon(MenuIcons::kPaste, m_dark), tr("Paste\t⌘V"), this, [this] {
        if (m_activePane && m_activePane->view()) m_activePane->view()->pasteClipboard();
    });
#ifdef Q_OS_MACOS
    pasteAct->setShortcut(QKeySequence::Paste);
#else
    pasteAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+V")));
#endif

    auto *selectAllAct = editMenu->addAction(MenuStyle::makeIcon(MenuIcons::kSelectAll, m_dark), tr("Select All\t⌘A"), this, [this] {
        if (m_activePane && m_activePane->view()) m_activePane->view()->selectAllText();
    });
    selectAllAct->setShortcut(QKeySequence::SelectAll);

    editMenu->addSeparator();

    auto *clearAct = editMenu->addAction(MenuStyle::makeIcon(MenuIcons::kClear, m_dark), tr("Clear Terminal\t⌘K"), this, [this] {
        if (m_activePane && m_activePane->view()) m_activePane->view()->clearTerminal();
    });
    clearAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+K")));

    editMenu->addSeparator();

    auto *findAct = editMenu->addAction(tr("Find…\t⌘F"), this, [this] {
        if (m_activePane) m_activePane->toggleSearch();
    });
    findAct->setShortcut(QKeySequence::Find);

    // 3. View menu
    auto *viewMenu = bar->addMenu(tr("&View"));

    auto *aiAct = viewMenu->addAction(tr("Ask AI…\t⌘G"), this, [this] {
        if (m_activePane) m_activePane->toggleAi();
    });
    aiAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+G")));

    auto *taskAct = viewMenu->addAction(MenuStyle::makeIcon(MenuIcons::kFlash, m_dark), tr("Run Background Task…\t⌘B"), this, [this] {
        if (m_activePane) m_activePane->toggleTask();
    });
    taskAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+B")));

    viewMenu->addSeparator();

    viewMenu->addAction(tr("Next Tab\t⌃Tab"), this, [this] {
        if (m_tabs.size() <= 1) return;
        const int curIdx = currentTabIndex();
        const int nextIdx = (curIdx + 1) % m_tabs.size();
        m_tabBar->setActiveTab(m_tabs[nextIdx].id);
    });

    viewMenu->addAction(tr("Previous Tab\t⌃⇧Tab"), this, [this] {
        if (m_tabs.size() <= 1) return;
        const int curIdx = currentTabIndex();
        const int prevIdx = (curIdx - 1 + m_tabs.size()) % m_tabs.size();
        m_tabBar->setActiveTab(m_tabs[prevIdx].id);
    });

    viewMenu->addSeparator();

    auto *fsAct = viewMenu->addAction(tr("Toggle Full Screen\t⌃⌘F"), this, [this] {
        if (isFullScreen()) showNormal(); else showFullScreen();
    });
    fsAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+Meta+F")));

    // 4. Window menu
    auto *winMenu = bar->addMenu(tr("&Window"));
    auto *minAct = winMenu->addAction(tr("Minimize\t⌘M"), this, &QWidget::showMinimized);
    minAct->setShortcut(QKeySequence(QStringLiteral("Ctrl+M")));

    winMenu->addAction(tr("Zoom"), this, [this] {
        if (isMaximized()) showNormal(); else showMaximized();
    });

    winMenu->addSeparator();
    winMenu->addAction(tr("Bring All to Front"), this, &QWidget::raise);

#ifndef Q_OS_MACOS
    addActions(shellMenu->actions());
    addActions(editMenu->actions());
    addActions(viewMenu->actions());
    addActions(winMenu->actions());

    chevronMenu->addSeparator();
    auto *settingsAct = chevronMenu->addAction(MenuStyle::makeIcon(MenuIcons::kSettings, m_dark), tr("Settings…\tCtrl+,"), this, &MainWindow::openSettings);
    settingsAct->setShortcut(QKeySequence::Preferences);
    addAction(settingsAct);
    m_chevronMenu = chevronMenu;
    MenuStyle::apply(chevronMenu, m_dark);
    m_tabBar->setAppMenu(chevronMenu);
#endif
}

void MainWindow::newWindow(const QString &cwd) {
    auto *win = new MainWindow();
    win->setAttribute(Qt::WA_DeleteOnClose);
    const QString targetCwd = cwd.isEmpty() ? (m_activePane ? m_activePane->currentDirectory() : QString()) : cwd;
    win->newTab(targetCwd);
    win->resize(size());
    win->move(pos() + QPoint(30, 30));
    win->show();
    win->raise();
    win->activateWindow();
}

void MainWindow::duplicateTab(int id) {
    auto *t = tabInfoForId(id);
    if (!t) return;
    QString cwd;
    if (!t->panes.isEmpty() && t->panes.first()) {
        cwd = t->panes.first()->currentDirectory();
    }
    newTab(cwd);
}

void MainWindow::closeTab(int id) {
    if (m_tabs.size() == 1 && tabInfoForId(id)) {
        close();
        return;
    }
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].id == id) {
            auto *container = m_tabs[i].container;
            m_tabs.removeAt(i);
            m_tabBar->removeTab(id);
            if (container) {
                m_stack->removeWidget(container);
                container->deleteLater();
            }
            break;
        }
    }
    if (m_tabs.isEmpty()) {
        close();
    } else {
        auto *t = currentTabInfo();
        if (t && !t->panes.isEmpty() && t->panes.first()) {
            setActivePane(t->panes.first());
        }
    }
}

void MainWindow::closeActiveTab() {
    if (m_tabBar) closeTab(m_tabBar->activeTabId());
}

void MainWindow::closeOtherTabs(int keepId) {
    QList<int> toClose;
    for (const auto &t : m_tabs) {
        if (t.id != keepId) toClose.append(t.id);
    }
    for (int id : toClose) {
        closeTab(id);
    }
}

void MainWindow::closeAllTabs() {
    close();
}

void MainWindow::setupShortcuts() {
    new QShortcut(QKeySequence(QStringLiteral("Ctrl+Tab")), this, [this] {
        if (m_tabs.size() <= 1) return;
        const int curIdx = currentTabIndex();
        const int nextIdx = (curIdx + 1) % m_tabs.size();
        m_tabBar->setActiveTab(m_tabs[nextIdx].id);
    });

    new QShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+Tab")), this, [this] {
        if (m_tabs.size() <= 1) return;
        const int curIdx = currentTabIndex();
        const int prevIdx = (curIdx - 1 + m_tabs.size()) % m_tabs.size();
        m_tabBar->setActiveTab(m_tabs[prevIdx].id);
    });

    // Cmd+1 to Cmd+9
    for (int i = 1; i <= 9; ++i) {
        new QShortcut(QKeySequence(QStringLiteral("Ctrl+%1").arg(i)), this, [this, i] {
            if (i <= m_tabs.size()) {
                m_tabBar->setActiveTab(m_tabs[i - 1].id);
            }
        });
    }
}

TerminalPane *MainWindow::createPane(const QString &cwd, QWidget *parent) {
    auto *pane = new TerminalPane(cwd, parent);
    pane->setDark(m_dark);
    connect(pane, &TerminalPane::activated, this, &MainWindow::setActivePane);
    connect(pane, &TerminalPane::splitRequested, this, [this](TerminalPane *p, bool right) {
        if (p) setActivePane(p);
        splitActivePane(right);
    });
    connect(pane, &TerminalPane::closeRequested, this, [this](TerminalPane *p) {
        removePane(p);
    });
    connect(pane, &TerminalPane::moveRequested, this, [this](TerminalPane *p, Qt::Edge side) {
        setActivePane(p);
        moveActivePane(side);
    });
    connect(pane, &TerminalPane::moveDragged, this, &MainWindow::showDropGuide);
    connect(pane, &TerminalPane::moveDropped, this, &MainWindow::dropPane);
    connect(pane, &TerminalPane::attentionRequested, this, [this](TerminalPane *p) {
        // Nothing to flag if the user is already looking at it.
        if (p != m_activePane || !isActiveWindow()) p->setAttention(true);
    });
    connect(pane, &TerminalPane::attentionChanged, this,
            qOverload<TerminalPane *>(&MainWindow::updateTabAttention));
    return pane;
}

void MainWindow::setActivePane(TerminalPane *pane) {
    if (m_activePane == pane) return;
    if (m_activePane) m_activePane->setActive(false);
    m_activePane = pane;
    if (m_activePane) m_activePane->setActive(true);
}

void MainWindow::updateTabAttention(TerminalPane *pane) {
    // The pane is usually in a background tab, so search them all.
    for (const auto &t : std::as_const(m_tabs)) {
        if (t.panes.contains(pane)) updateTabAttention(t);
    }
}

void MainWindow::updateTabAttention(const TabInfo &tab) {
    const bool on = std::any_of(tab.panes.begin(), tab.panes.end(),
                                [](const QPointer<TerminalPane> &p) { return p && p->needsAttention(); });
    m_tabBar->setTabAttention(tab.id, on);
}

void MainWindow::newTab(const QString &cwd) {
    auto *t = currentTabInfo();
    QString dir = cwd;
    if (dir.isEmpty() && m_activePane) {
        dir = m_activePane->currentDirectory();
    }
    if (dir.isEmpty()) dir = QDir::homePath();

    auto *container = new QWidget(m_stack);
    auto *layout = new QVBoxLayout(container);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *pane = createPane(dir, container);
    layout->addWidget(pane);

    const int id = m_tabBar->addTab(QStringLiteral("Tab %1").arg(m_tabs.size() + 1));
    m_stack->addWidget(container);

    TabInfo info;
    info.id = id;
    info.container = container;
    info.panes.append(pane);
    m_tabs.append(info);

    m_tabBar->setActiveTab(id);
    setActivePane(pane);
}

void MainWindow::splitPaneAt(int index, bool right) {
    auto *t = currentTabInfo();
    if (!t || index < 0 || index >= t->panes.size() || !t->panes[index]) return;
    setActivePane(t->panes[index]);
    splitActivePane(right);
}

void MainWindow::splitActivePane(bool right) {
    auto *t = currentTabInfo();
    if (!t || !m_activePane) return;

    TerminalPane *targetPane = m_activePane;
    const QString originCwd = targetPane->currentDirectory();

    auto *splitter = new PaneSplitter(right ? Qt::Horizontal : Qt::Vertical);
    splitter->setChildrenCollapsible(false);

    auto *newPane = createPane(originCwd, splitter);
    t->panes.append(newPane);

    QWidget *parentWidget = targetPane->parentWidget();
    if (auto *parentSplit = qobject_cast<QSplitter *>(parentWidget)) {
        const int idx = parentSplit->indexOf(targetPane);
        const QList<int> oldSizes = parentSplit->sizes();
        parentSplit->replaceWidget(idx, splitter);
        splitter->addWidget(targetPane);
        splitter->addWidget(newPane);
        parentSplit->setSizes(oldSizes);
    } else if (parentWidget && parentWidget->layout()) {
        parentWidget->layout()->replaceWidget(targetPane, splitter);
        splitter->addWidget(targetPane);
        splitter->addWidget(newPane);
    }

    const int half = (right ? splitter->width() : splitter->height()) / 2;
    splitter->setSizes({std::max(100, half), std::max(100, half)});

    setActivePane(newPane);
}

void MainWindow::removePane(TerminalPane *pane) {
    auto *t = currentTabInfo();
    if (!t || !pane) return;

    if (m_tabs.size() == 1 && t->panes.size() == 1 && t->panes.contains(pane)) {
        close();
        return;
    }

    t->panes.removeAll(pane);

    if (t->panes.isEmpty()) {
        closeTab(t->id);
        return;
    }
    updateTabAttention(*t);

    if (m_dropGuide) m_dropGuide->hide();

    auto *parentSplit = qobject_cast<QSplitter *>(pane->parentWidget());
    pane->setParent(nullptr);
    pane->deleteLater();
    PaneSplitter::collapse(parentSplit);

    // Set focus to another remaining pane
    TerminalPane *nextPane = nullptr;
    for (auto &p : t->panes) {
        if (p) { nextPane = p; break; }
    }
    if (nextPane) setActivePane(nextPane);
}

void MainWindow::closeActivePane() {
    if (m_activePane) {
        removePane(m_activePane);
    }
}

void MainWindow::focusPane(TerminalPane *pane) {
    setActivePane(pane);
    // Reparenting drops keyboard focus, even if the pane was already active.
    if (pane && pane->view()) pane->view()->setFocus();
}

void MainWindow::moveActivePane(Qt::Edge side) {
    auto *t = currentTabInfo();
    if (!t || !m_activePane || !t->panes.contains(m_activePane)) return;
    QList<QWidget *> panes;
    for (const auto &p : std::as_const(t->panes)) {
        if (p) panes.append(p);
    }
    TerminalPane *pane = m_activePane;
    if (PaneSplitter::moveToward(pane, side, panes)) focusPane(pane);
}

TerminalPane *MainWindow::dropTargetAt(TerminalPane *source, const QPoint &globalPos, Qt::Edge *edge) {
    auto *t = currentTabInfo();
    if (!t || !t->panes.contains(source)) return nullptr;
    for (const auto &p : std::as_const(t->panes)) {
        if (!p || p == source) continue;
        const QPoint local = p->mapFromGlobal(globalPos);
        if (!p->rect().contains(local)) continue;
        // Nearest edge, relative to the pane's size.
        const double x = double(local.x()) / std::max(1, p->width());
        const double y = double(local.y()) / std::max(1, p->height());
        const double nearest = std::min({x, 1 - x, y, 1 - y});
        *edge = nearest == x ? Qt::LeftEdge : nearest == 1 - x ? Qt::RightEdge
              : nearest == y ? Qt::TopEdge : Qt::BottomEdge;
        return p;
    }
    return nullptr;
}

void MainWindow::showDropGuide(TerminalPane *source, const QPoint &globalPos) {
    Qt::Edge edge = Qt::LeftEdge;
    TerminalPane *target = dropTargetAt(source, globalPos, &edge);
    if (!target) {
        if (m_dropGuide) m_dropGuide->hide();
        return;
    }
    if (!m_dropGuide) {
        m_dropGuide = new QWidget(this);
        m_dropGuide->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_dropGuide->setAttribute(Qt::WA_StyledBackground);
        m_dropGuide->setStyleSheet(QStringLiteral("background-color: rgba(56, 189, 248, 70); border: 2px solid #38bdf8;"));
    }
    QRect r(target->mapTo(this, QPoint(0, 0)), target->size());
    switch (edge) {
    case Qt::LeftEdge:   r.setWidth(r.width() / 2); break;
    case Qt::RightEdge:  r.setLeft(r.left() + r.width() / 2); break;
    case Qt::TopEdge:    r.setHeight(r.height() / 2); break;
    case Qt::BottomEdge: r.setTop(r.top() + r.height() / 2); break;
    }
    m_dropGuide->setGeometry(r);
    m_dropGuide->raise();
    m_dropGuide->show();
}

void MainWindow::dropPane(TerminalPane *source, const QPoint &globalPos) {
    if (m_dropGuide) m_dropGuide->hide();
    Qt::Edge edge = Qt::LeftEdge;
    QPointer<TerminalPane> target = dropTargetAt(source, globalPos, &edge);
    if (!target) return;
    // Deferred: don't reparent the header while it is handling the mouse event.
    QTimer::singleShot(0, this, [this, src = QPointer<TerminalPane>(source), target, edge] {
        if (src && target && PaneSplitter::dock(src, target, edge)) focusPane(src);
    });
}

void MainWindow::rerunLastCommand() {
    if (m_activePane) {
        m_activePane->rerunLastTypedCommand();
    }
}

void MainWindow::openSettings() {
    SettingsDialog dlg(this);
    if (dlg.exec() != QDialog::Accepted) return;

    const QString hotkey = CoreBridge::settings().toObject().value(QStringLiteral("globalHotkey")).toString().trimmed();
    if (hotkey == GlobalHotkey::instance()->shortcut()) return;
    QString error;
    if (!GlobalHotkey::instance()->setShortcut(hotkey, &error)) {
        QMessageBox::warning(this, tr("Global Hotkey"),
                             tr("Couldn't register \"%1\" as the global hotkey.\n\n%2").arg(hotkey, error));
    }
}

int MainWindow::currentTabIndex() const {
    const int activeId = m_tabBar ? m_tabBar->activeTabId() : -1;
    for (int i = 0; i < m_tabs.size(); ++i) {
        if (m_tabs[i].id == activeId) return i;
    }
    return 0;
}

MainWindow::TabInfo *MainWindow::currentTabInfo() {
    return tabInfoForId(m_tabBar->activeTabId());
}

MainWindow::TabInfo *MainWindow::tabInfoForId(int id) {
    for (auto &t : m_tabs) {
        if (t.id == id) return &t;
    }
    return nullptr;
}

bool MainWindow::confirmClose() {
    QMessageBox box(this);
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("Confirm Close"));
    box.setText(tr("Are you sure you want to close this window?"));
    box.setInformativeText(tr("All active terminal sessions in this window will be terminated."));
    auto *dontAskCheck = new QCheckBox(tr("Never ask again"), &box);
    box.setCheckBox(dontAskCheck);
    auto *closeBtn = box.addButton(tr("Close Window"), QMessageBox::AcceptRole);
    auto *cancelBtn = box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(closeBtn);
    box.setEscapeButton(cancelBtn);
    box.exec();
    const bool confirmed = box.clickedButton() == closeBtn;
    if (confirmed && dontAskCheck->isChecked()) {
        QJsonObject patch;
        patch[QStringLiteral("confirmOnQuit")] = false;
        CoreBridge::setSettings(QString::fromUtf8(QJsonDocument(patch).toJson(QJsonDocument::Compact)));
    }
    return confirmed;
}

void MainWindow::closeEvent(QCloseEvent *e) {
    const auto s = CoreBridge::settings().toObject();
    if (s.value(QStringLiteral("confirmOnQuit")).toBool(true) && qEnvironmentVariableIsEmpty("TP_SHOT") && qEnvironmentVariableIsEmpty("TP_HEADLESS_EXIT")) {
        if (!confirmClose()) {
            qApp->setProperty("tpSignalQuit", false);  // staying open: track AI sessions again
            e->ignore();
            return;
        }
    }
    saveWindowGeometry();
    saveSession();
    QMainWindow::closeEvent(e);
}

void MainWindow::saveWindowGeometry() const {
    if (!qEnvironmentVariableIsEmpty("TP_SHOT") || !qEnvironmentVariableIsEmpty("TP_HEADLESS_EXIT")) {
        return;
    }
    QJsonObject patch;
    patch[QStringLiteral("windowGeometry")] = QString::fromLatin1(saveGeometry().toBase64());
    CoreBridge::setSettings(QString::fromUtf8(QJsonDocument(patch).toJson(QJsonDocument::Compact)));
}

bool MainWindow::restoreWindowGeometry() {
    if (!qEnvironmentVariableIsEmpty("TP_SHOT") || !qEnvironmentVariableIsEmpty("TP_HEADLESS_EXIT")) {
        return false;
    }
    const QString encoded = CoreBridge::settings().toObject().value(QStringLiteral("windowGeometry")).toString();
    if (encoded.isEmpty()) return false;
    const QByteArray bytes = QByteArray::fromBase64(encoded.toLatin1());
    if (bytes.isEmpty()) return false;
    return restoreGeometry(bytes);
}

void MainWindow::saveSession() {
    const auto s = CoreBridge::settings().toObject();
    if (!s.value(QStringLiteral("restoreSession")).toBool(true)) return;

    // On SIGTERM/SIGHUP the AI tools may already be exiting: keep what the last autosave saw.
    const bool refreshAi = !qApp->property("tpSignalQuit").toBool();
    QJsonArray tabArr;
    for (const auto &t : m_tabs) {
        if (!t.container) continue;
        QJsonObject tabObj;
        tabObj[QStringLiteral("id")] = t.id;
        tabObj[QStringLiteral("title")] = m_tabBar->tabTitle(t.id);
        if (t.container->layout() && t.container->layout()->count() > 0) {
            tabObj[QStringLiteral("layout")] = serializeNode(t.container->layout()->itemAt(0)->widget(), refreshAi);
        }
        tabArr.append(tabObj);
    }

    CoreBridge::saveSession(QString::fromUtf8(QJsonDocument(tabArr).toJson(QJsonDocument::Compact)));
}

namespace {
// The saved AI command for a pane. Only Claude resumes by id; for the others a second pane in the same
// folder would reopen the same "latest" conversation, so it just starts the tool.
QString aiCommandFor(const QJsonObject &pane, QSet<QString> &used) {
    static const QRegularExpression aiTool(QStringLiteral("^(claude|codex|agy|opencode)(\\s|$)"));
    static const QRegularExpression latest(QStringLiteral(" (resume --last|--continue)$"));
    QString cmd = pane.value(QStringLiteral("savedLastCommand")).toString().trimmed();
    if (!aiTool.match(cmd).hasMatch() || cmd.contains(QLatin1Char('\n'))) return {};
    const auto m = latest.match(cmd);
    if (m.hasMatch()) {
        const QString key = cmd.section(QLatin1Char(' '), 0, 0) + QLatin1Char('\n') + pane.value(QStringLiteral("savedCwd")).toString();
        if (used.contains(key)) cmd.truncate(m.capturedStart());
        used.insert(key);
    }
    return cmd;
}

QWidget *deserializeNode(const QJsonObject &obj, QWidget *parent, QList<QPointer<TerminalPane>> &panesList, MainWindow *mw, QSet<QString> &usedAi) {
    const QString type = obj.value(QStringLiteral("type")).toString();
    if (type == QStringLiteral("pane")) {
        const QString cwd = obj.value(QStringLiteral("savedCwd")).toString();
        auto *pane = mw->createPane(cwd, parent);
        const QString ai = aiCommandFor(obj, usedAi);
        if (!ai.isEmpty()) pane->view()->restoreAiSession(ai);
        panesList.append(pane);
        return pane;
    }
    if (type == QStringLiteral("split")) {
        const QString dir = obj.value(QStringLiteral("direction")).toString();
        auto *splitter = new PaneSplitter(dir == QStringLiteral("vertical") ? Qt::Horizontal : Qt::Vertical, parent);
        splitter->setChildrenCollapsible(false);
        const auto children = obj.value(QStringLiteral("children")).toArray();
        for (const auto &cVal : children) {
            auto *childW = deserializeNode(cVal.toObject(), splitter, panesList, mw, usedAi);
            if (childW) splitter->addWidget(childW);
        }
        const auto sizes = obj.value(QStringLiteral("sizes")).toArray();
        if (!sizes.isEmpty()) {
            QList<int> szList;
            for (const auto &sz : sizes) szList.append(sz.toInt());
            splitter->setSizes(szList);
        }
        return splitter;
    }
    return nullptr;
}
}

void MainWindow::startAutosave() {
    if (!qEnvironmentVariableIsEmpty("TP_SHOT") || !qEnvironmentVariableIsEmpty("TP_HEADLESS_EXIT")) return;
    auto *timer = new QTimer(this);
    timer->setInterval(5000);
    connect(timer, &QTimer::timeout, this, [this] { saveSession(); saveWindowGeometry(); });
    timer->start();
    QPointer<MainWindow> self(this);
    connect(qApp, &QCoreApplication::aboutToQuit, this, [self] {
        if (self) { self->saveSession(); self->saveWindowGeometry(); }
    });
}

bool MainWindow::restoreSession() {
    const auto s = CoreBridge::settings().toObject();
    if (!s.value(QStringLiteral("restoreSession")).toBool(true)) return false;

    const QString raw = CoreBridge::loadSession();
    if (raw.trimmed().isEmpty()) return false;

    const auto doc = QJsonDocument::fromJson(raw.toUtf8());
    if (!doc.isArray() || doc.array().isEmpty()) return false;

    const auto tabArr = doc.array();
    QSet<QString> usedAi;
    for (const auto &tVal : tabArr) {
        const auto tabObj = tVal.toObject();
        const QString title = tabObj.value(QStringLiteral("title")).toString(QStringLiteral("Terminal"));
        const auto layoutObj = tabObj.value(QStringLiteral("layout")).toObject();

        auto *container = new QWidget(m_stack);
        auto *rootLayout = new QVBoxLayout(container);
        rootLayout->setContentsMargins(0, 0, 0, 0);
        rootLayout->setSpacing(0);

        QList<QPointer<TerminalPane>> panesList;
        auto *rootChild = deserializeNode(layoutObj, container, panesList, this, usedAi);
        if (!rootChild) {
            rootChild = createPane(QString(), container);
            panesList.append(qobject_cast<TerminalPane *>(rootChild));
        }
        rootLayout->addWidget(rootChild);

        const int id = m_tabBar->addTab(title);
        m_stack->addWidget(container);

        TabInfo info;
        info.id = id;
        info.container = container;
        info.panes = panesList;
        m_tabs.append(info);
    }

    if (!m_tabs.isEmpty()) {
        m_tabBar->setActiveTab(m_tabs.first().id);
        if (!m_tabs.first().panes.isEmpty() && m_tabs.first().panes.first()) {
            setActivePane(m_tabs.first().panes.first());
        }
        return true;
    }
    return false;
}

void MainWindow::keyPressEvent(QKeyEvent *e) {
    const Qt::KeyboardModifiers mods = e->modifiers();
    const bool cmd = (mods & Qt::ControlModifier) != 0;
    const bool shift = (mods & Qt::ShiftModifier) != 0;

    if (cmd) {
        if (shift) {
            if (e->key() == Qt::Key_R) {
                splitActivePane(true); // Cmd+Shift+R: Split Right
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_D) {
                splitActivePane(false); // Cmd+Shift+D: Split Down
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_C) {
                if (m_activePane) m_activePane->openCommitDialog(); // Cmd+Shift+C: Commit Dialog
                e->accept();
                return;
            }
        } else {
            if (e->key() == Qt::Key_F) {
                if (m_activePane) m_activePane->toggleSearch(); // Cmd+F: Find
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_G) {
                if (m_activePane) m_activePane->toggleAi(); // Cmd+G: Ask AI
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_B) {
                if (m_activePane) m_activePane->toggleTask(); // Cmd+B: Run Background Task
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_T) {
                newTab();
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_W) {
                closeActivePane();
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_R) {
                rerunLastCommand();
                e->accept();
                return;
            }
            if (e->key() == Qt::Key_Comma) {
                openSettings();
                e->accept();
                return;
            }
        }
    }

    QMainWindow::keyPressEvent(e);
}

void MainWindow::applyTheme(bool dark) {
    m_dark = dark;
    MenuStyle::instance()->setProperty("dark", dark);
    if (m_chevronMenu) {
        MenuStyle::apply(m_chevronMenu, dark);
    }
#ifdef Q_OS_WIN
    const QString centralBorder = isMaximized()
        ? QStringLiteral("#tpCentral { border: none; }")
        : (dark
            ? QStringLiteral("#tpCentral { border: 1px solid #2e323b; }")
            : QStringLiteral("#tpCentral { border: 1px solid #cbd5e1; }"));
#else
    const QString centralBorder = QStringLiteral("#tpCentral { border: none; }");
#endif
    setStyleSheet((dark
        ? QStringLiteral(
            "QMainWindow { background-color: #000000; }"
            "QMenuBar { background-color: #111111; color: #dfe1e5; border-bottom: 1px solid #222222; }"
            "QMenuBar::item { background-color: transparent; padding: 4px 10px; }"
            "QMenuBar::item:selected { background-color: #2e436e; color: #ffffff; }"
            "QMenuBar::item:pressed { background-color: #3574f0; color: #ffffff; }"
            "QSplitter::handle { background-color: #222222; }"
            "QSplitter::handle:hover { background-color: #38bdf8; }")
        : QStringLiteral(
            "QMainWindow { background-color: #ffffff; }"
            "QMenuBar { background-color: #f3f4f6; color: #0f172a; border-bottom: 1px solid #e2e8f0; }"
            "QMenuBar::item { background-color: transparent; padding: 4px 10px; }"
            "QMenuBar::item:selected { background-color: #dbeafe; color: #0f172a; }"
            "QMenuBar::item:pressed { background-color: #bfdbfe; color: #0f172a; }"
            "QSplitter::handle { background-color: #e2e8f0; }"
            "QSplitter::handle:hover { background-color: #0284c7; }")) + centralBorder);

#ifdef Q_OS_WIN
    applyWindowsTitleBarTheme(this, dark);
#elif defined(Q_OS_MACOS)
    if (testAttribute(Qt::WA_WState_Created)) {
        applyMacTitleBar(this, dark);
    }
#else
    updateWindowBorder();
#endif
    if (m_tabBar) {
        m_tabBar->setDark(dark);
    }
    for (const auto &t : m_tabs) {
        for (const auto &pane : t.panes) {
            if (pane) pane->setDark(dark);
        }
    }
}

void MainWindow::changeEvent(QEvent *e) {
    if (e->type() == QEvent::WindowStateChange && m_tabBar) {
        m_tabBar->setMaximizedState(isMaximized());
#ifdef Q_OS_MACOS
        m_tabBar->setTitleBarInset(isFullScreen() ? 0 : 110);
#elif !defined(Q_OS_WIN)
        updateResizeCursor({});
#endif
        applyTheme(m_dark);
    }
    else if (e->type() == QEvent::ActivationChange && isActiveWindow() && m_activePane) {
        // Re-assert focus on the active pane so the cursor shows solid and blinks.
        m_activePane->setActive(true);
    }
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    if (e->type() == QEvent::ActivationChange) {
        updateWindowBorder();
    }
#endif
    QMainWindow::changeEvent(e);
}

#ifdef Q_OS_MACOS
void MainWindow::showEvent(QShowEvent *e) {
    QMainWindow::showEvent(e);
    applyMacTitleBar(this, m_dark);
    if (m_tabBar) {
        m_tabBar->setTitleBarInset(isFullScreen() ? 0 : 110);
    }
}
#endif

#ifdef Q_OS_WIN
bool MainWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result) {
    if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
        auto *msg = static_cast<MSG *>(message);
        if (msg->message == WM_NCCALCSIZE && msg->wParam == TRUE) {
            if (IsZoomed(msg->hwnd)) {
                auto *params = reinterpret_cast<NCCALCSIZE_PARAMS *>(msg->lParam);
                const int fx = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                const int fy = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                params->rgrc[0].left += fx;
                params->rgrc[0].top += fy;
                params->rgrc[0].right -= fx;
                params->rgrc[0].bottom -= fy;
            }
            *result = 0;
            return true;
        }
        if (msg->message == WM_NCHITTEST) {
            RECT rc{};
            GetWindowRect(msg->hwnd, &rc);
            const int x = GET_X_LPARAM(msg->lParam);
            const int y = GET_Y_LPARAM(msg->lParam);
            const qreal dpr = devicePixelRatioF();
            if (!IsZoomed(msg->hwnd)) {
                const int border = qRound(10 * dpr);
                const bool left = x >= rc.left && x < rc.left + border;
                const bool right = x < rc.right && x >= rc.right - border;
                const bool top = y >= rc.top && y < rc.top + border;
                const bool bottom = y < rc.bottom && y >= rc.bottom - border;
                if (top && left) { *result = HTTOPLEFT; return true; }
                if (top && right) { *result = HTTOPRIGHT; return true; }
                if (bottom && left) { *result = HTBOTTOMLEFT; return true; }
                if (bottom && right) { *result = HTBOTTOMRIGHT; return true; }
                if (left) { *result = HTLEFT; return true; }
                if (right) { *result = HTRIGHT; return true; }
                if (top) { *result = HTTOP; return true; }
                if (bottom) { *result = HTBOTTOM; return true; }
            }
            const QPoint globalLogical(qRound(x / dpr), qRound(y / dpr));
            if (m_tabBar && m_tabBar->isCaptionArea(globalLogical)) {
                *result = HTCAPTION;
                return true;
            }
        }
    }
    return QMainWindow::nativeEvent(eventType, message, result);
}
#endif

#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
namespace {

Qt::CursorShape cursorForEdges(Qt::Edges edges) {
    if (edges == (Qt::TopEdge | Qt::LeftEdge) || edges == (Qt::BottomEdge | Qt::RightEdge)) {
        return Qt::SizeFDiagCursor;
    }
    if (edges == (Qt::TopEdge | Qt::RightEdge) || edges == (Qt::BottomEdge | Qt::LeftEdge)) {
        return Qt::SizeBDiagCursor;
    }
    if (edges & (Qt::LeftEdge | Qt::RightEdge)) {
        return Qt::SizeHorCursor;
    }
    if (edges & (Qt::TopEdge | Qt::BottomEdge)) {
        return Qt::SizeVerCursor;
    }
    return Qt::ArrowCursor;
}

} // namespace

Qt::Edges MainWindow::resizeEdgesAt(const QPoint &localPos) const {
    if (isMaximized() || isFullScreen()) return {};
    constexpr int kMargin = 5;
    Qt::Edges edges;
    if (localPos.x() < kMargin) {
        edges |= Qt::LeftEdge;
    } else if (localPos.x() >= width() - kMargin) {
        edges |= Qt::RightEdge;
    }
    if (localPos.y() < kMargin) {
        edges |= Qt::TopEdge;
    } else if (localPos.y() >= height() - kMargin) {
        edges |= Qt::BottomEdge;
    }
    return edges;
}

void MainWindow::updateWindowBorder() {
    QWidget *central = centralWidget();
    if (!central || !central->layout()) return;
    const bool bordered = !isMaximized() && !isFullScreen();
    const int margin = bordered ? 1 : 0;
    central->layout()->setContentsMargins(margin, margin, margin, margin);
    if (bordered) {
        const bool active = isActiveWindow();
        const char *color = m_dark
            ? (active ? "#525a6a" : "#383e4a")
            : (active ? "#94a3b8" : "#cbd5e1");
        central->setStyleSheet(QStringLiteral("#tpCentral { background-color: %1; }").arg(QLatin1String(color)));
    } else {
        central->setStyleSheet(QStringLiteral("#tpCentral { background-color: transparent; }"));
    }
}

void MainWindow::updateResizeCursor(Qt::Edges edges) {
    if (edges == m_resizeEdges) return;
    m_resizeEdges = edges;
    if (edges == Qt::Edges{}) {
        if (m_resizeCursorActive) {
            QGuiApplication::restoreOverrideCursor();
            m_resizeCursorActive = false;
        }
    } else {
        const QCursor c(cursorForEdges(edges));
        if (m_resizeCursorActive) {
            QGuiApplication::changeOverrideCursor(c);
        } else {
            QGuiApplication::setOverrideCursor(c);
            m_resizeCursorActive = true;
        }
    }
}

bool MainWindow::event(QEvent *e) {
    switch (e->type()) {
    case QEvent::HoverMove: {
        if (QApplication::activePopupWidget() || QApplication::activeModalWidget() ||
            QApplication::mouseButtons() != Qt::NoButton) {
            updateResizeCursor({});
        } else {
            auto *he = static_cast<QHoverEvent *>(e);
            updateResizeCursor(resizeEdgesAt(he->position().toPoint()));
        }
        break;
    }
    case QEvent::HoverLeave:
    case QEvent::Leave:
    case QEvent::WindowDeactivate:
    case QEvent::Hide:
        updateResizeCursor({});
        break;
    default:
        break;
    }
    return QMainWindow::event(e);
}

bool MainWindow::eventFilter(QObject *obj, QEvent *e) {
    if (e->type() == QEvent::MouseButtonPress) {
        if (QApplication::activePopupWidget() || QApplication::activeModalWidget()) {
            return false;
        }
        auto *w = qobject_cast<QWidget *>(obj);
        if (!w || w->window() != this) {
            return false;
        }
        auto *me = static_cast<QMouseEvent *>(e);
        if (me->button() == Qt::LeftButton) {
            const QPoint localPos = mapFromGlobal(me->globalPosition().toPoint());
            const Qt::Edges edges = resizeEdgesAt(localPos);
            if (edges != Qt::Edges{}) {
                updateResizeCursor({});
                if (QWindow *wh = windowHandle()) {
                    if (wh->startSystemResize(edges)) {
                        return true;
                    }
                }
            }
        }
    }
    return QMainWindow::eventFilter(obj, e);
}
#endif

// --- default terminal suggestion (Linux) ---

#if defined(Q_OS_LINUX)
static bool plumTermIsDefaultTerminal() {
    const QString self = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
    const QString alt = QFileInfo(QStringLiteral("/usr/bin/x-terminal-emulator")).canonicalFilePath();
    return !self.isEmpty() && alt == self;
}
#endif

void MainWindow::showDefaultTerminalBannerIfNeeded() {
#if defined(Q_OS_LINUX)
    if (m_banner || !m_rootLayout) return;
    if (!qEnvironmentVariableIsEmpty("TP_SHOT") || !qEnvironmentVariableIsEmpty("TP_HEADLESS_EXIT")) return;
    if (!CoreBridge::settings().toObject().value(QStringLiteral("suggestDefaultTerminal")).toBool(true)) return;
    if (plumTermIsDefaultTerminal()) return;
    if (QStandardPaths::findExecutable(QStringLiteral("update-alternatives")).isEmpty()
        && !QFile::exists(QStringLiteral("/usr/bin/update-alternatives"))) return;

    auto *banner = new QFrame(this);
    m_banner = banner;
    banner->setObjectName(QStringLiteral("defaultTermBanner"));
    banner->setStyleSheet(QStringLiteral(
        "#defaultTermBanner { background:%1; border-bottom:1px solid %2; }"
        "#defaultTermBanner QLabel { color:%3; }"
        "#defaultTermBanner QPushButton { padding:3px 10px; border-radius:4px; border:1px solid %2; color:%3; background:transparent; }"
        "#defaultTermBanner QPushButton:hover { background:%2; }"
        "#defaultTermBanner QPushButton#primary { background:#8e4585; border-color:#8e4585; color:white; }"
        "#defaultTermBanner QPushButton#primary:hover { background:#a4529a; }")
        .arg(m_dark ? "#2a2433" : "#f1e9f5", m_dark ? "#4a3d57" : "#d8c6e2", m_dark ? "#e6e0ec" : "#2b2233"));
    auto *row = new QHBoxLayout(banner);
    row->setContentsMargins(12, 6, 8, 6);
    row->setSpacing(8);
    auto *label = new QLabel(tr("Make PlumTerm your default terminal?"), banner);
    auto *setBtn = new QPushButton(tr("Set as default"), banner);
    setBtn->setObjectName(QStringLiteral("primary"));
    auto *laterBtn = new QPushButton(tr("Not now"), banner);
    auto *neverBtn = new QPushButton(tr("Don't ask again"), banner);
    for (auto *b : {setBtn, laterBtn, neverBtn}) b->setCursor(Qt::PointingHandCursor);
    row->addWidget(label);
    row->addStretch(1);
    row->addWidget(setBtn);
    row->addWidget(laterBtn);
    row->addWidget(neverBtn);
    m_rootLayout->insertWidget(1, banner);  // between tab bar and terminals

    auto dismiss = [this] { if (m_banner) { m_banner->deleteLater(); m_banner = nullptr; } };
    connect(laterBtn, &QPushButton::clicked, this, dismiss);
    connect(neverBtn, &QPushButton::clicked, this, [dismiss] {
        CoreBridge::setSettings(QStringLiteral("{\"suggestDefaultTerminal\":false}"));
        dismiss();
    });
    connect(setBtn, &QPushButton::clicked, this, [this, label, setBtn, laterBtn, neverBtn, dismiss] {
        const QString self = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        setBtn->setEnabled(false);
        // x-terminal-emulator needs root: ask through polkit's graphical prompt.
        auto *proc = new QProcess(this);
        const QString script = QStringLiteral(
            "update-alternatives --install /usr/bin/x-terminal-emulator x-terminal-emulator \"$1\" 60 && "
            "update-alternatives --set x-terminal-emulator \"$1\"");
        connect(proc, &QProcess::finished, this, [=](int code, QProcess::ExitStatus st) {
            proc->deleteLater();
            if (st == QProcess::NormalExit && code == 0) {
                // Per-user settings: GNOME default terminal + xdg-terminal-exec list.
                QProcess::execute(QStringLiteral("gsettings"), {QStringLiteral("set"), QStringLiteral("org.gnome.desktop.default-applications.terminal"), QStringLiteral("exec"), self});
                QProcess::execute(QStringLiteral("gsettings"), {QStringLiteral("set"), QStringLiteral("org.gnome.desktop.default-applications.terminal"), QStringLiteral("exec-arg"), QStringLiteral("-e")});
                const QString cfg = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
                QFile f(cfg + QStringLiteral("/xdg-terminals.list"));
                if (QDir().mkpath(cfg) && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("plumterm.desktop\n");
                label->setText(tr("PlumTerm is now your default terminal."));
                setBtn->hide(); neverBtn->hide();
                laterBtn->setText(tr("Close"));
                QTimer::singleShot(4000, this, dismiss);
            } else {
                label->setText(tr("Could not set the default terminal (authorization cancelled or failed)."));
                setBtn->setEnabled(true);
            }
        });
        proc->start(QStringLiteral("pkexec"), {QStringLiteral("sh"), QStringLiteral("-c"), script, QStringLiteral("sh"), self});
    });
#endif
}
