#include "PaneHeader.h"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QMessageBox>
#include <QPushButton>
#include <QUrl>
#include <QDir>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonObject>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QRegularExpression>
#include <QtConcurrent>
#include <algorithm>
#include "CoreBridge.h"
#include "TerminalView.h"

#include "CommitDialog.h"
#include "DiffViewerDialog.h"
#include "MenuStyle.h"

namespace {

QIcon createTerminalConsoleIcon() {
    auto makePix = [](const QColor &color) {
        QPixmap pix(48, 48);
        pix.fill(Qt::transparent);
        QPainter p(&pix);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.scale(2.0, 2.0); // 24x24 logical viewport

        // Window border
        p.setPen(QPen(color, 1.8));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(QRectF(2.5, 3.5, 19, 17), 2.5, 2.5);

        // Header divider line
        p.drawLine(QPointF(2.5, 8.5), QPointF(21.5, 8.5));

        // Prompt '>'
        QPainterPath prompt;
        prompt.moveTo(6.0, 11.5);
        prompt.lineTo(9.5, 14.0);
        prompt.lineTo(6.0, 16.5);
        p.setPen(QPen(color, 2.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawPath(prompt);

        // Cursor '_'
        p.drawLine(QPointF(11.5, 16.5), QPointF(16.5, 16.5));
        p.end();
        return pix;
    };

    QIcon icon;
    icon.addPixmap(makePix(QColor(0x94, 0xa3, 0xb8)), QIcon::Normal);
    icon.addPixmap(makePix(QColor(0x38, 0xbd, 0xf8)), QIcon::Active);
    icon.addPixmap(makePix(QColor(0x38, 0xbd, 0xf8)), QIcon::Selected);
    return icon;
}

} // namespace

PaneHeader::PaneHeader(TerminalView *view, QWidget *parent)
    : QFrame(parent), m_view(view) {
    setObjectName(QStringLiteral("paneHeader"));
    setFixedHeight(28);
    setMouseTracking(true);  // refresh the resize cursor if splits change under the pointer

    auto *layout = new QHBoxLayout(this);
    layout->setContentsMargins(8, 2, 8, 2);
    layout->setSpacing(8);

    m_grip = new QLabel(QStringLiteral("⠿"), this);
    m_grip->setCursor(Qt::OpenHandCursor);
    m_grip->setToolTip(QStringLiteral("Drag to move this pane"));
    m_grip->setStyleSheet(QStringLiteral("color: #777777; font-size: 13px;"));
    m_grip->setVisible(false);
    layout->addWidget(m_grip);

    m_folderLabel = new QLabel(this);
    m_folderLabel->setCursor(Qt::PointingHandCursor);
    m_folderLabel->setStyleSheet(QStringLiteral("color: #aaaaaa; font-size: 11px; font-weight: 500;"));
    m_folderLabel->setText(QStringLiteral("📁 ..."));
    layout->addWidget(m_folderLabel);

    m_pluminateBtn = new QToolButton(this);
    m_pluminateBtn->setIcon(QIcon(QStringLiteral(":/resources/pluminate.png")));
    m_pluminateBtn->setIconSize(QSize(16, 16));
    m_pluminateBtn->setToolTip(QStringLiteral("Open in Pluminate"));
    m_pluminateBtn->setAutoRaise(true);
    m_pluminateBtn->setCursor(Qt::PointingHandCursor);
    m_pluminateBtn->setStyleSheet(QStringLiteral(
        "QToolButton { border: none; padding: 2px; }"
        "QToolButton:hover { background-color: rgba(128, 128, 128, 60); border-radius: 3px; }"
    ));
    connect(m_pluminateBtn, &QToolButton::clicked, this, &PaneHeader::openInPluminate);
    layout->addWidget(m_pluminateBtn);

    m_branchBtn = new QToolButton(this);
    m_branchBtn->setCursor(Qt::PointingHandCursor);
    m_branchBtn->setAutoRaise(true);
    m_branchBtn->setStyleSheet(QStringLiteral(
        "QToolButton { color: #2ecc71; font-size: 11px; font-weight: 500; border: none; padding: 2px 0; }"
        "QToolButton:hover { color: #27ae60; background-color: #1a1a1a; border-radius: 3px; }"
    ));
    m_branchBtn->setVisible(false);
    connect(m_branchBtn, &QToolButton::clicked, this, [this] {
        showBranchMenu(m_branchBtn->mapToGlobal(QPoint(0, m_branchBtn->height())));
    });
    layout->addWidget(m_branchBtn);

    m_statsLabel = new QLabel(this);
    m_statsLabel->setCursor(Qt::PointingHandCursor);
    m_statsLabel->setStyleSheet(QStringLiteral("font-size: 11px; font-weight: 500;"));
    m_statsLabel->setVisible(false);
    layout->addWidget(m_statsLabel);

    layout->addStretch();

    // Centered, editable pane name (folder name by default, session name for AI sessions).
    m_titleBtn = new QToolButton(this);
    m_titleBtn->setAutoRaise(true);
    m_titleBtn->setCursor(Qt::PointingHandCursor);
    m_titleBtn->setToolTip(QStringLiteral("Click to rename this pane"));
    m_titleBtn->setVisible(false);
    connect(m_titleBtn, &QToolButton::clicked, this, &PaneHeader::beginTitleEdit);

    m_titleEdit = new QLineEdit(this);
    m_titleEdit->setFixedWidth(180);
    m_titleEdit->setPlaceholderText(QStringLiteral("Pane name"));
    m_titleEdit->installEventFilter(this);
    m_titleEdit->setVisible(false);
    connect(m_titleEdit, &QLineEdit::editingFinished, this, &PaneHeader::commitTitleEdit);

    m_aiBtn = new QToolButton(this);
    m_aiBtn->setText(QStringLiteral("✨"));
    m_aiBtn->setToolTip(QStringLiteral("Ask AI (Cmd+G)"));
    m_aiBtn->setAutoRaise(true);
    m_aiBtn->setCursor(Qt::PointingHandCursor);
    m_aiBtn->setStyleSheet(QStringLiteral(
        "QToolButton { color: #888888; font-size: 12px; border: none; padding: 2px 4px; }"
        "QToolButton:hover { color: #f1c40f; background-color: #1a1a1a; border-radius: 3px; }"
    ));
    connect(m_aiBtn, &QToolButton::clicked, this, &PaneHeader::aiRequested);
    layout->addWidget(m_aiBtn);

    m_taskBtn = new QToolButton(this);
    m_taskBtn->setIcon(createTerminalConsoleIcon());
    m_taskBtn->setIconSize(QSize(18, 18));
    m_taskBtn->setToolTip(QStringLiteral("Run Background Task (Cmd+B)"));
    m_taskBtn->setAutoRaise(true);
    m_taskBtn->setCursor(Qt::PointingHandCursor);
    m_taskBtn->setStyleSheet(QStringLiteral(
        "QToolButton { border: none; padding: 2px 4px; border-radius: 3px; }"
        "QToolButton:hover { background-color: #1a1a1a; }"
    ));
    connect(m_taskBtn, &QToolButton::clicked, this, &PaneHeader::taskRequested);
    layout->addWidget(m_taskBtn);

    m_taskIndicatorBtn = new QToolButton(this);
    m_taskIndicatorBtn->setAutoRaise(true);
    m_taskIndicatorBtn->setCursor(Qt::PointingHandCursor);
    m_taskIndicatorBtn->setVisible(false);
    connect(m_taskIndicatorBtn, &QToolButton::clicked, this, &PaneHeader::taskIndicatorClicked);
    layout->addWidget(m_taskIndicatorBtn);
    m_taskIndicatorBtn->installEventFilter(this);
    m_taskDismissTimer.setSingleShot(true);
    m_taskDismissTimer.setInterval(30000);
    connect(&m_taskDismissTimer, &QTimer::timeout, this, [this] {
        if (m_taskFinished) m_taskIndicatorBtn->setVisible(false);
    });

    m_runBtn = new QToolButton(this);
    m_runBtn->setText(QStringLiteral("▶"));
    m_runBtn->setToolTip(QStringLiteral("Run in background · Right-click for options"));
    m_runBtn->setAutoRaise(true);
    m_runBtn->setCursor(Qt::PointingHandCursor);
    m_runBtn->setStyleSheet(QStringLiteral(
        "QToolButton { color: #2ecc71; font-size: 13px; font-weight: bold; border: none; padding: 2px 4px; }"
        "QToolButton:hover { color: #4ade80; background-color: #1a1a1a; border-radius: 3px; }"
    ));
    connect(m_runBtn, &QToolButton::clicked, this, &PaneHeader::runRequested);
    m_runBtn->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(m_runBtn, &QToolButton::customContextMenuRequested, this, [this](const QPoint &p) {
        emit runContextMenuRequested(m_runBtn->mapToGlobal(p));
    });
    layout->addWidget(m_runBtn);

    setActive(true);

    if (m_view) {
        connect(m_view, &TerminalView::cwdChanged, this, [this](const QString &) { updateStatus(); });
        connect(m_view, &TerminalView::titleChanged, this, &PaneHeader::onTerminalTitle);
    }
    connect(&m_pollTimer, &QTimer::timeout, this, &PaneHeader::updateStatus);
    m_pollTimer.start(3000);

    QTimer::singleShot(200, this, &PaneHeader::updateStatus);
}

bool PaneHeader::eventFilter(QObject *obj, QEvent *ev) {
    // Middle-click dismisses a finished task indicator.
    if (obj == m_taskIndicatorBtn && m_taskFinished && ev->type() == QEvent::MouseButtonRelease
        && static_cast<QMouseEvent *>(ev)->button() == Qt::MiddleButton) {
        m_taskDismissTimer.stop();
        m_taskIndicatorBtn->setVisible(false);
        return true;
    }
    // Escape abandons a rename without committing.
    if (obj == m_titleEdit && ev->type() == QEvent::KeyPress
        && static_cast<QKeyEvent *>(ev)->key() == Qt::Key_Escape) {
        m_titleEdit->setVisible(false);
        refreshTitle();
        if (m_view) m_view->setFocus();
        return true;
    }
    return QFrame::eventFilter(obj, ev);
}

void PaneHeader::setTaskStatus(bool running, const QString &command, int exitCode) {
    m_taskFinished = !running && !command.isEmpty();
    m_taskDismissTimer.stop();
    if (m_taskFinished) m_taskDismissTimer.start();
    if (command.isEmpty()) {
        m_taskIndicatorBtn->setVisible(false);
        return;
    }

    const QString shortCmd = command.length() > 25 ? (command.left(22) + QStringLiteral("…")) : command;

    if (running) {
        m_taskIndicatorBtn->setText(QStringLiteral("● %1").arg(shortCmd));
        m_taskIndicatorBtn->setToolTip(QStringLiteral("Running: %1\nClick to view output").arg(command));
        m_taskIndicatorBtn->setStyleSheet(QStringLiteral(
            "QToolButton { color: #f59e0b; font-size: 11px; font-weight: 600; padding: 1px 6px; background-color: #271c08; border: 1px solid #78350f; border-radius: 3px; }"
            "QToolButton:hover { background-color: #3b280b; color: #fbbf24; }"
        ));
        m_taskIndicatorBtn->setVisible(true);
    } else {
        if (exitCode == 0) {
            m_taskIndicatorBtn->setText(QStringLiteral("✓ %1").arg(shortCmd));
            m_taskIndicatorBtn->setToolTip(QStringLiteral("Finished successfully: %1\nClick to view output").arg(command));
            m_taskIndicatorBtn->setStyleSheet(QStringLiteral(
                "QToolButton { color: #22c55e; font-size: 11px; font-weight: 600; padding: 1px 6px; background-color: #0d2b1a; border: 1px solid #166534; border-radius: 3px; }"
                "QToolButton:hover { background-color: #143d26; color: #4ade80; }"
            ));
        } else {
            m_taskIndicatorBtn->setText(QStringLiteral("✗ %1 (%2)").arg(shortCmd).arg(exitCode));
            m_taskIndicatorBtn->setToolTip(QStringLiteral("Failed with exit code %1: %2\nClick to view output").arg(exitCode).arg(command));
            m_taskIndicatorBtn->setStyleSheet(QStringLiteral(
                "QToolButton { color: #ef4444; font-size: 11px; font-weight: 600; padding: 1px 6px; background-color: #2b0d0d; border: 1px solid #991b1b; border-radius: 3px; }"
                "QToolButton:hover { background-color: #3d1414; color: #f87171; }"
            ));
        }
        m_taskIndicatorBtn->setVisible(true);
    }
}

void PaneHeader::setDark(bool dark) {
    m_dark = dark;
    const QString hoverBg = dark ? QStringLiteral("#1a1a1a") : QStringLiteral("#e2e8f0");
    if (m_branchBtn) {
        m_branchBtn->setStyleSheet(QStringLiteral(
            "QToolButton { color: %1; font-size: 11px; font-weight: 500; border: none; padding: 2px 0; }"
            "QToolButton:hover { color: %2; background-color: %3; border-radius: 3px; }"
        ).arg(dark ? QStringLiteral("#2ecc71") : QStringLiteral("#16a34a"),
              dark ? QStringLiteral("#27ae60") : QStringLiteral("#15803d"),
              hoverBg));
    }
    if (m_aiBtn) {
        m_aiBtn->setStyleSheet(QStringLiteral(
            "QToolButton { color: %1; font-size: 12px; border: none; padding: 2px 4px; }"
            "QToolButton:hover { color: #f1c40f; background-color: %2; border-radius: 3px; }"
        ).arg(dark ? QStringLiteral("#888888") : QStringLiteral("#64748b"), hoverBg));
    }
    if (m_taskBtn) {
        m_taskBtn->setStyleSheet(QStringLiteral(
            "QToolButton { border: none; padding: 2px 4px; border-radius: 3px; }"
            "QToolButton:hover { background-color: %1; }"
        ).arg(hoverBg));
    }
    if (m_runBtn) {
        m_runBtn->setStyleSheet(QStringLiteral(
            "QToolButton { color: %1; font-size: 13px; font-weight: bold; border: none; padding: 2px 4px; }"
            "QToolButton:hover { color: %2; background-color: %3; border-radius: 3px; }"
        ).arg(dark ? QStringLiteral("#2ecc71") : QStringLiteral("#16a34a"),
              dark ? QStringLiteral("#4ade80") : QStringLiteral("#15803d"),
              hoverBg));
    }
    setActive(m_isActive);
    refreshTitle();
}

void PaneHeader::setMovable(bool movable) {
    m_grip->setVisible(movable);
    m_multiPane = movable;
    refreshTitle();
}

QString PaneHeader::displayTitle() const {
    if (!m_customTitle.isEmpty()) return m_customTitle;
    if (!m_autoTitle.isEmpty()) return m_autoTitle;
    const QString name = QDir(m_lastCwd).dirName();
    return name.isEmpty() ? m_lastCwd : name;
}

void PaneHeader::refreshTitle() {
    if (!m_titleBtn) return;
    const QString title = displayTitle();
    // Called from the status poll too: skip the pixmap + stylesheet rebuild when nothing changed.
    const QString key = QStringLiteral("%1|%2|%3").arg(title).arg(m_dark).arg(m_isActive);
    if (key == m_titleKey) { updateTitleVisibility(); return; }
    m_titleKey = key;
    m_titleBtn->setToolTip(QStringLiteral("%1\nClick to rename this pane").arg(title));
    const QString c = m_dark ? (m_isActive ? QStringLiteral("#cccccc") : QStringLiteral("#777777"))
                             : (m_isActive ? QStringLiteral("#334155") : QStringLiteral("#64748b"));
    // Small vector pencil (tip toward the lower left), drawn in a softer shade
    // of the title color so it stays secondary to the name.
    {
        const qreal dpr = devicePixelRatioF();
        QPixmap out(QSize(9, 10) * dpr);
        out.setDevicePixelRatio(dpr);
        out.fill(Qt::transparent);
        QPainter p(&out);
        p.setRenderHint(QPainter::Antialiasing);
        QColor pc(c);
        pc.setAlphaF(0.6);
        QPen pen(pc, 1.0);
        pen.setJoinStyle(Qt::RoundJoin);
        pen.setCapStyle(Qt::RoundCap);
        p.setPen(pen);
        p.translate(4.6, 5.0);
        p.rotate(45);
        p.scale(0.82, 0.82);
        p.drawRect(QRectF(-1.7, -4.6, 3.4, 6.2));          // body
        p.drawLine(QPointF(-1.7, -2.8), QPointF(1.7, -2.8)); // eraser band
        const QPointF tip[3] = {{-1.7, 1.6}, {1.7, 1.6}, {0, 4.6}};
        p.drawPolygon(tip, 3);
        p.end();
        m_titleBtn->setIcon(QIcon(out));
        m_titleBtn->setIconSize(QSize(9, 10));
        m_titleBtn->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
        m_titleBtn->setLayoutDirection(Qt::RightToLeft);
    }
    m_titleBtn->setStyleSheet(QStringLiteral(
        "QToolButton { color: %1; font-size: 11px; font-weight: 500; border: none; padding: 2px 5px; }"
        "QToolButton:hover { background-color: %2; border-radius: 3px; }"
    ).arg(c, m_dark ? QStringLiteral("#1a1a1a") : QStringLiteral("#e2e8f0")));
    updateTitleVisibility();
}

void PaneHeader::updateTitleVisibility() {
    if (!m_titleBtn || (m_titleEdit && m_titleEdit->isVisible())) return;
    // Centered, so each side reserves the wider of the left and right groups.
    const auto groupWidth = [](std::initializer_list<QWidget *> group) {
        int w = 20;  // header margin and breathing room
        for (QWidget *x : group)
            if (x && !x->isHidden()) w += x->sizeHint().width() + 8;
        return w;
    };
    const int side = qMax(groupWidth({m_grip, m_folderLabel, m_pluminateBtn, m_branchBtn, m_statsLabel}),
                          groupWidth({m_aiBtn, m_taskBtn, m_taskIndicatorBtn, m_runBtn}));
    // Shorten a long name to the room left; hide only when almost nothing fits.
    constexpr int kPencilAndPadding = 30, kMinText = 40, kMaxText = 320;
    const int room = qMin(width() - 2 * side - kPencilAndPadding, kMaxText);
    m_titleBtn->setText(m_titleBtn->fontMetrics().elidedText(displayTitle(), Qt::ElideRight, qMax(room, 0)));
    m_titleBtn->setVisible(m_multiPane && room >= kMinText);
    placeTitle();
}

void PaneHeader::placeTitle() {
    // Truly centered in the header, independent of what the left/right groups hold.
    for (QWidget *w : {static_cast<QWidget *>(m_titleBtn), static_cast<QWidget *>(m_titleEdit)}) {
        const QSize sz = w->sizeHint();
        w->setGeometry((width() - sz.width()) / 2, (height() - sz.height()) / 2, sz.width(), sz.height());
        w->raise();
    }
}

void PaneHeader::resizeEvent(QResizeEvent *e) {
    QFrame::resizeEvent(e);
    placeTitle();
    updateTitleVisibility();
}

void PaneHeader::beginTitleEdit() {
    m_titleEdit->setText(displayTitle());
    m_titleBtn->setVisible(false);
    placeTitle();
    m_titleEdit->setVisible(true);
    m_titleEdit->setFocus();
    m_titleEdit->selectAll();
}

void PaneHeader::commitTitleEdit() {
    if (!m_titleEdit->isVisible()) return;
    const QString t = m_titleEdit->text().trimmed();
    m_titleEdit->setVisible(false);
    // Empty name resets to automatic (folder / AI session name).
    m_customTitle = t;
    refreshTitle();
    if (m_view) m_view->setFocus();
}

void PaneHeader::onTerminalTitle(const QString &raw) {
    // AI CLIs (Claude Code etc.) set the terminal title to "<spinner> <session name>".
    static const QString symbols = QStringLiteral("✳✶✻✽✢·●○◐◓◑◒");
    auto isSpinner = [](QChar ch) {
        return symbols.contains(ch) || (ch.unicode() >= 0x2800 && ch.unicode() <= 0x28FF);  // Braille dots
    };
    QString t = raw.trimmed();
    bool ai = false;
    while (!t.isEmpty() && isSpinner(t.at(0))) {
        ai = true;
        t.remove(0, 1);
        t = t.trimmed();
    }
    if (!ai) {
        static const QRegularExpression userAtHost(QStringLiteral("^\\S+@\\S+"));
        // Plain title set by the shell: the running command, or the prompt's
        // path / user@host (which is not worth showing).
        const bool promptLike = t.isEmpty() || t.startsWith(QLatin1Char('/')) || t.startsWith(QLatin1Char('~'))
            || userAtHost.match(t).hasMatch();
        const QString cmd = promptLike ? QString() : t;
        if (cmd != m_autoTitle) { m_autoTitle = cmd; refreshTitle(); }
        return;
    }
    // AI session: use the session title the tool generated (the spinner-prefixed
    // title). Ignore empty updates so the last good name sticks.
    if (t.isEmpty() || t == m_autoTitle) return;
    m_autoTitle = t;
    refreshTitle();
}

void PaneHeader::setActive(bool active) {
    m_isActive = active;
    if (m_dark) {
        if (active) {
            setStyleSheet(QStringLiteral(
                "#paneHeader { background-color: #111111; border-bottom: 1px solid #222222; }"
            ));
            m_folderLabel->setStyleSheet(QStringLiteral("color: #cccccc; font-size: 11px; font-weight: 500;"));
        } else {
            setStyleSheet(QStringLiteral(
                "#paneHeader { background-color: #161618; border-bottom: 1px solid #222222; }"
            ));
            m_folderLabel->setStyleSheet(QStringLiteral("color: #777777; font-size: 11px; font-weight: 500;"));
        }
    } else {
        if (active) {
            setStyleSheet(QStringLiteral(
                "#paneHeader { background-color: #f8fafc; border-bottom: 1px solid #e2e8f0; }"
            ));
            m_folderLabel->setStyleSheet(QStringLiteral("color: #334155; font-size: 11px; font-weight: 500;"));
        } else {
            setStyleSheet(QStringLiteral(
                "#paneHeader { background-color: #f1f5f9; border-bottom: 1px solid #e2e8f0; }"
            ));
            m_folderLabel->setStyleSheet(QStringLiteral("color: #64748b; font-size: 11px; font-weight: 500;"));
        }
    }
    refreshTitle();
}

void PaneHeader::updateStatus() {
    if (!m_view || m_polling) return;

    QString cwd = m_view->currentDirectory();
    if (cwd.isEmpty()) cwd = m_lastCwd;
    if (cwd.isEmpty()) cwd = QDir::currentPath();
    m_lastCwd = cwd;
    // The AI tool exited and the shell doesn't retitle: drop the stale session name.
    if (!m_autoTitle.isEmpty() && !m_view->hasForegroundProcess()) m_autoTitle.clear();

    const QString folderName = QDir(cwd).dirName();
    m_folderLabel->setText(QStringLiteral("📁 %1").arg(folderName.isEmpty() ? cwd : folderName));
    m_folderLabel->setToolTip(cwd);
    refreshTitle();

    m_polling = true;
    QPointer<PaneHeader> self = this;
    (void)QtConcurrent::run([self, cwd] {
        const auto statusVal = CoreBridge::git::status(cwd);
        QMetaObject::invokeMethod(qApp, [self, statusVal] {
            if (!self) return;
            self->m_polling = false;

            if (statusVal.isObject()) {
                const auto obj = statusVal.toObject();
                const QString branch = obj.value(QStringLiteral("branch")).toString();
                self->m_lastBranch = branch;
                if (!branch.isEmpty()) {
                    self->m_branchBtn->setText(QStringLiteral("⎇ %1").arg(branch));
                    // The native size hint pads far wider than the text, which leaves
                    // a bigger gap before the branch than after the folder name.
                    self->m_branchBtn->ensurePolished();
                    self->m_branchBtn->setFixedWidth(
                        self->m_branchBtn->fontMetrics().horizontalAdvance(self->m_branchBtn->text()));
                    self->m_branchBtn->setVisible(true);
                } else {
                    self->m_branchBtn->setVisible(false);
                }

                const auto statsVal = obj.value(QStringLiteral("gitStats"));
                if (statsVal.isObject()) {
                    const auto statsObj = statsVal.toObject();
                    const int ins = statsObj.value(QStringLiteral("insertions")).toInt();
                    const int del = statsObj.value(QStringLiteral("deletions")).toInt();
                    if (ins > 0 || del > 0) {
                        self->m_statsLabel->setText(QStringLiteral(
                            "<span style=\"color: #2ecc71;\">+%1</span> <span style=\"color: #e74c3c;\">-%2</span>"
                        ).arg(ins).arg(del));
                        self->m_statsLabel->setVisible(true);
                    } else {
                        self->m_statsLabel->setVisible(false);
                    }
                } else {
                    self->m_statsLabel->setVisible(false);
                }
            } else {
                self->m_branchBtn->setVisible(false);
                self->m_statsLabel->setVisible(false);
            }
        });
    });
}

void PaneHeader::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton && m_grip->isVisible() && m_grip->geometry().contains(e->pos())) {
        m_moving = true;
        m_grip->setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton) {
        if (m_folderLabel->geometry().contains(e->pos())) {
            CoreBridge::openIn(QStringLiteral("finder"), m_lastCwd);
            e->accept();
            return;
        }
        if (m_statsLabel->isVisible() && m_statsLabel->geometry().contains(e->pos())) {
            const auto res = CoreBridge::openIn(QStringLiteral("pluminate-changes"), m_lastCwd);
            if (res.toObject().value(QStringLiteral("opened")).toBool()) {
                e->accept();
                return;
            }
            showDiffMenu(mapToGlobal(e->pos()));
            e->accept();
            return;
        }
    }
    if (e->button() == Qt::LeftButton) {
        // Start a header drag: collect the splitter handle bordering this pane
        // on each axis (preceding handle, else following one).
        m_dragHandles.clear();
        m_activeHandle = nullptr;
        m_dragStart = e->globalPosition().toPoint();
        bool haveH = false, haveV = false;
        QWidget *child = parentWidget();
        while (child && child->parentWidget()) {
            auto *sp = qobject_cast<QSplitter *>(child->parentWidget());
            if (sp) {
                bool &have = sp->orientation() == Qt::Horizontal ? haveH : haveV;
                if (!have) {
                    const int idx = sp->indexOf(child);
                    const int handleIdx = idx > 0 ? idx : 1;
                    if (sp->count() > 1 && handleIdx < sp->count()) {
                        if (auto *h = dynamic_cast<SplitHandle *>(sp->handle(handleIdx))) {
                            m_dragHandles.append(h);
                            have = true;
                        }
                    }
                }
            }
            child = child->parentWidget();
        }
        if (!m_dragHandles.isEmpty()) {
            e->accept();
            return;
        }
    }
    QFrame::mousePressEvent(e);
}

void PaneHeader::updateResizeCursor() {
    bool haveH = false, haveV = false;
    for (QWidget *child = parentWidget(); child && child->parentWidget(); child = child->parentWidget()) {
        auto *sp = qobject_cast<QSplitter *>(child->parentWidget());
        if (sp && sp->count() > 1)
            (sp->orientation() == Qt::Horizontal ? haveH : haveV) = true;
    }
    if (haveH && haveV) setCursor(Qt::SizeAllCursor);
    else if (haveH) setCursor(Qt::SplitHCursor);
    else if (haveV) setCursor(Qt::SplitVCursor);
    else unsetCursor();
}

void PaneHeader::enterEvent(QEnterEvent *e) {
    updateResizeCursor();
    QFrame::enterEvent(e);
}

void PaneHeader::mouseMoveEvent(QMouseEvent *e) {
    if (m_moving) {
        emit moveDragged(e->globalPosition().toPoint());
        e->accept();
        return;
    }
    if (e->buttons() == Qt::NoButton) updateResizeCursor();
    if (m_dragHandles.isEmpty() || !(e->buttons() & Qt::LeftButton)) {
        QFrame::mouseMoveEvent(e);
        return;
    }
    const QPoint now = e->globalPosition().toPoint();
    if (!m_activeHandle) {
        const QPoint d = now - m_dragStart;
        if (std::max(std::abs(d.x()), std::abs(d.y())) < 3) {
            e->accept();
            return;
        }
        // Horizontal splitters have vertical dividers -> move with x motion.
        const Qt::Orientation want = std::abs(d.x()) >= std::abs(d.y()) ? Qt::Horizontal : Qt::Vertical;
        for (const auto &h : std::as_const(m_dragHandles)) {
            if (h && h->orientation() == want) { m_activeHandle = h; break; }
        }
        if (!m_activeHandle) {
            e->accept();
            return;
        }
        m_activeHandle->beginDrag(QPointF(m_dragStart), true);
    }
    m_activeHandle->dragTo(QPointF(now));
    e->accept();
}

void PaneHeader::mouseReleaseEvent(QMouseEvent *e) {
    if (m_moving && e->button() == Qt::LeftButton) {
        m_moving = false;
        m_grip->setCursor(Qt::OpenHandCursor);
        emit moveDropped(e->globalPosition().toPoint());
        e->accept();
        return;
    }
    if (m_activeHandle) m_activeHandle->endDrag();
    m_activeHandle = nullptr;
    m_dragHandles.clear();
    QFrame::mouseReleaseEvent(e);
}

void PaneHeader::contextMenuEvent(QContextMenuEvent *e) {
    if (m_folderLabel->geometry().contains(e->pos())) {
        showFolderMenu(e->globalPos());
        e->accept();
        return;
    }
    if (m_statsLabel->isVisible() && m_statsLabel->geometry().contains(e->pos())) {
        showDiffMenu(e->globalPos());
        e->accept();
        return;
    }

    QMenu menu(this);
    MenuStyle::apply(&menu, m_dark);

    // The branch button is only shown inside a git repo. The +/- counter is hidden
    // when only untracked files changed, so offer commit here too.
    if (!m_branchBtn->isHidden()) {
        addCommitAction(menu);
        menu.addSeparator();
    }

    auto *splitRightAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitRight, m_dark), QStringLiteral("Split Right\t⌘⇧R"));
    connect(splitRightAct, &QAction::triggered, this, [this] { emit splitRequested(true); });

    auto *splitDownAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitDown, m_dark), QStringLiteral("Split Down\t⌘⇧D"));
    connect(splitDownAct, &QAction::triggered, this, [this] { emit splitRequested(false); });

    if (m_grip->isVisible()) {
        auto *moveMenu = menu.addMenu(QStringLiteral("Move Pane"));
        MenuStyle::apply(moveMenu, m_dark);
        const std::pair<const char *, Qt::Edge> sides[] = {
            {"Left", Qt::LeftEdge}, {"Right", Qt::RightEdge}, {"Up", Qt::TopEdge}, {"Down", Qt::BottomEdge}};
        for (const auto &[name, side] : sides) {
            connect(moveMenu->addAction(QString::fromLatin1(name)), &QAction::triggered, this,
                    [this, side = side] { emit moveRequested(side); });
        }
    }

    menu.addSeparator();

    auto *closeAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kClose, m_dark), QStringLiteral("Close Pane\t⌘W"));
    connect(closeAct, &QAction::triggered, this, &PaneHeader::closeRequested);

    menu.exec(e->globalPos());
}

void PaneHeader::addCommitAction(QMenu &menu) {
    auto *commitAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kGit, m_dark), QStringLiteral("Commit Changes…"));
    connect(commitAct, &QAction::triggered, this, [this] {
        CommitDialog dlg(m_lastCwd, this);
        dlg.exec();
        updateStatus();
    });
}

void PaneHeader::showDiffMenu(const QPoint &globalPos) {
    QMenu menu(this);
    MenuStyle::apply(&menu, m_dark);

    addCommitAction(menu);

    const auto filesVal = CoreBridge::git::changedFiles(m_lastCwd);
    if (filesVal.isArray() && !filesVal.toArray().isEmpty()) {
        menu.addSeparator();
        for (const auto &item : filesVal.toArray()) {
            const auto obj = item.toObject();
            const QString st = obj.value(QStringLiteral("status")).toString();
            const QString f = obj.value(QStringLiteral("file")).toString();

            auto *fileAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kDiff, m_dark), QStringLiteral("[%1] %2").arg(st, f));
            connect(fileAct, &QAction::triggered, this, [this, f] {
                DiffViewerDialog dlg(m_lastCwd, f, this);
                dlg.exec();
                updateStatus();
            });
        }
    }

    menu.exec(globalPos);
}

void PaneHeader::showFolderMenu(const QPoint &globalPos) {
    QMenu menu(this);
    MenuStyle::apply(&menu, m_dark);

    auto *copyPath = menu.addAction(MenuStyle::makeIcon(MenuIcons::kCopy, m_dark), QStringLiteral("Copy Path"));
    connect(copyPath, &QAction::triggered, this, [this] {
        QApplication::clipboard()->setText(m_lastCwd);
    });

    menu.addSeparator();

    auto *openFinder = menu.addAction(MenuStyle::makeIcon(MenuIcons::kFinder, m_dark), QStringLiteral("Open in Finder"));
    connect(openFinder, &QAction::triggered, this, [this] {
        CoreBridge::openIn(QStringLiteral("finder"), m_lastCwd);
    });

    menu.exec(globalPos);
}

void PaneHeader::openInPluminate() {
    const auto res = CoreBridge::openIn(QStringLiteral("pluminate"), m_lastCwd).toObject();
    if (res.value(QStringLiteral("opened")).toBool()) return;

    QMessageBox box(this);
    box.setIcon(QMessageBox::Information);
    box.setWindowTitle(QStringLiteral("Open in Pluminate"));
    QPushButton *download = nullptr;
    if (res.value(QStringLiteral("installed")).toBool()) {
        box.setText(QStringLiteral("Couldn't open this folder in Pluminate."));
        box.setInformativeText(m_lastCwd);
        box.addButton(QMessageBox::Ok);
    } else {
        box.setText(QStringLiteral("Pluminate is not installed."));
        box.setInformativeText(QStringLiteral("Install Pluminate to open this folder in it."));
        download = box.addButton(QStringLiteral("Download Pluminate"), QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
    }
    box.exec();
    if (download && box.clickedButton() == download) {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://pluminate.com/download.html")));
    }
}

void PaneHeader::showBranchMenu(const QPoint &globalPos) {
    const auto branchesVal = CoreBridge::git::branches(m_lastCwd);
    if (!branchesVal.isArray()) return;

    QMenu menu(this);
    MenuStyle::apply(&menu, m_dark);

    const auto branches = branchesVal.toArray();
    for (const auto &bVal : branches) {
        const QString b = bVal.toString();
        auto *act = menu.addAction(b);
        act->setCheckable(true);
        if (b == m_lastBranch) {
            act->setChecked(true);
        }
        connect(act, &QAction::triggered, this, [this, b] {
            if (m_view) {
                m_view->sendInput(QStringLiteral("git checkout %1\r").arg(b).toUtf8());
            }
        });
    }

    menu.exec(globalPos);
}
