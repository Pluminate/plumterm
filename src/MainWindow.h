#pragma once
#include <QHash>
#include <QMainWindow>
#include <QPointer>
#include <QSplitter>
#include <QStackedWidget>

class QVBoxLayout;
class TabBar;
class TerminalPane;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget *parent = nullptr);
    ~MainWindow() override;

    TerminalPane *activePane() const { return m_activePane; }
    void newTab(const QString &cwd = {});
    void newWindow(const QString &cwd = {});
    void duplicateTab(int id);
    void closeTab(int id);
    void closeActiveTab();
    void closeOtherTabs(int keepId);
    void closeAllTabs();
    void splitActivePane(bool right);
    void splitPaneAt(int index, bool right);
    void closeActivePane();
    void moveActivePane(Qt::Edge side);
    void rerunLastCommand();
    void openSettings();
    bool restoreSession();
    // Linux: show a dismissible banner offering to make PlumTerm the default terminal.
    void showDefaultTerminalBannerIfNeeded();
    void saveSession();
    // Periodically persist the session so a kill/reboot (no closeEvent) doesn't lose it.
    void startAutosave();
    bool restoreWindowGeometry();
    void saveWindowGeometry() const;

    TerminalPane *createPane(const QString &cwd, QWidget *parent);

protected:
    void keyPressEvent(QKeyEvent *e) override;
    void closeEvent(QCloseEvent *e) override;
    void changeEvent(QEvent *e) override;
#ifdef Q_OS_MACOS
    void showEvent(QShowEvent *e) override;
#elif defined(Q_OS_WIN)
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
#else
    bool event(QEvent *e) override;
    bool eventFilter(QObject *obj, QEvent *e) override;
#endif

private:
    struct TabInfo {
        int id;
        QWidget *container = nullptr;
        QList<QPointer<TerminalPane>> panes;
    };

    void setActivePane(TerminalPane *pane);
    void updateTabAttention(TerminalPane *pane);
    void updateTabAttention(const TabInfo &tab);
    void removePane(TerminalPane *pane);
    // Pane under the cursor during a move drag, and the edge nearest to it.
    TerminalPane *dropTargetAt(TerminalPane *source, const QPoint &globalPos, Qt::Edge *edge);
    void showDropGuide(TerminalPane *source, const QPoint &globalPos);
    void dropPane(TerminalPane *source, const QPoint &globalPos);
    void focusPane(TerminalPane *pane);
    bool confirmClose();
    int currentTabIndex() const;
    TabInfo *currentTabInfo();
    TabInfo *tabInfoForId(int id);
    void setupShortcuts();
    void setupMenuBar();
    void applyTheme(bool dark);
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    Qt::Edges resizeEdgesAt(const QPoint &localPos) const;
    void updateResizeCursor(Qt::Edges edges);
    void updateWindowBorder();
#endif

    TabBar *m_tabBar = nullptr;
    QStackedWidget *m_stack = nullptr;
    QWidget *m_banner = nullptr;
    QVBoxLayout *m_rootLayout = nullptr;
    QList<TabInfo> m_tabs;
    QPointer<TerminalPane> m_activePane;
    QPointer<QWidget> m_dropGuide;
    QPointer<QMenu> m_chevronMenu;
    bool m_dark = true;
#if !defined(Q_OS_MACOS) && !defined(Q_OS_WIN)
    Qt::Edges m_resizeEdges;
    bool m_resizeCursorActive = false;
#endif
};
