/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef DEBUGGER_CONTROLLER_HPP
#define DEBUGGER_CONTROLLER_HPP

#include <QMap>
#include <QObject>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVector>

#include <RMG-Core/Debugger.hpp>

class QWidget;

namespace Debugger
{

struct Bookmark
{
    uint32_t address = 0;
    QString name;
};

// The one owner of the debugger's state, shared by the debugger window, the
// memory viewer and the GDB server: run control, and what is kept per game
// (bookmarks, symbols, breakpoints).
class DebugController : public QObject
{
    Q_OBJECT

  public:
    static DebugController& instance();

    // Who wants the debugger on: the window, the GDB server.
    void setUser(const QObject* user, bool wanted);
    // The master switch over the user's breakpoints.
    void setBreakpointsEnabled(bool enabled);
    bool breakpointsEnabled() const { return m_breakpointsEnabled; }

    CoreDebugStatus status() const { return m_status; }
    QString statusText() const;
    bool isHalted() const { return CoreDebugIsHalted(); }
    const CoreDebugHalt& lastHalt() const { return m_halt; }

    void pause();
    void resume();
    void stepInto();
    // false, leaving the game halted, when there's no room for the breakpoint
    bool stepOver();
    bool runTo(uint32_t address);

    bool addBreakpoint(const CoreDebugBreakpoint& breakpoint);
    bool setRegisterBreakpoint(int reg, uint32_t types); // 0 removes
    // Breakpoints halt only when their condition is true; empty always does.
    void setCondition(uint32_t address, uint32_t types, const QString& condition);
    void setRegisterCondition(int reg, const QString& condition);
    void removeBreakpoint(uint32_t address, uint32_t types,
                          CoreDebugBreakOwner owner = CoreDebugBreakOwner::User);
    void removeBreakpoints(CoreDebugBreakOwner owner);
    void setBreakpointEnabled(uint32_t address, uint32_t types, bool enabled);

    // Writes an instruction, remembering the one it replaces.
    bool patch(uint32_t address, uint32_t instruction);
    bool revert(uint32_t address);
    bool isPatched(uint32_t address) const { return m_patches.contains(address); }
    // Tells the views that memory or registers were written.
    void notifyChanged() { emit changed(); }

    const QVector<Bookmark>& bookmarks() const { return m_bookmarks; }
    void addBookmark(uint32_t address, const QString& name);
    void removeBookmark(int index);

    bool loadSymbols(const QString& path, QString& error);
    const QMap<uint32_t, QString>& symbols() const { return m_symbols; }
    QString symbolAt(uint32_t address) const;      // exact
    QString describe(uint32_t address) const;      // name+0x10, or empty

    // "80001234", "0x80001234", a symbol, a register or "pc", each +/- an offset.
    bool resolve(const QString& expression, uint32_t& address) const;

  signals:
    void statusChanged();
    void halted();
    void resumed();
    void changed();            // memory, registers or patches
    void breakpointsChanged();
    void bookmarksChanged();
    void symbolsChanged();

  private:
    DebugController();

    void poll();
    void onHalt(const CoreDebugHalt& halt);
    void loadSession(bool merge);
    void saveSession() const;

    QSet<const QObject*> m_users;
    bool m_breakpointsEnabled = true;
    QTimer m_timer;
    CoreDebugStatus m_status = CoreDebugStatus::NotRunning;
    CoreDebugHalt m_halt;
    QString m_game;
    QString m_symbolsPath;
    QMap<uint32_t, QString> m_symbols;
    QMap<uint32_t, uint32_t> m_patches; // address -> original instruction
    QVector<Bookmark> m_bookmarks;
};

QString hex32(uint32_t value);
// Asks for a condition until it can be understood; false when cancelled.
bool promptCondition(QWidget* parent, QString& condition);
// by the numbers register breakpoints use
QString breakpointRegisterName(int reg);

} // namespace Debugger

#endif // DEBUGGER_CONTROLLER_HPP
