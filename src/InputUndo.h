#pragma once
#include <QElapsedTimer>
#include <QList>
#include <QString>

// Editor-style undo/redo for text entered at a prompt. The shell owns the line, so this only mirrors what we sent:
// undo erases with DEL, redo re-sends. Anything that may move the cursor or rewrite the line must call reset().
class InputUndo {
public:
    struct Step {
        int erase = 0;       // DELs to send
        QString insert;      // text to send
        bool paste = false;  // send `insert` as a paste
    };

    void reset() { m_text.clear(); m_undo.clear(); m_redo.clear(); }

    void type(const QString &s) {
        const bool merge = m_redo.isEmpty() && !m_undo.isEmpty() && m_undo.last().kind == Typed
            && m_clock.isValid() && m_clock.elapsed() < kPauseMs
            && !(m_undo.last().text.back().isSpace() && !s.front().isSpace());  // new word = new step
        if (merge) m_undo.last().text += s; else m_undo.append({Typed, s});
        m_redo.clear();
        m_text += s;
        m_clock.start();
    }

    void paste(const QString &s) {
        m_undo.append({Pasted, s});
        m_redo.clear();
        m_text += s;
    }

    void backspace() {
        if (m_text.isEmpty()) { reset(); return; }  // erasing text we never saw
        const int n = m_text.size() > 1 && m_text.back().isLowSurrogate() ? 2 : 1;
        const QString gone = m_text.right(n);
        m_text.chop(n);
        if (m_redo.isEmpty() && !m_undo.isEmpty() && m_undo.last().kind == Erased
            && m_clock.isValid() && m_clock.elapsed() < kPauseMs)
            m_undo.last().text.prepend(gone);
        else
            m_undo.append({Erased, gone});
        m_redo.clear();
        m_clock.start();
    }

    Step undo() {
        if (m_undo.isEmpty()) return {};
        const Edit e = m_undo.takeLast();
        m_redo.append(e);
        m_clock.invalidate();
        if (e.kind == Erased) {
            m_text += e.text;
            // Newlines/tabs must go back as a paste, or the shell would run or complete them.
            return {0, e.text, e.text.contains(QLatin1Char('\r')) || e.text.contains(QLatin1Char('\t'))};
        }
        m_text.chop(e.text.size());
        return {length(e.text), {}, false};
    }

    Step redo() {
        if (m_redo.isEmpty()) return {};
        const Edit e = m_redo.takeLast();
        m_undo.append(e);
        m_clock.invalidate();
        if (e.kind == Erased) { m_text.chop(e.text.size()); return {length(e.text), {}, false}; }
        m_text += e.text;
        return {0, e.text, e.kind == Pasted};
    }

private:
    enum Kind { Typed, Pasted, Erased };
    struct Edit { Kind kind; QString text; };
    static int length(const QString &s) { return int(s.toUcs4().size()); }
    static constexpr int kPauseMs = 1000;

    QString m_text;
    QList<Edit> m_undo, m_redo;
    QElapsedTimer m_clock;
};
