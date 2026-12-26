/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "ScriptingConsoleDialog.hpp"
#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

#include <RMG-Scripting/ScriptManager.hpp>

#include <RMG-Core/Directories.hpp>

#include <QApplication>
#include <QDesktopServices>
#include <QFileDialog>
#include <QCryptographicHash>
#include <QDateTime>
#include <QHash>
#include <QMap>
#include <QAction>
#include <QMenu>
#include <functional>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QStyle>
#include <QTreeWidgetItem>
#include <QSettings>
#include <QUrl>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QEventLoop>
#include <QFileInfo>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMetaObject>
#include <QPair>
#include <QPixmap>
#include <QThread>
#include <QScrollBar>
#include <QTabBar>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTime>
#include <QToolButton>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>

using namespace UserInterface::Dialog;

// The play mark of a running script, in the theme's "ok" green.
QIcon ScriptingConsoleDialog::makePlayIcon()
{
    return QIcon(LobbyTheme::icon(QStringLiteral("play-fill"), LobbyTheme::tokens().ok, 14, qApp->devicePixelRatio()));
}

// folder rows carry their path here; script rows carry theirs in Qt::UserRole
static constexpr int FolderPathRole = Qt::UserRole + 1;
static constexpr int FolderIsDefaultRole = Qt::UserRole + 2;
static constexpr int AddEntryRole = Qt::UserRole + 3; // the trailing "Add folder..." row

// A script that waits on emu.input() gets a "!" in the theme's warning colour.
QIcon ScriptingConsoleDialog::makeWaitingIcon()
{
    return QIcon(LobbyTheme::icon(QStringLiteral("error-warning-line"), LobbyTheme::tokens().warn, 14, qApp->devicePixelRatio()));
}

// Tabs shrink (eliding long titles) when there are many or the names are long,
// but never below a readable width.
namespace
{
class ClampedTabBar : public QTabBar
{
  public:
    explicit ClampedTabBar(QWidget* parent = nullptr) : QTabBar(parent)
    {
        this->setElideMode(Qt::ElideRight);
        this->setExpanding(false);
        this->setUsesScrollButtons(true); // past the minimum width the tabs scroll
    }

  protected:
    QSize tabSizeHint(int index) const override
    {
        QSize size = QTabBar::tabSizeHint(index);
        size.setWidth(qMin(size.width(), MaxWidth));
        return size;
    }
    QSize minimumTabSizeHint(int index) const override
    {
        QSize size = QTabBar::minimumTabSizeHint(index);
        size.setWidth(MinWidth);
        return size;
    }

  private:
    static constexpr int MaxWidth = 190;
    static constexpr int MinWidth = 90;
};

class ScriptTabWidget : public QTabWidget
{
  public:
    explicit ScriptTabWidget(QWidget* parent) : QTabWidget(parent)
    {
        this->setTabBar(new ClampedTabBar(this));
    }
};
} // namespace

ScriptingConsoleDialog::ScriptingConsoleDialog(QWidget* parent) : QDialog(parent)
{
    this->setWindowTitle("Scripting Console");
    this->setWindowIcon(QIcon(":Resource/RMG.png"));
    this->setWindowFlags(this->windowFlags() | Qt::WindowMinimizeButtonHint);
    this->resize(960, 580);

    QVBoxLayout* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 16, 16, 12);
    root->setSpacing(10);

    // ── Splitter: script list | output ───────────────────────────────────────
    this->splitter = new QSplitter(Qt::Horizontal, this);
    this->splitter->setHandleWidth(10);

    this->scriptListWidget = new QTreeWidget(this->splitter);
    this->scriptListWidget->setHeaderHidden(true);
    this->scriptListWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
    this->scriptListWidget->setIconSize(QSize(14, 14));
    this->scriptListWidget->setMinimumWidth(200);
    this->scriptListWidget->setExpandsOnDoubleClick(false);

    // Right panel: output + input row
    QWidget*     rightPanel  = new QWidget(this->splitter);
    QVBoxLayout* rightLayout = new QVBoxLayout(rightPanel);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->setSpacing(8);

    // a current monospace face where there is one, as the log's
    QFont mono("monospace");
    mono.setFamilies({ "Cascadia Mono", "Consolas", "monospace" });
#ifdef _WIN32
    mono.setStyleHint(QFont::TypeWriter);
#endif
    this->monoFont = mono;

    // one tab per script run
    this->tabWidget = new ScriptTabWidget(rightPanel);
    this->tabWidget->setDocumentMode(true);
    this->tabWidget->setMovable(true); // drag tabs to reorder them
    this->tabWidget->setIconSize(QSize(14, 14));
    this->tabWidget->tabBar()->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this->tabWidget->tabBar(), &QWidget::customContextMenuRequested,
            this, &ScriptingConsoleDialog::onTabContextMenu);

    // what shows while no script has a tab
    this->emptyHint = new QLabel("Run a script to see its output here.", rightPanel);
    this->emptyHint->setAlignment(Qt::AlignCenter);
    this->emptyHint->setProperty("role", "muted");
    rightLayout->addWidget(this->emptyHint, 1);
    rightLayout->addWidget(this->tabWidget, 1);
    this->tabWidget->hide();

    QHBoxLayout* inputRow = new QHBoxLayout();
    inputRow->setSpacing(8);
    this->promptLabel = new QLabel(">", rightPanel);
    this->promptLabel->setFont(mono);
    this->promptLabel->setProperty("role", "muted");
    this->inputLineEdit = new QLineEdit(rightPanel);
    this->inputLineEdit->setFont(mono);
    this->inputLineEdit->setPlaceholderText("Input...");
    this->sendButton = new QPushButton("Send", rightPanel);
    inputRow->addWidget(this->promptLabel);
    inputRow->addWidget(this->inputLineEdit, 1);
    inputRow->addWidget(this->sendButton);
    rightLayout->addLayout(inputRow);

    this->splitter->addWidget(this->scriptListWidget);
    this->splitter->addWidget(rightPanel);
    this->splitter->setStretchFactor(0, 1);
    this->splitter->setStretchFactor(1, 3);
    root->addWidget(this->splitter, 1);

    // ── Status strip: scripts waiting for input, whichever tab is in front ───
    this->waitingBanner = new QPushButton(this);
    this->waitingBanner->setFlat(true);
    this->waitingBanner->setCursor(Qt::PointingHandCursor);
    this->waitingBanner->setFocusPolicy(Qt::NoFocus);
    this->waitingBanner->hide();
    root->addWidget(this->waitingBanner);
    connect(this->waitingBanner, &QPushButton::clicked, this, [this]() {
        // to the script that has waited longest (ids grow with start time)
        uint64_t first = 0;
        for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd(); ++it)
            if (it->waiting && it->end == Instance::None && (first == 0 || it.key() < first))
                first = it.key();
        const auto it = this->m_instances.constFind(first);
        if (it != this->m_instances.constEnd())
        {
            this->tabWidget->setCurrentWidget(it->edit);
            this->inputLineEdit->setFocus();
        }
    });

    // brief notices ("No script selected", ...), which have no tab to go to
    this->noticeLabel = new QLabel(this);
    this->noticeLabel->setProperty("role", "muted");
    this->noticeLabel->hide();
    root->addWidget(this->noticeLabel);
    this->noticeTimer = new QTimer(this);
    this->noticeTimer->setSingleShot(true);
    connect(this->noticeTimer, &QTimer::timeout, this->noticeLabel, &QLabel::hide);

    // ── Bottom buttons ────────────────────────────────────────────────────────
    QHBoxLayout* btns = new QHBoxLayout();
    btns->setSpacing(8);

    this->runButton     = new QPushButton("Run",     this);
    this->refreshButton = new QPushButton("Reload Scripts", this);
    btns->addWidget(this->runButton);
    btns->addWidget(this->refreshButton);
    btns->addStretch();
    this->stopAllButton = new QPushButton("Stop All",     this);
    this->clearButton   = new QPushButton("Clear Output", this);
    // stopping every script is the drastic one; clearing is quiet
    this->stopAllButton->setProperty("kind", "danger");
    this->clearButton->setProperty("kind", "ghost");
    btns->addWidget(this->stopAllButton);
    btns->addWidget(this->clearButton);

    root->addLayout(btns);
    this->applyTheme();

    // ── Connections ───────────────────────────────────────────────────────────
    connect(this->runButton,     &QPushButton::clicked, this, &ScriptingConsoleDialog::onRunSelected);
    connect(this->refreshButton, &QPushButton::clicked, this, &ScriptingConsoleDialog::onRefresh);
    connect(this->stopAllButton, &QPushButton::clicked, this, &ScriptingConsoleDialog::onStopAll);
    connect(this->clearButton,   &QPushButton::clicked, this, &ScriptingConsoleDialog::onClearOutput);

    this->scriptListWidget->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this->scriptListWidget, &QTreeWidget::customContextMenuRequested,
            this, &ScriptingConsoleDialog::onContextMenu);
    connect(this->scriptListWidget, &QTreeWidget::itemSelectionChanged, this, &ScriptingConsoleDialog::updateButtons);
    // scripts can end on their own, so keep the running marks and buttons current
    QTimer* stateTimer = new QTimer(this);
    connect(stateTimer, &QTimer::timeout, this, [this]() {
        if (this->isVisible())
            this->RefreshRunningList();
    });
    stateTimer->start(500);
    connect(this->scriptListWidget, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item, int) {
        if (item->data(0, AddEntryRole).toBool())
            this->onAddFolder();
    });
    connect(this->scriptListWidget, &QTreeWidget::itemDoubleClicked,
            this, &ScriptingConsoleDialog::onItemDoubleClicked);

    connect(this->sendButton,    &QPushButton::clicked, this, &ScriptingConsoleDialog::onSendInput);
    connect(this->inputLineEdit, &QLineEdit::returnPressed, this, &ScriptingConsoleDialog::onSendInput);

    connect(this->tabWidget, &QTabWidget::currentChanged, this, [this](int) { this->updateInputIndicator(); });

    ScriptManager::GetInstance().SetOutputCallback([this](uint64_t id, const std::string& line) {
        const QString qline = QString::fromStdString(line);
        QMetaObject::invokeMethod(this, [this, id, qline]() {
            this->appendInstanceLine(id, qline);
        }, Qt::QueuedConnection);
    });

    ScriptManager::GetInstance().SetEndCallback([this](uint64_t id, ScriptEnd end) {
        // queued like the output, so it lands after the script's last line
        QMetaObject::invokeMethod(this, [this, id, end]() {
            this->markEnded(id, end == ScriptEnd::Stopped ? Instance::Stopped : Instance::Done);
        }, Qt::QueuedConnection);
    });

    ScriptManager::GetInstance().SetInputStateCallback([this](uint64_t id, bool waiting) {
        // queued: a blocked UI-thread prompt keeps handling events, so this still lands
        QMetaObject::invokeMethod(this, [this, id, waiting]() {
            auto it = this->m_instances.find(id);
            if (it == this->m_instances.end())
                return;
            it->waiting = waiting;
            this->updateInstance(id);
        }, Qt::QueuedConnection);
    });

    ScriptManager::GetInstance().SetInputPromptCallback([this](uint64_t id, const std::string& message) -> std::string {
        const QString qmsg = QString::fromStdString(message);

        std::shared_ptr<PromptSlot> slot;
        {
            std::lock_guard<std::mutex> lock(this->m_slotsMutex);
            std::shared_ptr<PromptSlot>& entry = this->m_slots[id];
            if (!entry)
                entry = std::make_shared<PromptSlot>();
            slot = entry;
        }

        if (QThread::currentThread() == QCoreApplication::instance()->thread()) {
            // UI thread: print the prompt, then spin a nested event loop so the
            // input bar stays responsive and we can capture the next submission.
            // (Nested loops end last-in first-out: answering an older prompt
            // while a newer one waits takes effect once the newer one is answered.)
            QMetaObject::invokeMethod(this, [this, id, qmsg]() {
                this->appendInstanceLine(id, qmsg);
            }, Qt::QueuedConnection);
            QEventLoop loop;
            {
                std::lock_guard<std::mutex> lock(slot->mutex);
                if (slot->cancelled)
                    return std::string(kScriptInputCancelled);
                slot->waiting = true;
                slot->loop = &loop;
                slot->result.clear();
            }
            loop.exec();
            std::unique_lock<std::mutex> lock(slot->mutex);
            const bool unanswered = slot->waiting;
            slot->waiting = false;
            slot->loop = nullptr;
            if (!unanswered)
                return slot->result;
            // the app is quitting, and every later loop would end at once too
            slot->cancelled = true;
            lock.unlock();
            ScriptManager::GetInstance().StopInstance(id);
            return std::string(kScriptInputCancelled);
        } else {
            // Non-UI thread (e.g. emulation thread): print on UI thread async,
            // then block with a condition variable until the input is delivered.
            QMetaObject::invokeMethod(this, [this, id, qmsg]() {
                this->appendInstanceLine(id, qmsg);
            }, Qt::QueuedConnection);
            std::unique_lock<std::mutex> lock(slot->mutex);
            if (slot->cancelled)
                return std::string(kScriptInputCancelled);
            slot->waiting = true;
            slot->loop = nullptr;
            slot->result.clear();
            slot->cv.wait(lock, [&slot] { return !slot->waiting; });
            return slot->result;
        }
    });

    this->updateTabsVisibility();
    this->refreshList();
}

ScriptingConsoleDialog::~ScriptingConsoleDialog(void)
{
    ScriptManager::GetInstance().SetOutputCallback(nullptr);
    ScriptManager::GetInstance().SetInputPromptCallback(nullptr);
    ScriptManager::GetInstance().SetInputStateCallback(nullptr);
    ScriptManager::GetInstance().SetEndCallback(nullptr);
}

// The buttons' icons and the running scripts' marks, in the current theme's
// colors (run again when it changes).
void ScriptingConsoleDialog::applyTheme()
{
    if (this->runButton == nullptr)
    {
        return;
    }
    this->runButton->setIcon(QIcon::fromTheme("play-line"));
    this->refreshButton->setIcon(QIcon::fromTheme("refresh-line"));
    for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd(); ++it)
        this->makeCloseButton(it->edit);
    this->RefreshRunningList();
}

void ScriptingConsoleDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange)
    {
        this->applyTheme();
    }
}

static QString userScriptsPath()
{
    // UTF-16, as string() loses non-ASCII names on Windows
    return QString::fromStdU16String((CoreGetUserDataDirectory() / "Scripts").u16string());
}

static QStringList extraScriptFolders()
{
    return QSettings("RMG-K", "n02").value("scripting/extraFolders").toStringList();
}

static QByteArray fileHash(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return QByteArray();
    return QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha1).toHex();
}

// Keeps the user's Scripts folder in sync with the scripts bundled with the app:
//  - missing scripts are copied in
//  - scripts the user never edited are updated silently
//  - scripts the user edited AND that changed in this version are asked about,
//    once per bundled change: backup + overwrite, overwrite, or keep
static void syncBundledScripts(QWidget* parent, const QString& userDir)
{
    QDir().mkpath(userDir);

    // a folder of its own: a portable install's Scripts folder is the user's,
    // and extracting a newer version must not overwrite their edits
    const QDir source(QString::fromStdU16String((CoreGetSharedDataDirectory() / "DefaultScripts").u16string()));

    QMap<QString, QString> bundled; // file name -> path
    for (const QFileInfo& fi : source.entryInfoList(QStringList() << "*.js", QDir::Files))
        bundled.insert(fi.fileName(), fi.absoluteFilePath());

    // per Scripts folder, so one install's record doesn't skip another's update
    QSettings settings(userDir + "/bundled-scripts.ini", QSettings::IniFormat);
    QStringList conflicts;

    for (auto it = bundled.constBegin(); it != bundled.constEnd(); ++it)
    {
        const QString name = it.key();
        const QString dst = userDir + "/" + name;
        const QString key = "scripting/bundledHashes/" + QString::fromLatin1(QByteArray(name.toUtf8()).toHex());
        const QByteArray newHash = fileHash(it.value());
        const QByteArray oldHash = settings.value(key).toByteArray();

        if (!QFileInfo::exists(dst))
        {
            if (QFile::copy(it.value(), dst))
                settings.setValue(key, newHash);
            continue;
        }
        if (oldHash == newHash)
            continue; // nothing new since last time (or the user chose to keep theirs)

        const QByteArray userHash = fileHash(dst);
        if (userHash == newHash)
        {
            settings.setValue(key, newHash);
        }
        else if (!oldHash.isEmpty() && userHash == oldHash)
        {
            // never edited: safe to update
            if (QFile::remove(dst) && QFile::copy(it.value(), dst))
                settings.setValue(key, newHash);
        }
        else
        {
            conflicts << name;
        }
    }

    if (conflicts.isEmpty())
        return;

    QMessageBox box(QMessageBox::Question, "Scripts updated",
                    "Some bundled scripts have changed in this version, and your copies differ from them.\n\n"
                    "What should happen to them?",
                    QMessageBox::NoButton, parent);
    box.setDetailedText(conflicts.join("\n"));
    QPushButton* backup    = box.addButton("Backup && Overwrite", QMessageBox::AcceptRole);
    QPushButton* overwrite = box.addButton("Overwrite", QMessageBox::DestructiveRole);
    QPushButton* keep      = box.addButton("Keep My Versions", QMessageBox::RejectRole);
    box.setDefaultButton(backup);
    box.setEscapeButton(keep);
    box.exec();

    if (box.clickedButton() == keep)
    {
        // remember the new version so the same update isn't asked about again
        for (const QString& name : conflicts)
            settings.setValue("scripting/bundledHashes/" + QString::fromLatin1(QByteArray(name.toUtf8()).toHex()),
                              fileHash(bundled.value(name)));
        return;
    }

    const QString stamp = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss");
    for (const QString& name : conflicts)
    {
        const QString dst = userDir + "/" + name;
        if (box.clickedButton() == backup)
        {
            // ".bak-..." isn't *.js, so backups don't show up in the list
            if (!QFile::copy(dst, dst + ".bak-" + stamp))
                continue; // never overwrite without the backup we promised
        }
        if (QFile::remove(dst) && QFile::copy(bundled.value(name), dst))
            settings.setValue("scripting/bundledHashes/" + QString::fromLatin1(QByteArray(name.toUtf8()).toHex()),
                              fileHash(dst));
    }
}


static bool isScriptItem(const QTreeWidgetItem* item)
{
    return item->parent() != nullptr;
}

// (Re)reads one folder's scripts into its row.
void ScriptingConsoleDialog::populateFolder(QTreeWidgetItem* folder)
{
    qDeleteAll(folder->takeChildren());

    const QString dirPath = folder->data(0, FolderPathRole).toString();
    const bool isDefault = folder->data(0, FolderIsDefaultRole).toBool();
    const QDir dir(dirPath);
    const QString label = isDefault ? QString("Scripts") : dir.dirName();

    if (!dir.exists())
    {
        folder->setText(0, QString("%1 (missing)").arg(label));
        folder->setForeground(0, this->palette().color(QPalette::Disabled, QPalette::Text));
        return;
    }

    folder->setForeground(0, QBrush());
    const QFileInfoList files = dir.entryInfoList(QStringList() << "*.js", QDir::Files, QDir::Name);
    folder->setText(0, QString("%1 (%2)").arg(label).arg(files.size()));

    for (const QFileInfo& fi : files)
    {
        QTreeWidgetItem* item = new QTreeWidgetItem(folder);
        item->setText(0, fi.fileName());
        item->setData(0, Qt::UserRole, fi.absoluteFilePath());
        item->setToolTip(0, fi.absoluteFilePath());
    }
}

void ScriptingConsoleDialog::refreshList()
{
    const QString userDir = userScriptsPath();
    static bool synced = false; // once per session; the prompt itself is once per update
    if (!synced)
    {
        synced = true;
        syncBundledScripts(this, userDir);
    }

    QStringList dirs;
    dirs << userDir;
    for (const QString& extra : extraScriptFolders())
        if (!dirs.contains(extra))
            dirs << extra;

    // keep each folder's collapsed/expanded state across a refresh
    QHash<QString, bool> expanded;
    for (int i = 0; i < this->scriptListWidget->topLevelItemCount(); ++i)
    {
        const QTreeWidgetItem* f = this->scriptListWidget->topLevelItem(i);
        expanded[f->data(0, FolderPathRole).toString()] = f->isExpanded();
    }

    this->scriptListWidget->clear();

    const QIcon folderIcon = this->style()->standardIcon(QStyle::SP_DirIcon);
    for (const QString& dirPath : dirs)
    {
        const bool isDefault = (dirPath == userDir);

        QTreeWidgetItem* folder = new QTreeWidgetItem(this->scriptListWidget);
        folder->setIcon(0, folderIcon);
        folder->setData(0, FolderPathRole, dirPath);
        folder->setData(0, FolderIsDefaultRole, isDefault);
        folder->setToolTip(0, dirPath);
        this->populateFolder(folder);
        folder->setExpanded(expanded.value(dirPath, true));
    }

    // last row, so it is visible from the list that folders can be added
    QTreeWidgetItem* add = new QTreeWidgetItem(this->scriptListWidget);
    add->setText(0, "Add folder...");
    add->setIcon(0, this->style()->standardIcon(QStyle::SP_FileDialogNewFolder));
    add->setData(0, AddEntryRole, true);
    add->setToolTip(0, "Add another folder of scripts");
    QFont f = add->font(0);
    f.setItalic(true);
    add->setFont(0, f);
}

void ScriptingConsoleDialog::onAddFolder()
{
    // Qt's own dialog: the native GTK one aborts in AppImages (no GSettings schemas bundled)
    const QString dir = QFileDialog::getExistingDirectory(this, "Add scripts folder", userScriptsPath(),
                                                          QFileDialog::ShowDirsOnly | QFileDialog::DontUseNativeDialog);
    if (dir.isEmpty())
        return;
    QSettings settings("RMG-K", "n02");
    QStringList folders = settings.value("scripting/extraFolders").toStringList();
    if (!folders.contains(dir))
        folders << dir;
    settings.setValue("scripting/extraFolders", folders);
    this->refreshList();
}

void ScriptingConsoleDialog::onRemoveFolder()
{
    QSettings settings("RMG-K", "n02");
    QStringList folders = settings.value("scripting/extraFolders").toStringList();
    bool removed = false;
    bool triedDefault = false;

    for (QTreeWidgetItem* item : this->scriptListWidget->selectedItems())
    {
        // a selected script stands for its folder
        QTreeWidgetItem* folder = isScriptItem(item) ? item->parent() : item;
        if (folder->data(0, AddEntryRole).toBool())
            continue;
        if (folder->data(0, FolderIsDefaultRole).toBool())
        {
            triedDefault = true;
            continue;
        }
        if (folders.removeAll(folder->data(0, FolderPathRole).toString()) > 0)
        {
            removed = true;
            // scripts from a removed folder must not keep running unseen
            QStringList paths;
            for (int i = 0; i < folder->childCount(); ++i)
                paths << folder->child(i)->data(0, Qt::UserRole).toString();
            for (const QString& scriptPath : paths)
                this->stopScriptPath(scriptPath);
        }
    }

    if (!removed)
    {
        this->appendOutputLine(triedDefault ? "The default Scripts folder cannot be removed."
                                            : "No folder selected.");
        return;
    }
    settings.setValue("scripting/extraFolders", folders);
    this->refreshList();
}

void ScriptingConsoleDialog::onRefresh()
{
    this->refreshList();
}


// ── Instances, tabs and input ────────────────────────────────────────────────

static QIcon tintedIcon(const char* name, const QColor& color)
{
    return QIcon(LobbyTheme::icon(QString::fromLatin1(name), color, 14, qApp->devicePixelRatio()));
}

// A short message under the lists, for things that belong to no script.
void ScriptingConsoleDialog::appendOutputLine(const QString& line)
{
    this->noticeLabel->setText(line);
    this->noticeLabel->show();
    this->noticeTimer->start(5000);
}

// Shows the tabs, or the hint when there are none; the input box only works on a tab.
void ScriptingConsoleDialog::updateTabsVisibility()
{
    const bool any = this->tabWidget->count() > 0;
    this->tabWidget->setVisible(any);
    this->emptyHint->setVisible(!any);
    this->inputLineEdit->setEnabled(any);
    this->sendButton->setEnabled(any);
    this->clearButton->setEnabled(any);
}

// Output of one instance goes to its tab; anything else (no tab, or one that
// was closed) goes to the console.
void ScriptingConsoleDialog::appendInstanceLine(uint64_t id, const QString& line)
{
    auto it = this->m_instances.find(id);
    if (it == this->m_instances.end())
    {
        // a closed tab's late output is dropped; a script started elsewhere (the
        // command line) gets a tab when it first speaks
        if (id == 0 || this->m_closedIds.contains(id))
            return;
        const QString path = QString::fromStdString(ScriptManager::GetInstance().GetInstanceFilepath(id));
        this->createInstance(id, path, path.isEmpty() ? QString("Script") : QFileInfo(path).fileName(), false);
        it = this->m_instances.find(id);
    }

    it->edit->appendPlainText(line);
}

// Ends an instance's run (once): the state, and a faded last line in its log
// saying how it ended.
void ScriptingConsoleDialog::markEnded(uint64_t id, Instance::End end)
{
    auto it = this->m_instances.find(id);
    if (it == this->m_instances.end() || it->end != Instance::None || end == Instance::None)
        return;
    it->end = end;
    this->deliverInput(id, kScriptInputCancelled); // an ended run asks no more

    const QString what = end == Instance::Stopped ? "Script stopped"
                       : end == Instance::Failed  ? "Script failed"
                                                  : "Script finished";
    // queued, so it comes after the output the script has already sent
    const QString line = QString("%1 (%2)").arg(what, QTime::currentTime().toString("HH:mm:ss"));
    QMetaObject::invokeMethod(this, [this, id, line]() {
        auto it = this->m_instances.find(id);
        if (it == this->m_instances.end())
            return;
        QTextCharFormat muted;
        muted.setForeground(this->palette().color(QPalette::Disabled, QPalette::Text));
        muted.setFontItalic(true);
        QTextCursor cursor(it->edit->document());
        cursor.movePosition(QTextCursor::End);
        if (!it->edit->document()->isEmpty())
            cursor.insertBlock();
        cursor.insertText(line, muted);
        it->edit->verticalScrollBar()->setValue(it->edit->verticalScrollBar()->maximum());
    }, Qt::QueuedConnection);

    this->updateInstance(id);
}

uint64_t ScriptingConsoleDialog::instanceOfTab(const QWidget* widget) const
{
    for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd(); ++it)
        if (it->edit == widget)
            return it.key();
    return 0;
}

QList<uint64_t> ScriptingConsoleDialog::activeInstancesOf(const QString& path) const
{
    QList<uint64_t> ids;
    for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd(); ++it)
        if (it->path == path && it->end == Instance::None)
            ids << it.key();
    return ids;
}

// A tab's icon says what its script is doing: playing, waiting for input
// (a warning "!"), done, stopped, or failed.
void ScriptingConsoleDialog::updateInstance(uint64_t id)
{
    auto it = this->m_instances.find(id);
    if (it == this->m_instances.end())
        return;

    const int index = this->tabWidget->indexOf(it->edit);
    if (index >= 0)
    {
        const auto& tokens = LobbyTheme::tokens();
        QIcon icon;
        QString state;
        switch (it->end)
        {
        case Instance::None:
            if (it->waiting)
            {
                icon = makeWaitingIcon();
                state = "Waiting for input";
            }
            else
            {
                icon = makePlayIcon();
                state = "Running";
            }
            break;
        case Instance::Done:
            icon = tintedIcon("check-line", tokens.ok);
            state = "Finished";
            break;
        case Instance::Stopped:
            icon = tintedIcon("stop-circle-line", this->palette().color(QPalette::Disabled, QPalette::Text));
            state = "Stopped";
            break;
        case Instance::Failed:
            icon = tintedIcon("close-circle-line", tokens.bad);
            state = "Failed";
            break;
        }
        this->tabWidget->setTabIcon(index, icon);
        this->tabWidget->setTabToolTip(index, it->path + "\n" + state);
    }

    this->updateButtons();
    this->updateInputIndicator();
}

// Instances that ended on their own (no callbacks left) are noticed here.
void ScriptingConsoleDialog::RefreshRunningList()
{
    QList<uint64_t> changed;
    for (auto it = this->m_instances.begin(); it != this->m_instances.end(); ++it)
    {
        if (it->end == Instance::None && !it->starting &&
            !ScriptManager::GetInstance().IsInstanceRunning(it.key()))
        {
            changed << it.key();
        }
    }
    for (uint64_t id : changed)
        this->markEnded(id, Instance::Done);

    this->updateButtons();
    this->updateInputIndicator();
}

// The input bar says so when the tab in front has a script blocked on emu.input():
// a warning-coloured frame and prompt, and the placeholder names the script.
void ScriptingConsoleDialog::updateInputIndicator()
{
    if (this->promptLabel == nullptr || this->tabWidget == nullptr)
        return;

    this->updateWaitingBanner();

    const uint64_t current = this->instanceOfTab(this->tabWidget->currentWidget());
    const auto cur = this->m_instances.constFind(current);
    const bool currentWaiting = cur != this->m_instances.constEnd() && cur->waiting && cur->end == Instance::None;

    int waitingElsewhere = 0;
    for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd(); ++it)
        if (it->waiting && it->end == Instance::None && it.key() != current)
            ++waitingElsewhere;

    if (currentWaiting)
    {
        const QColor warn = LobbyTheme::tokens().warn;
        this->promptLabel->setText("\u25B6");
        this->promptLabel->setStyleSheet(QString("color: %1;").arg(warn.name()));
        this->inputLineEdit->setStyleSheet(QString("QLineEdit { border: 2px solid %1; }").arg(warn.name()));
        this->inputLineEdit->setPlaceholderText(
            QString("%1 is waiting for input - type here and press Enter").arg(cur->name));
        return;
    }

    this->promptLabel->setText(">");
    this->promptLabel->setStyleSheet(QString());
    this->inputLineEdit->setStyleSheet(QString());
    this->inputLineEdit->setPlaceholderText(
        waitingElsewhere > 0 ? QString("%1 script(s) waiting for input - see their tabs").arg(waitingElsewhere)
                             : QString("Input..."));
}

QTreeWidgetItem* ScriptingConsoleDialog::findScriptItem(const QString& path) const
{
    for (int i = 0; i < this->scriptListWidget->topLevelItemCount(); ++i)
    {
        QTreeWidgetItem* folder = this->scriptListWidget->topLevelItem(i);
        for (int j = 0; j < folder->childCount(); ++j)
            if (folder->child(j)->data(0, Qt::UserRole).toString() == path)
                return folder->child(j);
    }
    return nullptr;
}

// the selected script rows; selecting a folder row selects all of its scripts
QList<QTreeWidgetItem*> ScriptingConsoleDialog::selectedScripts() const
{
    QList<QTreeWidgetItem*> out;
    for (QTreeWidgetItem* item : this->scriptListWidget->selectedItems())
    {
        if (isScriptItem(item))
        {
            if (!out.contains(item))
                out << item;
            continue;
        }
        for (int i = 0; i < item->childCount(); ++i)
            if (!out.contains(item->child(i)))
                out << item->child(i);
    }
    return out;
}

// A tab for one run of a script.
void ScriptingConsoleDialog::createInstance(uint64_t id, const QString& path, const QString& name, bool starting)
{
    Instance inst;
    inst.path     = path;
    inst.name     = name;
    inst.starting = starting;
    inst.edit     = new QPlainTextEdit(this->tabWidget);
    inst.edit->setReadOnly(true);
    inst.edit->setFont(this->monoFont);
    this->m_instances.insert(id, inst);

    const int run = ++this->m_runCounts[path];
    const int tabIndex = this->tabWidget->addTab(inst.edit, run > 1 ? QString("%1 #%2").arg(name).arg(run) : name);
    this->tabWidget->setCurrentIndex(tabIndex);
    this->tabWidget->setTabToolTip(tabIndex, path);
    this->makeCloseButton(inst.edit);
    this->updateTabsVisibility();
    this->updateInstance(id);
}

// Starts a script in a new tab. Its top level can block (emu.input()) in a nested
// event loop, so everything afterwards looks the instance up again: its tab may
// have been closed, or the list reloaded, meanwhile.
void ScriptingConsoleDialog::startScript(const QString& path, const QString& name)
{
    const uint64_t id = ScriptManager::GetInstance().NewInstanceId();

    this->createInstance(id, path, name, true);

    const bool ok = ScriptManager::GetInstance().LoadScript(path.toStdString(), id);

    auto it = this->m_instances.find(id);
    if (it == this->m_instances.end() || it->end != Instance::None)
    {
        // stopped or closed while its top level ran: don't leave it running
        ScriptManager::GetInstance().StopInstance(id);
        if (it != this->m_instances.end())
        {
            it->starting = false;
            this->updateInstance(id);
        }
        return;
    }

    // queued, so these lines come after the script's own output
    QMetaObject::invokeMethod(this, [this, id, name, ok]() {
        auto it = this->m_instances.find(id);
        if (it == this->m_instances.end())
            return;
        it->starting = false;
        if (it->end == Instance::None)
        {
            if (!ok)
                this->markEnded(id, Instance::Failed);
            else if (ScriptManager::GetInstance().IsInstanceRunning(id))
                it->edit->appendPlainText(QString("[started] %1").arg(name));
            else
                this->markEnded(id, Instance::Done); // ran to completion
        }
        this->updateInstance(id);
    }, Qt::QueuedConnection);
}

void ScriptingConsoleDialog::stopInstance(uint64_t id)
{
    auto it = this->m_instances.find(id);
    if (it == this->m_instances.end() || it->end != Instance::None)
        return;

    const bool registered = ScriptManager::GetInstance().IsInstanceRunning(id);
    if (!it->waiting && !registered)
        return; // busy in its top level: nothing to interrupt

    if (it->waiting) // make the blocked emu.input() throw so the script ends
        this->deliverInput(id, kScriptInputCancelled);
    ScriptManager::GetInstance().StopInstance(id); // registered, or in its top level
    this->markEnded(id, Instance::Stopped);
}

void ScriptingConsoleDialog::stopScriptPath(const QString& path)
{
    for (uint64_t id : this->activeInstancesOf(path))
        this->stopInstance(id);
    // instances without a tab (started from the command line)
    ScriptManager::GetInstance().StopScript(path.toStdString());
}

void ScriptingConsoleDialog::onTabCloseRequested(int index)
{
    QWidget* widget = this->tabWidget->widget(index);
    const uint64_t id = this->instanceOfTab(widget);
    if (id == 0)
        return;

    this->stopInstance(id);
    const QString path = this->m_instances.value(id).path;
    this->m_instances.remove(id);
    this->m_closedIds.insert(id);
    this->tabWidget->removeTab(index);
    widget->deleteLater();
    this->updateTabsVisibility();

    this->updateButtons();
    this->updateInputIndicator();
}

// Run needs a selected script; Stop All only makes sense while something runs.
void ScriptingConsoleDialog::updateButtons()
{
    if (this->runButton == nullptr || this->stopAllButton == nullptr)
        return;

    this->runButton->setEnabled(!this->selectedScripts().isEmpty());

    bool anyActive = !ScriptManager::GetInstance().GetRunningScripts().empty();
    for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd() && !anyActive; ++it)
        anyActive = it->end == Instance::None;
    this->stopAllButton->setEnabled(anyActive);
}

// Runs every selected script; one that is already running gets another instance.
void ScriptingConsoleDialog::onRunSelected()
{
    const QList<QTreeWidgetItem*> items = this->selectedScripts();
    if (items.isEmpty())
    {
        this->appendOutputLine("No script selected.");
        return;
    }
    // copied first: running a script can spin an event loop, and a reload in
    // it would free the items
    QList<QPair<QString, QString>> scripts;
    for (const QTreeWidgetItem* item : items)
        scripts << qMakePair(item->data(0, Qt::UserRole).toString(), item->text(0));

    for (const auto& [path, name] : scripts)
        this->startScript(path, name);
    this->updateButtons();
}

void ScriptingConsoleDialog::onStopAll()
{
    const QList<uint64_t> ids = this->m_instances.keys();
    for (uint64_t id : ids)
        this->stopInstance(id);
    ScriptManager::GetInstance().StopAll();
    this->appendOutputLine("[stopped all scripts]");
    this->RefreshRunningList();
}

void ScriptingConsoleDialog::StopScriptsForExit()
{
    QList<uint64_t> ids;
    {
        std::lock_guard<std::mutex> lock(this->m_slotsMutex);
        for (const auto& [id, slot] : this->m_slots)
            ids << id;
    }
    ids << this->m_instances.keys();
    for (uint64_t id : ids)
        this->deliverInput(id, kScriptInputCancelled);
    ScriptManager::GetInstance().StopAll();
}

void ScriptingConsoleDialog::onClearOutput()
{
    if (QPlainTextEdit* edit = qobject_cast<QPlainTextEdit*>(this->tabWidget->currentWidget()))
        edit->clear();
}

// Hands a line to the instance blocked on emu.input(); false if it isn't.
bool ScriptingConsoleDialog::deliverInput(uint64_t id, const std::string& text)
{
    std::shared_ptr<PromptSlot> slot;
    {
        std::lock_guard<std::mutex> lock(this->m_slotsMutex);
        auto it = this->m_slots.find(id);
        if (it != this->m_slots.end())
            slot = it->second;
        else if (text == kScriptInputCancelled) // may be about to prompt
            slot = this->m_slots[id] = std::make_shared<PromptSlot>();
        else
            return false;
    }

    std::lock_guard<std::mutex> lock(slot->mutex);
    if (text == kScriptInputCancelled)
        slot->cancelled = true;
    if (!slot->waiting)
        return false;
    slot->result  = text;
    slot->waiting = false;
    if (slot->loop != nullptr)
        slot->loop->quit(); // UI thread nested event loop path
    else
        slot->cv.notify_one(); // non-UI thread condition variable path
    return true;
}

// Input goes to the script of the tab in front: its pending emu.input() if it has
// one, else its on_input handlers.
void ScriptingConsoleDialog::onSendInput()
{
    const QString text = this->inputLineEdit->text().trimmed();
    if (text.isEmpty())
        return;

    QPlainTextEdit* edit = qobject_cast<QPlainTextEdit*>(this->tabWidget->currentWidget());
    const uint64_t id = this->instanceOfTab(edit);
    if (id == 0)
        return; // no tab, nobody to send to
    this->inputLineEdit->clear();
    edit->appendPlainText("> " + text);

    if (this->deliverInput(id, text.toStdString()))
        return;

    const auto it = this->m_instances.constFind(id);
    if (it != this->m_instances.constEnd() && it->end == Instance::None)
    {
        if (!ScriptManager::GetInstance().SubmitInputTo(id, text.toStdString()))
            edit->appendPlainText("[script is busy - input ignored]");
    }
    else
        edit->appendPlainText("[script has ended - input ignored]");
}

void ScriptingConsoleDialog::onItemDoubleClicked(QTreeWidgetItem* item, int)
{
    if (!isScriptItem(item))
    {
        item->setExpanded(!item->isExpanded());
        return;
    }
    this->startScript(item->data(0, Qt::UserRole).toString(), item->text(0));
    this->updateButtons();
}

void ScriptingConsoleDialog::onContextMenu(const QPoint& pos)
{
    QTreeWidgetItem* item = this->scriptListWidget->itemAt(pos);
    QMenu menu(this);

    if (item != nullptr && item->data(0, AddEntryRole).toBool())
        item = nullptr; // the "Add folder..." row gets the plain menu

    if (item != nullptr)
    {
        QTreeWidgetItem* folder = isScriptItem(item) ? item->parent() : item;
        const QString path = folder->data(0, FolderPathRole).toString();
        const bool isDefault = folder->data(0, FolderIsDefaultRole).toBool();

        if (isScriptItem(item))
        {
            // act on what was right-clicked, not on a stale selection
            if (!item->isSelected())
            {
                this->scriptListWidget->clearSelection();
                item->setSelected(true);
            }
            menu.addAction("Run", this, &ScriptingConsoleDialog::onRunSelected);
            menu.addSeparator();
        }
        menu.addAction("Reload Folder", this, [this, folder]() {
            this->populateFolder(folder);
            this->updateButtons();
        });
        menu.addAction("Open Folder", this, [path]() {
            QDir().mkpath(path);
            QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        });
        QAction* remove = menu.addAction("Remove Folder", this, &ScriptingConsoleDialog::onRemoveFolder);
        if (isDefault)
        {
            remove->setEnabled(false);
            remove->setToolTip("The default Scripts folder cannot be removed");
        }
        else if (!item->isSelected())
        {
            this->scriptListWidget->clearSelection();
            item->setSelected(true);
        }
        menu.addSeparator();
    }
    menu.addAction("Add Folder...", this, &ScriptingConsoleDialog::onAddFolder);
    menu.addAction("Reload All Scripts", this, &ScriptingConsoleDialog::onRefresh);
    menu.exec(this->scriptListWidget->viewport()->mapToGlobal(pos));
}

// A plain X in the tab, instead of the style's close button.
void ScriptingConsoleDialog::makeCloseButton(QWidget* page)
{
    const int index = this->tabWidget->indexOf(page);
    if (index < 0)
        return;

    QToolButton* button = new QToolButton(this->tabWidget->tabBar());
    button->setAutoRaise(true);
    button->setFocusPolicy(Qt::NoFocus);
    button->setCursor(Qt::ArrowCursor);
    button->setToolTip("Close");
    button->setIconSize(QSize(10, 10));
    // the style puts a tab's button flush against its right edge, past the tab's
    // padding; a transparent right border pulls the X back inside (and, with the
    // background clipped to the padding box, keeps the hover fill off that gap)
    button->setFixedSize(28, 16);
    // the theme boxes every tool button in a tab bar (padding, border); this one is a bare X
    button->setStyleSheet("QToolButton { background: transparent; border: none; border-right: 12px solid transparent;"
                          " background-clip: padding; padding: 0; border-radius: 3px; }"
                          "QToolButton:hover { background: rgba(128, 128, 128, 70); }");
    button->setIcon(QIcon(LobbyTheme::icon(QStringLiteral("close-line"), this->palette().color(QPalette::ButtonText),
                                           10, qApp->devicePixelRatio())));
    // looked up by page when clicked: the tab's index moves as others close
    connect(button, &QToolButton::clicked, this, [this, page]() {
        this->onTabCloseRequested(this->tabWidget->indexOf(page));
    });
    this->tabWidget->tabBar()->setTabButton(index, QTabBar::RightSide, button);
}

// Closes every script tab that satisfies the test; running ones are stopped first.
void ScriptingConsoleDialog::closeTabsWhere(const std::function<bool(const Instance&)>& test)
{
    QList<QWidget*> pages;
    for (int i = 0; i < this->tabWidget->count(); ++i)
    {
        const uint64_t id = this->instanceOfTab(this->tabWidget->widget(i));
        const auto it = this->m_instances.constFind(id);
        if (it != this->m_instances.constEnd() && test(*it))
            pages << this->tabWidget->widget(i);
    }
    for (QWidget* page : pages)
        this->onTabCloseRequested(this->tabWidget->indexOf(page));
}

void ScriptingConsoleDialog::onTabContextMenu(const QPoint& pos)
{
    const int index = this->tabWidget->tabBar()->tabAt(pos);
    const uint64_t id = index >= 0 ? this->instanceOfTab(this->tabWidget->widget(index)) : 0;
    const auto it = this->m_instances.constFind(id);
    QMenu menu(this);

    if (it != this->m_instances.constEnd())
    {
        QWidget* page = this->tabWidget->widget(index);
        if (it->end == Instance::None)
            menu.addAction("Stop", this, [this, id]() { this->stopInstance(id); });
        menu.addAction("Close", this, [this, page]() {
            this->onTabCloseRequested(this->tabWidget->indexOf(page));
        });
        menu.addSeparator();
    }

    QAction* finished = menu.addAction("Close All Finished Scripts", this, [this]() {
        this->closeTabsWhere([](const Instance& inst) { return inst.end != Instance::None; });
    });
    bool anyFinished = false;
    for (auto i = this->m_instances.constBegin(); i != this->m_instances.constEnd(); ++i)
        anyFinished |= i->end != Instance::None;
    finished->setEnabled(anyFinished);

    QAction* all = menu.addAction("Close All Scripts (stops running ones)", this, [this]() {
        this->closeTabsWhere([](const Instance&) { return true; });
    });
    all->setEnabled(!this->m_instances.isEmpty());

    menu.exec(this->tabWidget->tabBar()->mapToGlobal(pos));
}

// The strip across the window: shown while any script waits for input, whichever
// tab is in front; a click goes to the script.
void ScriptingConsoleDialog::updateWaitingBanner()
{
    QStringList names;
    for (auto it = this->m_instances.constBegin(); it != this->m_instances.constEnd(); ++it)
        if (it->waiting && it->end == Instance::None)
            names << it->name;

    if (names.isEmpty())
    {
        this->waitingBanner->hide();
        return;
    }

    const QColor warn = LobbyTheme::tokens().warn;
    const QColor tint = LobbyTheme::tokens().warnTint;
    this->waitingBanner->setStyleSheet(
        QString("QPushButton { background-color: %1; color: %2; border: 1px solid %3; border-radius: 6px;"
                " padding: 6px 10px; text-align: left; }")
            .arg(tint.name(QColor::HexArgb), this->palette().color(QPalette::WindowText).name(), warn.name()));
    this->waitingBanner->setIcon(makeWaitingIcon());
    this->waitingBanner->setText(names.size() == 1
        ? QString("%1 is waiting for input - click to answer").arg(names.first())
        : QString("%1 scripts are waiting for input (%2) - click to answer the first")
              .arg(names.size()).arg(names.join(", ")));
    this->waitingBanner->show();
}
