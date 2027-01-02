/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#include "DisassemblyView.hpp"
#include "DebugController.hpp"
#include "Mips.hpp"

#include "UserInterface/AppTheme.hpp"

#include <QContextMenuEvent>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include <algorithm>

namespace Debugger
{

enum Column { Gutter, Arrows, Address, Hex, Instruction, Comment };

constexpr int kMaxLanes = 8;
constexpr int kLaneWidth = 7;

DisassemblyView::DisassemblyView(QWidget* parent) : QWidget(parent)
{
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setFamilies({ "Cascadia Mono", "Consolas", mono.family() });
    mono.setStyleHint(QFont::TypeWriter);
    mono.setPointSize(9);
    setFont(mono);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(520, 200);
    setMouseTracking(true);

    m_editor = new QLineEdit(this);
    m_editor->setFont(mono);
    m_editor->setStyleSheet("QLineEdit { padding: 0 3px; border-radius: 2px; }");
    m_editor->installEventFilter(this);
    m_editor->hide();

    auto& controller = DebugController::instance();
    auto repaint = [this]() { update(); };
    connect(&controller, &DebugController::changed, this, repaint);
    connect(&controller, &DebugController::breakpointsChanged, this, repaint);
    connect(&controller, &DebugController::symbolsChanged, this, repaint);
    connect(&controller, &DebugController::statusChanged, this, repaint);
    connect(&controller, &DebugController::halted, this, repaint);
    connect(&controller, &DebugController::resumed, this, repaint);
}

int DisassemblyView::rowHeight() const
{
    return fontMetrics().height() + 4;
}

int DisassemblyView::visibleRows() const
{
    return std::max(1, height() / rowHeight());
}

int DisassemblyView::columnX(int column) const
{
    const int ch = fontMetrics().horizontalAdvance('0');
    const int widths[] = { 22, kMaxLanes * kLaneWidth + 10, ch * 10, ch * 10, ch * 34 };
    int x = 0;
    for (int i = 0; i < column; i++)
        x += widths[i];
    return x;
}

uint32_t DisassemblyView::addressAt(int y) const
{
    return m_top + static_cast<uint32_t>(y / rowHeight()) * 4;
}

void DisassemblyView::show(uint32_t address)
{
    address &= ~3u;
    const uint32_t lead = static_cast<uint32_t>(visibleRows() / 3) * 4;
    m_top = address - std::min(address, lead);
    m_cursor = address;
    update();
}

void DisassemblyView::navigate(uint32_t address)
{
    cancelEdit();
    m_back.append({ m_top, m_cursor });
    if (m_back.size() > 100)
        m_back.removeFirst();
    m_forward.clear();
    show(address);
    emit navigated();
}

void DisassemblyView::reveal(uint32_t address)
{
    const uint32_t last = m_top + static_cast<uint32_t>(visibleRows() - 2) * 4;
    if (address >= m_top && address <= last)
    {
        m_cursor = address;
        update();
    }
    else
    {
        navigate(address);
    }
}

void DisassemblyView::back()
{
    if (m_back.isEmpty())
        return;
    cancelEdit();
    m_forward.append({ m_top, m_cursor });
    const Position p = m_back.takeLast();
    m_top = p.top;
    m_cursor = p.cursor;
    update();
    emit navigated();
}

void DisassemblyView::forward()
{
    if (m_forward.isEmpty())
        return;
    cancelEdit();
    m_back.append({ m_top, m_cursor });
    const Position p = m_forward.takeLast();
    m_top = p.top;
    m_cursor = p.cursor;
    update();
    emit navigated();
}

void DisassemblyView::scroll(int instructions)
{
    cancelEdit();
    m_top += static_cast<uint32_t>(instructions * 4);
    update();
}

void DisassemblyView::moveCursor(int instructions)
{
    m_cursor += static_cast<uint32_t>(instructions * 4);
    const uint32_t rows = static_cast<uint32_t>(std::max(1, visibleRows() - 1));
    if (static_cast<int32_t>(m_cursor - m_top) < 0)
        m_top = m_cursor;
    else if (m_cursor - m_top >= rows * 4)
        m_top = m_cursor - (rows - 1) * 4;
    update();
    emit navigated();
}

void DisassemblyView::toggleBreakpoint(uint32_t address)
{
    auto& controller = DebugController::instance();
    for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
    {
        if (bp.address == address && bp.types == CoreDebugBreakExec && bp.owner == CoreDebugBreakOwner::User)
        {
            controller.removeBreakpoint(address, CoreDebugBreakExec);
            return;
        }
    }
    CoreDebugBreakpoint bp;
    bp.address = address;
    if (!controller.addBreakpoint(bp))
        emit message("Too many breakpoints", true);
}

void DisassemblyView::follow(uint32_t address)
{
    uint32_t word = 0;
    if (!CoreDebugReadWord(address, word))
        return;
    const Mips::Flow flow = Mips::analyze(word, address);
    CoreDebugRegisters regs;
    if (flow.hasTarget)
        navigate(flow.target);
    else if (flow.kind != Mips::Flow::None && CoreDebugGetRegisters(regs))
        navigate(static_cast<uint32_t>(regs.gpr[(word >> 21) & 31]));
}

void DisassemblyView::editInstruction(uint32_t address)
{
    uint32_t word = 0;
    if (!CoreDebugReadWord(address, word))
    {
        emit message("No game memory at " + hex32(address), true);
        return;
    }
    reveal(address);
    m_editing = address;
    const int row = static_cast<int>((address - m_top) / 4);
    m_editor->setGeometry(columnX(Instruction) - 4, row * rowHeight(),
                          columnX(Comment) - columnX(Instruction), rowHeight());
    m_editor->setText(Mips::disassemble(word, address));
    m_editor->selectAll();
    m_editor->show();
    m_editor->setFocus();
}

void DisassemblyView::commitEdit()
{
    uint32_t word = 0;
    QString error;
    if (!Mips::assemble(m_editor->text(), m_editing, word, error))
    {
        emit message(error, true);
        return; // the editor stays open for another try
    }
    cancelEdit();
    if (DebugController::instance().patch(m_editing, word))
        emit message(QString("Wrote %1 at %2").arg(hex32(word), hex32(m_editing)), false);
    else
        emit message("That address can't be written (pause first if it has a read or write breakpoint)", true);
}

void DisassemblyView::cancelEdit()
{
    if (m_editor != nullptr && !m_editor->isHidden())
    {
        m_editor->hide();
        setFocus();
    }
}

bool DisassemblyView::eventFilter(QObject* object, QEvent* event)
{
    if (object == m_editor && (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride))
    {
        const int key = static_cast<QKeyEvent*>(event)->key();
        if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Escape)
        {
            // keeps the dialog from acting on the key as well
            event->accept();
            if (event->type() == QEvent::KeyPress)
            {
                if (key == Qt::Key_Escape)
                    cancelEdit();
                else
                    commitEdit();
            }
            return true;
        }
    }
    return QWidget::eventFilter(object, event);
}

void DisassemblyView::paintEvent(QPaintEvent*)
{
    const auto& tokens = UserInterface::AppTheme::tokens();
    auto& controller = DebugController::instance();
    QPainter p(this);
    p.fillRect(rect(), tokens.well);
    // the margin that takes breakpoints, set apart so it reads as something to click
    p.fillRect(QRect(0, 0, columnX(Arrows), height()), tokens.panel2);
    p.setPen(tokens.line);
    p.drawLine(columnX(Arrows), 0, columnX(Arrows), height());

    const int rh = rowHeight();
    const int rows = height() / rh + 1;
    const int baseline = 2 + fontMetrics().ascent();

    CoreDebugRegisters regs;
    const bool haveRegs = CoreDebugGetRegisters(regs);
    const bool halted = controller.isHalted();
    const auto breakpoints = CoreDebugGetBreakpoints();

    struct Arrow { int from, to; QColor color; bool dashed; };
    QVector<Arrow> arrows;

    // branches just outside the view may point into it
    constexpr int kMargin = 64;
    for (int row = -kMargin; row < rows + kMargin; row++)
    {
        const uint32_t address = m_top + static_cast<uint32_t>(row * 4);
        uint32_t word = 0;
        if (!CoreDebugReadWord(address, word))
            continue;
        const Mips::Flow flow = Mips::analyze(word, address);
        if (!flow.hasTarget || Mips::isCall(flow))
            continue;
        const int to = static_cast<int32_t>(flow.target - m_top) / 4;
        const bool visible = (row >= 0 && row < rows) || (to >= 0 && to < rows);
        if (!visible || std::abs(to - row) > 4096)
            continue;

        Arrow arrow{ row, to, tokens.muted, false };
        if (address == m_cursor || flow.target == m_cursor)
            arrow.color = tokens.accent;
        if (halted && haveRegs && address == regs.pc && flow.conditional)
        {
            // FCR31 isn't exposed: a COP1 branch's outcome is unknown
            if ((word >> 26) != 0x11)
            {
                const bool taken = Mips::isTaken(word, regs, 0);
                arrow.color = taken ? tokens.ok : tokens.faint;
                arrow.dashed = !taken;
            }
        }
        arrows.append(arrow);
    }

    for (int row = 0; row < rows; row++)
    {
        const uint32_t address = m_top + static_cast<uint32_t>(row * 4);
        const int y = row * rh;
        const QRect line(0, y, width(), rh);
        const bool isPC = haveRegs && halted && address == regs.pc;

        if (isPC)                                  p.fillRect(line, tokens.okTint);
        else if (controller.isPatched(address))    p.fillRect(line, tokens.warnTint);
        if (address == m_cursor)                   p.fillRect(line, tokens.accentTint);

        // where a click would put one
        const QRect dot(columnX(Arrows) / 2 - 5, y + rh / 2 - 5, 10, 10);
        bool hasBreakpoint = false;
        for (const CoreDebugBreakpoint& bp : breakpoints)
        {
            if (bp.address != address || !(bp.types & CoreDebugBreakExec) || bp.owner == CoreDebugBreakOwner::Temporary)
                continue;
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QPen(tokens.bad, 1.5));
            p.setBrush(bp.enabled ? QBrush(tokens.bad) : QBrush(Qt::NoBrush));
            p.drawEllipse(dot);
            if (!bp.condition.empty()) // a hole marks a condition
            {
                p.setPen(Qt::NoPen);
                p.setBrush(tokens.panel2);
                p.drawEllipse(dot.adjusted(3, 3, -3, -3));
            }
            p.setRenderHint(QPainter::Antialiasing, false);
            hasBreakpoint = true;
        }
        if (row == m_hoverRow && !hasBreakpoint)
        {
            QColor ghost = tokens.bad;
            ghost.setAlpha(110);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(Qt::NoPen);
            p.setBrush(ghost);
            p.drawEllipse(dot);
            p.setRenderHint(QPainter::Antialiasing, false);
        }

        p.setPen(isPC ? tokens.ink : tokens.muted);
        p.drawText(columnX(Address), y + baseline, hex32(address));

        uint32_t word = 0;
        if (!CoreDebugReadWord(address, word))
        {
            p.setPen(tokens.faint);
            p.drawText(columnX(Hex), y + baseline, "????????");
            continue;
        }
        p.setPen(tokens.faint);
        p.drawText(columnX(Hex), y + baseline, hex32(word));

        // an instruction after a jump runs before the jump does
        uint32_t previous = 0;
        const bool delaySlot = CoreDebugReadWord(address - 4, previous) &&
                               Mips::analyze(previous, address - 4).kind != Mips::Flow::None;
        const Mips::Flow flow = Mips::analyze(word, address);
        const QString text = Mips::disassemble(word, address);
        const int x = columnX(Instruction) + (delaySlot ? fontMetrics().horizontalAdvance("  ") : 0);
        if (delaySlot)
        {
            p.setPen(tokens.faint);
            p.drawText(columnX(Instruction), y + baseline, QString::fromUtf8("·"));
        }
        const int mnemonicEnd = text.indexOf(' ');
        p.setPen(flow.kind != Mips::Flow::None ? tokens.accentInk : tokens.ink);
        p.drawText(x, y + baseline, text.left(mnemonicEnd < 0 ? text.size() : mnemonicEnd));
        if (mnemonicEnd >= 0)
        {
            p.setPen(tokens.ink);
            p.drawText(x + fontMetrics().horizontalAdvance(text.left(mnemonicEnd)), y + baseline,
                       text.mid(mnemonicEnd));
        }

        // names, targets and, for the current instruction, what it will do
        QStringList notes;
        const QString symbol = controller.symbolAt(address);
        if (!symbol.isEmpty())
            notes << symbol + ":";
        for (const CoreDebugBreakpoint& bp : breakpoints)
        {
            if (bp.address == address && bp.types == CoreDebugBreakExec && !bp.condition.empty())
                notes << "break when " + QString::fromStdString(bp.condition);
        }
        if (flow.hasTarget)
        {
            const QString target = controller.describe(flow.target);
            if (!target.isEmpty())
                notes << QString::fromUtf8("→ ") + target;
        }
        if (isPC)
        {
            uint32_t accessed = 0, value = 0;
            bool store = false;
            if (flow.conditional && (word >> 26) != 0x11)
                notes << (Mips::isTaken(word, regs, 0) ? "branch taken" : "branch not taken");
            else if (Mips::memoryOperand(word, regs, accessed, store))
            {
                QString note = (store ? "writes " : "reads ") + hex32(accessed);
                if (CoreDebugReadWord(accessed & ~3u, value))
                    note += " = " + hex32(value);
                notes << note;
            }
        }
        if (!notes.isEmpty())
        {
            p.setPen(tokens.ink2);
            p.drawText(columnX(Comment), y + baseline, notes.join("  "));
        }
    }

    // short jumps sit nearest the code, longer ones go around them
    std::sort(arrows.begin(), arrows.end(), [](const Arrow& a, const Arrow& b) {
        return std::abs(a.to - a.from) < std::abs(b.to - b.from);
    });
    QVector<QVector<QPair<int, int>>> lanes(kMaxLanes);
    const int right = columnX(Address) - 4;
    for (const Arrow& arrow : arrows)
    {
        const int low = std::min(arrow.from, arrow.to), high = std::max(arrow.from, arrow.to);
        int lane = 0;
        for (; lane < kMaxLanes - 1; lane++)
        {
            const bool free = std::none_of(lanes[lane].begin(), lanes[lane].end(),
                [&](const QPair<int, int>& s) { return low <= s.second && s.first <= high; });
            if (free)
                break;
        }
        lanes[lane].append({ low, high });

        const int x = right - 8 - lane * kLaneWidth;
        const int y1 = arrow.from * rh + rh / 2, y2 = arrow.to * rh + rh / 2;
        p.setPen(QPen(arrow.color, 1, arrow.dashed ? Qt::DashLine : Qt::SolidLine));
        p.drawLine(right, y1, x, y1);
        p.drawLine(x, y1, x, y2);
        p.drawLine(x, y2, right, y2);
        p.setBrush(arrow.color);
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygon({ QPoint(right + 1, y2), QPoint(right - 5, y2 - 4), QPoint(right - 5, y2 + 4) }));
    }
}

void DisassemblyView::wheelEvent(QWheelEvent* event)
{
    scroll(-event->angleDelta().y() / 40);
    event->accept();
}

void DisassemblyView::keyPressEvent(QKeyEvent* event)
{
    if (event->modifiers() & Qt::AltModifier)
    {
        if (event->key() == Qt::Key_Left)  { back(); return; }
        if (event->key() == Qt::Key_Right) { forward(); return; }
    }
    switch (event->key())
    {
    case Qt::Key_Up:       moveCursor(-1); return;
    case Qt::Key_Down:     moveCursor(1); return;
    case Qt::Key_PageUp:   moveCursor(-(visibleRows() - 1)); return;
    case Qt::Key_PageDown: moveCursor(visibleRows() - 1); return;
    case Qt::Key_F9:       toggleBreakpoint(m_cursor); return;
    case Qt::Key_F2:       editInstruction(m_cursor); return;
    case Qt::Key_Return:
    case Qt::Key_Enter:    follow(m_cursor); return;
    case Qt::Key_Backspace: back(); return;
    default: break;
    }
    QWidget::keyPressEvent(event);
}

void DisassemblyView::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::BackButton)    { back(); return; }
    if (event->button() == Qt::ForwardButton) { forward(); return; }
    cancelEdit();
    setFocus();
    m_cursor = addressAt(event->position().toPoint().y());
    if (event->button() == Qt::LeftButton && event->position().x() < columnX(Arrows))
        toggleBreakpoint(m_cursor);
    update();
    emit navigated();
}

void DisassemblyView::mouseMoveEvent(QMouseEvent* event)
{
    const bool inMargin = event->position().x() < columnX(Arrows);
    const int row = inMargin ? event->position().toPoint().y() / rowHeight() : -1;
    setCursor(inMargin ? Qt::PointingHandCursor : Qt::ArrowCursor);
    setToolTip(inMargin ? "Click to add or remove a breakpoint (F9)" : QString());
    if (row != m_hoverRow)
    {
        m_hoverRow = row;
        update();
    }
}

void DisassemblyView::leaveEvent(QEvent* event)
{
    m_hoverRow = -1;
    update();
    QWidget::leaveEvent(event);
}

void DisassemblyView::mouseDoubleClickEvent(QMouseEvent* event)
{
    if (event->button() != Qt::LeftButton || event->position().x() < columnX(Arrows))
        return;
    const uint32_t address = addressAt(event->position().toPoint().y());
    uint32_t word = 0;
    if (CoreDebugReadWord(address, word) && Mips::analyze(word, address).kind != Mips::Flow::None)
        follow(address);
    else
        editInstruction(address);
}

void DisassemblyView::contextMenuEvent(QContextMenuEvent* event)
{
    cancelEdit();
    m_cursor = addressAt(event->pos().y());
    update();
    emit contextRequested(m_cursor, event->globalPos());
}

void DisassemblyView::resizeEvent(QResizeEvent*)
{
    cancelEdit();
}

} // namespace Debugger
