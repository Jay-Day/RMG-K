/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef DEBUGGERDIALOG_HPP
#define DEBUGGERDIALOG_HPP

#include <QCheckBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableWidget>
#include <QTreeWidget>

#include <RMG-Core/Debugger.hpp>

namespace Debugger
{
class DisassemblyView;
class GdbServer;
} // namespace Debugger

namespace UserInterface
{
namespace Dialog
{

class DebuggerDialog : public QDialog
{
    Q_OBJECT

  public:
    explicit DebuggerDialog(QWidget* parent = nullptr);

    // Shows an address in the current code tab.
    void showAddress(uint32_t address);
    bool isGdbConnected() const;

  public slots:
    void done(int result) override;

  signals:
    void memoryRequested(uint32_t address);

  protected:
    void showEvent(QShowEvent* event) override;
    void changeEvent(QEvent* event) override;

  private:
    Debugger::DisassemblyView* view() const;
    void addCodeTab(uint32_t address);
    void closeCodeTab(QWidget* page);
    // the X of each code tab, as the script console draws it
    void makeCloseButton(QWidget* page);
    void updateCloseButtons();
    void updateTabTitle(Debugger::DisassemblyView* view);

    QWidget* buildRegisters();
    QWidget* buildBreakpoints();
    QWidget* buildBookmarks();
    QWidget* buildSymbols();

    void refreshState();
    void refreshRegisters();
    void refreshBreakpoints();
    void refreshBookmarks();
    void refreshSymbols();
    void refreshStack();

    void onHalted();
    void goToExpression();
    void addBreakpointDialog();
    void showCodeMenu(uint32_t address, const QPoint& position);
    void showRegisterMenu(QTableWidget* table, const QPoint& position);
    void showMessage(const QString& text, bool isError);

    QTabWidget* m_code = nullptr;
    QTabWidget* m_side = nullptr;
    QLineEdit* m_address = nullptr;
    QPushButton* m_backButton = nullptr;
    QPushButton* m_forwardButton = nullptr;
    QPushButton* m_pcButton = nullptr;
    QPushButton* m_raButton = nullptr;
    QPushButton* m_runButton = nullptr;
    QPushButton* m_stepButton = nullptr;
    QPushButton* m_overButton = nullptr;
    QCheckBox* m_breakpointsCheck = nullptr;
    QLabel* m_status = nullptr;
    QLabel* m_message = nullptr;
    QCheckBox* m_gdbCheck = nullptr;
    QSpinBox* m_gdbPort = nullptr;

    QTableWidget* m_gpr = nullptr;
    QTableWidget* m_fpr = nullptr;
    QTreeWidget* m_breakpoints = nullptr;
    QListWidget* m_bookmarks = nullptr;
    QLineEdit* m_symbolFilter = nullptr;
    QListWidget* m_symbolList = nullptr;
    QListWidget* m_stack = nullptr;

    Debugger::GdbServer* m_gdb = nullptr;
    CoreDebugRegisters m_registers;
    CoreDebugRegisters m_previousRegisters;
    bool m_filling = false;
};

} // namespace Dialog
} // namespace UserInterface

#endif // DEBUGGERDIALOG_HPP
