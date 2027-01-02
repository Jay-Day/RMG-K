/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifndef MEMORYVIEWERDIALOG_HPP
#define MEMORYVIEWERDIALOG_HPP

#include <RMG-Core/Debugger.hpp>

#include <QDialog>
#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSet>
#include <QTabBar>
#include <QTimer>
#include <QTreeWidget>
#include <QVector>

namespace UserInterface::Dialog
{

class MemoryViewerDialog : public QDialog
{
    Q_OBJECT

public:
    using QDialog::show;
    explicit MemoryViewerDialog(QWidget* parent = nullptr);

    void openAt(uint32_t address);
    void done(int result) override;

signals:
    void disassemblyRequested(uint32_t address);

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QPlainTextEdit* m_hex     = nullptr;
    QLineEdit*      m_address = nullptr;
    QLabel*         m_status  = nullptr;
    QTimer*         m_timer   = nullptr;
    QLineEdit*      m_find    = nullptr;
    QPushButton*    m_backButton    = nullptr;
    QPushButton*    m_forwardButton = nullptr;
    QWidget*        m_watchPanel = nullptr;
    QTreeWidget*    m_watches    = nullptr;
    bool            m_filling    = false;

    uint32_t m_base = 0x80000000;
    // as many as fit the window
    int m_columns = 4; // words per row
    int m_rows = 16;
    // what was last read, to write back only what was changed
    QHash<uint32_t, uint32_t> m_shown;
    // words that differ from the read before: marked
    QSet<uint32_t> m_changed;

    // the word jumped to, and where we were before
    struct Place
    {
        uint32_t base = 0x80000000;
        uint32_t target = 0x80000000;
    };
    uint32_t m_target = 0x80000000;
    QVector<Place> m_back;
    QVector<Place> m_forward;

    // each tab's place and history; the current one's live in the members above
    struct TabState
    {
        Place place;
        QVector<Place> back, forward;
    };
    QTabBar* m_tabs = nullptr;
    QHash<int, TabState> m_tabStates; // by the id kept as the tab's data
    int m_currentTab = 0;
    int m_lastTab = 0;

    void newTab(uint32_t address);
    void switchTab(int index);
    void closeTab(int id);
    void makeCloseButtons();
    void storeTab();
    void loadTab(int id);
    int tabIndex(int id) const;
    void updateTabTitle();
    // switching would lose what was typed
    bool hasUnapplied();

    // where the last search matched, to carry on from there
    QString m_lastQuery;
    uint32_t m_lastMatch = 0;

    void refresh();
    bool fit(); // true when the number of rows or columns changed
    void scrollRows(int rows);
    void mark();
    QWidget* buildWatchList();
    void refreshWatchList();
    // the read and write breakpoints covering a word
    QVector<CoreDebugBreakpoint> watchesAt(uint32_t address) const;
    bool goTo(uint32_t address);
    void show(const Place& place);
    void step(QVector<Place>& from, QVector<Place>& to);
    void findNext();
    void apply();
    void jump();
    void showMenu(const QPoint& position);
    // the address of the word under the text cursor
    bool wordAt(const QTextCursor& cursor, uint32_t& address) const;
};

} // namespace UserInterface::Dialog
#endif // MEMORYVIEWERDIALOG_HPP
