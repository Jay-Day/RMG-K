/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#include "MemoryViewerDialog.hpp"

#include "UserInterface/AppTheme.hpp"
#include "UserInterface/Debugger/DebugController.hpp"
#include "UserInterface/Debugger/Mips.hpp"
#include "UserInterface/Debugger/TabClose.hpp"
#include "UserInterface/Debugger/TintDelegate.hpp"

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QIcon>
#include <QKeyEvent>
#include <QMenu>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTextBlock>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <utility>

using namespace UserInterface::Dialog;
using Debugger::DebugController;
using Debugger::hex32;

MemoryViewerDialog::MemoryViewerDialog(QWidget* parent) : QDialog(parent)
{
    setWindowTitle("Memory Viewer");
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setWindowFlags(Qt::Window);
    resize(720, 700);

    QFont mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    mono.setFamilies({ "Cascadia Mono", "Consolas", mono.family() });
    mono.setStyleHint(QFont::TypeWriter);
    mono.setPointSize(9);

    QVBoxLayout* root = new QVBoxLayout(this);
    QHBoxLayout* bar = new QHBoxLayout();
    m_backButton = new QPushButton(QString::fromUtf8("\u25C0"), this);
    m_backButton->setToolTip("Back (Alt+Left)");
    m_backButton->setShortcut(QKeySequence("Alt+Left"));
    m_forwardButton = new QPushButton(QString::fromUtf8("\u25B6"), this);
    m_forwardButton->setToolTip("Forward (Alt+Right)");
    m_forwardButton->setShortcut(QKeySequence("Alt+Right"));
    for (QPushButton* b : { m_backButton, m_forwardButton })
    {
        b->setAutoDefault(false);
        b->setEnabled(false);
        bar->addWidget(b);
    }
    bar->addWidget(new QLabel("Address:", this));
    m_address = new QLineEdit("80000000", this);
    m_address->setFont(mono);
    bar->addWidget(m_address, 1);
    bar->addSpacing(12);
    QPushButton* revert = new QPushButton("Revert", this);
    revert->setToolTip("Discard what you typed and read memory again");
    QPushButton* write = new QPushButton("Apply", this);
    write->setToolTip("Write the words you changed");
    for (QPushButton* b : { revert, write })
    {
        b->setAutoDefault(false);
        bar->addWidget(b);
    }
    root->addLayout(bar);

    QHBoxLayout* findBar = new QHBoxLayout();
    findBar->addWidget(new QLabel("Find:", this));
    m_find = new QLineEdit(this);
    m_find->setFont(mono);
    m_find->setPlaceholderText("Bytes in hexadecimal (80 37 12 40), or \"text\"");
    findBar->addWidget(m_find, 1);
    QPushButton* next = new QPushButton("Find next", this);
    next->setAutoDefault(false);
    findBar->addWidget(next);
    root->addLayout(findBar);

    QHBoxLayout* tabBar = new QHBoxLayout();
    m_tabs = new QTabBar(this);
    m_tabs->setMovable(true);
    m_tabs->setExpanding(false);
    m_tabs->setDrawBase(false);
    QPushButton* add = new QPushButton("+", this);
    add->setToolTip("New tab (Ctrl+T)");
    add->setProperty("kind", "ghost");
    add->setAutoDefault(false);
    tabBar->addWidget(m_tabs);
    tabBar->addWidget(add);
    tabBar->addStretch();
    root->addLayout(tabBar);

    m_hex = new QPlainTextEdit(this);
    m_hex->setFont(mono);
    m_hex->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_hex->setContextMenuPolicy(Qt::CustomContextMenu);
    // the rows always fit: the wheel and Page Up/Down move through memory instead
    m_hex->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_hex->installEventFilter(this);
    m_hex->viewport()->installEventFilter(this);
    root->addWidget(m_hex, 1);
    root->addWidget(buildWatchList());

    m_status = new QLabel(this);
    m_status->setProperty("role", "muted");
    root->addWidget(m_status);

    m_currentTab = ++m_lastTab;
    m_tabs->setTabData(m_tabs->addTab(""), m_currentTab);
    makeCloseButtons();
    updateTabTitle();
    connect(m_tabs, &QTabBar::currentChanged, this, &MemoryViewerDialog::switchTab);
    connect(add, &QPushButton::clicked, this, [this]() { newTab(m_target); });
    for (const auto& [keys, closing] : { std::pair{ "Ctrl+T", false }, std::pair{ "Ctrl+W", true } })
    {
        QAction* action = new QAction(this);
        action->setShortcut(QKeySequence(keys));
        addAction(action);
        connect(action, &QAction::triggered, this, [this, closing]() {
            closing ? closeTab(m_currentTab) : newTab(m_target);
        });
    }

    m_timer = new QTimer(this);
    m_timer->setInterval(500);
    connect(m_timer, &QTimer::timeout, this, [this]() {
        // never over what's being typed or selected
        if (!m_hex->document()->isModified() && !m_hex->textCursor().hasSelection())
            refresh();
    });

    connect(m_address, &QLineEdit::returnPressed, this, &MemoryViewerDialog::jump);
    connect(m_find, &QLineEdit::returnPressed, this, &MemoryViewerDialog::findNext);
    connect(next, &QPushButton::clicked, this, &MemoryViewerDialog::findNext);
    connect(m_backButton, &QPushButton::clicked, this, [this]() { step(m_back, m_forward); });
    connect(m_forwardButton, &QPushButton::clicked, this, [this]() { step(m_forward, m_back); });
    connect(revert, &QPushButton::clicked, this, [this]() { refresh(); });
    connect(write, &QPushButton::clicked, this, &MemoryViewerDialog::apply);
    connect(m_hex, &QWidget::customContextMenuRequested, this, &MemoryViewerDialog::showMenu);
    // an edited instruction, register or word; and no marks left once running
    connect(&DebugController::instance(), &DebugController::changed, this, [this]() {
        if (isVisible() && !m_hex->document()->isModified())
            refresh();
    });
    connect(&DebugController::instance(), &DebugController::resumed, this, [this]() {
        if (isVisible())
            mark();
    });
    connect(&DebugController::instance(), &DebugController::halted, this, [this]() {
        if (isVisible() && !m_hex->document()->isModified())
        {
            m_changed.clear(); // mark what this run or step changed
            refresh();
        }
    });
}

namespace
{
QColor watchColor(uint32_t types)
{
    const auto t = UserInterface::AppTheme::tokens();
    QColor color = (types & CoreDebugBreakRead) && (types & CoreDebugBreakWrite) ? t.warn
                   : (types & CoreDebugBreakWrite) ? t.bad : QColor(56, 132, 224); // not the accent's green
    color.setAlpha(110);
    return color;
}

QString watchName(uint32_t types)
{
    if ((types & CoreDebugBreakRead) && (types & CoreDebugBreakWrite))
        return "Read, write";
    return (types & CoreDebugBreakWrite) ? "Write" : "Read";
}
} // namespace

// only there while something is watched
QWidget* MemoryViewerDialog::buildWatchList()
{
    m_watchPanel = new QWidget(this);
    QVBoxLayout* layout = new QVBoxLayout(m_watchPanel);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(new QLabel("Read/write breakpoints (double-click to go there)", m_watchPanel));

    m_watches = new QTreeWidget(m_watchPanel);
    m_watches->setHeaderLabels({ "Address", "Breaks on", "Condition", "Bytes", "Name" });
    m_watches->setRootIsDecorated(false);
    m_watches->setItemDelegate(new Debugger::TintDelegate(m_watches));
    m_watches->setMaximumHeight(130);
    m_watches->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(m_watches);

    QHBoxLayout* buttons = new QHBoxLayout();
    QPushButton* remove = new QPushButton("Remove", m_watchPanel);
    remove->setToolTip("Remove the selected breakpoint (Delete)");
    QPushButton* all = new QPushButton("Remove all", m_watchPanel);
    QPushButton* when = new QPushButton("Condition…", m_watchPanel);
    when->setToolTip("Halt at the selected breakpoint only when something is true");
    for (QPushButton* b : { remove, when, all })
    {
        b->setAutoDefault(false);
        buttons->addWidget(b);
    }
    buttons->addStretch();
    layout->addLayout(buttons);

    auto removeItem = [](QTreeWidgetItem* item) {
        if (item != nullptr)
        {
            DebugController::instance().removeBreakpoint(item->data(0, Qt::UserRole).toUInt(),
                                                         item->data(1, Qt::UserRole).toUInt());
        }
    };
    connect(remove, &QPushButton::clicked, this, [this, removeItem]() { removeItem(m_watches->currentItem()); });
    connect(when, &QPushButton::clicked, this, [this]() {
        QTreeWidgetItem* item = m_watches->currentItem();
        if (item == nullptr)
            return;
        const uint32_t address = item->data(0, Qt::UserRole).toUInt();
        const uint32_t types = item->data(1, Qt::UserRole).toUInt();
        QString condition = item->text(2);
        if (Debugger::promptCondition(this, condition))
            DebugController::instance().setCondition(address, types, condition);
    });
    connect(all, &QPushButton::clicked, this, []() {
        for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
        {
            if (bp.owner == CoreDebugBreakOwner::User && !(bp.types & CoreDebugBreakExec))
                DebugController::instance().removeBreakpoint(bp.address, bp.types);
        }
    });
    QAction* deleteKey = new QAction(m_watches);
    deleteKey->setShortcut(QKeySequence::Delete);
    deleteKey->setShortcutContext(Qt::WidgetShortcut);
    m_watches->addAction(deleteKey);
    connect(deleteKey, &QAction::triggered, this, [this, removeItem]() { removeItem(m_watches->currentItem()); });
    connect(m_watches, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item) {
        openAt(item->data(0, Qt::UserRole).toUInt());
    });
    connect(m_watches, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* item) {
        if (!m_filling)
        {
            DebugController::instance().setBreakpointEnabled(item->data(0, Qt::UserRole).toUInt(),
                item->data(1, Qt::UserRole).toUInt(), item->checkState(0) == Qt::Checked);
        }
    });
    // later: the list changes from inside its own signals
    connect(&DebugController::instance(), &DebugController::breakpointsChanged, this,
            &MemoryViewerDialog::refreshWatchList, Qt::QueuedConnection);
    return m_watchPanel;
}

void MemoryViewerDialog::refreshWatchList()
{
    m_filling = true;
    m_watches->clear();
    for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
    {
        if (bp.owner != CoreDebugBreakOwner::User || !(bp.types & (CoreDebugBreakRead | CoreDebugBreakWrite)))
            continue;
        QTreeWidgetItem* item = new QTreeWidgetItem(m_watches, { hex32(bp.address), watchName(bp.types),
            QString::fromStdString(bp.condition), QString::number(bp.length), DebugController::instance().describe(bp.address) });
        item->setData(0, Qt::UserRole, bp.address);
        item->setData(1, Qt::UserRole, bp.types);
        item->setCheckState(0, bp.enabled ? Qt::Checked : Qt::Unchecked);
        item->setBackground(1, watchColor(bp.types)); // the key to the colors above
    }
    m_filling = false;
    m_watchPanel->setVisible(m_watches->topLevelItemCount() > 0);
    mark();
}

QVector<CoreDebugBreakpoint> MemoryViewerDialog::watchesAt(uint32_t address) const
{
    // compared as physical addresses, so that either mirror shows it
    auto physical = [](uint32_t virtualAddress) {
        uint32_t result = 0;
        return CoreDebugTranslateAddress(virtualAddress, false, result) ? result : virtualAddress;
    };
    const uint32_t word = physical(address);
    QVector<CoreDebugBreakpoint> found;
    for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
    {
        if (bp.owner != CoreDebugBreakOwner::User || !(bp.types & (CoreDebugBreakRead | CoreDebugBreakWrite)))
            continue;
        const uint32_t start = physical(bp.address);
        if (start < word + 4 && word < start + std::max<uint32_t>(bp.length, 1))
            found.append(bp);
    }
    return found;
}

void MemoryViewerDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // writing memory needs the debugger, as much as the debugger window does
    DebugController::instance().setUser(this, true);
    // restoring a minimized window keeps what was typed
    if (!m_hex->document()->isModified())
    {
        fit();
        refresh();
    }
    refreshWatchList();
    m_timer->start();
}

void MemoryViewerDialog::hideEvent(QHideEvent* event)
{
    m_timer->stop();
    QDialog::hideEvent(event);
}

// Closing (or Escape) gives the debugger up, unless something else is using it.
void MemoryViewerDialog::done(int result)
{
    DebugController::instance().setUser(this, false);
    QDialog::done(result);
}

void MemoryViewerDialog::openAt(uint32_t address)
{
    show();
    raise();
    activateWindow();
    if (goTo(address))
        m_address->setText(hex32(address));
}

bool MemoryViewerDialog::goTo(uint32_t address)
{
    if (hasUnapplied())
        return false;
    const Place place{ address & ~0xFu, address & ~3u };
    if (place.base != m_base || place.target != m_target)
    {
        m_back.append({ m_base, m_target });
        m_forward.clear();
    }
    show(place);
    return true;
}

void MemoryViewerDialog::show(const Place& place)
{
    m_base = place.base;
    m_target = place.target;
    m_backButton->setEnabled(!m_back.isEmpty());
    m_forwardButton->setEnabled(!m_forward.isEmpty());
    refresh();
    updateTabTitle();
}

int MemoryViewerDialog::tabIndex(int id) const
{
    for (int i = 0; i < m_tabs->count(); i++)
    {
        if (m_tabs->tabData(i).toInt() == id)
            return i;
    }
    return -1;
}

void MemoryViewerDialog::updateTabTitle()
{
    const QString name = DebugController::instance().describe(m_target);
    m_tabs->setTabText(tabIndex(m_currentTab), name.isEmpty() ? hex32(m_target) : name);
}

bool MemoryViewerDialog::hasUnapplied()
{
    if (!m_hex->document()->isModified())
        return false;
    m_status->setText("Apply or Revert what you typed before going elsewhere");
    return true;
}

void MemoryViewerDialog::storeTab()
{
    m_tabStates.insert(m_currentTab, { { m_base, m_target }, m_back, m_forward });
}

void MemoryViewerDialog::loadTab(int id)
{
    const TabState state = m_tabStates.value(id);
    m_currentTab = id;
    m_back = state.back;
    m_forward = state.forward;
    m_address->setText(hex32(state.place.target));
    show(state.place);
}

void MemoryViewerDialog::newTab(uint32_t address)
{
    if (hasUnapplied())
        return;
    storeTab();
    const int id = ++m_lastTab;
    m_tabStates.insert(id, { { address & ~0xFu, address & ~3u }, {}, {} });
    {
        const QSignalBlocker blocker(m_tabs);
        const int index = m_tabs->addTab("");
        m_tabs->setTabData(index, id);
        m_tabs->setCurrentIndex(index);
    }
    makeCloseButtons();
    loadTab(id);
}

void MemoryViewerDialog::switchTab(int index)
{
    const int id = m_tabs->tabData(index).toInt();
    if (id == 0 || id == m_currentTab)
        return;
    if (hasUnapplied())
    {
        const QSignalBlocker blocker(m_tabs);
        m_tabs->setCurrentIndex(tabIndex(m_currentTab));
        return;
    }
    storeTab();
    loadTab(id);
}

void MemoryViewerDialog::closeTab(int id)
{
    const bool current = id == m_currentTab;
    if (m_tabs->count() <= 1 || (current && hasUnapplied()))
        return;
    {
        const QSignalBlocker blocker(m_tabs);
        m_tabs->removeTab(tabIndex(id));
    }
    m_tabStates.remove(id);
    Debugger::updateTabCloseButtons(m_tabs);
    if (current)
        loadTab(m_tabs->tabData(m_tabs->currentIndex()).toInt());
}

void MemoryViewerDialog::makeCloseButtons()
{
    for (int i = 0; i < m_tabs->count(); i++)
    {
        const int id = m_tabs->tabData(i).toInt();
        Debugger::makeTabCloseButton(m_tabs, i, [this, id]() { closeTab(id); });
    }
    Debugger::updateTabCloseButtons(m_tabs);
}

void MemoryViewerDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange && m_tabs != nullptr)
        makeCloseButtons();
}

void MemoryViewerDialog::step(QVector<Place>& from, QVector<Place>& to)
{
    if (from.isEmpty() || hasUnapplied())
        return;
    to.append({ m_base, m_target });
    const Place place = from.takeLast();
    m_address->setText(hex32(place.target));
    show(place);
}

void MemoryViewerDialog::findNext()
{
    const QString query = m_find->text().trimmed();
    QByteArray needle;
    if (query.size() > 2 && query.startsWith('"') && query.endsWith('"'))
    {
        needle = query.mid(1, query.size() - 2).toLatin1();
    }
    else
    {
        QString digits = query;
        digits.remove(' ');
        static const QRegularExpression hex(QStringLiteral("^([0-9A-Fa-f]{2})+$"));
        if (hex.match(digits).hasMatch())
            needle = QByteArray::fromHex(digits.toLatin1());
    }
    if (needle.isEmpty())
    {
        m_status->setText("Type whole bytes in hexadecimal, or text in quotes");
        return;
    }

    // all of RDRAM, as large as it turns out to be
    QByteArray memory;
    memory.reserve(8 * 1024 * 1024);
    uint32_t value = 0;
    while (memory.size() < 8 * 1024 * 1024 &&
           CoreDebugReadWord(0x80000000u + static_cast<uint32_t>(memory.size()), value))
    {
        for (int shift = 24; shift >= 0; shift -= 8)
            memory.append(static_cast<char>(value >> shift));
    }
    if (memory.isEmpty())
    {
        m_status->setText("No game memory to search");
        return;
    }

    // after the last match, or from what's shown when the search is new
    qsizetype from = query == m_lastQuery ? static_cast<qsizetype>(m_lastMatch - 0x80000000u) + 1
                                          : static_cast<qsizetype>(m_base - 0x80000000u);
    if (from < 0 || from >= memory.size())
        from = 0;
    qsizetype at = memory.indexOf(needle, from);
    if (at < 0)
        at = memory.indexOf(needle);
    if (at < 0)
    {
        m_status->setText("Not found in RDRAM");
        return;
    }
    const uint32_t match = 0x80000000u + static_cast<uint32_t>(at);
    if (!goTo(match))
        return; // the next search finds it again
    m_lastQuery = query;
    m_lastMatch = match;
    m_address->setText(hex32(m_lastMatch));
    m_status->setText("Found at " + hex32(m_lastMatch));
}

// colors the word jumped to and the words that changed
void MemoryViewerDialog::mark()
{
    QColor target = palette().color(QPalette::Highlight);
    target.setAlpha(90);

    QList<QTextEdit::ExtraSelection> marks;
    auto add = [this, &marks](uint32_t address, const QColor& color, bool underline = false) {
        const uint32_t offset = address - m_base;
        const QTextBlock block = m_hex->document()->findBlockByNumber(static_cast<int>(offset / static_cast<uint32_t>(m_columns * 4)));
        const int column = 10 + static_cast<int>((offset / 4) % static_cast<uint32_t>(m_columns)) * 9;
        if (!block.isValid() || block.length() <= column + 8) // nothing shown there yet
            return;
        QTextEdit::ExtraSelection selection;
        selection.cursor = QTextCursor(block);
        selection.cursor.setPosition(block.position() + column);
        selection.cursor.movePosition(QTextCursor::Right, QTextCursor::KeepAnchor, 8);
        selection.format.setBackground(color);
        // stays visible under the marks that go on top
        selection.format.setFontUnderline(underline);
        marks.append(selection);
    };
    for (uint32_t address : m_changed)
        add(address, UserInterface::AppTheme::tokens().warnTint);
    for (int n = 0; n < m_rows * m_columns; n++)
    {
        const uint32_t address = m_base + static_cast<uint32_t>(n * 4);
        uint32_t types = 0;
        bool enabled = false;
        for (const CoreDebugBreakpoint& bp : watchesAt(address))
        {
            types |= bp.types;
            enabled |= bp.enabled;
        }
        if (types != 0) // a disabled one is only underlined
            add(address, enabled ? watchColor(types) : QColor(Qt::transparent), true);
    }
    add(m_target, target);

    // what the instruction about to run loads or stores
    CoreDebugRegisters registers;
    uint32_t instruction = 0, accessed = 0;
    bool store = false;
    if (DebugController::instance().isHalted() && CoreDebugGetRegisters(registers) &&
        CoreDebugReadWord(registers.pc, instruction) &&
        Debugger::Mips::memoryOperand(instruction, registers, accessed, store))
    {
        QColor inUse = UserInterface::AppTheme::tokens().accent;
        inUse.setAlpha(150);
        add(accessed & ~3u, inUse);
        const uint32_t opcode = instruction >> 26;
        // ld, sd and their FPU forms take two words
        if (opcode == 0x35 || opcode == 0x37 || opcode == 0x3D || opcode == 0x3F)
            add((accessed & ~3u) + 4, inUse);
    }
    m_hex->setExtraSelections(marks);
}

void MemoryViewerDialog::jump()
{
    uint32_t address = 0;
    if (!DebugController::instance().resolve(m_address->text(), address))
    {
        m_status->setText("No address, symbol or register called '" + m_address->text() + "'");
        return;
    }
    goTo(address);
}

bool MemoryViewerDialog::fit()
{
    const QFontMetricsF metrics(m_hex->font());
    const double margin = 2 * m_hex->document()->documentMargin();
    const double width = m_hex->viewport()->width() - margin;
    const double height = m_hex->viewport()->height() - margin;

    // a row of n words is 13 + 13n characters
    const double characters = width / metrics.horizontalAdvance(QLatin1Char('0'));
    const int columns = std::clamp(static_cast<int>((characters - 13) / 13), 1, 32);
    const int rows = std::max(1, static_cast<int>(height / metrics.lineSpacing()));

    if (columns == m_columns && rows == m_rows)
        return false;
    m_columns = columns;
    m_rows = rows;
    return true;
}

void MemoryViewerDialog::scrollRows(int rows)
{
    if (m_hex->document()->isModified())
    {
        m_status->setText("Apply or Revert what you typed before scrolling");
        return;
    }
    m_base += static_cast<uint32_t>(rows * m_columns * 4); // addresses wrap
    m_address->setText(hex32(m_base));
    m_target = m_base;
    refresh();
    updateTabTitle();
}

bool MemoryViewerDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_hex->viewport() && event->type() == QEvent::Resize)
    {
        // what's being typed is left alone until it's applied or reverted
        if (!m_hex->document()->isModified() && fit())
            refresh();
    }
    else if (watched == m_hex->viewport() && event->type() == QEvent::Wheel)
    {
        const int delta = static_cast<QWheelEvent*>(event)->angleDelta().y();
        if (delta != 0)
            scrollRows(delta > 0 ? -3 : 3);
        return true;
    }
    else if (watched == m_hex && event->type() == QEvent::KeyPress)
    {
        const int key = static_cast<QKeyEvent*>(event)->key();
        const int line = m_hex->textCursor().blockNumber();
        int rows = 0;
        if (key == Qt::Key_PageUp)                                rows = -m_rows;
        else if (key == Qt::Key_PageDown)                         rows = m_rows;
        else if (key == Qt::Key_Up && line == 0)                  rows = -1;
        else if (key == Qt::Key_Down && line >= m_rows - 1)       rows = 1;
        if (rows != 0)
        {
            scrollRows(rows);
            return true;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void MemoryViewerDialog::refresh()
{
    m_base &= ~3u;

    const int across = m_hex->horizontalScrollBar()->value();
    const int cursor = m_hex->textCursor().position();

    QString text;
    const QHash<uint32_t, uint32_t> before = m_shown;
    QSet<uint32_t> changed;
    m_shown.clear();
    bool any = false;
    for (int row = 0; row < m_rows; row++)
    {
        const uint32_t rowAddress = m_base + static_cast<uint32_t>(row * m_columns * 4);
        QString ascii;
        text += hex32(rowAddress) + ":";
        for (int w = 0; w < m_columns; w++)
        {
            const uint32_t address = rowAddress + static_cast<uint32_t>(w * 4);
            uint32_t value = 0;
            if (CoreDebugReadWord(address, value))
            {
                any = true;
                m_shown.insert(address, value);
                if (before.contains(address) && before.value(address) != value)
                    changed.insert(address);
                text += " " + hex32(value);
                for (int shift = 24; shift >= 0; shift -= 8)
                {
                    const char c = static_cast<char>(value >> shift);
                    ascii += (c >= 32 && c < 127) ? QChar(c) : QChar('.');
                }
            }
            else
            {
                text += " ????????";
                ascii += "    ";
            }
        }
        text += "  |" + ascii + "|";
        if (row + 1 < m_rows)
            text += "\n";
    }

    // while halted the marks stay until something else changes
    if (!changed.isEmpty() || !DebugController::instance().isHalted())
        m_changed = changed;

    m_hex->setPlainText(text);
    QTextCursor restored = m_hex->textCursor();
    restored.setPosition(std::min(cursor, static_cast<int>(text.size())));
    m_hex->setTextCursor(restored);
    m_hex->horizontalScrollBar()->setValue(across);
    mark();
    m_status->setText(any ? QString("%1 bytes from %2").arg(m_rows * m_columns * 4).arg(hex32(m_base))
                          : QString("Nothing to read here: no game running, or unmapped memory"));
}

void MemoryViewerDialog::apply()
{
    static const QRegularExpression rowPattern(QStringLiteral("^\\s*([0-9A-Fa-f]{8}):([^|]*)"));
    int written = 0, failed = 0;

    // each line says where it is, so deleted or added text moves nothing
    for (const QString& line : m_hex->toPlainText().split('\n'))
    {
        const auto match = rowPattern.match(line);
        if (!match.hasMatch())
            continue;
        const uint32_t rowAddress = match.captured(1).toUInt(nullptr, 16);
        const QStringList words = match.captured(2).simplified().split(' ', Qt::SkipEmptyParts);
        for (int w = 0; w < words.size() && w < 32; w++)
        {
            const uint32_t address = rowAddress + static_cast<uint32_t>(w * 4);
            bool ok = false;
            const uint32_t value = words[w].toUInt(&ok, 16);
            if (!ok || !m_shown.contains(address) || m_shown.value(address) == value)
                continue;
            CoreDebugWriteWord(address, value) ? written++ : failed++;
        }
    }

    refresh();
    DebugController::instance().notifyChanged();
    m_status->setText(failed == 0 ? QString("Wrote %1 words").arg(written)
                                  : QString("Wrote %1 words; %2 can't be written").arg(written).arg(failed));
}

bool MemoryViewerDialog::wordAt(const QTextCursor& cursor, uint32_t& address) const
{
    bool ok = false;
    const uint32_t rowAddress = cursor.block().text().left(8).toUInt(&ok, 16);
    // "XXXXXXXX:" then a space and eight digits per word
    const int word = std::clamp((cursor.positionInBlock() - 10) / 9, 0, m_columns - 1);
    address = rowAddress + static_cast<uint32_t>(word * 4);
    return ok;
}

void MemoryViewerDialog::showMenu(const QPoint& position)
{
    QMenu* menu = m_hex->createStandardContextMenu();
    uint32_t address = 0;
    if (wordAt(m_hex->cursorForPosition(position), address))
    {
        menu->addSeparator();
        uint32_t value = 0, ignored = 0;
        if (m_shown.contains(address))
        {
            value = m_shown.value(address);
            if (CoreDebugReadWord(value & ~3u, ignored))
            {
                menu->addAction(QIcon::fromTheme("arrow-bar-right-line"), "Follow pointer to " + hex32(value), this, [this, value]() {
                    if (goTo(value))
                        m_address->setText(hex32(value));
                });
                menu->addAction(QIcon::fromTheme("add-line"), "Open " + hex32(value) + " in a new tab", this,
                                [this, value]() { newTab(value); });
            }
            menu->addAction(QIcon::fromTheme("copy-line"), "Copy value " + hex32(value), this,
                            [value]() { QApplication::clipboard()->setText(hex32(value)); });
        }
        menu->addAction(QIcon::fromTheme("add-line"), "Open this address in a new tab", this,
                        [this, address]() { newTab(address); });
        menu->addAction(QIcon::fromTheme("copy-line"), "Copy address " + hex32(address), this,
                        [address]() { QApplication::clipboard()->setText(hex32(address)); });
        menu->addSeparator();
        for (const CoreDebugBreakpoint& bp : watchesAt(address))
        {
            menu->addAction(QIcon::fromTheme("delete-bin-line"), "Remove " + watchName(bp.types).toLower() + " breakpoint at " + hex32(bp.address), this,
                            [bp]() { DebugController::instance().removeBreakpoint(bp.address, bp.types); });
        }
        auto watch = [this, address](uint32_t types) {
            CoreDebugBreakpoint bp;
            bp.address = address;
            bp.types = types;
            m_status->setText(DebugController::instance().addBreakpoint(bp)
                                  ? "Breakpoint set at " + hex32(address) + " (halts while the debugger is open)"
                                  : "Can't set a breakpoint at " + hex32(address));
        };
        menu->addAction(QIcon::fromTheme("pencil-line"), "Add write breakpoint at " + hex32(address), this,
                        [watch]() { watch(CoreDebugBreakWrite); });
        menu->addAction(QIcon::fromTheme("eye-line"), "Add read breakpoint at " + hex32(address), this, [watch]() { watch(CoreDebugBreakRead); });
        menu->addAction(QIcon::fromTheme("code-box-line"), "Show in disassembly", this, [this, address]() { emit disassemblyRequested(address); });
    }
    menu->exec(m_hex->viewport()->mapToGlobal(position));
    delete menu;
}
