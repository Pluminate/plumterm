#include "PaneSplitter.h"

#include <QApplication>
#include <QLayout>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <algorithm>
#include <cstdlib>

namespace {
constexpr int kSnapPx = 10;
constexpr int kMovedPx = 3;
constexpr int kLinePx = 4;  // visible divider
constexpr int kGrabPx = 8;  // resize cursor and drag target, centred on the line
}

// Transparent overlay painted over the window while dragging.
class AlignGuide : public QWidget {
public:
    explicit AlignGuide(QWidget *window) : QWidget(window) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setGeometry(window->rect());
        hide();
    }
    void setLine(const QRect &r) {
        m_line = r;
        setGeometry(parentWidget()->rect());
        raise();
        show();
        update();
    }
protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(m_line, QColor(0xef, 0x44, 0x44));
    }
private:
    QRect m_line;
};

PaneSplitter::PaneSplitter(Qt::Orientation o, QWidget *parent) : QSplitter(o, parent) {
    setChildrenCollapsible(false);
    setHandleWidth(kLinePx);
}

QSplitterHandle *PaneSplitter::createHandle() {
    return new SplitHandle(orientation(), this);
}

bool PaneSplitter::flipAligned(PaneSplitter *a, PaneSplitter *b) {
    if (!a || !b || a == b) return false;
    auto *p = qobject_cast<PaneSplitter *>(a->parentWidget());
    if (!p || p != b->parentWidget() || p->count() != 2) return false;
    if (a->count() != 2 || b->count() != 2) return false;
    if (a->orientation() != b->orientation() || a->orientation() == p->orientation()) return false;

    // Keep a on the first slot, b on the second.
    if (p->indexOf(a) > p->indexOf(b)) std::swap(a, b);

    QPointer<QWidget> focus = QApplication::focusWidget();
    const Qt::Orientation inner = a->orientation();
    const Qt::Orientation outer = p->orientation();
    const QList<int> lineSizes = a->sizes();  // old inner split == new outer split
    const QList<int> crossSizes = p->sizes();

    QWidget *b1 = b->widget(0);
    QWidget *a2 = a->widget(1);

    p->setOrientation(inner);
    a->setOrientation(outer);
    b->setOrientation(outer);
    a->insertWidget(1, b1);
    b->insertWidget(0, a2);

    p->setSizes(lineSizes);
    a->setSizes(crossSizes);
    b->setSizes(crossSizes);

    if (focus) focus->setFocus();
    return true;
}

void PaneSplitter::collapse(QSplitter *splitter) {
    if (!splitter || splitter->count() != 1) return;
    QWidget *survivor = splitter->widget(0);
    QWidget *parent = splitter->parentWidget();
    if (auto *grand = qobject_cast<QSplitter *>(parent)) {
        const QList<int> sizes = grand->sizes();
        grand->replaceWidget(grand->indexOf(splitter), survivor);
        grand->setSizes(sizes);
    } else if (parent && parent->layout()) {
        delete parent->layout()->replaceWidget(splitter, survivor);
    } else {
        return;
    }
    splitter->hide();
    splitter->deleteLater();
}

bool PaneSplitter::dock(QWidget *src, QWidget *dst, Qt::Edge edge) {
    if (!src || !dst || src == dst || src->isAncestorOf(dst) || dst->isAncestorOf(src)) return false;
    QPointer<QSplitter> oldParent = qobject_cast<QSplitter *>(src->parentWidget());
    if (!oldParent) return false;  // the only pane of its tab

    const bool horizontal = edge == Qt::LeftEdge || edge == Qt::RightEdge;
    const bool first = edge == Qt::LeftEdge || edge == Qt::TopEdge;
    auto *wrapper = new PaneSplitter(horizontal ? Qt::Horizontal : Qt::Vertical);

    QWidget *dstParent = dst->parentWidget();
    if (auto *split = qobject_cast<QSplitter *>(dstParent)) {
        const QList<int> sizes = split->sizes();
        split->replaceWidget(split->indexOf(dst), wrapper);
        split->setSizes(sizes);
    } else if (dstParent && dstParent->layout()) {
        delete dstParent->layout()->replaceWidget(dst, wrapper);
    } else {
        delete wrapper;
        return false;
    }

    wrapper->addWidget(first ? src : dst);
    wrapper->addWidget(first ? dst : src);
    src->show();
    dst->show();
    wrapper->show();
    wrapper->setSizes({1 << 16, 1 << 16});

    collapse(oldParent);
    return true;
}

bool PaneSplitter::swap(QWidget *a, QWidget *b) {
    if (!a || !b || a == b || a->isAncestorOf(b) || b->isAncestorOf(a)) return false;
    auto *pa = qobject_cast<QSplitter *>(a->parentWidget());
    auto *pb = qobject_cast<QSplitter *>(b->parentWidget());
    if (!pa || !pb) return false;

    const QList<int> sizesA = pa->sizes();
    const QList<int> sizesB = pb->sizes();
    const int ia = pa->indexOf(a);
    const int ib = pb->indexOf(b);
    auto *placeholder = new QWidget;
    pa->replaceWidget(ia, placeholder);
    pb->replaceWidget(ib, a);
    pa->replaceWidget(ia, b);
    delete placeholder;
    a->show();
    b->show();
    pa->setSizes(sizesA);
    pb->setSizes(sizesB);
    return true;
}

bool PaneSplitter::moveToward(QWidget *src, Qt::Edge side, const QList<QWidget *> &panes) {
    if (!src) return false;
    const bool horizontal = side == Qt::LeftEdge || side == Qt::RightEdge;
    const auto globalRect = [](const QWidget *w) { return QRect(w->mapToGlobal(QPoint(0, 0)), w->size()); };
    const QRect from = globalRect(src);

    // Nearest pane on that side; among equally near ones, the largest overlap.
    QWidget *best = nullptr;
    int bestGap = 0, bestOverlap = 0;
    for (QWidget *w : panes) {
        if (!w || w == src) continue;
        const QRect r = globalRect(w);
        int gap = 0;
        switch (side) {
        case Qt::LeftEdge:   gap = from.left() - r.right(); break;
        case Qt::RightEdge:  gap = r.left() - from.right(); break;
        case Qt::TopEdge:    gap = from.top() - r.bottom(); break;
        case Qt::BottomEdge: gap = r.top() - from.bottom(); break;
        }
        const int overlap = horizontal
            ? std::min(from.bottom(), r.bottom()) - std::max(from.top(), r.top())
            : std::min(from.right(), r.right()) - std::max(from.left(), r.left());
        if (gap <= 0 || overlap <= 0) continue;
        if (!best || gap < bestGap || (gap == bestGap && overlap > bestOverlap)) {
            best = w;
            bestGap = gap;
            bestOverlap = overlap;
        }
    }
    if (best) return swap(src, best);

    auto *parent = qobject_cast<QSplitter *>(src->parentWidget());
    if (!parent || parent->count() != 2 || (parent->orientation() == Qt::Horizontal) == horizontal) return false;
    return dock(src, parent->widget(1 - parent->indexOf(src)), side);
}

SplitHandle::SplitHandle(Qt::Orientation o, PaneSplitter *s) : QSplitterHandle(o, s) {}

// Like QSplitterHandle's own thin-handle mode, but with a wider target: the
// widget overlaps its neighbours, the mask limits painting to the line, and
// mouse events ignore the mask. Qt's base handler is deliberately not called.
void SplitHandle::resizeEvent(QResizeEvent *e) {
    constexpr int m = (kGrabPx - kLinePx) / 2;
    const bool horiz = orientation() == Qt::Horizontal;
    setContentsMargins(horiz ? m : 0, horiz ? 0 : m, horiz ? m : 0, horiz ? 0 : m);
    setMask(QRegion(contentsRect()));
    setAttribute(Qt::WA_MouseNoMask);
    // The base handler sets this cursor; bypassing it means setting it here.
    setCursor(horiz ? Qt::SplitHCursor : Qt::SplitVCursor);
    QWidget::resizeEvent(e);
}

int SplitHandle::axisPos() const {
    // The divider's position, not the widget's: it overhangs by the grab margin.
    return orientation() == Qt::Horizontal ? x() + contentsMargins().left() : y() + contentsMargins().top();
}

void SplitHandle::beginDrag(const QPointF &globalPos) {
    m_press = globalPos;
    m_startPos = axisPos();
    m_dragging = true;
    m_moved = false;
    m_snapTarget = nullptr;
}

void SplitHandle::dragTo(const QPointF &globalPos) {
    if (!m_dragging) return;
    auto *sp = static_cast<PaneSplitter *>(splitter());
    const bool horiz = orientation() == Qt::Horizontal;
    const int idx = sp->indexOf(this);
    if (idx < 1) return;

    const int delta = int((horiz ? globalPos.x() - m_press.x() : globalPos.y() - m_press.y()));
    if (std::abs(delta) >= kMovedPx) m_moved = true;

    const int hw = sp->handleWidth();
    const QPoint origin = sp->mapToGlobal(QPoint(0, 0));
    auto lineAt = [&](int pos) { return (horiz ? origin.x() : origin.y()) + pos + hw / 2; };

    int target = sp->closestLegalPosition(m_startPos + delta, idx);

    // Find the nearest matching divider among sibling splitters.
    m_snapTarget = nullptr;
    int bestLine = 0, bestDist = kSnapPx + 1;
    QRect bestExtent;
    auto *parent = qobject_cast<PaneSplitter *>(sp->parentWidget());
    if (parent && parent->orientation() != sp->orientation()) {
        for (int i = 0; i < parent->count(); ++i) {
            auto *other = qobject_cast<PaneSplitter *>(parent->widget(i));
            if (!other || other == sp || other->orientation() != sp->orientation()) continue;
            for (int j = 1; j < other->count(); ++j) {
                QWidget *h = other->handle(j);
                const QPoint c = h->mapToGlobal(h->rect().center());
                const int line = horiz ? c.x() : c.y();
                const int dist = std::abs(line - lineAt(target));
                if (dist < bestDist) {
                    bestDist = dist;
                    bestLine = line;
                    m_snapTarget = other;
                    bestExtent = QRect(other->mapToGlobal(QPoint(0, 0)), other->size());
                }
            }
        }
    }
    bool snapped = false;
    if (m_snapTarget) {
        const int snappedPos = sp->closestLegalPosition(target + (bestLine - lineAt(target)), idx);
        if (lineAt(snappedPos) == bestLine) {
            target = snappedPos;
            snapped = true;
        }
    }
    if (!snapped) m_snapTarget = nullptr;

    sp->moveSplitter(target, idx);

    if (snapped) {
        QWidget *win = window();
        if (!m_guide) m_guide = new AlignGuide(win);
        const QRect mine(sp->mapToGlobal(QPoint(0, 0)), sp->size());
        const QRect span = mine.united(bestExtent);
        const QPoint tl = win->mapFromGlobal(span.topLeft());
        const QRect line = horiz ? QRect(win->mapFromGlobal(QPoint(bestLine, 0)).x() - 1, tl.y(), 2, span.height())
                                 : QRect(tl.x(), win->mapFromGlobal(QPoint(0, bestLine)).y() - 1, span.width(), 2);
        m_guide->setLine(line);
    } else if (m_guide) {
        m_guide->hide();
    }
}

void SplitHandle::endDrag() {
    if (!m_dragging) return;
    m_dragging = false;
    QPointer<PaneSplitter> mine = static_cast<PaneSplitter *>(splitter());
    QPointer<PaneSplitter> other = m_snapTarget;
    const bool flip = m_moved && other;
    m_snapTarget = nullptr;
    if (m_guide) {
        m_guide->deleteLater();
        m_guide = nullptr;
    }
    if (flip) {
        // Deferred: flipping rebuilds handles, including this one.
        QTimer::singleShot(0, qApp, [mine, other] {
            if (mine && other) PaneSplitter::flipAligned(mine, other);
        });
    }
}

void SplitHandle::mousePressEvent(QMouseEvent *e) {
    if (e->button() == Qt::LeftButton) {
        beginDrag(e->globalPosition());
        e->accept();
        return;
    }
    QSplitterHandle::mousePressEvent(e);
}

void SplitHandle::mouseMoveEvent(QMouseEvent *e) {
    if (m_dragging && (e->buttons() & Qt::LeftButton)) {
        dragTo(e->globalPosition());
        e->accept();
        return;
    }
    QSplitterHandle::mouseMoveEvent(e);
}

void SplitHandle::mouseReleaseEvent(QMouseEvent *e) {
    if (m_dragging && e->button() == Qt::LeftButton) {
        endDrag();
        e->accept();
        return;
    }
    QSplitterHandle::mouseReleaseEvent(e);
}
