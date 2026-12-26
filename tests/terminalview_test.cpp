#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QMimeData>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QWheelEvent>
#include <QtTest/QtTest>
#include "MenuStyle.h"
#include "TabBar.h"
#include "TerminalView.h"

class TerminalViewTest : public QObject {
    Q_OBJECT

    static QString screenText(const TerminalView &v) {
        return v.screen().extractText(QPoint(0, 0), QPoint(v.cols(), v.screen().totalLines() - 1));
    }
    // Resize events are only delivered to shown widgets.
    static void sized(TerminalView &v, int w, int h) {
        v.show();
        v.resize(w, h);
    }
    static QByteArray keys(TerminalView &v, int key, Qt::KeyboardModifiers m = Qt::NoModifier, const QString &text = {}) {
        QKeyEvent e(QEvent::KeyPress, key, m, text);
        return v.encodeKey(&e);
    }

private slots:
    void keyEncoding() {
        TerminalView v;
        QCOMPARE(keys(v, Qt::Key_Up), QByteArrayLiteral("\x1b[A"));
        QCOMPARE(keys(v, Qt::Key_Left, Qt::ShiftModifier), QByteArrayLiteral("\x1b[1;2D"));
        QCOMPARE(keys(v, Qt::Key_Delete), QByteArrayLiteral("\x1b[3~"));
        QCOMPARE(keys(v, Qt::Key_F1), QByteArrayLiteral("\x1bOP"));
        QCOMPARE(keys(v, Qt::Key_F5), QByteArrayLiteral("\x1b[15~"));
        QCOMPARE(keys(v, Qt::Key_F12, Qt::ShiftModifier), QByteArrayLiteral("\x1b[24;2~"));
        QCOMPARE(keys(v, Qt::Key_Return), QByteArrayLiteral("\r"));
        QCOMPARE(keys(v, Qt::Key_Backspace), QByteArrayLiteral("\x7f"));
        QCOMPARE(keys(v, Qt::Key_Tab, Qt::ShiftModifier), QByteArrayLiteral("\x1b[Z"));
        QCOMPARE(keys(v, Qt::Key_A, Qt::NoModifier, "a"), QByteArrayLiteral("a"));
        QCOMPARE(keys(v, Qt::Key_E, Qt::AltModifier, "e"), QByteArrayLiteral("\x1b" "e"));
        QCOMPARE(keys(v, Qt::Key_Q, Qt::NoModifier, QString::fromUtf8("é")), QString::fromUtf8("é").toUtf8());
#ifdef Q_OS_MACOS
        const Qt::KeyboardModifier ctrl = Qt::MetaModifier;  // physical Control on macOS
#else
        const Qt::KeyboardModifier ctrl = Qt::ControlModifier;
#endif
        QCOMPARE(keys(v, Qt::Key_C, ctrl), QByteArray(1, '\x03'));
        QCOMPARE(keys(v, Qt::Key_Space, ctrl), QByteArray(1, '\0'));
    }

    void applicationCursorKeys() {
        TerminalView v;
        v.feedOutput("\x1b[?1h");
        QCOMPARE(keys(v, Qt::Key_Up), QByteArrayLiteral("\x1bOA"));
    }

    void mouseTrackingAndSgrModes() {
        TerminalView v;
        QVERIFY(!v.screen().mouseTracking());
        QVERIFY(!v.screen().mouseSgr());
        QVERIFY(!v.screen().alternateScroll());

        v.feedOutput("\x1b[?47h");  // the oldest way to the alternate screen, nothing to do with the mouse
        QVERIFY(v.screen().usingAlternateScreen());
        QVERIFY(!v.screen().mouseTracking());
        v.feedOutput("\x1b[?47l");

        v.feedOutput("\x1b[?1049h\x1b[?1000h\x1b[?1006h");
        QVERIFY(v.screen().usingAlternateScreen());
        QVERIFY(v.screen().mouseTracking());
        QVERIFY(v.screen().mouseSgr());
        QVERIFY(!v.screen().alternateScroll());

        v.feedOutput("\x1b[?1006l\x1b[?1000l\x1b[?1049l");
        QVERIFY(!v.screen().usingAlternateScreen());
        QVERIFY(!v.screen().mouseTracking());
        QVERIFY(!v.screen().mouseSgr());
    }

    void resizeChangesGrid() {
        TerminalView v;
        sized(v, 400, 200);
        const int c1 = v.cols(), r1 = v.rows();
        sized(v, 800, 400);
        QVERIFY(v.cols() > c1);
        QVERIFY(v.rows() > r1);
    }

    void urlDetection() {
        const QString line = "see https://example.com/a?b=1, and (http://x.org/y). done";
        QCOMPARE(TerminalView::urlAt(line, 6), QString("https://example.com/a?b=1"));
        QCOMPARE(TerminalView::urlAt(line, line.indexOf("http://") + 3), QString("http://x.org/y"));
        QCOMPARE(TerminalView::urlAt(line, 0), QString());
        QCOMPARE(TerminalView::urlAt(line, line.indexOf("and")), QString());
    }

    void signalsFromOutput() {
        TerminalView v;
        v.setBeepOnBell(false);
        QSignalSpy title(&v, &TerminalView::titleChanged), cwd(&v, &TerminalView::cwdChanged), bell(&v, &TerminalView::bell),
            out(&v, &TerminalView::output);
        v.feedOutput("\x1b]0;my title\x07\x1b]7;file:///tmp/x\x07\x07");
        QCOMPARE(title.value(0).value(0).toString(), QString("my title"));
        QCOMPARE(cwd.value(0).value(0).toString(), QString("/tmp/x"));
        QCOMPARE(bell.count(), 1);
        QCOMPARE(out.count(), 1);
    }

    void lineTextAndWideColumns() {
        TerminalView v;
        sized(v, 400, 200);
        v.feedOutput(QString::fromUtf8("a你b").toUtf8());
        QList<int> map;
        const QString t = v.lineText(v.screen().scrollbackCount(), &map).trimmed();
        QCOMPARE(t, QString::fromUtf8("a你b"));
        QCOMPARE(map.mid(0, 3), (QList<int>{0, 1, 3}));  // wide glyph occupies columns 1-2
    }

    void searchSelectsAndScrolls() {
        TerminalView v;
        sized(v, 400, 120);  // few rows, so history builds up
        for (int i = 0; i < 60; ++i) v.feedOutput(QStringLiteral("line %1 apple\r\n").arg(i).toUtf8());
        v.feedOutput("the needle is here\r\nand another Needle\r\n");
        QVERIFY(v.screen().scrollbackCount() > 0);

        QVERIFY(v.find("needle", true));          // backward from bottom: last match
        QCOMPARE(v.selectedText(), QString("Needle"));
        QVERIFY(v.find("needle", true));          // previous match
        QCOMPARE(v.selectedText(), QString("needle"));
        QVERIFY(v.find("needle", false));         // forward again
        QCOMPARE(v.selectedText(), QString("Needle"));
        QVERIFY(v.find("needle", false));         // wraps to the first
        QCOMPARE(v.selectedText(), QString("needle"));
        QVERIFY(!v.find("nothere"));
        QVERIFY(!v.find("needle", false, Qt::CaseSensitive) || v.selectedText() == "needle");

        QVERIFY(v.find("line 0 ", false));        // oldest line is in scrollback: view must scroll up
        QVERIFY(v.scrollOffset() > 0);
    }

    void selectionCopyAndPaste() {
        TerminalView v;
        sized(v, 400, 200);
        v.feedOutput("hello world\r\n");
        v.selectAllText();
        QVERIFY(v.hasSelection());
        v.copySelection();
        QVERIFY(QApplication::clipboard()->text().contains("hello world"));
        v.clearTerminal();
        QVERIFY(!v.hasSelection());
    }

    void copyJoinsWordWrappedRows() {
        auto copy = [&](const QStringList &rows, int endX = 40) {
            TerminalView v;
            sized(v, 400, 200);
            const int cols = v.screen().cols();
            QByteArray feed;
            QStringList filled = rows;
            // "@" expands to filler reaching close to the right edge.
            for (QString &r : filled) r.replace("@", QString(cols - r.size() - 1, 'x'));
            v.feedOutput(filled.join("\r\n").toUtf8());
            v.selectAllText();
            v.copySelection();
            QString got = QApplication::clipboard()->text();
            got.replace(QRegularExpression("x{3,}"), "@");
            while (got.endsWith('\n')) got.chop(1);
            return got;
        };
        QCOMPARE(copy({"  Nothing @", "  session, so."}), QString("Nothing @ session, so."));
        QCOMPARE(copy({"  one @", "  two @", "  three"}), QString("one @ two @ three"));
        QCOMPARE(copy({"short", "lines"}), QString("short\nlines"));
        QCOMPARE(copy({"- first @", "  more", "- second @", "- third"}),
                 QString("- first @ more\n- second @\n- third"));
        QCOMPARE(copy({"  para @", "", "  next"}), QString("  para @\n\n  next"));
    }

    void clicksGoToAppsThatAskForThem() {
        TerminalView v;
        sized(v, 400, 200);
        v.feedOutput("hello world\r\n");
        QSignalSpy sent(&v, &TerminalView::mouseReported);
        const auto take = [&sent] {
            QByteArrayList out;
            for (const auto &args : std::as_const(sent)) out << args.value(0).toByteArray().replace('\x1b', '^');
            sent.clear();
            return out;
        };
        const QPoint from(12, 10), to(120, 10);
        const auto drag = [&](Qt::KeyboardModifiers mods = Qt::NoModifier) {
            QTest::mousePress(&v, Qt::LeftButton, mods, from);
            QMouseEvent move(QEvent::MouseMove, to, v.mapToGlobal(to), Qt::NoButton, Qt::LeftButton, mods);
            QApplication::sendEvent(&v, &move);
            QTest::mouseRelease(&v, Qt::LeftButton, mods, to);
        };

        drag();  // nobody asked: selects
        QVERIFY(take().isEmpty());
        QVERIFY(v.hasSelection());

        v.feedOutput("\x1b[?1000h\x1b[?1006h");
        drag();
        QByteArrayList got = take();
        QCOMPARE(got.size(), 2);  // no moves in this mode
        QVERIFY2(got[0].startsWith("^[<0;") && got[0].endsWith(";1M"), got[0]);
        QVERIFY2(got[1].startsWith("^[<0;") && got[1].endsWith(";1m"), got[1]);
        QVERIFY(!v.hasSelection());

        v.feedOutput("\x1b[?1002h");
        drag();
        got = take();
        QCOMPARE(got.size(), 3);
        QVERIFY2(got[1].startsWith("^[<32;") && got[1].endsWith("M"), got[1]);

        QTest::mouseClick(&v, Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseDClick(&v, Qt::LeftButton, Qt::NoModifier, from);  // only the second press
        QTest::mouseRelease(&v, Qt::LeftButton, Qt::NoModifier, from);
        got = take();
        QCOMPARE(got.size(), 4);  // two presses, two releases
        QVERIFY(!v.hasSelection());

        drag(Qt::ShiftModifier);  // Shift selects here all the same
        QVERIFY(take().isEmpty());
        QVERIFY(v.hasSelection());

        v.feedOutput("\x1b[?1006l");  // the old encoding
        QTest::mouseClick(&v, Qt::LeftButton, Qt::NoModifier, from);
        got = take();
        QCOMPARE(got.size(), 2);
        QVERIFY(got[0].startsWith("^[M ") && got[1].startsWith("^[M#"));

        v.feedOutput("\x1b[?1002l\x1b[?1000l");
        drag();
        QVERIFY(take().isEmpty());
        QVERIFY(v.hasSelection());
    }

    void wheelScrollsHistory() {
        TerminalView v;
        sized(v, 400, 120);
        for (int i = 0; i < 50; ++i) v.feedOutput(QStringLiteral("row %1\r\n").arg(i).toUtf8());
        QCOMPARE(v.scrollOffset(), 0);
        QWheelEvent up(QPointF(10, 10), QPointF(10, 10), QPoint(0, 0), QPoint(0, 240), Qt::NoButton, Qt::NoModifier,
                       Qt::NoScrollPhase, false);
        QApplication::sendEvent(&v, &up);
        QVERIFY(v.scrollOffset() > 0);
        const int off = v.scrollOffset();
        v.feedOutput("more\r\n");  // stays anchored while scrolled back
        QVERIFY(v.scrollOffset() >= off);
    }

    void tracksLastTypedCommand() {
        TerminalView v;
        sized(v, 640, 320);
        v.start("/tmp");
        QVERIFY(v.isRunning());
        auto key = [&](int k, const QString &t) { QKeyEvent e(QEvent::KeyPress, k, Qt::NoModifier, t); QApplication::sendEvent(&v, &e); };
        QVERIFY(v.lastTypedCommand().isEmpty());
        for (QChar c : QStringLiteral("lsx")) key(c.toUpper().unicode(), QString(c));
        key(Qt::Key_Backspace, QString());
        key(Qt::Key_Return, QStringLiteral("\r"));
        QCOMPARE(v.lastTypedCommand(), QStringLiteral("ls"));
        key(Qt::Key_Return, QStringLiteral("\r"));  // empty line keeps the previous command
        QCOMPARE(v.lastTypedCommand(), QStringLiteral("ls"));
    }

    void inputUndoSteps() {
        InputUndo u;
        u.type("l"); u.type("s"); u.type(" "); u.type("-");  // "ls " and "-" are separate words
        u.paste("a\rb");
        QCOMPARE(u.undo().erase, 3);
        QCOMPARE(u.undo().erase, 1);
        const auto again = u.redo();
        QCOMPARE(again.insert, QStringLiteral("-"));
        const auto pasted = u.redo();
        QCOMPARE(pasted.insert, QStringLiteral("a\rb"));
        QVERIFY(pasted.paste);

        u.backspace(); u.backspace();
        const auto restored = u.undo();
        QCOMPARE(restored.insert, QStringLiteral("\rb"));  // undo restores erased text...
        QVERIFY(restored.paste);                           // ...without running it

        u.reset();
        QCOMPARE(u.undo().erase, 0);
        u.paste(QString::fromUtf8("\xF0\x9F\x98\x80"));  // one codepoint, one DEL
        QCOMPARE(u.undo().erase, 1);
    }

    void cmdZUndoesAndRedoesAtShellPrompt() {
        TerminalView v;
        sized(v, 640, 320);
        v.start("/tmp");
        QVERIFY(v.isRunning());
        auto key = [&](int k, const QString &t, Qt::KeyboardModifiers m = Qt::NoModifier) {
            QKeyEvent e(QEvent::KeyPress, k, m, t);
            QApplication::sendEvent(&v, &e);
        };
#ifdef Q_OS_MACOS
        const Qt::KeyboardModifiers undoMods = Qt::ControlModifier, redoMods = Qt::ControlModifier | Qt::ShiftModifier;
        const int redoKey = Qt::Key_Z;
#else
        const Qt::KeyboardModifiers undoMods = Qt::ControlModifier | Qt::ShiftModifier, redoMods = undoMods;
        const int redoKey = Qt::Key_Y;
#endif
        auto screenText = [&] {
            QString all;
            for (int i = 0; i < v.screen().totalLines(); ++i) {
                QString line = v.lineText(i);
                while (line.endsWith(QLatin1Char(' '))) line.chop(1);
                all += line + QLatin1Char('\n');
            }
            return all;
        };
        auto type = [&](const QString &str) { for (QChar c : str) key(c.toUpper().unicode(), QString(c)); };
        QTRY_VERIFY_WITH_TIMEOUT(v.screen().bracketedPaste(), 15000);  // shell is at its prompt

        QApplication::clipboard()->setText("zz-gone");
        type("echo A$((1+1))");
        v.pasteClipboard();
        key(Qt::Key_Z, {}, undoMods);
        key(Qt::Key_Return, "\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText().contains("\nA2\n"), 10000);  // paste was erased

        QTRY_VERIFY_WITH_TIMEOUT(v.screen().bracketedPaste(), 10000);
        type("echo B$((1+1))");
        v.pasteClipboard();
        key(Qt::Key_Z, {}, undoMods);
        key(redoKey, {}, redoMods);
        key(Qt::Key_Return, "\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText().contains("\nB2zz-gone\n"), 10000);  // redo put it back
    }

    void realShellEchoAndExit() {
        TerminalView v;
        sized(v, 640, 320);
        QSignalSpy exited(&v, &TerminalView::exited);
        v.start("/tmp");
        QVERIFY(v.isRunning());
        v.sendInput("echo tp-$((20+22))-done\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText(v).contains("tp-42-done"), 15000);
        v.sendInput("exit\r");
        QTRY_VERIFY_WITH_TIMEOUT(exited.count() == 1, 15000);
        QVERIFY(!v.isRunning());
    }

    void fullScreenProgramUsesAlternateScreen() {
        QTemporaryDir dir;
        QFile f(dir.filePath("pager.txt"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        for (int i = 0; i < 200; ++i) f.write(QStringLiteral("pager-line-%1\n").arg(i).toUtf8());
        f.close();

        TerminalView v;
        sized(v, 640, 320);
        v.start(dir.path());
        v.sendInput("less pager.txt\r");
        QTRY_VERIFY_WITH_TIMEOUT(v.screen().usingAlternateScreen(), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(screenText(v).contains("pager-line-0"), 15000);
        v.sendInput("G");  // jump to end
        QTRY_VERIFY_WITH_TIMEOUT(screenText(v).contains("pager-line-199"), 15000);
        v.sendInput("q");
        QTRY_VERIFY_WITH_TIMEOUT(!v.screen().usingAlternateScreen(), 15000);
    }

    void startBeforeSizedWaitsForResize() {
        TerminalView v;
        sized(v, 10, 10);  // too small for a grid: no PTY until it has a usable size
        v.start("/tmp");
        QVERIFY(!v.isRunning());
        v.resize(640, 320);
        QVERIFY(v.isRunning());
        // shell must see the grid size
        v.sendInput("stty size\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText(v).contains(QStringLiteral("%1 %2").arg(v.rows()).arg(v.cols())), 15000);
    }

    void destroyingRunningViewIsSafe() {
        for (int i = 0; i < 3; ++i) {
            auto *v = new TerminalView;
            v->show();
            v->resize(400, 200);
            v->start("/tmp");
            QVERIFY(v->isRunning());
            delete v;
        }
        QTest::qWait(300);  // let exit callbacks run against destroyed views
    }

    void menuStyleAndSplitSignals() {
        const auto &dark = MenuStyle::colors(true);
        QCOMPARE(dark.panel, QColor("#2b2d30"));
        QCOMPARE(dark.selFill, QColor("#2e436e"));
        QCOMPARE(dark.selBorder, QColor("#3574f0"));

        QIcon icon = MenuStyle::makeIcon(MenuIcons::kCopy, true);
        QVERIFY(!icon.isNull());
        QVERIFY(!MenuStyle::makeIcon(MenuIcons::kSplitRight, true).isNull());
        QVERIFY(!MenuStyle::makeIcon(MenuIcons::kSplitDown, true).isNull());

        TerminalView v;
        sized(v, 400, 200);

        QSignalSpy spySplit(&v, &TerminalView::splitRequested);
        emit v.splitRequested(true);
        QCOMPARE(spySplit.count(), 1);
        QCOMPARE(spySplit.at(0).at(0).toBool(), true);

        emit v.splitRequested(false);
        QCOMPARE(spySplit.count(), 2);
        QCOMPARE(spySplit.at(1).at(0).toBool(), false);

        QMenu menu;
        MenuStyle::apply(&menu, true);
        auto *copyAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kCopy, true), QStringLiteral("Copy\t⌘C"));
        copyAct->setEnabled(false);
        menu.addAction(MenuStyle::makeIcon(MenuIcons::kPaste, true), QStringLiteral("Paste\t⌘V"));
        menu.addSeparator();
        menu.addAction(MenuStyle::makeIcon(MenuIcons::kSelectAll, true), QStringLiteral("Select All\t⌘A"));
        menu.addAction(MenuStyle::makeIcon(MenuIcons::kClear, true), QStringLiteral("Clear Terminal\t⌘K"));
        menu.addSeparator();
        auto *splitRightAct = menu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitRight, true), QStringLiteral("Split Right\t⌘⇧R"));
        menu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitDown, true), QStringLiteral("Split Down\t⌘⇧D"));

        menu.ensurePolished();
        menu.adjustSize();
        const QSize s = menu.sizeHint();
        QVERIFY(s.width() >= 180);
        QVERIFY(s.height() > 100);

        QImage img(s, QImage::Format_ARGB32_Premultiplied);
        img.fill(Qt::transparent);
        menu.render(&img);
        QVERIFY(!img.isNull());
        img.save(QDir::temp().filePath(QStringLiteral("menu_render.png")));

        menu.setActiveAction(splitRightAct);
        img.fill(Qt::transparent);
        menu.render(&img);
        img.save(QDir::temp().filePath(QStringLiteral("menu_render_selected.png")));

        // Render Tab Menu
        QMenu tabMenu;
        MenuStyle::apply(&tabMenu, true);
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kAdd, true), QStringLiteral("New Tab\t⌘T"));
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kWindow, true), QStringLiteral("New Window\t⌘N"));
        tabMenu.addSeparator();
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kRename, true), QStringLiteral("Rename Tab…"));
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kCopy, true), QStringLiteral("Duplicate Tab"));
        tabMenu.addSeparator();
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kClose, true), QStringLiteral("Close Tab\t⌘W"));
        tabMenu.addAction(QStringLiteral("Close Other Tabs"));
        tabMenu.addAction(QStringLiteral("Close All Tabs"));
        tabMenu.addSeparator();
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitRight, true), QStringLiteral("Split Right\t⌘⇧R"));
        tabMenu.addAction(MenuStyle::makeIcon(MenuIcons::kSplitDown, true), QStringLiteral("Split Down\t⌘⇧D"));

        tabMenu.ensurePolished();
        tabMenu.adjustSize();
        const QSize ts = tabMenu.sizeHint();
        QImage tImg(ts, QImage::Format_ARGB32_Premultiplied);
        tImg.fill(Qt::transparent);
        tabMenu.render(&tImg);
        tImg.save(QDir::temp().filePath(QStringLiteral("tab_menu_render.png")));
    }

    void tabDragReorder() {
        TabBar bar;
        bar.resize(600, 34);
        bar.show();

        const int id1 = bar.addTab(QStringLiteral("Tab 1"));
        const int id2 = bar.addTab(QStringLiteral("Tab 2"));
        const int id3 = bar.addTab(QStringLiteral("Tab 3"));
        QApplication::processEvents();

        QCOMPARE(bar.tabIdAt(0), id1);
        QCOMPARE(bar.tabIdAt(1), id2);
        QCOMPARE(bar.tabIdAt(2), id3);

        QSignalSpy movedSpy(&bar, &TabBar::tabMoved);

        const auto items = bar.findChildren<TabItem *>();
        TabItem *tab1 = nullptr;
        TabItem *tab3 = nullptr;
        for (auto *item : items) {
            if (item->id() == id1) tab1 = item;
            if (item->id() == id3) tab3 = item;
        }
        QVERIFY(tab1 != nullptr);
        QVERIFY(tab3 != nullptr);

        // Drag Tab 1 past the center of Tab 3
        const QPoint startLocal = tab1->rect().center();
        const QPoint startGlobal = tab1->mapToGlobal(startLocal);
        const QPoint targetGlobal = tab3->mapToGlobal(tab3->rect().center() + QPoint(20, 0));

        QMouseEvent pressEvt(QEvent::MouseButtonPress, startLocal, startGlobal, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tab1, &pressEvt);

        const QPoint endLocalInTab1 = tab1->mapFromGlobal(targetGlobal);
        QMouseEvent moveEvt(QEvent::MouseMove, endLocalInTab1, targetGlobal, Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(tab1, &moveEvt);

        QMouseEvent releaseEvt(QEvent::MouseButtonRelease, tab1->mapFromGlobal(targetGlobal), targetGlobal, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(tab1, &releaseEvt);

        QVERIFY(movedSpy.count() >= 1);
        QCOMPARE(bar.tabIdAt(0), id2);
        QCOMPARE(bar.tabIdAt(1), id3);
        QCOMPARE(bar.tabIdAt(2), id1);
        QCOMPARE(bar.indexOfTab(id1), 2);
    }

    void clearTerminalClearsBufferAndScrollback() {
        TerminalView v;
        sized(v, 400, 120);
        for (int i = 0; i < 40; ++i) v.feedOutput(QStringLiteral("line %1\r\n").arg(i).toUtf8());
        v.feedOutput("prompt% ");
        QVERIFY(v.screen().scrollbackCount() > 0);
        v.selectAllText();
        QVERIFY(v.hasSelection());

        v.clearTerminal();
        QVERIFY(!v.hasSelection());
        QCOMPARE(v.scrollOffset(), 0);
        QCOMPARE(v.screen().scrollbackCount(), 0);
        QCOMPARE(v.screen().cursorRow(), 0);
        QCOMPARE(v.lineText(0).trimmed(), QStringLiteral("prompt%"));
        QVERIFY(v.lineText(1).trimmed().isEmpty());
    }

    void pasteClipboardImageSavesTempPngPath() {
        QImage src(16, 12, QImage::Format_ARGB32);
        src.fill(QColor(0x33, 0x66, 0x99));
        QByteArray pngBytes;
        {
            QBuffer buf(&pngBytes);
            QVERIFY(buf.open(QIODevice::WriteOnly));
            QVERIFY(src.save(&buf, "PNG"));
        }

        auto *mime = new QMimeData;
        mime->setData(QStringLiteral("image/png"), pngBytes);
        QApplication::clipboard()->setMimeData(mime);

        TerminalView v;
        sized(v, 640, 320);
        v.start(QStringLiteral("/tmp"));
        QVERIFY(v.isRunning());
        // Wait for shell prompt, then echo whatever pasteClipboard() sends.
        v.sendInput("printf 'READY\\n'\r");
        QTRY_VERIFY_WITH_TIMEOUT(screenText(v).contains(QStringLiteral("READY")), 15000);
        v.sendInput("echo IMG=");
        v.pasteClipboard();
        v.sendInput("\r");

        static const QRegularExpression re(QStringLiteral("IMG=(/[^\\s]+plumterm-paste-[^\\s]+\\.png)"));
        QString pastedPath;
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
            const auto m = re.match(screenText(v));
            if (m.hasMatch()) {
                pastedPath = m.captured(1);
                return true;
            }
            return false;
        }()), 15000);

        QVERIFY2(QFile::exists(pastedPath), qPrintable(pastedPath));
        QImage loaded(pastedPath);
        QVERIFY(!loaded.isNull());
        QCOMPARE(loaded.size(), QSize(16, 12));
        QCOMPARE(loaded.pixelColor(0, 0), QColor(0x33, 0x66, 0x99));
        QFile::remove(pastedPath);
    }
};

QTEST_MAIN(TerminalViewTest)
#include "terminalview_test.moc"
