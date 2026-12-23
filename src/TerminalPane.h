#pragma once
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QWidget>

class AskAiBar;
class PaneHeader;
class SearchBar;
class TaskBar;
class TaskOutputDialog;
class TerminalView;

class TerminalPane : public QWidget {
    Q_OBJECT
public:
    explicit TerminalPane(const QString &cwd = {}, QWidget *parent = nullptr);

    TerminalView *view() const { return m_view; }
    PaneHeader *header() const { return m_header; }
    SearchBar *searchBar() const { return m_searchBar; }
    AskAiBar *aiBar() const { return m_aiBar; }
    TaskBar *taskBar() const { return m_taskBar; }
    QString currentDirectory() const;

    void setActive(bool active);
    void setDark(bool dark);
    bool isActive() const { return m_isActive; }
    // Set when the program asks for the user; cleared when the pane is activated.
    void setAttention(bool on);
    bool needsAttention() const { return m_attention; }

    void runLastCommand();
    void rerunLastTypedCommand();  // Cmd+R: last command typed in this terminal, else the project run command
    QString getProjectRunCommand(const QString &cwd = QString()) const;
    QString projectRunCommand() const;
    void showRunContextMenu(const QPoint &globalPos);
    void toggleSearch();
    void toggleAi();
    void toggleTask();
    void runBackgroundTask(const QString &cmd);
    void showTaskOutput();
    void stopBackgroundTask();
    void openCommitDialog();

signals:
    void activated(TerminalPane *pane);
    void splitRequested(TerminalPane *pane, bool right);
    void closeRequested(TerminalPane *pane);
    void moveRequested(TerminalPane *pane, Qt::Edge side);
    void moveDragged(TerminalPane *pane, const QPoint &globalPos);
    void moveDropped(TerminalPane *pane, const QPoint &globalPos);
    void newTabRequested();
    void attentionRequested(TerminalPane *pane);
    void attentionChanged(TerminalPane *pane);

protected:
    void mousePressEvent(QMouseEvent *e) override;
    void changeEvent(QEvent *e) override;

private:
    void runCommandInTerminal(const QString &cmd);

    PaneHeader *m_header = nullptr;
    SearchBar *m_searchBar = nullptr;
    AskAiBar *m_aiBar = nullptr;
    TaskBar *m_taskBar = nullptr;
    TerminalView *m_view = nullptr;
    bool m_isActive = false;
    bool m_attention = false;

    QProcess *m_bgProcess = nullptr;
    QString m_bgCommand;
    QString m_bgOutput;
    int m_bgExitCode = 0;
    bool m_bgRunning = false;
    QPointer<TaskOutputDialog> m_taskDialog;
    QPointer<QTimer> m_rerunTimer;
};
