/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#include "DebugController.hpp"
#include "Mips.hpp"

#include <QCoreApplication>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTextStream>

#include <algorithm>

#include <RMG-Core/DebuggerCondition.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/RomSettings.hpp>

namespace Debugger
{

QString hex32(uint32_t value)
{
    return QString("%1").arg(value, 8, 16, QChar('0')).toUpper();
}

DebugController& DebugController::instance()
{
    static DebugController* controller = new DebugController(); // lives as long as the app
    return *controller;
}

DebugController::DebugController()
{
    CoreDebugSetHaltListener([](const CoreDebugHalt& halt) {
        // on the emulation thread
        QMetaObject::invokeMethod(&DebugController::instance(), [halt]() {
            DebugController::instance().onHalt(halt);
        }, Qt::QueuedConnection);
    });
    connect(&m_timer, &QTimer::timeout, this, &DebugController::poll);
    m_timer.start(250);
}

void DebugController::setUser(const QObject* user, bool wanted)
{
    if (wanted)
        m_users.insert(user);
    else
        m_users.remove(user);

    const bool any = !m_users.isEmpty();
    CoreDebugSetRequested(any);
    // with nobody watching, nothing may halt the game
    CoreDebugSetBreakpointsSuspended(!any || !m_breakpointsEnabled);
    if (!any)
    {
        CoreDebugRemoveBreakpoints(CoreDebugBreakOwner::Temporary);
        resume();
    }
    poll();
}

void DebugController::setBreakpointsEnabled(bool enabled)
{
    m_breakpointsEnabled = enabled;
    CoreDebugSetBreakpointsSuspended(m_users.isEmpty() || !enabled);
    emit breakpointsChanged();
}

void DebugController::poll()
{
    CoreDebugStatus status = CoreDebugGetStatus();
    if (status == CoreDebugStatus::Detached && !m_users.isEmpty() && CoreDebugAttach())
        status = CoreDebugGetStatus();

    if (status != CoreDebugStatus::NotRunning)
    {
        CoreRomSettings rom;
        if (CoreGetCurrentRomSettings(rom) && QString::fromStdString(rom.MD5) != m_game)
        {
            // what was set up before any game started belongs to the first one
            const bool first = m_game.isEmpty();
            m_game = QString::fromStdString(rom.MD5);
            m_patches.clear();
            loadSession(first);
        }
    }

    if (status != m_status)
    {
        if (status == CoreDebugStatus::NotRunning)
            m_patches.clear();
        m_status = status;
        emit statusChanged();
    }
}

QString DebugController::statusText() const
{
    switch (m_status)
    {
    case CoreDebugStatus::Unsupported: return "This core was built without debugger support.";
    case CoreDebugStatus::NotRunning:  return "No game running. Start one to debug it.";
    case CoreDebugStatus::Netplay:     return "The debugger is off during netplay and replays.";
    case CoreDebugStatus::Recompiler:
        return "This game runs in the recompiler. Restart it: with the debugger open, it starts in the interpreter.";
    case CoreDebugStatus::Detached:    return "Attaching…";
    case CoreDebugStatus::Ready:
        return QString(isHalted() ? "Halted" : "Running") +
               (CoreDebugIsPureInterpreter() ? " (pure interpreter: breakpoints in delay slots don't halt)" : "");
    }
    return {};
}

void DebugController::onHalt(const CoreDebugHalt& halt)
{
    if (!CoreDebugIsHalted())
        return; // already resumed

    // a step over's breakpoint has done its job
    CoreDebugRemoveBreakpoints(CoreDebugBreakOwner::Temporary);
    m_halt = halt;
    // a halted game is one the debugger is ready for, whatever the last poll said
    poll();
    emit halted();
}

void DebugController::pause()
{
    CoreDebugPause();
}

void DebugController::resume()
{
    if (!CoreDebugIsHalted())
        return;
    CoreDebugResume();
    emit resumed();
}

void DebugController::stepInto()
{
    CoreDebugStep();
}

bool DebugController::stepOver()
{
    CoreDebugRegisters regs;
    uint32_t instruction = 0;
    if (!CoreDebugIsHalted() || !CoreDebugGetRegisters(regs))
        return true;
    if (!CoreDebugReadWord(regs.pc, instruction) || !Mips::isCall(Mips::analyze(instruction, regs.pc)))
    {
        stepInto();
        return true;
    }
    return runTo(regs.pc + 8); // past the delay slot
}

bool DebugController::runTo(uint32_t address)
{
    CoreDebugBreakpoint bp;
    bp.address = address;
    bp.owner = CoreDebugBreakOwner::Temporary;
    if (!CoreDebugAddBreakpoint(bp))
        return false;
    resume();
    return true;
}

bool DebugController::addBreakpoint(const CoreDebugBreakpoint& breakpoint)
{
    const bool added = CoreDebugAddBreakpoint(breakpoint);
    saveSession();
    emit breakpointsChanged();
    return added;
}

bool DebugController::setRegisterBreakpoint(int reg, uint32_t types)
{
    const bool set = CoreDebugSetRegisterBreakpoint(reg, types);
    saveSession();
    emit breakpointsChanged();
    return set;
}

void DebugController::setCondition(uint32_t address, uint32_t types, const QString& condition)
{
    for (CoreDebugBreakpoint bp : CoreDebugGetBreakpoints())
    {
        if (bp.address == address && bp.types == types && bp.owner == CoreDebugBreakOwner::User)
        {
            bp.condition = condition.trimmed().toStdString();
            addBreakpoint(bp);
            return;
        }
    }
}

void DebugController::setRegisterCondition(int reg, const QString& condition)
{
    CoreDebugSetRegisterCondition(reg, condition.trimmed().toStdString());
    saveSession();
    emit breakpointsChanged();
}

void DebugController::removeBreakpoint(uint32_t address, uint32_t types, CoreDebugBreakOwner owner)
{
    CoreDebugRemoveBreakpoint(address, types, owner);
    saveSession();
    emit breakpointsChanged();
}

void DebugController::removeBreakpoints(CoreDebugBreakOwner owner)
{
    CoreDebugRemoveBreakpoints(owner);
    saveSession();
    emit breakpointsChanged();
}

void DebugController::setBreakpointEnabled(uint32_t address, uint32_t types, bool enabled)
{
    CoreDebugSetBreakpointEnabled(address, types, enabled);
    saveSession();
    emit breakpointsChanged();
}

bool DebugController::patch(uint32_t address, uint32_t instruction)
{
    uint32_t old = 0;
    if (!CoreDebugReadWord(address, old) || !CoreDebugWriteWord(address, instruction))
        return false;
    if (!m_patches.contains(address))
        m_patches.insert(address, old);
    if (m_patches.value(address) == instruction)
        m_patches.remove(address);
    emit changed();
    return true;
}

bool DebugController::revert(uint32_t address)
{
    return m_patches.contains(address) && patch(address, m_patches.value(address));
}

void DebugController::addBookmark(uint32_t address, const QString& name)
{
    m_bookmarks.append({ address, name });
    saveSession();
    emit bookmarksChanged();
}

void DebugController::removeBookmark(int index)
{
    if (index < 0 || index >= m_bookmarks.size())
        return;
    m_bookmarks.removeAt(index);
    saveSession();
    emit bookmarksChanged();
}

// Any text file with one address and one name a line: nm output, linker maps,
// "name = 0x80001234;", CSV.
bool DebugController::loadSymbols(const QString& path, QString& error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        error = file.errorString();
        return false;
    }
    static const QRegularExpression address(QStringLiteral(
        "(?<![\\w.])(?:0x([0-9A-Fa-f]{6,16})|([0-9A-Fa-f]{8}|[0-9A-Fa-f]{16}))(?![\\w.])"));
    static const QRegularExpression name(QStringLiteral("[A-Za-z_.@][\\w.$@:]+|[A-Za-z_]{2,}"));

    QMap<uint32_t, QString> loaded;
    QTextStream in(&file);
    while (!in.atEnd() && loaded.size() < 200000)
    {
        QString line = in.readLine().trimmed();
        if (line.startsWith('#') || line.startsWith("//") || line.startsWith(';'))
            continue;
        const auto at = address.match(line);
        if (!at.hasMatch())
            continue;
        const QString digits = at.captured(1).isEmpty() ? at.captured(2) : at.captured(1);
        line.remove(at.capturedStart(), at.capturedLength());
        const auto symbol = name.match(line);
        if (symbol.hasMatch())
            loaded.insert(static_cast<uint32_t>(digits.toULongLong(nullptr, 16)), symbol.captured());
    }
    if (loaded.isEmpty())
    {
        error = "No lines with an address and a name.";
        return false;
    }
    m_symbols = loaded;
    m_symbolsPath = path;
    saveSession();
    emit symbolsChanged();
    return true;
}

QString DebugController::symbolAt(uint32_t address) const
{
    return m_symbols.value(address);
}

QString DebugController::describe(uint32_t address) const
{
    auto it = m_symbols.upperBound(address);
    if (it == m_symbols.begin())
        return {};
    --it;
    const uint32_t offset = address - it.key();
    if (offset == 0)
        return it.value();
    return offset < 0x2000 ? it.value() + "+0x" + QString::number(offset, 16) : QString();
}

bool DebugController::resolve(const QString& expression, uint32_t& address) const
{
    static const QRegularExpression form(QStringLiteral(
        "^\\s*([^\\s+-]+)\\s*(?:([+-])\\s*(?:0x)?([0-9A-Fa-f]+))?\\s*$"));
    const auto match = form.match(expression);
    if (!match.hasMatch())
        return false;

    const QString base = match.captured(1);
    bool found = false;
    for (auto it = m_symbols.constBegin(); it != m_symbols.constEnd() && !found; ++it)
    {
        if (it.value().compare(base, Qt::CaseInsensitive) == 0)
        {
            address = it.key();
            found = true;
        }
    }
    CoreDebugRegisters regs;
    if (!found && CoreDebugGetRegisters(regs))
    {
        const QString reg = base.toLower();
        if (reg == "pc") { address = regs.pc; found = true; }
        for (int i = 1; i < 32 && !found; i++)
        {
            // "a0" to "a3" are registers, not hexadecimal numbers
            if (reg == Mips::RegisterNames[i])
            {
                address = static_cast<uint32_t>(regs.gpr[i]);
                found = true;
            }
        }
    }
    if (!found)
    {
        QString digits = base.startsWith("0x", Qt::CaseInsensitive) ? base.mid(2) : base;
        address = digits.toUInt(&found, 16);
    }
    if (found && !match.captured(3).isEmpty())
    {
        const uint32_t offset = match.captured(3).toUInt(nullptr, 16);
        address = match.captured(2) == "+" ? address + offset : address - offset;
    }
    return found;
}

static QString sessionPath(const QString& game)
{
    const QString folder = QString::fromStdU16String((CoreGetUserDataDirectory() / "Debugger").u16string());
    QDir().mkpath(folder);
    return folder + "/" + game + ".json";
}

// merge keeps what there is already and adds the saved session to it;
// otherwise the saved session replaces it
void DebugController::loadSession(bool merge)
{
    if (!merge)
    {
        CoreDebugRemoveBreakpoints(CoreDebugBreakOwner::User);
        for (int reg = 1; reg < CoreDebugRegisterCount; reg++)
            CoreDebugSetRegisterBreakpoint(reg, 0);
        m_bookmarks.clear();
        m_symbols.clear();
        m_symbolsPath.clear();
    }

    QFile file(sessionPath(m_game));
    if (file.open(QIODevice::ReadOnly))
    {
        const QJsonObject root = QJsonDocument::fromJson(file.readAll()).object();
        const QVector<Bookmark> keptBookmarks = m_bookmarks;
        for (const QJsonValue& value : root.value("bookmarks").toArray())
        {
            const QJsonObject o = value.toObject();
            const Bookmark bookmark{ static_cast<uint32_t>(o.value("address").toDouble()), o.value("name").toString() };
            if (std::none_of(keptBookmarks.begin(), keptBookmarks.end(),
                             [&](const Bookmark& kept) { return kept.address == bookmark.address; }))
                m_bookmarks.append(bookmark);
        }
        const std::vector<CoreDebugBreakpoint> keptBreakpoints = CoreDebugGetBreakpoints();
        for (const QJsonValue& value : root.value("breakpoints").toArray())
        {
            const QJsonObject o = value.toObject();
            CoreDebugBreakpoint bp;
            bp.address = static_cast<uint32_t>(o.value("address").toDouble());
            bp.length = static_cast<uint32_t>(o.value("length").toDouble(4));
            bp.types = static_cast<uint32_t>(o.value("types").toInt(CoreDebugBreakExec));
            bp.enabled = o.value("enabled").toBool(true);
            bp.condition = o.value("condition").toString().toStdString();
            if (std::none_of(keptBreakpoints.begin(), keptBreakpoints.end(), [&](const CoreDebugBreakpoint& kept) {
                    return kept.owner == bp.owner && kept.address == bp.address && kept.types == bp.types;
                }))
                CoreDebugAddBreakpoint(bp);
        }
        for (const QJsonValue& value : root.value("registers").toArray())
        {
            const QJsonObject o = value.toObject();
            const int reg = o.value("register").toInt();
            const uint32_t types = static_cast<uint32_t>(o.value("types").toInt());
            const uint32_t kept = CoreDebugGetRegisterBreakpoint(reg);
            CoreDebugSetRegisterBreakpoint(reg, kept | types);
            if (kept == 0)
                CoreDebugSetRegisterCondition(reg, o.value("condition").toString().toStdString());
        }
        const QString symbols = root.value("symbols").toString();
        QString error;
        file.close();
        if (!symbols.isEmpty() && m_symbolsPath.isEmpty() && !loadSymbols(symbols, error))
            m_symbolsPath = symbols; // kept: the file may be back next time
    }
    if (merge)
        saveSession();
    emit breakpointsChanged();
    emit bookmarksChanged();
    emit symbolsChanged();
}

void DebugController::saveSession() const
{
    if (m_game.isEmpty())
        return;
    QJsonArray bookmarks, breakpoints;
    for (const Bookmark& b : m_bookmarks)
        bookmarks.append(QJsonObject{ { "address", double(b.address) }, { "name", b.name } });
    for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
    {
        if (bp.owner == CoreDebugBreakOwner::User)
            breakpoints.append(QJsonObject{ { "address", double(bp.address) }, { "length", double(bp.length) },
                                            { "types", int(bp.types) }, { "enabled", bp.enabled },
                                            { "condition", QString::fromStdString(bp.condition) } });
    }
    QJsonArray registers;
    for (int reg = 1; reg < CoreDebugRegisterCount; reg++)
    {
        if (const uint32_t types = CoreDebugGetRegisterBreakpoint(reg))
            registers.append(QJsonObject{ { "register", reg }, { "types", int(types) },
                                          { "condition", QString::fromStdString(CoreDebugGetRegisterCondition(reg)) } });
    }
    QFile file(sessionPath(m_game));
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    {
        file.write(QJsonDocument(QJsonObject{ { "bookmarks", bookmarks }, { "breakpoints", breakpoints }, { "registers", registers },
                                              { "symbols", m_symbolsPath } }).toJson());
    }
}

QString breakpointRegisterName(int reg)
{
    if (reg == CoreDebugRegisterHi) return QStringLiteral("hi");
    if (reg == CoreDebugRegisterLo) return QStringLiteral("lo");
    if (reg >= CoreDebugRegisterFpr0) return QString("f%1").arg(reg - CoreDebugRegisterFpr0);
    return Mips::RegisterNames[reg & 31];
}

bool promptCondition(QWidget* parent, QString& condition)
{
    QString text = condition;
    while (true)
    {
        bool ok = false;
        text = QInputDialog::getText(parent, "Breakpoint condition",
                                     "Halt only when (empty: always)\n\n"
                                     "t1 == 5      a0 > 0x80100000      [sp+0x10] != 0\n"
                                     "Join with && and ||. Values are signed; hexadecimal needs 0x.",
                                     QLineEdit::Normal, text, &ok).trimmed();
        if (!ok)
            return false;
        std::string error;
        if (text.isEmpty() || CoreDebugCheckCondition(text.toStdString(), error))
        {
            condition = text;
            return true;
        }
        QMessageBox::warning(parent, "Breakpoint condition", QString::fromStdString(error));
    }
}

} // namespace Debugger
