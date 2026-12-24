#include "PaneSplitter.h"

#include <QApplication>
#include <QLayout>
#include <QMouseEvent>
#include <algorithm>
#include <cstdlib>
#include <limits>

namespace {
constexpr int kLinePx = 4;  // visible divider
constexpr int kGrabPx = 8;  // resize cursor and drag target, centred on the line
constexpr int kAlignedPx = 1;  // divider lines this close count as aligned
}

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

int SplitHandle::dividerLine() const {
    auto *sp = static_cast<QSplitter *>(splitter());
    const bool horiz = orientation() == Qt::Horizontal;
    const QPoint origin = sp->mapToGlobal(QPoint(0, 0));
    return (horiz ? origin.x() : origin.y()) + axisPos() + sp->handleWidth() / 2;
}

void SplitHandle::beginDrag(const QPointF &globalPos, bool moveAligned) {
    m_press = globalPos;
    m_dragging = true;
    m_group.clear();
    m_group.append({this, axisPos()});
    if (!moveAligned) return;

    // A header drag keeps collinear divider segments of sibling rows/columns
    // together, so the layout stays aligned while the group is resized.
    auto *sp = static_cast<PaneSplitter *>(splitter());
    auto *parent = qobject_cast<PaneSplitter *>(sp->parentWidget());
    if (!parent || parent->count() < 2 || parent->orientation() == sp->orientation()) return;
    const int line = dividerLine();
    for (int i = 0; i < parent->count(); ++i) {
        auto *other = qobject_cast<PaneSplitter *>(parent->widget(i));
        if (!other || other == sp || other->orientation() != sp->orientation()) continue;
        for (int j = 1; j < other->count(); ++j) {
            auto *h = dynamic_cast<SplitHandle *>(other->handle(j));
            if (h && std::abs(h->dividerLine() - line) <= kAlignedPx)
                m_group.append({h, h->axisPos()});
        }
    }
}

void SplitHandle::dragTo(const QPointF &globalPos) {
    if (!m_dragging) return;
    const bool horiz = orientation() == Qt::Horizontal;
    const int delta = int((horiz ? globalPos.x() - m_press.x() : globalPos.y() - m_press.y()));

    // Clamp once for the whole group so one handle hitting its minimum size
    // cannot leave the previously aligned segments out of line.
    constexpr int kInf = std::numeric_limits<int>::max() / 4;
    int minDelta = -kInf, maxDelta = kInf;
    for (const AlignedHandle &entry : m_group) {
        SplitHandle *h = entry.handle;
        if (!h) continue;
        auto *sp = static_cast<PaneSplitter *>(h->splitter());
        const int idx = sp->indexOf(h);
        if (idx < 1) continue;
        const int extent = horiz ? sp->width() : sp->height();
        minDelta = std::max(minDelta, sp->closestLegalPosition(0, idx) - entry.startPos);
        maxDelta = std::min(maxDelta, sp->closestLegalPosition(extent, idx) - entry.startPos);
    }
    if (minDelta > maxDelta) return;
    const int move = std::clamp(delta, minDelta, maxDelta);

    for (const AlignedHandle &entry : m_group) {
        SplitHandle *h = entry.handle;
        if (!h) continue;
        auto *sp = static_cast<PaneSplitter *>(h->splitter());
        const int idx = sp->indexOf(h);
        if (idx >= 1) sp->moveSplitter(entry.startPos + move, idx);
    }
}

void SplitHandle::endDrag() {
    if (!m_dragging) return;
    m_dragging = false;
    m_group.clear();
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
