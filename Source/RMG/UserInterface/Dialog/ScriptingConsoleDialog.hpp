/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef SCRIPTINGCONSOLEDIALOG_HPP
#define SCRIPTINGCONSOLEDIALOG_HPP

#include <QDialog>
#include <QFont>
#include <QTimer>
#include <QLineEdit>
#include <QLabel>
#include <QHash>
#include <QSet>
#include <QTabWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSplitter>

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

class QEventLoop;

namespace UserInterface
{
namespace Dialog
{
class ScriptingConsoleDialog : public QDialog
{
    Q_OBJECT

  public:
    explicit ScriptingConsoleDialog(QWidget* parent = nullptr);
    ~ScriptingConsoleDialog(void);

    // Refresh the visual state of all script items (called when a script stops externally).
    void RefreshRunningList();

    // Stops every script and cancels their prompts, for when the app closes: a
    // script waiting in emu.input() holds its thread, which the app waits for.
    void StopScriptsForExit();

  protected:
    void changeEvent(QEvent* event) override;

  private:
    QSplitter*      splitter         = nullptr;
    QTreeWidget*    scriptListWidget = nullptr;
    QFont           monoFont;
    QLabel*         emptyHint        = nullptr;
    QLabel*         noticeLabel      = nullptr;
    QTimer*         noticeTimer      = nullptr;
    QSet<uint64_t>  m_closedIds;     // tabs the user closed: their late output is dropped
    QLineEdit*      inputLineEdit    = nullptr;
    QPushButton*    sendButton       = nullptr;
    QLabel*         promptLabel      = nullptr;
    QPushButton*    waitingBanner    = nullptr;

    QPushButton* runButton      = nullptr;
    QPushButton* refreshButton  = nullptr;
    QPushButton* stopAllButton  = nullptr;
    QPushButton* clearButton    = nullptr;

    // One run of a script. Lives in the UI thread only; its tab is `edit`.
    struct Instance
    {
        QString         path;
        QString         name;
        QPlainTextEdit* edit = nullptr;
        bool            starting = false; // still in the script's top level (it can block there)
        bool            waiting  = false; // blocked in emu.input()
        enum End { None, Done, Stopped, Failed } end = None;
    };
    QHash<uint64_t, Instance> m_instances;
    QHash<QString, int>       m_runCounts; // per script, for "#2" in tab titles
    QTabWidget*               tabWidget = nullptr;

    // The pending emu.input() of one instance, shared with whichever thread the
    // script runs on.
    struct PromptSlot
    {
        std::mutex              mutex;
        std::condition_variable cv;
        bool                    waiting = false;
        bool                    cancelled = false; // stopped: further prompts throw at once
        std::string             result;
        QEventLoop*             loop = nullptr; // set when the script runs on the UI thread
    };
    std::mutex                                       m_slotsMutex;
    std::unordered_map<uint64_t, std::shared_ptr<PromptSlot>> m_slots;

    static QIcon makePlayIcon();
    static QIcon makeWaitingIcon();
    QTreeWidgetItem* findScriptItem(const QString& path) const;
    void createInstance(uint64_t id, const QString& path, const QString& name, bool starting);
    void updateTabsVisibility();
    void startScript(const QString& path, const QString& name);
    void stopInstance(uint64_t id);
    void stopScriptPath(const QString& path);
    void updateInstance(uint64_t id);
    void markEnded(uint64_t id, Instance::End end);
    void appendInstanceLine(uint64_t id, const QString& line);
    uint64_t instanceOfTab(const QWidget* widget) const;
    QList<uint64_t> activeInstancesOf(const QString& path) const;

    void applyTheme();
    void refreshList();
    void populateFolder(QTreeWidgetItem* folder);
    QList<QTreeWidgetItem*> selectedScripts() const;
    bool deliverInput(uint64_t id, const std::string& text);
    void makeCloseButton(QWidget* page);
    void closeTabsWhere(const std::function<bool(const Instance&)>& test);
    void updateButtons();
    void updateInputIndicator();
    void updateWaitingBanner();
    void appendOutputLine(const QString& line);

  private slots:
    void onRunSelected();
    void onTabCloseRequested(int index);
    void onTabContextMenu(const QPoint& pos);
    void onRefresh();
    void onAddFolder();
    void onContextMenu(const QPoint& pos);
    void onStopAll();
    void onClearOutput();
    void onSendInput();
    void onItemDoubleClicked(QTreeWidgetItem* item, int column);
    void onRemoveFolder();
};
} // namespace Dialog
} // namespace UserInterface

#endif // SCRIPTINGCONSOLEDIALOG_HPP
