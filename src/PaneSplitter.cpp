#include "PaneSplitter.h"

#include <QApplication>
#include <QMouseEvent>
#include <QPainter>
#include <QTimer>
#include <algorithm>
#include <cstdlib>

namespace {
constexpr int kSnapPx = 10;
constexpr int kMovedPx = 3;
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
    setHandleWidth(2);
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

SplitHandle::SplitHandle(Qt::Orientation o, PaneSplitter *s) : QSplitterHandle(o, s) {}

int SplitHandle::axisPos() const {
    return orientation() == Qt::Horizontal ? x() : y();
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
