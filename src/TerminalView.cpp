#include "TerminalView.h"

#include <QApplication>
#include <QClipboard>
#include <QMimeData>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QImage>
#include <QDateTime>
#include <QFontMetricsF>
#include <QInputMethodEvent>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPointer>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <QTimer>
#include <QWheelEvent>
#include <algorithm>
#include <utility>
#include <atomic>
#include <climits>
#include <cmath>

#include "CoreBridge.h"
#include "MenuStyle.h"

namespace {
constexpr int kPadLeft = 8;
constexpr int kPadTop = 4;

bool isWordChar(char32_t ch) {
    if (ch <= U' ') return false;
    return QChar::isLetterOrNumber(ch) || ch == U'_' || ch == U'-' || ch == U'.' || ch == U'/';
}

QString shellQuote(const QString &path) {
    static const QRegularExpression unsafe(QStringLiteral("[^A-Za-z0-9_@%+=:,./~-]"));
    if (!path.contains(unsafe)) return path;
    QString q = path;
    q.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + q + QLatin1Char('\'');
}

bool mimeHasImage(const QMimeData *mime) {
    if (!mime) return false;
    if (mime->hasImage()) return true;
    for (const QString &fmt : mime->formats()) {
        if (fmt.startsWith(QStringLiteral("image/"), Qt::CaseInsensitive)) return true;
    }
    return false;
}

QString saveMimeImageToTempPng(const QMimeData *mime, const QString &prefix) {
    if (!mime) return {};
    const qint64 ms = QDateTime::currentMSecsSinceEpoch();
    QString path = QDir::temp().filePath(QStringLiteral("%1-%2.png").arg(prefix).arg(ms));
    for (int n = 1; QFile::exists(path); ++n) {
        path = QDir::temp().filePath(QStringLiteral("%1-%2-%3.png").arg(prefix).arg(ms).arg(n));
    }

    // Preserve exact PNG bytes when the clipboard already carries image/png (e.g. Ubuntu screenshot).
    if (mime->hasFormat(QStringLiteral("image/png"))) {
        const QByteArray raw = mime->data(QStringLiteral("image/png"));
        if (raw.startsWith("\x89PNG\r\n\x1a\n")) {
            QFile f(path);
            if (f.open(QIODevice::WriteOnly)) {
                f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
                if (f.write(raw) == raw.size()) {
                    f.close();
                    return path;
                }
                f.close();
                QFile::remove(path);
            }
        }
    }

    QImage img = qvariant_cast<QImage>(mime->imageData());
    if (img.isNull() && mime == QApplication::clipboard()->mimeData()) {
        img = QApplication::clipboard()->image();
    }
    if (img.isNull()) {
        for (const QString &fmt : mime->formats()) {
            if (fmt.startsWith(QStringLiteral("image/"), Qt::CaseInsensitive)) {
                if (img.loadFromData(mime->data(fmt))) break;
            }
        }
    }
    if (!img.isNull() && img.save(path, "PNG")) {
        QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        return path;
    }
    return {};
}

bool appCanReadClipboardImage() {
#if defined(Q_OS_LINUX)
    const bool wayland = !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY")
        || qEnvironmentVariable("XDG_SESSION_TYPE").compare(QStringLiteral("wayland"), Qt::CaseInsensitive) == 0;
    if (wayland) {
        return !QStandardPaths::findExecutable(QStringLiteral("wl-paste")).isEmpty();
    }
    return !QStandardPaths::findExecutable(QStringLiteral("xclip")).isEmpty();
#else
    return true;
#endif
}

#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifier kLinkModifier = Qt::ControlModifier;  // Cmd
#else
constexpr Qt::KeyboardModifier kLinkModifier = Qt::ControlModifier;
#endif
}  // namespace

// Lives from spawn until the PTY's exit callback. The view detaches by nulling `view`; the exit callback frees it.
struct TerminalView::Ctx {
    QPointer<TerminalView> view;
};

TerminalView::TerminalView(bool dark, QWidget *parent) : QWidget(parent), m_dark(dark) {
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_InputMethodEnabled, true);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
    setMouseTracking(true);
    setCursor(Qt::IBeamCursor);
    setAcceptDrops(true);

#ifdef Q_OS_MACOS
    m_font.setFamilies({QStringLiteral("Menlo"), QStringLiteral("SF Mono"), QStringLiteral("Monaco")});
#elif defined(Q_OS_WIN)
    m_font.setFamilies({QStringLiteral("Cascadia Mono"), QStringLiteral("Cascadia Code"), QStringLiteral("Consolas"), QStringLiteral("Courier New")});
#else
    m_font.setFamilies({QStringLiteral("JetBrains Mono"), QStringLiteral("Ubuntu Mono"), QStringLiteral("DejaVu Sans Mono"), QStringLiteral("Monospace")});
#endif
    m_font.setStyleHint(QFont::Monospace);
    m_font.setFixedPitch(true);
    m_font.setPixelSize(13);
    updateMetrics();

    m_screen.setReplyCallback([this](const QByteArray &reply) { writePty(reply); });
    m_screen.setTitleCallback([this](const QString &t) { emit titleChanged(t); });
    m_screen.setCwdCallback([this](const QString &c) {
        m_oscCwd = c;
        emit cwdChanged(c);
    });
    m_screen.setBellCallback([this] {
        emit bell();
        if (m_beepOnBell) QApplication::beep();
    });
    m_screen.setNotifyCallback([this] { emit attentionRequested(); });

    m_blinkTimer.setInterval(530);
    connect(&m_blinkTimer, &QTimer::timeout, this, [this] {
        if (!hasFocus() || m_scrollOffset != 0) return;
        m_cursorBlinkOn = !m_cursorBlinkOn;
        const int cr = m_screen.cursorRow(), cc = m_screen.cursorCol();
        const QRect curRect(int(kPadLeft + cc * m_cellW) - 1, int(kPadTop + cr * m_cellH) - 1, int(m_cellW * 2) + 2, int(m_cellH) + 2);
        update(curRect);
    });
}

TerminalView::~TerminalView() {
    if (m_ctx) m_ctx->view = nullptr;  // exit callback frees ctx
    if (m_pty) tp_pty_kill(m_pty);
}

// ---- PTY wiring --------------------------------------------------------------------------------------------------------

void TerminalView::start(const QString &cwd) {
    m_pendingCwd = cwd.isEmpty() ? QDir::homePath() : cwd;
    m_startRequested = true;
    recalculateGridSize();
}

void TerminalView::spawnIfReady() {
    if (!m_startRequested || m_pty != 0) return;
    m_startRequested = false;
    m_ctx = new Ctx{QPointer<TerminalView>(this)};
    m_pty = tp_pty_spawn(m_pendingCwd.toUtf8().constData(), quint16(m_screen.cols()), quint16(m_screen.rows()),
                         &TerminalView::onData, &TerminalView::onExit, m_ctx);
    if (!m_pty) {
        delete m_ctx;
        m_ctx = nullptr;
        emit exited();
        return;
    }
    if (!m_startupInput.isEmpty()) setStartupInput(m_startupInput);
}

void TerminalView::setStartupInput(const QByteArray &b) {
    m_startupInput = b;
    if (!m_pty) return;  // spawnIfReady() sends it
    writePty(m_startupInput);
    m_startupInput.clear();
    if (m_aiRestorePending) m_aiRestoreSince.start();
}

void TerminalView::restoreAiSession(const QString &command) {
    m_aiCommand = m_lastTypedCommand = command;
    m_aiRestorePending = true;
    setStartupInput(command.toUtf8() + '\n');
}

QString TerminalView::aiRestoreCommand(bool refresh) {
    if (!refresh) return m_aiCommand;
    QString live = m_pty ? CoreBridge::ptyAiRestoreCommand(m_pty) : QString();
#ifdef Q_OS_WIN
    // No foreground process group to inspect: fall back to the command that was typed.
    static const QRegularExpression aiTool(QStringLiteral("^(claude|codex|agy|opencode)(\\s|$)"));
    if (hasForegroundProcess() && aiTool.match(m_lastTypedCommand).hasMatch()) live = m_lastTypedCommand;
#endif
    // A restored command may not have run yet (tab never shown, tool still starting): don't forget it.
    const bool starting = m_aiRestorePending && (!m_aiRestoreSince.isValid() || m_aiRestoreSince.elapsed() < 30000);
    if (!live.isEmpty()) {
        m_aiCommand = live;
        m_aiRestorePending = false;
    } else if (!starting) {
        m_aiCommand.clear();
        m_aiRestorePending = false;
    }
    return m_aiCommand;
}

// Reader thread -> GUI thread.
void TerminalView::onData(void *user, uint64_t, const uint8_t *data, size_t len) {
    auto *ctx = static_cast<Ctx *>(user);
    QPointer<TerminalView> v = ctx->view;
    if (!v) return;
    const QByteArray bytes(reinterpret_cast<const char *>(data), qsizetype(len));
    QMetaObject::invokeMethod(v.data(), [v, bytes] { if (v) v->feedOutput(bytes); }, Qt::QueuedConnection);
}

void TerminalView::onExit(void *user, uint64_t) {
    auto *ctx = static_cast<Ctx *>(user);
    QPointer<TerminalView> v = ctx->view;
    delete ctx;
    if (!v) return;
    QMetaObject::invokeMethod(v.data(), [v] {
        if (!v) return;
        v->m_pty = 0;
        v->m_ctx = nullptr;
        v->feedOutput(QByteArrayLiteral("\r\n\x1b[90m[Process completed - Press Enter to restart shell]\x1b[0m\r\n"));
        emit v->exited();
    }, Qt::QueuedConnection);
}

void TerminalView::trackTypedInput(const QByteArray &bytes) {
    if (m_screen.usingAlternateScreen()) { m_lineBuf.clear(); m_lineDirty = false; return; }
    const QString text = QString::fromUtf8(bytes);
    if (!m_promptValid && !text.isEmpty()) {
        // First input of a new line: the cursor row currently holds just the prompt.
        m_promptText = lineText(m_screen.scrollbackCount() + m_screen.cursorRow());
        while (m_promptText.endsWith(QLatin1Char(' '))) m_promptText.chop(1);
        m_promptText += QLatin1Char(' ');
        m_promptValid = true;
    }
    for (const QChar ch : text) {
        const ushort c = ch.unicode();
        if (c == '\r' || c == '\n') {
            QString onScreen;
            if (m_lineDirty && m_promptValid) {
                // History recall / completion was used: read the edited command back off the screen.
                const int row = m_screen.scrollbackCount() + m_screen.cursorRow();
                QString t = lineText(row);
                while (t.endsWith(QLatin1Char(' '))) t.chop(1);
                if (t.size() > m_promptText.size() && t.startsWith(m_promptText)) onScreen = t.mid(m_promptText.size()).trimmed();
            }
            if (!onScreen.isEmpty()) {
                if (onScreen != QLatin1String("exit") && onScreen != QLatin1String("clear")) m_lastTypedCommand = onScreen;
            } else if (m_lineDirty) {
                // Screen read failed (wrapped line, right prompt...): fall back to the shell history file,
                // which lags behind for shells that only write it when a command finishes.
                QPointer<TerminalView> self(this);
                QTimer::singleShot(400, this, [self] {
                    if (!self) return;
                    const QString c = CoreBridge::lastShellCommand().trimmed();
                    if (!c.isEmpty() && c != QLatin1String("exit") && c != QLatin1String("clear")) self->m_lastTypedCommand = c;
                });
            } else {
                const QString c = m_lineBuf.trimmed();
                if (!c.isEmpty() && c != QLatin1String("exit") && c != QLatin1String("clear")) m_lastTypedCommand = c;
            }
            m_lineBuf.clear(); m_lineDirty = false; m_promptValid = false;
        } else if (c == 0x7f || c == 0x08) {
            if (!m_lineBuf.isEmpty()) m_lineBuf.chop(1);
        } else if (c == 0x15 || c == 0x03 || c == 0x04) {   // ^U, ^C, ^D
            m_lineBuf.clear(); m_lineDirty = false;
            if (c != 0x15) m_promptValid = false;  // ^C/^D redraw the prompt
        } else if (c == 0x1b || c == '\t' || c < 0x20) {     // escapes (arrows), tab, other control keys
            m_lineDirty = true;
            if (c == 0x1b) return;  // swallow the rest of the escape sequence
        } else {
            m_lineBuf.append(ch);
        }
    }
}

void TerminalView::sendInput(const QByteArray &bytes) {
    m_inputUndo.reset();  // input we don't model (AI bar, task buttons, mouse reports...)
    writePty(bytes);
}

void TerminalView::sendTyped(const QByteArray &bytes) {
    const QString s = QString::fromUtf8(bytes);
    const bool printable = std::all_of(s.begin(), s.end(), [](QChar c) { return c >= QLatin1Char(' ') && c != QChar(0x7f); });
    if (m_screen.usingAlternateScreen()) m_inputUndo.reset();  // full-screen apps: keys are commands
    else if (bytes == "\x7f") m_inputUndo.backspace();
    else if (printable && !s.isEmpty()) m_inputUndo.type(s);
    else m_inputUndo.reset();
    trackTypedInput(bytes);
    writePty(bytes);
}

void TerminalView::sendPaste(const QString &text) {
    const bool bracketed = m_screen.bracketedPaste();
    // Unbracketed newlines run commands and tabs complete, so those can't be erased afterwards.
    const bool undoable = !m_screen.usingAlternateScreen() && std::all_of(text.begin(), text.end(), [bracketed](QChar c) {
        return (c >= QLatin1Char(' ') && c != QChar(0x7f)) || (bracketed && (c == QLatin1Char('\r') || c == QLatin1Char('\t')));
    });
    if (undoable) m_inputUndo.paste(text); else m_inputUndo.reset();
    QByteArray payload = text.toUtf8();
    if (bracketed) {
        payload.prepend("\x1b[200~");
        payload.append("\x1b[201~");
        m_lineDirty = true;
    } else {
        trackTypedInput(payload);
    }
    writePty(payload);
}

void TerminalView::applyUndoStep(const InputUndo::Step &step) {
    if (step.erase == 0 && step.insert.isEmpty()) return;
    if ((step.insert.contains(QLatin1Char('\r')) || step.insert.contains(QLatin1Char('\t'))) && !m_screen.bracketedPaste()) {
        m_inputUndo.reset();  // can't re-send safely without bracketed paste
        return;
    }
    m_scrollOffset = 0;
    m_hasSelection = false;
    QByteArray bytes = QByteArray(step.erase, '\x7f') + step.insert.toUtf8();
    if (step.paste && m_screen.bracketedPaste()) {
        bytes = "\x1b[200~" + bytes + "\x1b[201~";
        m_lineDirty = true;
    } else {
        trackTypedInput(bytes);
    }
    writePty(bytes);
    update();
}

void TerminalView::undoInput() {
    if (!m_screen.usingAlternateScreen()) applyUndoStep(m_inputUndo.undo());
}

void TerminalView::redoInput() {
    if (!m_screen.usingAlternateScreen()) applyUndoStep(m_inputUndo.redo());
}

void TerminalView::writePty(const QByteArray &bytes) {
    if (m_pty && !bytes.isEmpty()) tp_pty_write(m_pty, reinterpret_cast<const uint8_t *>(bytes.constData()), size_t(bytes.size()));
}

bool TerminalView::hasForegroundProcess() const {
    return m_pty && CoreBridge::ptyHasForegroundProcess(m_pty);
}

QString TerminalView::currentDirectory() const {
    if (!m_oscCwd.isEmpty()) return m_oscCwd;
    if (m_pty) {
        const QString c = CoreBridge::ptyCwd(m_pty);
        if (!c.isEmpty()) return c;
    }
    return m_pendingCwd;
}

void TerminalView::feedOutput(const QByteArray &bytes) {
    const int oldSb = m_screen.scrollbackCount();
    m_screen.feed(bytes);
    const int newSb = m_screen.scrollbackCount();
    if (m_scrollOffset > 0) m_scrollOffset = std::clamp(m_scrollOffset + (newSb - oldSb), 0, newSb);
    emit output(bytes);
    update();
}

// ---- Geometry / metrics -----------------------------------------------------------------------------------------------

void TerminalView::updateMetrics() {
    QFontMetricsF fm(m_font);
    m_cellW = std::max(4.0, fm.horizontalAdvance(QLatin1Char('M')));
    m_cellH = std::max(8.0, std::ceil(fm.height() + 2.0));
    m_ascent = std::ceil(fm.ascent()) + 1.0;
}

void TerminalView::setTermFont(const QFont &font) {
    m_font = font;
    m_font.setFixedPitch(true);
    updateMetrics();
    recalculateGridSize();
    update();
}

void TerminalView::setDark(bool dark) {
    if (m_dark == dark) return;
    m_dark = dark;
    update();
}

void TerminalView::recalculateGridSize() {
    if (width() < 20 || height() < 20) return;
    const int availW = std::max(16, width() - kPadLeft - 4);
    const int availH = std::max(16, height() - kPadTop - 2);
    const int c = std::max(2, int(std::floor(availW / m_cellW)));
    const int r = std::max(1, int(std::floor(availH / m_cellH)));
    if (c != m_screen.cols() || r != m_screen.rows()) {
        m_screen.resize(c, r);
        m_scrollOffset = std::clamp(m_scrollOffset, 0, m_screen.scrollbackCount());
        if (m_pty) tp_pty_resize(m_pty, quint16(c), quint16(r));
    }
    spawnIfReady();
}

void TerminalView::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    recalculateGridSize();
}

QPoint TerminalView::pixelToCell(const QPointF &pos) const {
    const int col = std::clamp(int(std::floor((pos.x() - kPadLeft) / m_cellW)), 0, m_screen.cols());
    const int visRow = std::clamp(int(std::floor((pos.y() - kPadTop) / m_cellH)), 0, m_screen.rows() - 1);
    const int lineIdx = std::clamp(m_screen.scrollbackCount() - m_scrollOffset + visRow, 0, m_screen.totalLines() - 1);
    return QPoint(col, lineIdx);
}

bool TerminalView::isCellSelected(int lineIdx, int col) const {
    if (!m_hasSelection) return false;
    QPoint s = m_selAnchor, e = m_selActive;
    if (s.y() > e.y() || (s.y() == e.y() && s.x() > e.x())) std::swap(s, e);
    if (lineIdx < s.y() || lineIdx > e.y()) return false;
    if (s.y() == e.y()) return col >= s.x() && col < e.x();
    if (lineIdx == s.y()) return col >= s.x();
    if (lineIdx == e.y()) return col < e.x();
    return true;
}

// ---- Painting ---------------------------------------------------------------------------------------------------------

void TerminalView::paintEvent(QPaintEvent *) {
    QPainter p(this);
    const QColor themeBg = m_dark ? QColor(0x1e, 0x1f, 0x22) : QColor(0xff, 0xff, 0xff);
    const QColor defaultBg = m_bgOverride.isValid() ? m_bgOverride : themeBg;
    const QColor defaultFg = m_dark ? QColor(0xdf, 0xe1, 0xe5) : QColor(0x1f, 0x23, 0x28);
    const QColor selBg = m_dark ? QColor(0x2e, 0x43, 0x6e) : QColor(0xad, 0xd6, 0xff);

    p.fillRect(rect(), defaultBg);
    p.setFont(m_font);

    const int rows = m_screen.rows();
    const int cols = m_screen.cols();
    const int baseLine = m_screen.scrollbackCount() - m_scrollOffset;

    QFont normalFont = m_font, boldFont = m_font, italicFont = m_font, boldItalicFont = m_font;
    boldFont.setBold(true);
    italicFont.setItalic(true);
    boldItalicFont.setBold(true);
    boldItalicFont.setItalic(true);

    auto bgOf = [&](const TerminalScreen::Cell &cell, int lineIdx, int c) {
        const bool inv = (cell.flags & TerminalScreen::Inverse) != 0;
        return isCellSelected(lineIdx, c) ? selBg
               : inv ? TerminalScreen::resolveColor(cell.fg, m_dark, true)
                     : TerminalScreen::resolveColor(cell.bg, m_dark, false);
    };

    for (int r = 0; r < rows; ++r) {
        const int lineIdx = baseLine + r;
        if (lineIdx < 0 || lineIdx >= m_screen.totalLines()) continue;
        const TerminalScreen::Line &ln = m_screen.lineAt(lineIdx);
        const qreal y = kPadTop + r * m_cellH;

        // 1. backgrounds + selection, merged into runs
        for (int c = 0; c < cols && c < ln.cells.size(); ++c) {
            const QColor bg = bgOf(ln.cells[c], lineIdx, c);
            if (bg == themeBg) continue;  // cells with the default background show the widget fill
            int span = 1;
            while (c + span < cols && c + span < ln.cells.size() && bgOf(ln.cells[c + span], lineIdx, c + span) == bg) ++span;
            p.fillRect(QRectF(kPadLeft + c * m_cellW, y, span * m_cellW, m_cellH), bg);
            c += span - 1;
        }

        // 2. glyphs + decorations batched into runs
        uint8_t curFontStyle = 0xff;
        for (int c = 0; c < cols && c < ln.cells.size();) {
            const TerminalScreen::Cell &cell = ln.cells[c];
            if (cell.ch == 0 || cell.ch == U' ' || (cell.flags & TerminalScreen::Hidden)) {
                if ((cell.flags & (TerminalScreen::Underline | TerminalScreen::Strikethrough)) && cell.ch == U' ') {
                    const bool inv = (cell.flags & TerminalScreen::Inverse) != 0;
                    p.setPen(inv ? TerminalScreen::resolveColor(cell.bg, m_dark, false)
                                 : TerminalScreen::resolveColor(cell.fg, m_dark, true));
                    const qreal x = kPadLeft + c * m_cellW;
                    if (cell.flags & TerminalScreen::Underline)
                        p.drawLine(QPointF(x, y + m_ascent + 2.0), QPointF(x + m_cellW, y + m_ascent + 2.0));
                    if (cell.flags & TerminalScreen::Strikethrough)
                        p.drawLine(QPointF(x, y + m_cellH * 0.5), QPointF(x + m_cellW, y + m_cellH * 0.5));
                }
                ++c;
                continue;
            }

            // Wide character (takes 2 cells, e.g. emoji or CJK)
            if (cell.flags & TerminalScreen::Wide) {
                const uint8_t fstyle = cell.flags & (TerminalScreen::Bold | TerminalScreen::Italic);
                if (fstyle != curFontStyle) {
                    curFontStyle = fstyle;
                    p.setFont(fstyle == (TerminalScreen::Bold | TerminalScreen::Italic) ? boldItalicFont
                              : fstyle == TerminalScreen::Bold ? boldFont
                              : fstyle == TerminalScreen::Italic ? italicFont : normalFont);
                }
                const bool inv = (cell.flags & TerminalScreen::Inverse) != 0;
                QColor fg = inv ? TerminalScreen::resolveColor(cell.bg, m_dark, false)
                                : TerminalScreen::resolveColor(cell.fg, m_dark, true);
                if ((cell.flags & TerminalScreen::Bold) && cell.fg.kind == TerminalScreen::ColorKind::Indexed && cell.fg.index < 8 && !inv) {
                    TerminalScreen::ColorSpec bright = cell.fg;
                    bright.index += 8;
                    fg = TerminalScreen::resolveColor(bright, m_dark, true);
                }
                if (cell.flags & TerminalScreen::Dim) fg.setAlpha(155);
                p.setPen(fg);

                const qreal x = kPadLeft + c * m_cellW;
                p.drawText(QPointF(x, y + m_ascent), QString::fromUcs4(&cell.ch, 1));
                if (cell.flags & TerminalScreen::Underline)
                    p.drawLine(QPointF(x, y + m_ascent + 2.0), QPointF(x + 2 * m_cellW, y + m_ascent + 2.0));
                if (cell.flags & TerminalScreen::Strikethrough)
                    p.drawLine(QPointF(x, y + m_cellH * 0.5), QPointF(x + 2 * m_cellW, y + m_cellH * 0.5));
                c += 2;
                continue;
            }

            // Standard 1-cell glyph: gather run of consecutive cells with matching style
            const uint8_t fstyle = cell.flags & (TerminalScreen::Bold | TerminalScreen::Italic);
            if (fstyle != curFontStyle) {
                curFontStyle = fstyle;
                p.setFont(fstyle == (TerminalScreen::Bold | TerminalScreen::Italic) ? boldItalicFont
                          : fstyle == TerminalScreen::Bold ? boldFont
                          : fstyle == TerminalScreen::Italic ? italicFont : normalFont);
            }

            const bool inv = (cell.flags & TerminalScreen::Inverse) != 0;
            QColor fg = inv ? TerminalScreen::resolveColor(cell.bg, m_dark, false)
                            : TerminalScreen::resolveColor(cell.fg, m_dark, true);
            if ((cell.flags & TerminalScreen::Bold) && cell.fg.kind == TerminalScreen::ColorKind::Indexed && cell.fg.index < 8 && !inv) {
                TerminalScreen::ColorSpec bright = cell.fg;
                bright.index += 8;
                fg = TerminalScreen::resolveColor(bright, m_dark, true);
            }
            if (cell.flags & TerminalScreen::Dim) fg.setAlpha(155);
            p.setPen(fg);

            const int startC = c;
            QVector<char32_t> runChars;
            bool hasUnderline = false;
            bool hasStrikethrough = false;

            while (c < cols && c < ln.cells.size()) {
                const auto &nextCell = ln.cells[c];
                if (nextCell.ch == 0 || nextCell.ch == U' ' || (nextCell.flags & (TerminalScreen::Wide | TerminalScreen::Hidden))) break;
                const uint8_t nextFstyle = nextCell.flags & (TerminalScreen::Bold | TerminalScreen::Italic);
                if (nextFstyle != fstyle) break;

                const bool nextInv = (nextCell.flags & TerminalScreen::Inverse) != 0;
                QColor nextFg = nextInv ? TerminalScreen::resolveColor(nextCell.bg, m_dark, false)
                                        : TerminalScreen::resolveColor(nextCell.fg, m_dark, true);
                if ((nextCell.flags & TerminalScreen::Bold) && nextCell.fg.kind == TerminalScreen::ColorKind::Indexed && nextCell.fg.index < 8 && !nextInv) {
                    TerminalScreen::ColorSpec b = nextCell.fg;
                    b.index += 8;
                    nextFg = TerminalScreen::resolveColor(b, m_dark, true);
                }
                if (nextCell.flags & TerminalScreen::Dim) nextFg.setAlpha(155);
                if (nextFg != fg) break;

                if (nextCell.flags & TerminalScreen::Underline) hasUnderline = true;
                if (nextCell.flags & TerminalScreen::Strikethrough) hasStrikethrough = true;

                runChars.append(nextCell.ch);
                ++c;
            }

            const qreal runX = kPadLeft + startC * m_cellW;
            const QString runStr = QString::fromUcs4(runChars.constData(), runChars.size());
            p.drawText(QPointF(runX, y + m_ascent), runStr);

            if (hasUnderline) {
                for (int i = 0; i < runChars.size(); ++i) {
                    if (ln.cells[startC + i].flags & TerminalScreen::Underline) {
                        const qreal ux = kPadLeft + (startC + i) * m_cellW;
                        p.drawLine(QPointF(ux, y + m_ascent + 2.0), QPointF(ux + m_cellW, y + m_ascent + 2.0));
                    }
                }
            }
            if (hasStrikethrough) {
                for (int i = 0; i < runChars.size(); ++i) {
                    if (ln.cells[startC + i].flags & TerminalScreen::Strikethrough) {
                        const qreal sx = kPadLeft + (startC + i) * m_cellW;
                        p.drawLine(QPointF(sx, y + m_cellH * 0.5), QPointF(sx + m_cellW, y + m_cellH * 0.5));
                    }
                }
            }
        }
    }

    // 3. cursor
    if (m_scrollOffset == 0 && m_screen.cursorVisible()) {
        const int cr = m_screen.cursorRow(), cc = m_screen.cursorCol();
        if (cr >= 0 && cr < rows && cc >= 0 && cc < cols) {
            const TerminalScreen::Line &ln = m_screen.gridRow(cr);
            const TerminalScreen::Cell cell = (cc < ln.cells.size()) ? ln.cells[cc] : TerminalScreen::Cell{};
            const int cw = (cell.flags & TerminalScreen::Wide) ? 2 : 1;
            const QRectF cur(kPadLeft + cc * m_cellW, kPadTop + cr * m_cellH, cw * m_cellW, m_cellH);
            if (hasFocus()) {
                if (m_cursorBlinkOn) {
                    p.fillRect(cur, defaultFg);
                    if (cell.ch != 0 && cell.ch != U' ') {
                        p.setFont(normalFont);
                        p.setPen(defaultBg);
                        p.drawText(QPointF(cur.left(), cur.top() + m_ascent), QString::fromUcs4(&cell.ch, 1));
                    }
                }
            } else {
                p.setPen(QPen(defaultFg, 1.0));
                p.drawRect(cur.adjusted(0.5, 0.5, -0.5, -0.5));
            }
        }
    }

    // 4. scrollback thumb
    const int sb = m_screen.scrollbackCount();
    if (sb > 0 && m_scrollOffset > 0) {
        const qreal total = sb + rows;
        const qreal thumbH = std::max(20.0, (rows / total) * height());
        const qreal frac = qreal(sb - m_scrollOffset) / qreal(sb);
        p.fillRect(QRectF(width() - 4.0, frac * (height() - thumbH), 3.0, thumbH), QColor(128, 134, 144, 140));
    }
}

// ---- Focus ------------------------------------------------------------------------------------------------------------

bool TerminalView::focusNextPrevChild(bool) { return false; }  // keep Tab for shell completion

void TerminalView::focusInEvent(QFocusEvent *e) {
    QWidget::focusInEvent(e);
    m_cursorBlinkOn = true;
    m_blinkTimer.start();
    emit activated();
    update();
}

void TerminalView::focusOutEvent(QFocusEvent *e) {
    QWidget::focusOutEvent(e);
    refreshLinkCursor(false);  // the key release may go elsewhere (Cmd+Tab)
    m_blinkTimer.stop();
    m_cursorBlinkOn = true;
    update();
}

// ---- Clipboard / selection --------------------------------------------------------------------------------------------

QString TerminalView::selectedText() const {
    return m_hasSelection ? m_screen.extractText(m_selAnchor, m_selActive) : QString();
}

void TerminalView::copySelection() {
    if (!m_hasSelection) return;
    const QString text = m_screen.extractText(m_selAnchor, m_selActive, true);
    if (!text.isEmpty()) QApplication::clipboard()->setText(text);
}

void TerminalView::pasteClipboard() {
    const QMimeData *mime = QApplication::clipboard()->mimeData();
    QString text = QApplication::clipboard()->text();
    if (text.isEmpty()) {
        if (mime && mime->hasUrls()) {
            QStringList parts;
            for (const QUrl &u : mime->urls()) {
                parts << shellQuote(u.isLocalFile() ? u.toLocalFile() : u.toString());
            }
            text = parts.join(QLatin1Char(' '));
        } else if (mimeHasImage(mime)) {
            // If a foreground CLI app (agy, Claude Code, etc.) is running and the OS has the
            // clipboard tool it expects, forward Ctrl+V so the app reads the clipboard natively.
            // Otherwise (e.g. Linux without xclip/wl-clipboard, or an idle shell), save the
            // clipboard image via Qt to a temp PNG and paste its file path instead.
            if (hasForegroundProcess() && appCanReadClipboardImage()) {
                m_scrollOffset = 0;
                sendInput(QByteArrayLiteral("\x16"));
                return;
            }
            const QString path = saveMimeImageToTempPng(mime, QStringLiteral("plumterm-paste"));
            if (path.isEmpty()) return;
            text = shellQuote(path);
        }
    }
    if (text.isEmpty()) return;
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    text.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    m_scrollOffset = 0;
    sendPaste(text);
}

void TerminalView::selectAllText() {
    m_hasSelection = true;
    m_selAnchor = QPoint(0, 0);
    m_selActive = QPoint(m_screen.cols(), std::max(0, m_screen.totalLines() - 1));
    update();
}

void TerminalView::clearTerminal() {
    m_screen.clearBuffer();
    m_scrollOffset = 0;
    m_hasSelection = false;
    update();
}

// ---- Keyboard ---------------------------------------------------------------------------------------------------------

QByteArray TerminalView::encodeKey(QKeyEvent *e) const {
    const int key = e->key();
    const Qt::KeyboardModifiers mods = e->modifiers();
    const bool shift = mods & Qt::ShiftModifier;
    const bool alt = mods & Qt::AltModifier;
#ifdef Q_OS_MACOS
    const bool ctrl = (mods & Qt::MetaModifier) != 0;  // physical Control is Meta on macOS in Qt Cocoa
#else
    const bool ctrl = (mods & Qt::ControlModifier) != 0;
#endif
    const int xtermMod = 1 + (shift ? 1 : 0) + (alt ? 2 : 0) + (ctrl ? 4 : 0);
    auto csiCursor = [&](char f) -> QByteArray {
        if (xtermMod > 1) return QStringLiteral("\x1b[1;%1%2").arg(xtermMod).arg(QLatin1Char(f)).toLatin1();
        if (m_screen.applicationCursorKeys()) return QByteArray("\x1bO") + f;
        return QByteArray("\x1b[") + f;
    };
    auto csiTilde = [&](int code) -> QByteArray {
        if (xtermMod > 1) return QStringLiteral("\x1b[%1;%2~").arg(code).arg(xtermMod).toLatin1();
        return QStringLiteral("\x1b[%1~").arg(code).toLatin1();
    };
    auto fKey = [&](char f, const char *plain) -> QByteArray {
        return xtermMod > 1 ? QStringLiteral("\x1b[1;%1%2").arg(xtermMod).arg(QLatin1Char(f)).toLatin1() : QByteArray(plain);
    };

    switch (key) {
    case Qt::Key_Up:        return csiCursor('A');
    case Qt::Key_Down:      return csiCursor('B');
    case Qt::Key_Right:     return csiCursor('C');
    case Qt::Key_Left:      return csiCursor('D');
    case Qt::Key_Home:      return csiCursor('H');
    case Qt::Key_End:       return csiCursor('F');
    case Qt::Key_Insert:    return csiTilde(2);
    case Qt::Key_Delete:    return csiTilde(3);
    case Qt::Key_PageUp:    return csiTilde(5);
    case Qt::Key_PageDown:  return csiTilde(6);
    case Qt::Key_F1:        return fKey('P', "\x1bOP");
    case Qt::Key_F2:        return fKey('Q', "\x1bOQ");
    case Qt::Key_F3:        return fKey('R', "\x1bOR");
    case Qt::Key_F4:        return fKey('S', "\x1bOS");
    case Qt::Key_F5:        return csiTilde(15);
    case Qt::Key_F6:        return csiTilde(17);
    case Qt::Key_F7:        return csiTilde(18);
    case Qt::Key_F8:        return csiTilde(19);
    case Qt::Key_F9:        return csiTilde(20);
    case Qt::Key_F10:       return csiTilde(21);
    case Qt::Key_F11:       return csiTilde(23);
    case Qt::Key_F12:       return csiTilde(24);
    case Qt::Key_Tab:       return shift ? QByteArrayLiteral("\x1b[Z") : QByteArrayLiteral("\t");
    case Qt::Key_Backtab:   return QByteArrayLiteral("\x1b[Z");
    case Qt::Key_Return:
    case Qt::Key_Enter:     return shift ? QByteArrayLiteral("\n") : alt ? QByteArrayLiteral("\x1b\r") : QByteArrayLiteral("\r");
    case Qt::Key_Backspace: return alt ? QByteArrayLiteral("\x1b\x7f") : QByteArrayLiteral("\x7f");
    case Qt::Key_Escape:    return QByteArrayLiteral("\x1b");
    default: break;
    }

    if (ctrl) {
        if (key >= Qt::Key_A && key <= Qt::Key_Z) {
            const char ch = char(key - Qt::Key_A + 1);
            return alt ? (QByteArray("\x1b") + ch) : QByteArray(1, ch);
        }
        switch (key) {
        case Qt::Key_Space:
        case Qt::Key_2:            return QByteArray(1, '\x00');
        case Qt::Key_BracketLeft:  return QByteArray(1, '\x1b');
        case Qt::Key_Backslash:    return QByteArray(1, '\x1c');
        case Qt::Key_BracketRight: return QByteArray(1, '\x1d');
        case Qt::Key_6:
        case Qt::Key_AsciiCircum:  return QByteArray(1, '\x1e');
        case Qt::Key_Minus:
        case Qt::Key_Underscore:   return QByteArray(1, '\x1f');
        default: break;
        }
    }

    const QString text = e->text();
    if (!text.isEmpty()) {
        if (alt && text.size() == 1 && text[0].unicode() >= 0x20 && text[0].unicode() < 0x7f)
            return QByteArray("\x1b") + text.toUtf8();
        return text.toUtf8();
    }
    return {};
}

void TerminalView::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Control) refreshLinkCursor(true);  // Cmd on macOS
    if (!isRunning()) {
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter || e->key() == Qt::Key_C || e->key() == Qt::Key_Space) {
            m_inputUndo.reset();
            start(m_pendingCwd.isEmpty() ? QDir::homePath() : m_pendingCwd);
            e->accept();
            return;
        }
    }

    const Qt::KeyboardModifiers mods = e->modifiers();
#ifndef Q_OS_MACOS
    if ((mods & Qt::ControlModifier) && !(mods & (Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier))) {
        if (e->key() == Qt::Key_C && m_hasSelection) {
            copySelection();
            e->accept();
            return;
        }
        if (e->key() == Qt::Key_V) {
            pasteClipboard();
            e->accept();
            return;
        }
    }
#endif
#ifdef Q_OS_MACOS
    const bool cmd = (mods & Qt::ControlModifier) != 0;
#else
    const bool cmd = (mods & Qt::ControlModifier) && (mods & Qt::ShiftModifier);
#endif
    if (cmd) {
        if (e->key() == Qt::Key_C && !(mods & Qt::ShiftModifier)) {
            if (m_hasSelection) { copySelection(); e->accept(); return; }
        } else if (e->key() == Qt::Key_C) {
            copySelection(); e->accept(); return;
        } else if (e->key() == Qt::Key_V) {
            pasteClipboard(); e->accept(); return;
        } else if (e->key() == Qt::Key_A) {
            selectAllText(); e->accept(); return;
        } else if (e->key() == Qt::Key_K) {
            clearTerminal(); e->accept(); return;
        }
#ifdef Q_OS_MACOS
        else if (e->key() == Qt::Key_Z) {
            if (mods & Qt::ShiftModifier) redoInput(); else undoInput();
            e->accept(); return;
        }
#else
        // Ctrl+Z must stay SIGTSTP, so undo/redo are Ctrl+Shift+Z / Ctrl+Shift+Y.
        else if (e->key() == Qt::Key_Z) { undoInput(); e->accept(); return; }
        else if (e->key() == Qt::Key_Y) { redoInput(); e->accept(); return; }
#endif
#ifdef Q_OS_MACOS
        // Cmd+Left/Right/Backspace/Enter edit the shell line like the Electron app did.
        if (!(mods & (Qt::ShiftModifier | Qt::AltModifier | Qt::MetaModifier))) {
            QByteArray seq;
            switch (e->key()) {
            case Qt::Key_Left:      seq = "\x01"; break;  // beginning of line
            case Qt::Key_Right:     seq = "\x05"; break;  // end of line
            case Qt::Key_Backspace: seq = "\x15"; break;  // clear to line start
            case Qt::Key_Return:
            case Qt::Key_Enter:     seq = "\n"; break;
            case Qt::Key_End:       m_scrollOffset = 0; update(); e->accept(); return;
            default: break;
            }
            if (!seq.isEmpty()) { m_scrollOffset = 0; sendInput(seq); e->accept(); return; }
        }
        QWidget::keyPressEvent(e);  // other Cmd+key bubble up to window shortcuts
        return;
#endif
    }
#ifdef Q_OS_MACOS
    // Option+Left/Right/Delete move by word (ESC b / ESC f / ESC d); Option+Backspace is ESC DEL (encodeKey).
    if ((mods & Qt::AltModifier) && !(mods & (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier))) {
        QByteArray seq;
        if (e->key() == Qt::Key_Left) seq = "\x1b" "b";
        else if (e->key() == Qt::Key_Right) seq = "\x1b" "f";
        else if (e->key() == Qt::Key_Delete) seq = "\x1b" "d";
        if (!seq.isEmpty()) { m_scrollOffset = 0; sendInput(seq); e->accept(); return; }
    }
#endif

    if ((mods & Qt::ShiftModifier) && !m_screen.usingAlternateScreen()) {
        const int page = std::max(1, m_screen.rows() - 1);
        if (e->key() == Qt::Key_PageUp || e->key() == Qt::Key_PageDown) {
            const int d = e->key() == Qt::Key_PageUp ? page : -page;
            m_scrollOffset = std::clamp(m_scrollOffset + d, 0, m_screen.scrollbackCount());
            update();
            e->accept();
            return;
        }
    }

    const QByteArray bytes = encodeKey(e);
    if (!bytes.isEmpty()) {
        m_scrollOffset = 0;
        m_hasSelection = false;
        sendTyped(bytes);
        update();
        e->accept();
        return;
    }
    QWidget::keyPressEvent(e);
}

void TerminalView::inputMethodEvent(QInputMethodEvent *e) {
    const QString commit = e->commitString();
    if (!commit.isEmpty()) {
        m_scrollOffset = 0;
        m_hasSelection = false;
        sendTyped(commit.toUtf8());
        update();
    }
    e->accept();
}

QVariant TerminalView::inputMethodQuery(Qt::InputMethodQuery query) const {
    if (query == Qt::ImCursorRectangle)
        return QRect(int(kPadLeft + m_screen.cursorCol() * m_cellW), int(kPadTop + m_screen.cursorRow() * m_cellH),
                     int(m_cellW), int(m_cellH));
    return QWidget::inputMethodQuery(query);
}

// ---- Mouse ------------------------------------------------------------------------------------------------------------

QString TerminalView::urlUnder(const QPointF &pos) const {
    const QPoint cell = pixelToCell(pos);
    QList<int> map;
    const QString line = lineText(cell.y(), &map);
    int unit = 0;
    while (unit < map.size() && map[unit] < cell.x()) ++unit;
    if (unit >= map.size() || map[unit] != cell.x()) return {};
    return urlAt(line, unit);
}

bool TerminalView::appWantsMouse(Qt::KeyboardModifiers mods) const {
    // Scrolled back, the rows on screen are not the app's.
    return m_screen.mouseTracking() && !(mods & Qt::ShiftModifier) && m_scrollOffset == 0;
}

void TerminalView::reportMouse(int button, const QPointF &pos, Qt::KeyboardModifiers mods, bool release) {
    const int col = std::clamp(int((pos.x() - kPadLeft) / m_cellW) + 1, 1, m_screen.cols());
    const int row = std::clamp(int((pos.y() - kPadTop) / m_cellH) + 1, 1, m_screen.rows());
    m_appCell = QPoint(col, row);
    if (release && !m_screen.mouseSgr()) button = 3;  // the old encoding does not say which button
    if (mods & Qt::ShiftModifier) button |= 4;
    if (mods & Qt::AltModifier)   button |= 8;
#ifdef Q_OS_MACOS
    if (mods & Qt::MetaModifier)  button |= 16;
#else
    if (mods & Qt::ControlModifier) button |= 16;
#endif
    const QByteArray seq = m_screen.mouseSgr()
        ? QStringLiteral("\x1b[<%1;%2;%3%4").arg(button).arg(col).arg(row).arg(QLatin1Char(release ? 'm' : 'M')).toLatin1()
        : QByteArrayLiteral("\x1b[M") + char(32 + button) + char(32 + std::min(col, 223)) + char(32 + std::min(row, 223));
    emit mouseReported(seq);
    sendInput(seq);
}

void TerminalView::mousePressEvent(QMouseEvent *e) {
    setFocus(Qt::MouseFocusReason);
    emit activated();
    if (e->button() == Qt::LeftButton) {
        if (e->modifiers() & kLinkModifier) {
            const QString url = urlUnder(e->position());
            if (!url.isEmpty()) {
                QDesktopServices::openUrl(QUrl(url));
                e->accept();
                return;
            }
        }
    }
    // The right button keeps its menu.
    if ((e->button() == Qt::LeftButton || e->button() == Qt::MiddleButton) && appWantsMouse(e->modifiers())) {
        m_selecting = false;
        if (std::exchange(m_hasSelection, false)) update();
        m_appButton = e->button();
        reportMouse(m_appButton == Qt::LeftButton ? 0 : 1, e->position(), e->modifiers());
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton) {
        if (m_lastDoubleClickMs && QDateTime::currentMSecsSinceEpoch() - m_lastDoubleClickMs <= QApplication::doubleClickInterval()) {
            // Triple-click: select the whole line.
            m_lastDoubleClickMs = 0;
            const int y = pixelToCell(e->position()).y();
            m_selAnchor = QPoint(0, y);
            m_selActive = QPoint(m_screen.cols(), y);
            m_hasSelection = true;
            m_selecting = false;
            update();
            e->accept();
            return;
        }
        m_selecting = true;
        m_hasSelection = false;
        m_selAnchor = pixelToCell(e->position());
        m_selActive = m_selAnchor;
        update();
    }
    e->accept();
}

void TerminalView::mouseMoveEvent(QMouseEvent *e) {
    if (m_appButton != Qt::NoButton || (e->buttons() == Qt::NoButton && m_screen.mouseMoveTracking() && appWantsMouse(e->modifiers()))) {
        const QPoint before = m_appCell;
        const QPoint cell(std::clamp(int((e->position().x() - kPadLeft) / m_cellW) + 1, 1, m_screen.cols()),
                          std::clamp(int((e->position().y() - kPadTop) / m_cellH) + 1, 1, m_screen.rows()));
        if (cell != before && m_screen.mouseDragTracking()) {
            reportMouse(32 + (m_appButton == Qt::LeftButton ? 0 : m_appButton == Qt::MiddleButton ? 1 : 3), e->position(), e->modifiers());
        }
        if (m_appButton != Qt::NoButton) return;
    }
    if (m_selecting && (e->buttons() & Qt::LeftButton)) {
        const QPoint pt = pixelToCell(e->position());
        if (pt != m_selActive) {
            m_selActive = pt;
            m_hasSelection = (m_selAnchor != m_selActive);
            update();
        }
        return;
    }
    updateLinkCursor(e->position(), e->modifiers() & kLinkModifier);
}

void TerminalView::updateLinkCursor(const QPointF &pos, bool linkModifier) {
    const bool overLink = linkModifier && !urlUnder(pos).isEmpty();
    setCursor(overLink ? Qt::PointingHandCursor : Qt::IBeamCursor);
}

// The modifier can go down or up while the mouse is still.
void TerminalView::refreshLinkCursor(bool linkModifier) {
    if (underMouse()) updateLinkCursor(mapFromGlobal(QPointF(QCursor::pos())), linkModifier);
}

void TerminalView::keyReleaseEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Control) refreshLinkCursor(false);
    QWidget::keyReleaseEvent(e);
}

void TerminalView::mouseReleaseEvent(QMouseEvent *e) {
    if (m_appButton != Qt::NoButton && e->button() == m_appButton) {
        const int button = std::exchange(m_appButton, Qt::NoButton) == Qt::LeftButton ? 0 : 1;
        if (m_screen.mouseTracking()) reportMouse(button, e->position(), e->modifiers(), true);
        return;
    }
    if (e->button() == Qt::LeftButton) m_selecting = false;
}

void TerminalView::mouseDoubleClickEvent(QMouseEvent *e) {
    if (appWantsMouse(e->modifiers())) return mousePressEvent(e);  // to the app, a second press
    if (e->button() != Qt::LeftButton) return;
    m_lastDoubleClickMs = QDateTime::currentMSecsSinceEpoch();
    const QPoint cell = pixelToCell(e->position());
    const TerminalScreen::Line &ln = m_screen.lineAt(cell.y());
    if (ln.cells.isEmpty()) return;
    const int col = std::clamp(cell.x(), 0, int(ln.cells.size()) - 1);
    int left = col, right = col;
    if (isWordChar(ln.cells[col].ch)) {
        while (left > 0 && isWordChar(ln.cells[left - 1].ch)) --left;
        while (right + 1 < ln.cells.size() && isWordChar(ln.cells[right + 1].ch)) ++right;
    }
    ++right;
    m_selAnchor = QPoint(left, cell.y());
    m_selActive = QPoint(right, cell.y());
    m_hasSelection = (m_selAnchor != m_selActive);
    update();
}

void TerminalView::wheelEvent(QWheelEvent *e) {
    // Momentum/queued wheel events can arrive after the cursor moved onto another pane or window;
    // only scroll when the cursor is really over this view's window.
    if (QWidget *under = QApplication::widgetAt(e->globalPosition().toPoint())) {
        if (under->window() != window()) { e->ignore(); return; }
    }
    const qreal dy = !e->pixelDelta().isNull() ? e->pixelDelta().y() : (e->angleDelta().y() / 8.0);
    m_wheelCarry += dy;
    const int stepLines = int(m_wheelCarry / m_cellH);
    if (stepLines == 0) { e->accept(); return; }
    m_wheelCarry -= stepLines * m_cellH;

    if (m_screen.mouseTracking()) {
        const int count = std::min(10, std::abs(stepLines));
        for (int i = 0; i < count; ++i) reportMouse(stepLines > 0 ? 64 : 65, e->position(), e->modifiers());
    } else if (m_screen.usingAlternateScreen() && m_screen.alternateScroll()) {
        const bool app = m_screen.applicationCursorKeys();
        const QByteArray seq = stepLines > 0 ? (app ? QByteArrayLiteral("\x1bOA") : QByteArrayLiteral("\x1b[A"))
                                             : (app ? QByteArrayLiteral("\x1bOB") : QByteArrayLiteral("\x1b[B"));
        const int count = std::min(10, std::abs(stepLines));
        for (int i = 0; i < count; ++i) sendInput(seq);
    } else if (!m_screen.usingAlternateScreen()) {
        m_scrollOffset = std::clamp(m_scrollOffset + stepLines, 0, m_screen.scrollbackCount());
        update();
    }
    e->accept();
}

void TerminalView::contextMenuEvent(QContextMenuEvent *e) {
    setFocus(Qt::MouseFocusReason);
    emit activated();

    QMenu menu(this);
    MenuStyle::apply(&menu, m_dark);

    auto *copyAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kCopy, m_dark), tr("Copy\t⌘C"), this, &TerminalView::copySelection);
    copyAct->setEnabled(m_hasSelection);

    auto *pasteAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kPaste, m_dark), tr("Paste\t⌘V"), this, &TerminalView::pasteClipboard);
    const QMimeData *cbMime = QApplication::clipboard()->mimeData();
    const bool canPaste = !QApplication::clipboard()->text().isEmpty()
        || (cbMime && (cbMime->hasUrls() || mimeHasImage(cbMime)));
    pasteAct->setEnabled(canPaste);

    menu.addSeparator();

    menu.addAction(MenuStyle::makeIcon(MenuIcons::kSelectAll, m_dark), tr("Select All\t⌘A"), this, &TerminalView::selectAllText);
    menu.addAction(MenuStyle::makeIcon(MenuIcons::kClear, m_dark), tr("Clear Terminal\t⌘K"), this, &TerminalView::clearTerminal);

    menu.addSeparator();

    auto *splitRightAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitRight, m_dark), tr("Split Right\t⌘⇧R"));
    connect(splitRightAct, &QAction::triggered, this, [this] { emit splitRequested(true); });

    auto *splitDownAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitDown, m_dark), tr("Split Down\t⌘⇧D"));
    connect(splitDownAct, &QAction::triggered, this, [this] { emit splitRequested(false); });

    menu.exec(e->globalPos());
}

void TerminalView::dragEnterEvent(QDragEnterEvent *e) {
    const QMimeData *m = e->mimeData();
    if (m->hasUrls() || mimeHasImage(m) || m->hasText()) e->acceptProposedAction();
}

// Like other terminals: dropped files insert their (shell-quoted) paths; raw image data is saved to a temp PNG first.
void TerminalView::dropEvent(QDropEvent *e) {
    const QMimeData *m = e->mimeData();
    QStringList parts;
    if (m->hasUrls()) {
        for (const QUrl &u : m->urls()) parts << shellQuote(u.isLocalFile() ? u.toLocalFile() : u.toString());
    } else if (mimeHasImage(m)) {
        const QString path = saveMimeImageToTempPng(m, QStringLiteral("plumterm-drop"));
        if (!path.isEmpty()) parts << shellQuote(path);
    } else if (m->hasText()) {
        parts << m->text();
    }
    if (parts.isEmpty()) return;
    QString text = parts.join(QLatin1Char(' ')) + QLatin1Char(' ');
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\r"));
    text.replace(QLatin1Char('\n'), QLatin1Char('\r'));
    m_scrollOffset = 0;
    setFocus();
    sendPaste(text);
    e->acceptProposedAction();
}

// ---- Search / text helpers --------------------------------------------------------------------------------------------

QString TerminalView::lineText(int lineIdx, QList<int> *colOfUnit) const {
    if (colOfUnit) colOfUnit->clear();
    if (lineIdx < 0 || lineIdx >= m_screen.totalLines()) return {};
    const TerminalScreen::Line &ln = m_screen.lineAt(lineIdx);
    QString out;
    bool prevWide = false;
    for (int c = 0; c < ln.cells.size() && c < m_screen.cols(); ++c) {
        const auto &cell = ln.cells[c];
        if (cell.ch == 0 && prevWide) { prevWide = false; continue; }  // continuation of a wide glyph
        prevWide = (cell.flags & TerminalScreen::Wide) != 0;
        const QString s = cell.ch == 0 ? QStringLiteral(" ") : QString::fromUcs4(&cell.ch, 1);
        out += s;
        if (colOfUnit) for (int i = 0; i < s.size(); ++i) colOfUnit->append(c);
    }
    return out;
}

QString TerminalView::urlAt(const QString &line, int col, int *startUnit, int *endUnit) {
    static const QRegularExpression re(QStringLiteral(R"((?:https?|ftp|file)://[^\s<>"'`]+)"));
    auto it = re.globalMatch(line);
    while (it.hasNext()) {
        const auto m = it.next();
        int end = int(m.capturedEnd());
        while (end > m.capturedStart() && QStringLiteral(".,;:!?)]}").contains(line[end - 1])) --end;  // trailing punctuation
        if (col >= m.capturedStart() && col < end) {
            if (startUnit) *startUnit = int(m.capturedStart());
            if (endUnit) *endUnit = end;
            return line.mid(int(m.capturedStart()), end - int(m.capturedStart()));
        }
    }
    return {};
}

void TerminalView::scrollToLine(int lineIdx) {
    const int sb = m_screen.scrollbackCount();
    const int base = sb - m_scrollOffset;
    if (lineIdx < base) m_scrollOffset = sb - lineIdx;
    else if (lineIdx >= base + m_screen.rows()) m_scrollOffset = sb - (lineIdx - m_screen.rows() + 1);
    m_scrollOffset = std::clamp(m_scrollOffset, 0, sb);
}

bool TerminalView::find(const QString &needle, bool backward, Qt::CaseSensitivity cs) {
    if (needle.isEmpty()) return false;
    const int total = m_screen.totalLines();
    QPoint s = m_selAnchor, e = m_selActive;
    if (s.y() > e.y() || (s.y() == e.y() && s.x() > e.x())) std::swap(s, e);

    // search position as (line, unit index) in that line's text
    int line = backward ? total - 1 : 0;
    int fromCol = backward ? INT_MAX : 0;
    if (m_hasSelection) {
        line = backward ? s.y() : e.y();
        fromCol = backward ? s.x() : e.x();
    }

    for (int n = 0; n <= total; ++n) {  // one extra pass so the starting line is rescanned after wrapping
        QList<int> map;
        const QString text = lineText(line, &map);
        int hit = -1;
        if (!backward) {
            int unit = 0;
            while (unit < map.size() && map[unit] < fromCol) ++unit;
            hit = text.indexOf(needle, unit, cs);
        } else {
            int limit = text.size();  // matches must start before the previous selection
            if (fromCol != INT_MAX) {
                limit = 0;
                while (limit < map.size() && map[limit] < fromCol) ++limit;
            }
            hit = limit > 0 ? text.lastIndexOf(needle, limit - 1, cs) : -1;
        }
        if (hit >= 0) {
            const int lastUnit = hit + int(needle.size()) - 1;
            const int endCol = map[lastUnit] + 1 + (m_screen.lineAt(line).cells[map[lastUnit]].flags & TerminalScreen::Wide ? 1 : 0);
            m_selAnchor = QPoint(map[hit], line);
            m_selActive = QPoint(endCol, line);
            m_hasSelection = true;
            scrollToLine(line);
            update();
            return true;
        }
        line += backward ? -1 : 1;
        if (line < 0) line = total - 1;
        if (line >= total) line = 0;
        fromCol = backward ? INT_MAX : 0;
    }
    return false;
}
