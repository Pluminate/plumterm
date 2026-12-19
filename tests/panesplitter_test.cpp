#include <QtTest>
#include <QLabel>
#include "PaneSplitter.h"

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
};
QTEST_MAIN(PaneSplitterTest)
#include "panesplitter_test.moc"
