#pragma once

#include <QPointer>
#include <QSplitter>
#include <QSplitterHandle>

class AlignGuide;
class PaneSplitter;

// Splitter handle that snaps to the matching divider of a sibling splitter
// (showing a red guide line) and, once aligned, lets the layout flip so the
// shared divider becomes two independently movable segments.
class SplitHandle : public QSplitterHandle {
public:
    SplitHandle(Qt::Orientation o, PaneSplitter *s);

    // Drag API (also driven by the pane header).
    void beginDrag(const QPointF &globalPos);
    void dragTo(const QPointF &globalPos);
    void endDrag();

protected:
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    int axisPos() const;

    QPointF m_press;
    int m_startPos = 0;
    bool m_dragging = false;
    bool m_moved = false;
    QPointer<PaneSplitter> m_snapTarget;  // sibling splitter aligned with at the moment
    AlignGuide *m_guide = nullptr;
};

class PaneSplitter : public QSplitter {
    Q_OBJECT
public:
    explicit PaneSplitter(Qt::Orientation o, QWidget *parent = nullptr);

    using QSplitter::closestLegalPosition;
    using QSplitter::moveSplitter;

    // Given two aligned sibling splitters (children of the same perpendicular
    // parent, two children each), rotate the 2x2 grid: columns-of-rows becomes
    // rows-of-columns and vice versa. Pane widgets are reparented, not recreated.
    static bool flipAligned(PaneSplitter *a, PaneSplitter *b);

    // Moving panes. Widgets are reparented, never recreated, so shells survive.

    // Re-dock src on the given edge of dst, giving each half of dst's space.
    static bool dock(QWidget *src, QWidget *dst, Qt::Edge edge);
    // Exchange the positions of two widgets that live in splitters.
    static bool swap(QWidget *a, QWidget *b);
    // Move src one step: swap with the pane on that side, or, if there is none,
    // turn a side-by-side pair into a stacked one (and vice versa).
    static bool moveToward(QWidget *src, Qt::Edge side, const QList<QWidget *> &panes);
    // Replace a splitter that has a single child left with that child.
    static void collapse(QSplitter *splitter);

protected:
    QSplitterHandle *createHandle() override;
};
