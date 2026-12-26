#pragma once
#include <QFrame>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPoint>
#include <QPointer>
#include <QSplitter>
#include "PaneSplitter.h"
#include <QList>
#include <QVector>
#include <QTimer>
#include <QToolButton>

class TerminalView;
class QMenu;

// Header status bar above each terminal pane:
// [📁 folder] [Pluminate] [⎇ branch] [+ins -del]  ---spacer---  [✨ AI] [⚙ Task] [▶ Run]
class PaneHeader : public QFrame {
    Q_OBJECT
public:
    explicit PaneHeader(TerminalView *view, QWidget *parent = nullptr);

    void setActive(bool active);
    void setMovable(bool movable);  // show the move grip (only useful with 2+ panes)
    void setDark(bool dark);
    void updateStatus();
    void setTaskStatus(bool running, const QString &command, int exitCode = 0);

signals:
    void splitRequested(bool right);
    void moveRequested(Qt::Edge side);
    // Drag of the move grip, in global coordinates.
    void moveDragged(const QPoint &globalPos);
    void moveDropped(const QPoint &globalPos);
    void closeRequested();
    void runRequested();
    void runContextMenuRequested(const QPoint &globalPos);
    void aiRequested();
    void taskRequested();
    void taskIndicatorClicked();
    void searchRequested();
    void commitRequested();

protected:
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void enterEvent(QEnterEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    bool eventFilter(QObject *obj, QEvent *ev) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    void updateResizeCursor();
    QString displayTitle() const;
    void refreshTitle();
    void updateTitleVisibility();
    void placeTitle();
    void beginTitleEdit();
    void commitTitleEdit();
    void onTerminalTitle(const QString &raw);
    void showFolderMenu(const QPoint &globalPos);
    void openInPluminate();
    void showBranchMenu(const QPoint &globalPos);
    void addCommitAction(QMenu &menu);
    void showDiffMenu(const QPoint &globalPos);

    // Header-drag resizing: moves the splitter handles adjacent to this pane.
    // The axis is locked on the first dominant movement so only one divider
    // moves per drag (horizontal or vertical, never both).
    QVector<QPointer<SplitHandle>> m_dragHandles;
    QPointer<SplitHandle> m_activeHandle;
    QPoint m_dragStart;

    TerminalView *m_view = nullptr;
    QLabel *m_grip = nullptr;
    bool m_moving = false;
    QLabel *m_folderLabel = nullptr;
    QToolButton *m_titleBtn = nullptr;
    QLineEdit *m_titleEdit = nullptr;
    QString m_customTitle;   // user-set name (wins over everything)
    QString m_titleKey;      // last rendered title/theme state
    QString m_autoTitle;     // AI session name from the terminal title
    bool m_multiPane = false;
    QToolButton *m_pluminateBtn = nullptr;
    QToolButton *m_branchBtn = nullptr;
    QLabel *m_statsLabel = nullptr;
    QToolButton *m_aiBtn = nullptr;
    QToolButton *m_taskBtn = nullptr;
    QToolButton *m_taskIndicatorBtn = nullptr;
    QToolButton *m_runBtn = nullptr;

    QTimer m_pollTimer;
    QTimer m_taskDismissTimer;   // auto-hides a finished task indicator
    bool m_taskFinished = false;
    QString m_lastCwd;
    QString m_lastBranch;
    bool m_isActive = false;
    bool m_dark = true;
    bool m_polling = false;
};
