#pragma once
#include <cstdint>
#include <QElapsedTimer>
#include <QFont>
#include <QPoint>
#include <QTimer>
#include <QWidget>

#include "InputUndo.h"
#include "TerminalScreen.h"

// One terminal: a TerminalScreen painted by QPainter, wired to a Rust PTY session through CoreBridge.
// PTY callbacks arrive on a reader thread and are re-posted to the GUI thread.
class TerminalView : public QWidget {
    Q_OBJECT
public:
    explicit TerminalView(bool dark = true, QWidget *parent = nullptr);
    ~TerminalView() override;

    // Spawn the shell in `cwd` (empty = home). The PTY is created as soon as the widget has a usable size.
    void start(const QString &cwd = {});
    // Text typed into the shell right after it starts (used for `plumterm -e cmd`).
    void setStartupInput(const QByteArray &b);  // sent now if the shell has already spawned
    // Re-open an AI CLI session saved by aiRestoreCommand(). Call before the PTY has spawned.
    void restoreAiSession(const QString &command);
    // Command that would bring back the AI session open in this terminal (empty if none).
    // `refresh` false returns the last answer without looking at the process (it may be dying at logout).
    QString aiRestoreCommand(bool refresh = true);
    bool isRunning() const { return m_pty != 0; }
    bool hasForegroundProcess() const;

    TerminalScreen &screen() { return m_screen; }
    const TerminalScreen &screen() const { return m_screen; }
    int cols() const { return m_screen.cols(); }
    int rows() const { return m_screen.rows(); }

    void feedOutput(const QByteArray &bytes);  // PTY output (also usable without a PTY, e.g. tests)
    void sendInput(const QByteArray &bytes);   // bytes typed/pasted by the user -> PTY
    QByteArray encodeKey(QKeyEvent *e) const;

    void setDark(bool dark);
    void setTermFont(const QFont &font);
    void setBeepOnBell(bool on) { m_beepOnBell = on; }
    void setBackground(const QColor &bg) { m_bgOverride = bg; update(); }  // invalid = theme default
    QString currentDirectory() const;  // shell's cwd from the OS process, empty if unknown
    void copySelection();
    void pasteClipboard();
    void undoInput();  // erase the last typed run or paste
    void redoInput();
    void selectAllText();
    void clearTerminal();
    bool hasSelection() const { return m_hasSelection; }
    QString selectedText() const;
    int scrollOffset() const { return m_scrollOffset; }
    // Last command line the user submitted with Enter in this terminal (empty if none yet).
    QString lastTypedCommand() const { return m_lastTypedCommand; }

    // Search scrollback + screen; selects and scrolls to the match. Wraps around once.
    bool find(const QString &needle, bool backward = false, Qt::CaseSensitivity cs = Qt::CaseInsensitive);

    // Plain text of one line (history + grid index). colOfUnit (optional) maps each UTF-16 unit to its column.
    QString lineText(int lineIdx, QList<int> *colOfUnit = nullptr) const;
    // URL covering `col` in `line`, or empty.
    static QString urlAt(const QString &line, int col, int *startUnit = nullptr, int *endUnit = nullptr);

signals:
    void mouseReported(const QByteArray &sequence);  // a click, drag or wheel step went to the app
    void titleChanged(const QString &title);
    void cwdChanged(const QString &cwd);
    void bell();
    void attentionRequested();  // bell or notification escape from the program
    void exited();
    void output(const QByteArray &bytes);  // raw PTY output, for mirroring
    void activated();
    void splitRequested(bool right);

protected:
    void paintEvent(QPaintEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void keyReleaseEvent(QKeyEvent *e) override;
    void inputMethodEvent(QInputMethodEvent *e) override;
    QVariant inputMethodQuery(Qt::InputMethodQuery query) const override;
    bool focusNextPrevChild(bool next) override;
    void focusInEvent(QFocusEvent *e) override;
    void focusOutEvent(QFocusEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseDoubleClickEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void dragEnterEvent(QDragEnterEvent *e) override;
    void dropEvent(QDropEvent *e) override;

private:
    void updateLinkCursor(const QPointF &pos, bool linkModifier);
    void refreshLinkCursor(bool linkModifier);

    struct Ctx;  // heap state handed to the PTY callbacks
    static void onData(void *user, uint64_t id, const uint8_t *data, size_t len);
    static void onExit(void *user, uint64_t id);

    void updateMetrics();
    void recalculateGridSize();
    void spawnIfReady();
    QPoint pixelToCell(const QPointF &pos) const;
    // Whether the app in the terminal gets this click. Shift keeps it for selecting text here.
    bool appWantsMouse(Qt::KeyboardModifiers mods) const;
    void reportMouse(int button, const QPointF &pos, Qt::KeyboardModifiers mods, bool release = false);
    bool isCellSelected(int lineIdx, int col) const;
    QString urlUnder(const QPointF &pos) const;
    void scrollToLine(int lineIdx);

    TerminalScreen m_screen;
    QFont m_font;
    qreal m_cellW = 8.0, m_cellH = 16.0, m_ascent = 12.0;

    bool m_dark = true;
    bool m_beepOnBell = true;
    QColor m_bgOverride;
    bool m_cursorBlinkOn = true;
    QTimer m_blinkTimer;

    QString m_pendingCwd;
    QByteArray m_startupInput;
    QString m_aiCommand;
    bool m_aiRestorePending = false;  // restored command not yet seen running
    QElapsedTimer m_aiRestoreSince;   // started when that command is sent to the shell
    QString m_oscCwd;
    bool m_startRequested = false;
    uint64_t m_pty = 0;
    Ctx *m_ctx = nullptr;

    int m_scrollOffset = 0;  // 0 = live; >0 = lines scrolled back
    qreal m_wheelCarry = 0.0;

    void trackTypedInput(const QByteArray &bytes);
    void sendTyped(const QByteArray &bytes);  // keyboard/IME input, recorded for undo
    void sendPaste(const QString &text);      // pasted/dropped text ('\r' newlines), recorded for undo
    void writePty(const QByteArray &bytes);
    void applyUndoStep(const InputUndo::Step &step);
    InputUndo m_inputUndo;
    QString m_lineBuf;
    bool m_lineDirty = false;  // line was edited with keys we don't model (history recall, tab completion...)
    QString m_lastTypedCommand;
    QString m_promptText;  // cursor-row text when the current line started (the prompt)
    bool m_promptValid = false;

    bool m_selecting = false;
    Qt::MouseButton m_appButton = Qt::NoButton;  // held down, and reported to the app
    QPoint m_appCell;                            // last position reported to it
    bool m_hasSelection = false;
    qint64 m_lastDoubleClickMs = 0;   // for triple-click (select whole line)
    QPoint m_selAnchor, m_selActive;  // x = col, y = line index in [0, totalLines)
};
