/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef DEBUGGER_DISASSEMBLYVIEW_HPP
#define DEBUGGER_DISASSEMBLYVIEW_HPP

#include <QLineEdit>
#include <QVector>
#include <QWidget>

#include <cstdint>

namespace Debugger
{

// A listing of code with a breakpoint margin, arrows from branches to their
// targets, symbol names, and in-place assembly. Keeps its own history.
class DisassemblyView : public QWidget
{
    Q_OBJECT

  public:
    explicit DisassemblyView(QWidget* parent = nullptr);

    uint32_t cursor() const { return m_cursor; }
    uint32_t top() const { return m_top; }
    int visibleRows() const;

    // Jumps there, remembering where it was.
    void navigate(uint32_t address);
    // Scrolls only when the address isn't on screen.
    void reveal(uint32_t address);
    void back();
    void forward();
    bool canGoBack() const { return !m_back.isEmpty(); }
    bool canGoForward() const { return !m_forward.isEmpty(); }

    void toggleBreakpoint(uint32_t address);
    void editInstruction(uint32_t address);
    void follow(uint32_t address);

  signals:
    void navigated();
    void message(const QString& text, bool isError);
    void contextRequested(uint32_t address, const QPoint& globalPosition);

  protected:
    void paintEvent(QPaintEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    bool eventFilter(QObject* object, QEvent* event) override;

  private:
    struct Position { uint32_t top, cursor; };

    int rowHeight() const;
    int columnX(int column) const; // gutter, arrows, address, hex, instruction, comment
    uint32_t addressAt(int y) const;
    void moveCursor(int instructions);
    void scroll(int instructions);
    void show(uint32_t address);
    void commitEdit();
    void cancelEdit();

    uint32_t m_top = 0x80000000;
    uint32_t m_cursor = 0x80000000;
    QVector<Position> m_back, m_forward;
    QLineEdit* m_editor = nullptr;
    uint32_t m_editing = 0;
    int m_hoverRow = -1; // the row whose breakpoint margin is under the mouse
};

} // namespace Debugger

#endif // DEBUGGER_DISASSEMBLYVIEW_HPP
