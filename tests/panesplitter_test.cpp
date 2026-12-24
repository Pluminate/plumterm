#include <QtTest>
#include <QLabel>
#include <QVBoxLayout>
#include "PaneSplitter.h"

namespace {
// Two columns of two panes each.
struct Grid {
    QWidget window;
    PaneSplitter *root = new PaneSplitter(Qt::Horizontal);
    PaneSplitter *a = new PaneSplitter(Qt::Vertical), *b = new PaneSplitter(Qt::Vertical);
    QLabel *a1 = new QLabel("a1"), *a2 = new QLabel("a2"), *b1 = new QLabel("b1"), *b2 = new QLabel("b2");

    Grid() {
        a->addWidget(a1); a->addWidget(a2);
        b->addWidget(b1); b->addWidget(b2);
        root->addWidget(a); root->addWidget(b);
        (new QVBoxLayout(&window))->addWidget(root);
        window.resize(400, 300);
        window.show();
        settle();
    }
    void settle() {
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
    }
    QList<QWidget *> panes() const { return {a1, a2, b1, b2}; }
    void verify() {
        for (QWidget *w : panes()) QVERIFY(w->isVisible() && w->width() > 0 && w->height() > 0);
        for (auto *s : window.findChildren<PaneSplitter *>()) QCOMPARE(s->count(), 2);
    }
};

// Two rows of two panes each.
struct RowGrid {
    QWidget window;
    PaneSplitter *root = new PaneSplitter(Qt::Vertical);
    PaneSplitter *top = new PaneSplitter(Qt::Horizontal), *bottom = new PaneSplitter(Qt::Horizontal);
    QLabel *a = new QLabel("a"), *b = new QLabel("b"), *c = new QLabel("c"), *d = new QLabel("d");

    RowGrid() {
        top->addWidget(a); top->addWidget(b);
        bottom->addWidget(c); bottom->addWidget(d);
        root->addWidget(top); root->addWidget(bottom);
        (new QVBoxLayout(&window))->addWidget(root);
        window.resize(400, 300);
        window.show();
        settle();
        bottom->setSizes(top->sizes());  // start with the two dividers aligned
        settle();
    }
    void settle() { QCoreApplication::processEvents(); }
    static int lineOf(QSplitter *s, QSplitterHandle *h) {
        return h->mapToGlobal(h->rect().center()).x();
    }
};
}

class PaneSplitterTest : public QObject {
    Q_OBJECT
private slots:
    void flipRotatesGrid() {
        PaneSplitter root(Qt::Horizontal);
        auto *a = new PaneSplitter(Qt::Vertical);
        auto *b = new PaneSplitter(Qt::Vertical);
        QLabel *a1 = new QLabel("a1"), *a2 = new QLabel("a2"), *b1 = new QLabel("b1"), *b2 = new QLabel("b2");
        a->addWidget(a1); a->addWidget(a2);
        b->addWidget(b1); b->addWidget(b2);
        root.addWidget(a); root.addWidget(b);
        root.resize(400, 300);
        root.show();
        QVERIFY(PaneSplitter::flipAligned(a, b));
        QCOMPARE(root.orientation(), Qt::Vertical);
        QCOMPARE(a->orientation(), Qt::Horizontal);
        QCOMPARE(root.count(), 2);
        QCOMPARE(a->count(), 2);
        QCOMPARE(b->count(), 2);
        QCOMPARE(a->widget(0), a1);
        QCOMPARE(a->widget(1), b1);
        QCOMPARE(b->widget(0), a2);
        QCOMPARE(b->widget(1), b2);
        QVERIFY(a1->isVisible() && b1->isVisible() && a2->isVisible() && b2->isVisible());
        QVERIFY(a1->y() == b1->y());
        QVERIFY(a1->x() < b1->x());
        // and back
        QVERIFY(PaneSplitter::flipAligned(a, b));
        QCOMPARE(root.orientation(), Qt::Horizontal);
        QCOMPARE(a->widget(0), a1);
        QCOMPARE(a->widget(1), a2);
        QCOMPARE(b->widget(0), b1);
    }

    void dockMovesAPaneToEveryEdge() {
        const Qt::Edge edges[] = {Qt::LeftEdge, Qt::RightEdge, Qt::TopEdge, Qt::BottomEdge};
        for (Qt::Edge edge : edges) {
            Grid g;
            // Onto a pane in the other column: its old column collapses.
            QVERIFY(PaneSplitter::dock(g.a1, g.b2, edge));
            g.settle();
            auto *wrapper = qobject_cast<PaneSplitter *>(g.a1->parentWidget());
            QVERIFY(wrapper && wrapper == g.b2->parentWidget());
            const bool first = edge == Qt::LeftEdge || edge == Qt::TopEdge;
            QCOMPARE(wrapper->indexOf(g.a1), first ? 0 : 1);
            QCOMPARE(wrapper->orientation(),
                     edge == Qt::LeftEdge || edge == Qt::RightEdge ? Qt::Horizontal : Qt::Vertical);
            QCOMPARE(g.a2->parentWidget(), g.root);
            g.verify();
        }
    }

    void dockOntoSiblingCollapsesTheOldSplitter() {
        Grid g;
        QVERIFY(PaneSplitter::dock(g.a2, g.a1, Qt::LeftEdge));
        g.settle();
        auto *wrapper = qobject_cast<PaneSplitter *>(g.a1->parentWidget());
        QCOMPARE(wrapper->widget(0), g.a2);
        QCOMPARE(wrapper->parentWidget(), g.root);
        QCOMPARE(g.root->findChildren<PaneSplitter *>().size(), 2);
        g.verify();
    }

    void handleIsGrabbableBeyondItsLine() {
        for (const auto o : {Qt::Horizontal, Qt::Vertical}) {
            PaneSplitter s(o);
            s.addWidget(new QWidget);
            s.addWidget(new QWidget);
            s.resize(200, 200);
            s.show();
            QCoreApplication::processEvents();
            int grab = 0;
            for (int i = 0; i < 200; ++i) {
                const QPoint p = o == Qt::Horizontal ? QPoint(i, 100) : QPoint(100, i);
                if (qobject_cast<QSplitterHandle *>(s.childAt(p))) ++grab;
            }
            QCOMPARE(grab, 8);
            QCOMPARE(s.handle(1)->mask().boundingRect().size(),
                     o == Qt::Horizontal ? QSize(4, 200) : QSize(200, 4));
            QCOMPARE(s.handle(1)->cursor().shape(),
                     o == Qt::Horizontal ? Qt::SplitHCursor : Qt::SplitVCursor);

            // Pressing and not moving must leave the divider where it is.
            const QList<int> before = s.sizes();
            auto *h = static_cast<SplitHandle *>(s.handle(1));
            h->beginDrag(QPointF(100, 100));
            h->dragTo(QPointF(100, 100));
            h->endDrag();
            QCOMPARE(s.sizes(), before);
        }
    }

    void lineDragMovesOnlyItsSegment() {
        RowGrid g;
        QCOMPARE(RowGrid::lineOf(g.top, g.top->handle(1)),
                 RowGrid::lineOf(g.bottom, g.bottom->handle(1)));
        const QList<int> topBefore = g.top->sizes();
        const QList<int> bottomBefore = g.bottom->sizes();
        auto *h = static_cast<SplitHandle *>(g.top->handle(1));
        h->beginDrag(QPointF(100, 100));
        h->dragTo(QPointF(140, 100));
        h->endDrag();
        QVERIFY(g.top->sizes() != topBefore);
        QCOMPARE(g.bottom->sizes(), bottomBefore);
        QCOMPARE(g.root->orientation(), Qt::Vertical);
        QCOMPARE(g.top->orientation(), Qt::Horizontal);
    }

    void alignedHeaderDragMovesBothSegments() {
        RowGrid g;
        QCOMPARE(RowGrid::lineOf(g.top, g.top->handle(1)),
                 RowGrid::lineOf(g.bottom, g.bottom->handle(1)));
        const int topDelta = g.top->sizes().value(0);
        const int bottomDelta = g.bottom->sizes().value(0);
        auto *h = static_cast<SplitHandle *>(g.top->handle(1));
        h->beginDrag(QPointF(100, 100), true);
        h->dragTo(QPointF(140, 100));
        h->endDrag();
        QCOMPARE(g.top->sizes().value(0), topDelta + 40);
        QCOMPARE(g.bottom->sizes().value(0), bottomDelta + 40);
        QCOMPARE(RowGrid::lineOf(g.top, g.top->handle(1)),
                 RowGrid::lineOf(g.bottom, g.bottom->handle(1)));
        QCOMPARE(g.root->orientation(), Qt::Vertical);
        QCOMPARE(g.top->orientation(), Qt::Horizontal);
    }

    void headerDragLeavesUnalignedSegmentsAlone() {
        RowGrid g;
        // Move only the top divider so the two rows are no longer aligned.
        auto *h = static_cast<SplitHandle *>(g.top->handle(1));
        h->beginDrag(QPointF(100, 100));
        h->dragTo(QPointF(130, 100));
        h->endDrag();
        QVERIFY(RowGrid::lineOf(g.top, g.top->handle(1)) !=
                RowGrid::lineOf(g.bottom, g.bottom->handle(1)));

        const QList<int> bottomBefore = g.bottom->sizes();
        h->beginDrag(QPointF(100, 100), true);
        h->dragTo(QPointF(120, 100));
        h->endDrag();
        QCOMPARE(g.bottom->sizes(), bottomBefore);
    }

    void dockReplacesTheRootSplitter() {
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *root = new PaneSplitter(Qt::Horizontal);
        auto *a = new QLabel("a"), *b = new QLabel("b");
        root->addWidget(a); root->addWidget(b);
        layout->addWidget(root);
        window.resize(400, 300);
        window.show();
        QVERIFY(PaneSplitter::dock(b, a, Qt::TopEdge));
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        QCOMPARE(layout->count(), 1);
        auto *now = qobject_cast<PaneSplitter *>(layout->itemAt(0)->widget());
        QVERIFY(now);
        QCOMPARE(now->orientation(), Qt::Vertical);
        QCOMPARE(now->widget(0), b);
        QCOMPARE(now->widget(1), a);
        QVERIFY(a->isVisible() && b->isVisible());
    }

    void moveTowardSwapsWithTheNeighbour() {
        Grid g;
        QVERIFY(PaneSplitter::moveToward(g.a1, Qt::RightEdge, g.panes()));
        g.settle();
        QCOMPARE(g.b->widget(0), g.a1);
        QCOMPARE(g.a->widget(0), g.b1);
        QVERIFY(PaneSplitter::moveToward(g.a1, Qt::BottomEdge, g.panes()));
        g.settle();
        QCOMPARE(g.b->widget(0), g.b2);
        QCOMPARE(g.b->widget(1), g.a1);
        g.verify();
        // Nothing further down, and the pair is already stacked.
        QVERIFY(!PaneSplitter::moveToward(g.a1, Qt::BottomEdge, g.panes()));
    }

    void moveTowardTurnsSideBySideIntoStacked() {
        QWidget window;
        auto *layout = new QVBoxLayout(&window);
        auto *pair = new PaneSplitter(Qt::Horizontal);
        auto *a = new QLabel("a"), *b = new QLabel("b");
        pair->addWidget(a); pair->addWidget(b);
        layout->addWidget(pair);
        window.resize(400, 300);
        window.show();
        QVERIFY(PaneSplitter::moveToward(b, Qt::TopEdge, {a, b}));
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QCoreApplication::processEvents();
        auto *now = qobject_cast<PaneSplitter *>(a->parentWidget());
        QCOMPARE(now->orientation(), Qt::Vertical);
        QCOMPARE(now->widget(0), b);
    }
};
QTEST_MAIN(PaneSplitterTest)
#include "panesplitter_test.moc"
