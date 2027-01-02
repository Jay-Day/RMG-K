/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "DebuggerDialog.hpp"

#include <RMG-Core/DebuggerCondition.hpp>

#include "UserInterface/AppTheme.hpp"
#include "UserInterface/Debugger/DebugController.hpp"
#include "UserInterface/Debugger/DisassemblyView.hpp"
#include "UserInterface/Debugger/GdbServer.hpp"
#include "UserInterface/Debugger/Mips.hpp"
#include "UserInterface/Debugger/TabClose.hpp"
#include "UserInterface/Debugger/TintDelegate.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QInputDialog>
#include <QMenu>
#include <QSplitter>
#include <QTabBar>
#include <QVBoxLayout>

#include <cstring>

using namespace UserInterface::Dialog;
using Debugger::DebugController;
using Debugger::DisassemblyView;
using Debugger::hex32;
namespace Mips = Debugger::Mips;

namespace
{

enum ExtraRegister { RegHi = 32, RegLo, RegPC, RegStatus, RegCause, RegBadVAddr, RegCount };

QString registerName(int index)
{
    static const char* const extra[] = { "hi", "lo", "pc", "status", "cause", "badvaddr" };
    return index < 32 ? Mips::RegisterNames[index] : extra[index - 32];
}

uint64_t registerValue(const CoreDebugRegisters& r, int index)
{
    switch (index)
    {
    case RegHi: return r.hi;
    case RegLo: return r.lo;
    case RegPC: return r.pc;
    case RegStatus: return r.status;
    case RegCause: return r.cause;
    case RegBadVAddr: return r.badVAddr;
    default: return r.gpr[index];
    }
}

// shown after a register's name
QString breakpointMarker(int reg)
{
    const uint32_t types = reg < CoreDebugRegisterCount && (reg < 34 || reg >= CoreDebugRegisterFpr0)
                               ? CoreDebugGetRegisterBreakpoint(reg) : 0;
    if (types == 0)
        return {};
    return QString(" [%1%2]").arg((types & CoreDebugBreakRead) ? "R" : "", (types & CoreDebugBreakWrite) ? "W" : "");
}

// "Add read breakpoint on sp", or "Remove" when there already is one
void addRegisterBreakpointActions(QMenu& menu, int reg)
{
    const QString name = Debugger::breakpointRegisterName(reg);
    const uint32_t types = CoreDebugGetRegisterBreakpoint(reg);
    for (uint32_t type : { CoreDebugBreakRead, CoreDebugBreakWrite })
    {
        const bool set = types & type;
        const QString kind = type == CoreDebugBreakRead ? "read" : "write";
        QAction* action = menu.addAction(
            QIcon::fromTheme(set ? "delete-bin-line" : type == CoreDebugBreakRead ? "eye-line" : "pencil-line"),
            QString("%1 %2 breakpoint on register %3").arg(set ? "Remove" : "Add", kind, name));
        QObject::connect(action, &QAction::triggered, &menu, [reg, type]() {
            DebugController::instance().setRegisterBreakpoint(reg, CoreDebugGetRegisterBreakpoint(reg) ^ type);
        });
    }
}

QString typeName(uint32_t types)
{
    if (types == CoreDebugBreakExec) return "Execute";
    if (types == CoreDebugBreakRead) return "Read";
    if (types == CoreDebugBreakWrite) return "Write";
    return "Read/write";
}

QPushButton* button(const QString& text, const QString& tip, QWidget* parent)
{
    QPushButton* b = new QPushButton(text, parent);
    b->setToolTip(tip);
    b->setAutoDefault(false); // Enter belongs to the field or listing in use
    return b;
}

// themed icons follow the light or dark appearance by themselves
QPushButton* button(const char* icon, const QString& text, const QString& tip, QWidget* parent)
{
    QPushButton* b = button(text, tip, parent);
    b->setIcon(QIcon::fromTheme(icon));
    return b;
}

QFont monospace()
{
    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setFamilies({ "Cascadia Mono", "Consolas", mono.family() });
    mono.setStyleHint(QFont::TypeWriter);
    mono.setPointSize(9);
    return mono;
}

QTableWidget* registerTable(const QStringList& headers, int rows, QWidget* parent)
{
    QTableWidget* table = new QTableWidget(rows, headers.size(), parent);
    table->setFont(monospace());
    table->setHorizontalHeaderLabels(headers);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(table->fontMetrics().height() + 6);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setItemDelegate(new Debugger::TintDelegate(table));
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    return table;
}

} // namespace

DebuggerDialog::DebuggerDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle("N64 Debugger");
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setWindowFlags(Qt::Window);
    resize(1280, 760);

    auto& controller = DebugController::instance();

    QVBoxLayout* root = new QVBoxLayout(this);

    // ── Toolbar ──
    QHBoxLayout* bar = new QHBoxLayout();
    m_backButton = button(QString::fromUtf8("◀"), "Back (Alt+Left)", this);
    m_forwardButton = button(QString::fromUtf8("▶"), "Forward (Alt+Right)", this);
    m_address = new QLineEdit(this);
    m_address->setFont(monospace());
    m_address->setPlaceholderText("Address, symbol or register");
    m_address->setMinimumWidth(220);
    m_pcButton = button("crosshair-line", "Current (PC)", "Show the instruction the CPU is stopped on (the program counter)", this);
    m_raButton = button("return-line", "Return (RA)", "Show where the current function returns to (the ra register)", this);
    m_runButton = button("pause-line", "Pause", "Pause or run (F5)", this);
    m_stepButton = button("step-into-line", "Step", "Run one instruction (F11)", this);
    m_overButton = button("step-over-line", "Step over", "Run one instruction, or a whole call (F10)", this);
    m_breakpointsCheck = new QCheckBox("Breakpoints", this);
    m_breakpointsCheck->setChecked(controller.breakpointsEnabled());
    bar->addWidget(m_backButton);
    bar->addWidget(m_forwardButton);
    bar->addWidget(m_address, 1);
    bar->addWidget(m_pcButton);
    bar->addWidget(m_raButton);
    bar->addStretch(1);
    bar->addWidget(m_breakpointsCheck);
    bar->addWidget(m_runButton);
    bar->addWidget(m_stepButton);
    bar->addWidget(m_overButton);
    root->addLayout(bar);

    // ── Code tabs and side panels ──
    QSplitter* splitter = new QSplitter(Qt::Horizontal, this);
    splitter->setChildrenCollapsible(false);
    m_code = new QTabWidget(splitter);
    m_code->setMovable(true);
    QPushButton* newTab = button("+", "New code tab (Ctrl+T)", m_code);
    newTab->setProperty("kind", "ghost");
    m_code->setCornerWidget(newTab);

    m_side = new QTabWidget(splitter);
    m_side->addTab(buildRegisters(), "Registers");
    m_side->addTab(buildBreakpoints(), "Breakpoints");
    m_side->addTab(buildBookmarks(), "Bookmarks");
    m_side->addTab(buildSymbols(), "Symbols");
    m_stack = new QListWidget(this);
    m_stack->setFont(monospace());
    m_stack->setToolTip("Calls found by looking through the stack: an approximation");
    m_side->addTab(m_stack, "Call stack");
    connect(m_stack, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        view()->navigate(item->data(Qt::UserRole).toUInt());
    });
    m_side->setMinimumWidth(480);
    splitter->setStretchFactor(0, 1);
    splitter->setStretchFactor(1, 0);
    root->addWidget(splitter, 1);

    // ── Status and GDB ──
    QHBoxLayout* bottom = new QHBoxLayout();
    m_status = new QLabel(this);
    m_status->setProperty("role", "muted");
    m_message = new QLabel(this);
    m_gdbCheck = new QCheckBox("GDB server on localhost, port", this);
    m_gdbPort = new QSpinBox(this);
    m_gdbPort->setRange(1024, 65535);
    m_gdbPort->setValue(9123);
    bottom->addWidget(m_status);
    bottom->addSpacing(16);
    bottom->addWidget(m_message, 1);
    bottom->addWidget(m_gdbCheck);
    bottom->addWidget(m_gdbPort);
    root->addLayout(bottom);

    m_gdb = new Debugger::GdbServer(this);

    addCodeTab(0x80000400);

    // ── Connections ──
    connect(m_backButton, &QPushButton::clicked, this, [this]() { view()->back(); });
    connect(m_forwardButton, &QPushButton::clicked, this, [this]() { view()->forward(); });
    connect(m_address, &QLineEdit::returnPressed, this, &DebuggerDialog::goToExpression);
    connect(m_pcButton, &QPushButton::clicked, this, [this]() { view()->navigate(m_registers.pc); });
    connect(m_raButton, &QPushButton::clicked, this, [this]() {
        view()->navigate(static_cast<uint32_t>(m_registers.gpr[31]));
    });
    connect(m_runButton, &QPushButton::clicked, this, [this]() {
        auto& c = DebugController::instance();
        if (c.isHalted())
            c.resume();
        else
            c.pause();
    });
    connect(m_stepButton, &QPushButton::clicked, this, []() { DebugController::instance().stepInto(); });
    connect(m_overButton, &QPushButton::clicked, this, [this]() {
        if (!DebugController::instance().stepOver())
            showMessage("Can't step over: there are too many breakpoints", true);
    });
    connect(m_breakpointsCheck, &QCheckBox::toggled, this, [](bool on) {
        DebugController::instance().setBreakpointsEnabled(on);
    });
    connect(newTab, &QPushButton::clicked, this, [this]() { addCodeTab(view()->cursor()); });
    connect(m_code, &QTabWidget::currentChanged, this, [this]() { refreshState(); });

    connect(m_gdbCheck, &QCheckBox::toggled, this, [this](bool on) {
        QString error;
        if (!on)
            m_gdb->stop();
        else if (!m_gdb->start(static_cast<quint16>(m_gdbPort->value()), error))
        {
            m_gdbCheck->setChecked(false);
            showMessage("GDB server: " + error, true);
        }
        m_gdbPort->setEnabled(!m_gdbCheck->isChecked());
    });
    connect(m_gdb, &Debugger::GdbServer::message, this,
            [this](const QString& text) { showMessage(text, false); });

    connect(&controller, &DebugController::halted, this, &DebuggerDialog::onHalted);
    connect(&controller, &DebugController::resumed, this, [this]() { refreshState(); });
    connect(&controller, &DebugController::statusChanged, this, [this]() {
        refreshRegisters();
        refreshStack();
        refreshState();
    });
    connect(&controller, &DebugController::changed, this, [this]() { refreshRegisters(); });
    connect(&controller, &DebugController::breakpointsChanged, this, &DebuggerDialog::refreshBreakpoints);
    connect(&controller, &DebugController::bookmarksChanged, this, &DebuggerDialog::refreshBookmarks);
    connect(&controller, &DebugController::symbolsChanged, this, &DebuggerDialog::refreshSymbols);

    auto shortcut = [this](const QKeySequence& keys, auto slot) {
        QAction* action = new QAction(this);
        action->setShortcut(keys);
        connect(action, &QAction::triggered, this, slot);
        addAction(action);
    };
    shortcut(Qt::Key_F5, [this]() { m_runButton->click(); });
    shortcut(Qt::Key_F10, [this]() { m_overButton->click(); });
    shortcut(Qt::Key_F11, [this]() { m_stepButton->click(); });
    shortcut(QKeySequence("Ctrl+G"), [this]() { m_address->setFocus(); m_address->selectAll(); });
    shortcut(QKeySequence("Ctrl+T"), [this]() { addCodeTab(view()->cursor()); });
    shortcut(QKeySequence("Ctrl+D"), [this]() {
        const uint32_t address = view()->cursor();
        DebugController::instance().addBookmark(address,
            DebugController::instance().describe(address));
    });

    refreshBreakpoints();
    refreshBookmarks();
    refreshSymbols();
    refreshRegisters();
    refreshState();
}

void DebuggerDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    DebugController::instance().setUser(this, true);
    refreshState();
}

// Closing (or Escape) lets the game run on, unless GDB is using the debugger.
void DebuggerDialog::done(int result)
{
    DebugController::instance().setUser(this, false);
    QDialog::done(result);
}

void DebuggerDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && m_gpr != nullptr)
    {
        refreshRegisters();
        for (int i = 0; i < m_code->count(); i++) // the X is painted in the theme's ink
            makeCloseButton(m_code->widget(i));
        updateCloseButtons();
    }
}

bool DebuggerDialog::isGdbConnected() const
{
    return m_gdb->isConnected();
}

DisassemblyView* DebuggerDialog::view() const
{
    return static_cast<DisassemblyView*>(m_code->currentWidget());
}

void DebuggerDialog::closeCodeTab(QWidget* page)
{
    const int index = m_code->indexOf(page);
    if (index >= 0 && m_code->count() > 1)
    {
        m_code->removeTab(index);
        page->deleteLater();
        updateCloseButtons();
    }
}

void DebuggerDialog::makeCloseButton(QWidget* page)
{
    const int index = m_code->indexOf(page);
    if (index >= 0)
        Debugger::makeTabCloseButton(m_code->tabBar(), index, [this, page]() { closeCodeTab(page); });
}

void DebuggerDialog::updateCloseButtons()
{
    Debugger::updateTabCloseButtons(m_code->tabBar());
}

void DebuggerDialog::addCodeTab(uint32_t address)
{
    DisassemblyView* v = new DisassemblyView(m_code);
    connect(v, &DisassemblyView::navigated, this, [this, v]() {
        updateTabTitle(v);
        refreshState();
    });
    connect(v, &DisassemblyView::message, this, &DebuggerDialog::showMessage);
    connect(v, &DisassemblyView::contextRequested, this, &DebuggerDialog::showCodeMenu);
    m_code->setCurrentIndex(m_code->addTab(v, ""));
    makeCloseButton(v);
    updateCloseButtons();
    v->navigate(address);
    v->setFocus();
}

void DebuggerDialog::updateTabTitle(DisassemblyView* v)
{
    const QString name = DebugController::instance().describe(v->cursor());
    m_code->setTabText(m_code->indexOf(v), name.isEmpty() ? hex32(v->cursor()) : name);
}

void DebuggerDialog::showAddress(uint32_t address)
{
    view()->navigate(address);
    raise();
    activateWindow();
}

void DebuggerDialog::showMessage(const QString& text, bool isError)
{
    m_message->setProperty("role", isError ? "bad" : "ink2");
    m_message->style()->unpolish(m_message);
    m_message->style()->polish(m_message);
    m_message->setText(text);
}

void DebuggerDialog::goToExpression()
{
    uint32_t address = 0;
    if (!DebugController::instance().resolve(m_address->text(), address))
    {
        showMessage("No address, symbol or register called '" + m_address->text() + "'", true);
        return;
    }
    showMessage({}, false);
    view()->navigate(address);
    view()->setFocus();
}

void DebuggerDialog::refreshState()
{
    if (m_code->currentWidget() == nullptr || m_overButton == nullptr || m_status == nullptr)
        return;
    auto& controller = DebugController::instance();
    const bool ready = controller.status() == CoreDebugStatus::Ready;
    const bool halted = ready && controller.isHalted();

    m_runButton->setText(halted ? "Run" : "Pause");
    m_runButton->setIcon(QIcon::fromTheme(halted ? "play-line" : "pause-line"));
    m_runButton->setEnabled(ready);
    m_stepButton->setEnabled(halted);
    m_overButton->setEnabled(halted);
    m_pcButton->setEnabled(halted);
    m_raButton->setEnabled(halted);
    m_backButton->setEnabled(view()->canGoBack());
    m_forwardButton->setEnabled(view()->canGoForward());

    QString status = controller.statusText();
    const CoreDebugHalt& halt = controller.lastHalt();
    if (halted && halt.reg >= 0)
    {
        status = QString("Register breakpoint: %1 is about to be %2 by the instruction at %3")
                     .arg(Debugger::breakpointRegisterName(halt.reg),
                          (halt.regTypes & CoreDebugBreakWrite) ? "written" : "read", hex32(halt.pc));
    }
    else if (halted && halt.types != 0)
    {
        status = QString("Read/write breakpoint: %1 %2 by the instruction at %3")
                     .arg((halt.types & CoreDebugBreakWrite) ? "write to" : "read of",
                          hex32(0x80000000 | halt.accessed), hex32(halt.pc));
    }
    m_status->setText(status);
}

void DebuggerDialog::onHalted()
{
    m_previousRegisters = m_registers;
    refreshRegisters();
    refreshStack();
    view()->reveal(m_registers.pc);
    updateTabTitle(view());
    refreshState();
}

// ── Registers ────────────────────────────────────────────────────────────

QWidget* DebuggerDialog::buildRegisters()
{
    QTabWidget* tabs = new QTabWidget(this);
    const int rows = (RegCount + 1) / 2;
    m_gpr = registerTable({ "Reg", "Value", "Reg", "Value" }, rows, tabs);
    m_gpr->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_gpr->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_fpr = registerTable({ "Reg", "Bits", "Float" }, 32, tabs);
    m_fpr->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    tabs->addTab(m_gpr, "CPU");
    tabs->addTab(m_fpr, "FPU");

    connect(m_gpr, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (m_filling || (item->column() % 2) == 0)
            return;
        const int index = item->row() + (item->column() == 3 ? m_gpr->rowCount() : 0);
        QString text = item->text();
        text.remove(' ');
        if (text.startsWith("0x", Qt::CaseInsensitive))
            text.remove(0, 2);
        bool ok = false;
        uint64_t value = text.toULongLong(&ok, 16);
        // a 32-bit value is sign extended, as the CPU keeps it: 80000000 is a kernel address
        if (text.size() <= 8)
            value = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(value)));
        if (ok && index < 32)
            ok = CoreDebugSetGPR(index, value);
        else if (ok && (index == RegHi || index == RegLo))
            ok = CoreDebugSetHiLo(index == RegHi, value);
        else
            ok = false;
        if (!ok)
            showMessage("Registers can be edited (in hexadecimal) while halted", true);
        DebugController::instance().notifyChanged();
    });
    connect(m_fpr, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (m_filling || item->column() == 0)
            return;
        bool ok = false;
        uint32_t bits = 0;
        if (item->column() == 1)
        {
            bits = item->text().toUInt(&ok, 16);
        }
        else
        {
            const float value = item->text().toFloat(&ok);
            std::memcpy(&bits, &value, sizeof(bits));
        }
        if (!ok || !CoreDebugSetFPR(item->row(), bits))
            showMessage("Registers can be edited while halted", true);
        DebugController::instance().notifyChanged();
    });
    for (QTableWidget* table : { m_gpr, m_fpr })
    {
        connect(table, &QWidget::customContextMenuRequested, this,
                [this, table](const QPoint& pos) { showRegisterMenu(table, pos); });
    }
    return tabs;
}

void DebuggerDialog::refreshRegisters()
{
    if (m_gpr == nullptr)
        return;
    if (!CoreDebugGetRegisters(m_registers))
        m_registers = {};
    const bool halted = DebugController::instance().isHalted();
    const QColor changed = UserInterface::AppTheme::tokens().warnTint;

    // what the instruction about to run touches
    Mips::Usage used;
    uint32_t current = 0;
    if (halted && CoreDebugReadWord(m_registers.pc, current))
        used = Mips::usage(current);
    QColor inUse = palette().color(QPalette::Highlight);
    inUse.setAlpha(90);

    m_filling = true;
    auto set = [](QTableWidget* table, int row, int column, const QString& text, bool editable, const QColor& back) {
        QTableWidgetItem* item = table->item(row, column);
        if (item == nullptr)
        {
            item = new QTableWidgetItem();
            table->setItem(row, column, item);
        }
        item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | (editable ? Qt::ItemIsEditable : Qt::NoItemFlags));
        item->setText(text);
        // names line up against their values
        const bool isName = table->columnCount() == 4 ? column % 2 == 0 : column == 0;
        item->setTextAlignment((isName ? Qt::AlignRight : Qt::AlignLeft) | Qt::AlignVCenter);
        item->setBackground(back);
    };

    for (int i = 0; i < RegCount; i++)
    {
        const int row = i % m_gpr->rowCount();
        const int column = (i / m_gpr->rowCount()) * 2;
        const uint64_t value = registerValue(m_registers, i);
        // 32-bit values, nearly all of them, read better without their sign extension
        const bool narrow = i >= RegPC || value == static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(value)));
        const QString text = narrow ? hex32(static_cast<uint32_t>(value))
                                    : hex32(value >> 32) + " " + hex32(static_cast<uint32_t>(value));
        const bool differs = halted && value != registerValue(m_previousRegisters, i) && i != RegPC;
        const bool isUsed = i < 32 ? (used.gpr >> i) & 1 : (i == RegHi && used.hi) || (i == RegLo && used.lo);
        // the name says it's used, the value still says whether it just changed
        set(m_gpr, row, column, registerName(i) + breakpointMarker(i), false, isUsed ? inUse : QColor(Qt::transparent));
        set(m_gpr, row, column + 1, text, halted && i != 0 && i < RegPC,
            differs ? changed : isUsed ? inUse : QColor(Qt::transparent));
    }
    for (int i = 0; i < 32; i++)
    {
        float value;
        std::memcpy(&value, &m_registers.fpr[i], sizeof(value));
        const QColor back = halted && m_registers.fpr[i] != m_previousRegisters.fpr[i] ? changed : QColor(Qt::transparent);
        set(m_fpr, i, 0, QString("f%1").arg(i) + breakpointMarker(CoreDebugRegisterFpr0 + i), false, (used.fpr >> i) & 1 ? inUse : QColor(Qt::transparent));
        set(m_fpr, i, 1, hex32(m_registers.fpr[i]), halted, back);
        set(m_fpr, i, 2, QString::number(value, 'g', 7), halted, back);
    }
    m_filling = false;
}

void DebuggerDialog::showRegisterMenu(QTableWidget* table, const QPoint& position)
{
    QTableWidgetItem* item = table->itemAt(position);
    if (item == nullptr)
        return;
    if (table == m_fpr)
    {
        table->setCurrentItem(item);
        QMenu menu(this);
        addRegisterBreakpointActions(menu, CoreDebugRegisterFpr0 + item->row());
        QAction* bits = menu.addAction(QIcon::fromTheme("copy-line"), "Copy bits");
        if (menu.exec(table->viewport()->mapToGlobal(position)) == bits)
            QApplication::clipboard()->setText(hex32(m_registers.fpr[item->row()]));
        return;
    }
    const int index = item->row() + (item->column() >= 2 ? m_gpr->rowCount() : 0);
    if (index >= RegCount)
        return;
    const uint32_t value = static_cast<uint32_t>(registerValue(m_registers, index));

    table->setCurrentItem(item);

    QMenu menu(this);
    // zero never changes, and pc and the COP0 registers aren't watched
    if (index > 0 && index <= CoreDebugRegisterLo)
    {
        addRegisterBreakpointActions(menu, index);
        menu.addSeparator();
    }
    QAction* memory = menu.addAction(QIcon::fromTheme("database-2-line"), "View memory at " + hex32(value));
    QAction* code = menu.addAction(QIcon::fromTheme("code-box-line"), "View disassembly at " + hex32(value));
    QAction* tab = menu.addAction(QIcon::fromTheme("add-line"), "Open in a new code tab");
    menu.addSeparator();
    QAction* written = menu.addAction(QIcon::fromTheme("pencil-line"), "Add write breakpoint at " + hex32(value));
    QAction* read = menu.addAction(QIcon::fromTheme("eye-line"), "Add read breakpoint at " + hex32(value));
    QAction* bookmark = menu.addAction(QIcon::fromTheme("star"), "Bookmark this address");
    menu.addSeparator();
    QAction* copy = menu.addAction(QIcon::fromTheme("copy-line"), "Copy value");

    QAction* chosen = menu.exec(table->viewport()->mapToGlobal(position));
    if (chosen == memory)
        emit memoryRequested(value);
    else if (chosen == code)
        view()->navigate(value);
    else if (chosen == tab)
        addCodeTab(value);
    else if (chosen == written || chosen == read)
    {
        CoreDebugBreakpoint bp;
        bp.address = value & ~3u;
        bp.types = chosen == written ? CoreDebugBreakWrite : CoreDebugBreakRead;
        if (!DebugController::instance().addBreakpoint(bp))
            showMessage("Can't set a breakpoint at " + hex32(value), true);
    }
    else if (chosen == bookmark)
        DebugController::instance().addBookmark(value, registerName(index));
    else if (chosen == copy)
        QApplication::clipboard()->setText(hex32(value));
}

// ── Code menu ────────────────────────────────────────────────────────────

void DebuggerDialog::showCodeMenu(uint32_t address, const QPoint& position)
{
    auto& controller = DebugController::instance();
    DisassemblyView* v = view();

    uint32_t word = 0;
    const bool readable = CoreDebugReadWord(address, word);
    const Mips::Flow flow = readable ? Mips::analyze(word, address) : Mips::Flow();
    uint32_t accessed = 0;
    bool store = false;
    const bool hasOperand = readable && Mips::memoryOperand(word, m_registers, accessed, store);

    QMenu menu(this);
    QAction* breakpoint = menu.addAction(QIcon::fromTheme("checkbox-blank-circle-line"), "Toggle breakpoint\tF9");
    QAction* when = menu.addAction(QIcon::fromTheme("function-line"), "Break here only when…");
    QAction* runTo = menu.addAction(QIcon::fromTheme("play-line"), "Run to here");
    runTo->setEnabled(controller.isHalted());
    menu.addSeparator();
    QAction* follow = flow.kind != Mips::Flow::None ? menu.addAction(QIcon::fromTheme("arrow-bar-right-line"), "Follow jump\tEnter") : nullptr;
    QAction* openTab = flow.hasTarget ? menu.addAction(QIcon::fromTheme("add-line"), "Open target in a new tab") : nullptr;
    QAction* memory = nullptr;
    QAction* watch = nullptr;
    QAction* watchRead = nullptr;
    if (hasOperand)
    {
        // as written, e.g. 0x18(sp), then worked out from the registers as they are now
        const QString operand = Mips::disassemble(word, address).section(' ', -1);
        const QString now = controller.isHalted() ? QString() : QString(" right now");
        menu.addSeparator();
        memory = menu.addAction(QIcon::fromTheme("database-2-line"), "View memory at " + operand + " = " + hex32(accessed) + now);
        watch = menu.addAction(QIcon::fromTheme("pencil-line"), "Add write breakpoint at " + hex32(accessed));
        watchRead = menu.addAction(QIcon::fromTheme("eye-line"), "Add read breakpoint at " + hex32(accessed));
    }
    menu.addSeparator();
    QAction* bookmark = menu.addAction(QIcon::fromTheme("star"), "Bookmark…\tCtrl+D");
    QAction* copy = menu.addAction(QIcon::fromTheme("copy-line"), "Copy address");
    menu.addSeparator();
    QAction* edit = menu.addAction(QIcon::fromTheme("pencil-line"), "Edit instruction\tF2");
    QAction* nop = menu.addAction(QIcon::fromTheme("subtract-line"), "Replace with NOP");
    QAction* revert = menu.addAction(QIcon::fromTheme("restart-line"), "Revert to original");
    edit->setEnabled(readable);
    nop->setEnabled(readable);
    revert->setEnabled(controller.isPatched(address));

    QAction* chosen = menu.exec(position);
    if (chosen == nullptr)
        return;
    if (chosen == breakpoint)
        v->toggleBreakpoint(address);
    else if (chosen == when)
    {
        CoreDebugBreakpoint bp;
        bp.address = address;
        for (const CoreDebugBreakpoint& existing : CoreDebugGetBreakpoints())
        {
            if (existing.address == address && existing.types == CoreDebugBreakExec &&
                existing.owner == CoreDebugBreakOwner::User)
                bp = existing;
        }
        QString condition = QString::fromStdString(bp.condition);
        if (Debugger::promptCondition(this, condition))
        {
            bp.condition = condition.toStdString();
            bp.enabled = true;
            if (!controller.addBreakpoint(bp))
                showMessage("Too many breakpoints", true);
        }
    }
    else if (chosen == runTo)
    {
        if (!controller.runTo(address))
            showMessage("Can't run to " + hex32(address) + ": there are too many breakpoints", true);
    }
    else if (chosen == follow)
        v->follow(address);
    else if (chosen == openTab)
        addCodeTab(flow.target);
    else if (chosen == memory)
        emit memoryRequested(accessed);
    else if (chosen != nullptr && (chosen == watch || chosen == watchRead))
    {
        CoreDebugBreakpoint bp;
        bp.address = accessed & ~3u;
        bp.types = chosen == watch ? CoreDebugBreakWrite : CoreDebugBreakRead;
        if (!controller.addBreakpoint(bp))
            showMessage("Can't set a breakpoint at " + hex32(accessed), true);
    }
    else if (chosen == bookmark)
    {
        bool ok = false;
        const QString name = QInputDialog::getText(this, "Bookmark", "Name:", QLineEdit::Normal,
                                                   controller.describe(address), &ok);
        if (ok)
            controller.addBookmark(address, name);
    }
    else if (chosen == copy)
        QApplication::clipboard()->setText(hex32(address));
    else if (chosen == edit)
        v->editInstruction(address);
    else if (chosen == nop)
        controller.patch(address, 0);
    else if (chosen == revert)
        controller.revert(address);
}

// ── Breakpoints ──────────────────────────────────────────────────────────

QWidget* DebuggerDialog::buildBreakpoints()
{
    QWidget* page = new QWidget(this);
    QVBoxLayout* layout = new QVBoxLayout(page);
    m_breakpoints = new QTreeWidget(page);
    m_breakpoints->setFont(monospace());
    m_breakpoints->setHeaderLabels({ "Address", "Type", "Condition", "Bytes", "Name" });
    m_breakpoints->setRootIsDecorated(false);
    m_breakpoints->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(m_breakpoints);

    QHBoxLayout* buttons = new QHBoxLayout();
    QPushButton* add = button("Add…", "Break on execution, reads or writes of an address", page);
    QPushButton* remove = button("Remove", "Remove the selected breakpoint", page);
    QPushButton* when = button("Condition…", "Halt at the selected breakpoint only when something is true", page);
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addWidget(when);
    buttons->addStretch();
    layout->addLayout(buttons);

    auto editCondition = [this](QTreeWidgetItem* item) {
        if (item == nullptr)
            return;
        QString condition = item->text(2);
        const int reg = item->data(0, Qt::UserRole + 1).toInt();
        const uint32_t address = item->data(0, Qt::UserRole).toUInt();
        const uint32_t types = item->data(1, Qt::UserRole).toUInt();
        if (!Debugger::promptCondition(this, condition))
            return;
        if (reg != 0)
            DebugController::instance().setRegisterCondition(reg, condition);
        else
            DebugController::instance().setCondition(address, types, condition);
    };
    connect(when, &QPushButton::clicked, this, [this, editCondition]() { editCondition(m_breakpoints->currentItem()); });
    connect(m_breakpoints, &QTreeWidget::itemDoubleClicked, this, [editCondition](QTreeWidgetItem* item, int column) {
        if (column == 2)
            editCondition(item);
    });

    connect(add, &QPushButton::clicked, this, &DebuggerDialog::addBreakpointDialog);
    connect(remove, &QPushButton::clicked, this, [this]() {
        if (QTreeWidgetItem* item = m_breakpoints->currentItem())
        {
            if (const int reg = item->data(0, Qt::UserRole + 1).toInt())
            {
                DebugController::instance().setRegisterBreakpoint(reg, 0);
                return;
            }
            DebugController::instance().removeBreakpoint(item->data(0, Qt::UserRole).toUInt(),
                                                         item->data(1, Qt::UserRole).toUInt());
        }
    });
    connect(m_breakpoints, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item) {
        if (!m_filling && item->data(0, Qt::UserRole + 1).toInt() == 0)
        {
            DebugController::instance().setBreakpointEnabled(item->data(0, Qt::UserRole).toUInt(),
                item->data(1, Qt::UserRole).toUInt(), item->checkState(0) == Qt::Checked);
        }
    });
    connect(m_breakpoints, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int column) {
        if (column == 2 || item->data(0, Qt::UserRole + 1).toInt() != 0)
            return;
        const uint32_t address = item->data(0, Qt::UserRole).toUInt();
        if (item->data(1, Qt::UserRole).toUInt() == CoreDebugBreakExec)
            view()->navigate(address);
        else
            emit memoryRequested(address);
    });
    return page;
}

void DebuggerDialog::refreshBreakpoints()
{
    if (m_breakpoints == nullptr)
        return;
    refreshRegisters();
    // later: the list is often rebuilt from inside one of its own signals
    QMetaObject::invokeMethod(this, [this]() {
        m_filling = true;
        m_breakpoints->clear();
        for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
        {
            if (bp.owner != CoreDebugBreakOwner::User)
                continue;
            QTreeWidgetItem* item = new QTreeWidgetItem(m_breakpoints, { hex32(bp.address), typeName(bp.types),
                QString::fromStdString(bp.condition), QString::number(bp.length), DebugController::instance().describe(bp.address) });
            item->setData(0, Qt::UserRole, bp.address);
            item->setData(1, Qt::UserRole, bp.types);
            item->setCheckState(0, bp.enabled ? Qt::Checked : Qt::Unchecked);
        }
        for (int reg = 1; reg < CoreDebugRegisterCount; reg++)
        {
            if (const uint32_t types = CoreDebugGetRegisterBreakpoint(reg))
            {
                QTreeWidgetItem* item = new QTreeWidgetItem(m_breakpoints,
                    { Debugger::breakpointRegisterName(reg), typeName(types),
                      QString::fromStdString(CoreDebugGetRegisterCondition(reg)), "", "register" });
                item->setData(0, Qt::UserRole + 1, reg);
            }
        }
        m_filling = false;
    }, Qt::QueuedConnection);
}

void DebuggerDialog::addBreakpointDialog()
{
    QDialog dialog(this);
    dialog.setWindowTitle("Add breakpoint");
    QFormLayout* form = new QFormLayout(&dialog);
    QLineEdit* address = new QLineEdit(hex32(view()->cursor()), &dialog);
    QComboBox* type = new QComboBox(&dialog);
    type->addItem("Execute", CoreDebugBreakExec);
    type->addItem("Write", CoreDebugBreakWrite);
    type->addItem("Read", CoreDebugBreakRead);
    type->addItem("Read or write", CoreDebugBreakRead | CoreDebugBreakWrite);
    QSpinBox* length = new QSpinBox(&dialog);
    length->setRange(1, 0x10000);
    length->setValue(4);
    form->addRow("Address or symbol", address);
    form->addRow("Break on", type);
    form->addRow("Bytes covered", length);
    QLineEdit* condition = new QLineEdit(&dialog);
    condition->setPlaceholderText("always, or e.g. t1 == 5");
    form->addRow("Only when", condition);
    QDialogButtonBox* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
    form->addRow(box);
    connect(box, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(box, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    address->selectAll();

    if (dialog.exec() != QDialog::Accepted)
        return;
    CoreDebugBreakpoint bp;
    bp.types = type->currentData().toUInt();
    bp.length = bp.types == CoreDebugBreakExec ? 4 : static_cast<uint32_t>(length->value());
    bp.condition = condition->text().trimmed().toStdString();
    std::string error;
    if (!bp.condition.empty() && !CoreDebugCheckCondition(bp.condition, error))
    {
        showMessage("Condition: " + QString::fromStdString(error), true);
        return;
    }
    if (!DebugController::instance().resolve(address->text(), bp.address))
        showMessage("No address or symbol called '" + address->text() + "'", true);
    else
    {
        if (bp.types == CoreDebugBreakExec)
            bp.address &= ~3u;
        if (!DebugController::instance().addBreakpoint(bp))
            showMessage("Can't set a breakpoint at " + hex32(bp.address) + ": there are too many", true);
    }
}

// ── Bookmarks and symbols ────────────────────────────────────────────────

QWidget* DebuggerDialog::buildBookmarks()
{
    QWidget* page = new QWidget(this);
    QVBoxLayout* layout = new QVBoxLayout(page);
    m_bookmarks = new QListWidget(page);
    m_bookmarks->setFont(monospace());
    layout->addWidget(m_bookmarks);
    QHBoxLayout* buttons = new QHBoxLayout();
    QPushButton* add = button("Add…", "Bookmark the selected instruction (Ctrl+D)", page);
    QPushButton* remove = button("Remove", "Remove the selected bookmark", page);
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addStretch();
    layout->addLayout(buttons);

    connect(add, &QPushButton::clicked, this, [this]() {
        const uint32_t address = view()->cursor();
        bool ok = false;
        const QString name = QInputDialog::getText(this, "Bookmark " + hex32(address), "Name:",
            QLineEdit::Normal, DebugController::instance().describe(address), &ok);
        if (ok)
            DebugController::instance().addBookmark(address, name);
    });
    connect(remove, &QPushButton::clicked, this, [this]() {
        DebugController::instance().removeBookmark(m_bookmarks->currentRow());
    });
    connect(m_bookmarks, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        view()->navigate(item->data(Qt::UserRole).toUInt());
    });
    return page;
}

void DebuggerDialog::refreshBookmarks()
{
    m_bookmarks->clear();
    for (const Debugger::Bookmark& b : DebugController::instance().bookmarks())
    {
        QListWidgetItem* item = new QListWidgetItem(hex32(b.address) + "  " + b.name, m_bookmarks);
        item->setData(Qt::UserRole, b.address);
    }
}

QWidget* DebuggerDialog::buildSymbols()
{
    QWidget* page = new QWidget(this);
    QVBoxLayout* layout = new QVBoxLayout(page);
    QPushButton* load = button("Load symbol file…", "A text file with an address and a name on each line", page);
    m_symbolFilter = new QLineEdit(page);
    m_symbolFilter->setPlaceholderText("Filter");
    m_symbolList = new QListWidget(page);
    m_symbolList->setFont(monospace());
    layout->addWidget(load);
    layout->addWidget(m_symbolFilter);
    layout->addWidget(m_symbolList);

    connect(load, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(this, "Load symbols");
        QString error;
        if (path.isEmpty())
            return;
        if (!DebugController::instance().loadSymbols(path, error))
            showMessage(error, true);
        else
            showMessage(QString("%1 symbols loaded").arg(DebugController::instance().symbols().size()), false);
    });
    connect(m_symbolFilter, &QLineEdit::textChanged, this, &DebuggerDialog::refreshSymbols);
    connect(m_symbolList, &QListWidget::itemActivated, this, [this](QListWidgetItem* item) {
        view()->navigate(item->data(Qt::UserRole).toUInt());
    });
    return page;
}

void DebuggerDialog::refreshSymbols()
{
    m_symbolList->clear();
    const QString filter = m_symbolFilter->text();
    const auto& symbols = DebugController::instance().symbols();
    int shown = 0;
    for (auto it = symbols.constBegin(); it != symbols.constEnd() && shown < 2000; ++it)
    {
        if (!filter.isEmpty() && !it.value().contains(filter, Qt::CaseInsensitive))
            continue;
        QListWidgetItem* item = new QListWidgetItem(hex32(it.key()) + "  " + it.value(), m_symbolList);
        item->setData(Qt::UserRole, it.key());
        shown++;
    }
}

// ── Call stack ───────────────────────────────────────────────────────────

// Without debug information there's no sure way to unwind, so this lists the
// words on the stack that point just past a call.
void DebuggerDialog::refreshStack()
{
    if (m_stack == nullptr)
        return;
    m_stack->clear();
    auto& controller = DebugController::instance();
    if (!controller.isHalted())
        return;

    auto add = [&](const QString& label, uint32_t address) {
        const QString name = controller.describe(address);
        QListWidgetItem* item = new QListWidgetItem(
            QString("%1 %2  %3").arg(label, -6).arg(hex32(address), name), m_stack);
        item->setData(Qt::UserRole, address);
    };
    auto isReturnAddress = [](uint32_t address) {
        uint32_t word = 0;
        return (address & 3) == 0 && address >= 0x80000000 && address < 0x80800000 &&
               CoreDebugReadWord(address - 8, word) && Mips::isCall(Mips::analyze(word, address - 8));
    };

    add("pc", m_registers.pc);
    const uint32_t ra = static_cast<uint32_t>(m_registers.gpr[31]);
    if (isReturnAddress(ra))
        add("ra", ra);
    const uint32_t sp = static_cast<uint32_t>(m_registers.gpr[29]) & ~3u;
    for (uint32_t offset = 0; offset < 0x1000 && m_stack->count() < 32; offset += 4)
    {
        uint32_t word = 0;
        if (CoreDebugReadWord(sp + offset, word) && isReturnAddress(word))
            add("sp+" + QString::number(offset, 16), word);
    }
}
