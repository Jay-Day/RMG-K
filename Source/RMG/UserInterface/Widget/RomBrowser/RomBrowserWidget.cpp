/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "RomBrowserWidget.hpp"
#include "RomLibrary.hpp"

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

#include <QDesktopServices>
#include <QFileDialog>
#include <QGridLayout>
#include <QBoxLayout>
#include <QScrollBar>
#include <QPixmap>
#include <QLabel>
#include <algorithm>
#include <vector>
#include <QList>
#include <QDir>

#include <RMG-Core/Directories.hpp>
#include <RMG-Core/SaveState.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Plugins.hpp>

using namespace UserInterface::Widget;

//
// Internal Struct
//

struct RomBrowserModelData
{
    QString         file;
    CoreRomType     type;
    CoreRomHeader   header;
    CoreRomSettings settings;
    QString         coverFile;

    RomBrowserModelData() {}

    RomBrowserModelData(QString file, CoreRomType type, CoreRomHeader header, CoreRomSettings settings)
    {
        this->file     = file;
        this->type     = type;
        this->header   = header;
        this->settings = settings;
    }
};

Q_DECLARE_METATYPE(RomBrowserModelData);

//
// Exported Functions
// 

RomBrowserWidget::RomBrowserWidget(QWidget *parent) : QWidget(parent)
{
    // configure signal types
    qRegisterMetaType<CoreRomType>("CoreRomType");

    // before any column is sized or moved, which saves the settings
    this->migrateColumnSettings();
    this->applyColumnDefaults();

    // configure stacked widget
    this->stackedWidget = new QStackedWidget(this);

    // configure layout (the search field is the main window's, in its header)
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(this->stackedWidget);
    layout->setContentsMargins(0, 0, 0, 0);
    this->setLayout(layout);

    // configure rom searcher thread
    this->romSearcherThread = new Thread::RomSearcherThread(this);
    connect(this->romSearcherThread, &Thread::RomSearcherThread::RomsFound, this, &RomBrowserWidget::on_RomBrowserThread_RomsFound);
    connect(this->romSearcherThread, &Thread::RomSearcherThread::Finished, this, &RomBrowserWidget::on_RomBrowserThread_Finished);

    // configure empty widget
    this->emptyWidget = new Widget::RomBrowserEmptyWidget(this);
    this->stackedWidget->addWidget(this->emptyWidget);
    connect(this->emptyWidget, &RomBrowserEmptyWidget::SelectRomDirectory, this, &RomBrowserWidget::on_Action_ChangeRomDirectory);
    connect(this->emptyWidget, &RomBrowserEmptyWidget::Refresh, this, &RomBrowserWidget::on_Action_RefreshRomList);
    connect(this->emptyWidget, &RomBrowserEmptyWidget::FileDropped, this, &RomBrowserWidget::FileDropped);

    // configure loading widget
    this->loadingWidget = new Widget::RomBrowserLoadingWidget(this);
    connect(this->stackedWidget, &QStackedWidget::currentChanged, this->loadingWidget, &RomBrowserLoadingWidget::on_RomBrowserWidget_currentChanged);
    connect(this->loadingWidget, &RomBrowserLoadingWidget::FileDropped, this, &RomBrowserWidget::FileDropped);
    this->loadingWidget->SetWidgetIndex(this->stackedWidget->addWidget(this->loadingWidget));

    // configure list view widget
    this->listViewWidget = new Widget::RomBrowserListViewWidget(this);
    this->listViewWidget->setObjectName("RomBrowserList");
    // its header draws the star column's star itself (see RomListHeader)
    this->listViewWidget->setHorizontalHeader(new RomListHeader(this->listViewWidget));
    this->listViewModel  = new QStandardItemModel(this);
    this->listViewProxyModel = new RomBrowserSortProxy(false, this);
    this->listViewProxyModel->setSourceModel(this->listViewModel);
    this->listViewWidget->setModel(this->listViewProxyModel);
    this->listViewWidget->setFrameStyle(QFrame::NoFrame);
    this->listViewWidget->setItemDelegate(new RomListDelegate(this));
    this->listViewWidget->setMouseTracking(true);
    this->listViewWidget->setWordWrap(false);
    this->listViewWidget->setShowGrid(false);
    this->listViewWidget->setSortingEnabled(true);
    this->listViewWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    this->listViewWidget->setSelectionBehavior(QTableView::SelectRows);
    this->listViewWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    this->listViewWidget->setVerticalScrollMode(QAbstractItemView::ScrollMode::ScrollPerPixel);
    // Per column, the bar jumps a whole column at a time.
    this->listViewWidget->setHorizontalScrollMode(QAbstractItemView::ScrollMode::ScrollPerPixel);
    this->listViewWidget->verticalHeader()->hide();
    this->listViewWidget->verticalHeader()->setSectionResizeMode(QHeaderView::Fixed);
    this->listViewWidget->verticalHeader()->setMinimumSectionSize(RomListDelegate::MinimumRowHeight);
    this->listViewWidget->verticalHeader()->setDefaultSectionSize(
        std::clamp(CoreSettingsGetIntValue(SettingsID::RomBrowser_ListRowHeight), RomListDelegate::MinimumRowHeight,
                   RomListDelegate::MaximumRowHeight));
    this->listViewWidget->horizontalHeader()->setSectionsMovable(true);
    // the favorite star stays the first column: Qt keeps the first section
    // in place, and nothing can be dropped in front of it
    this->listViewWidget->horizontalHeader()->setFirstSectionMovable(false);
    this->listViewWidget->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    this->listViewWidget->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    this->listViewWidget->horizontalHeader()->setSortIndicatorShown(true);
    this->listViewWidget->horizontalHeader()->setHighlightSections(false);
    // narrow columns stay as narrow as before; the star column is fixed at
    // its own width (fixStarColumnWidth)
    this->listViewWidget->horizontalHeader()->setMinimumSectionSize(RomListDelegate::MinimumColumnWidth);
    this->listViewWidget->horizontalHeader()->setFixedHeight(30);
    this->listViewWidget->horizontalHeader()->setFont(UserInterface::Dialog::LobbyTheme::pixelFont(11, 1.0));
    this->listViewWidget->horizontalHeader()->setContextMenuPolicy(Qt::ContextMenuPolicy::CustomContextMenu);
    this->stackedWidget->addWidget(this->listViewWidget);
    connect(this->listViewWidget, &QTableView::doubleClicked, this, &RomBrowserWidget::on_DoubleClicked);
    connect(this->listViewWidget, &QTableView::clicked, this, &RomBrowserWidget::on_listViewWidget_clicked);
    connect(this->listViewWidget->horizontalHeader(), &QHeaderView::sortIndicatorChanged, this, &RomBrowserWidget::on_listViewWidget_sortIndicatorChanged);
    connect(this->listViewWidget->horizontalHeader(), &QHeaderView::sectionResized, this, &RomBrowserWidget::on_listViewWidget_sectionResized);
    connect(this->listViewWidget->horizontalHeader(), &QHeaderView::sectionMoved, this, &RomBrowserWidget::on_listViewWidget_sectionMoved);
    connect(this->listViewWidget->horizontalHeader(), &QHeaderView::customContextMenuRequested, this, &RomBrowserWidget::on_listViewWidget_headerContextMenuRequested);
    connect(this->listViewWidget, &Widget::RomBrowserListViewWidget::ZoomIn, this, &RomBrowserWidget::on_ZoomIn);
    connect(this->listViewWidget, &Widget::RomBrowserListViewWidget::ZoomOut, this, &RomBrowserWidget::on_ZoomOut);
    connect(this->listViewWidget, &Widget::RomBrowserListViewWidget::FileDropped, this, &RomBrowserWidget::FileDropped);

    // set up list view's columns (see RomBrowserColumn)
    QStringList labels;
    labels << tr("Favorite");
    labels << tr("Name");
    labels << tr("Internal Name");
    labels << tr("MD5");
    labels << tr("Format");
    labels << tr("File Name");
    labels << tr("File Ext.");
    labels << tr("File Size");
    labels << tr("I.D.");
    labels << tr("Region");
    labels << tr("Last Played");
    this->listViewModel->setColumnCount(labels.size());
    this->listViewModel->setHorizontalHeaderLabels(labels);

    // set full names of list view's columns
    this->columnNames << labels.at(RomBrowserColumn::Favorite);
    this->columnNames << labels.at(RomBrowserColumn::Name);
    this->columnNames << labels.at(RomBrowserColumn::InternalName);
    this->columnNames << labels.at(RomBrowserColumn::MD5);
    this->columnNames << tr("Game Format");
    this->columnNames << labels.at(RomBrowserColumn::FileName);
    this->columnNames << tr("File Extension");
    this->columnNames << labels.at(RomBrowserColumn::FileSize);
    this->columnNames << tr("Game I.D.");
    this->columnNames << tr("Game Region");
    this->columnNames << labels.at(RomBrowserColumn::LastPlayed);

    this->listViewWidget->horizontalHeader()->setSectionResizeMode(RomBrowserColumn::Favorite, QHeaderView::Fixed);
    this->fixStarColumnWidth();

    // configure grid view widget
    this->gridViewWidget = new Widget::RomBrowserGridViewWidget(this);
    this->gridViewWidget->setObjectName("RomBrowserGrid");
    this->gridViewModel  = new QStandardItemModel(this);
    this->gridViewProxyModel = new RomBrowserSortProxy(true, this);
    this->gridViewProxyModel->setSourceModel(this->gridViewModel);
    this->gridViewWidget->setModel(this->gridViewProxyModel);
    this->gridViewWidget->setItemDelegate(new RomGridDelegate(this));
    this->gridViewWidget->setMouseTracking(true);
    this->gridViewWidget->setFlow(QListView::Flow::LeftToRight);
    this->gridViewWidget->setResizeMode(QListView::Adjust);
    this->gridViewWidget->setUniformItemSizes(CoreSettingsGetBoolValue(SettingsID::RomBrowser_GridViewUniformItemSizes));
    this->gridViewWidget->setSelectionMode(QAbstractItemView::ExtendedSelection);
    this->gridViewWidget->setViewMode(QListView::ViewMode::IconMode);
    this->gridViewWidget->setTextElideMode(Qt::TextElideMode::ElideNone);
    this->gridViewWidget->setEditTriggers(QAbstractItemView::NoEditTriggers);
    this->gridViewWidget->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    this->gridViewWidget->verticalScrollBar()->setSingleStep(15);
    this->gridViewWidget->setWordWrap(true);
    this->gridViewWidget->setFrameStyle(QFrame::NoFrame);
    int iconWidth = CoreSettingsGetIntValue(SettingsID::RomBrowser_GridViewIconWidth);
    int iconHeight = CoreSettingsGetIntValue(SettingsID::RomBrowser_GridViewIconHeight);
    this->gridViewWidget->setIconSize(QSize(iconWidth, iconHeight));
    this->stackedWidget->addWidget(this->gridViewWidget);
    connect(this->gridViewWidget, &QListView::doubleClicked, this, &RomBrowserWidget::on_DoubleClicked);
    connect(this->gridViewWidget, &QListView::iconSizeChanged, this, &RomBrowserWidget::on_gridViewWidget_iconSizeChanged);
    connect(this->gridViewWidget, &Widget::RomBrowserGridViewWidget::ZoomIn, this, &RomBrowserWidget::on_ZoomIn);
    connect(this->gridViewWidget, &Widget::RomBrowserGridViewWidget::ZoomOut, this, &RomBrowserWidget::on_ZoomOut);
    connect(this->gridViewWidget, &Widget::RomBrowserGridViewWidget::FileDropped, this, &RomBrowserWidget::FileDropped);

    // configure drag & drop
    this->setAcceptDrops(true);

    // configure context menu policy
    this->setContextMenuPolicy(Qt::ContextMenuPolicy::CustomContextMenu);
    connect(this, &QStackedWidget::customContextMenuRequested, this, &RomBrowserWidget::customContextMenuRequested);

    // define context menu and its contents
    this->contextMenu = new QMenu(this);
    this->action_PlayGame = new QAction(this);
    this->action_PlayGameWith = new QAction(this);
    this->menu_PlayGameWithDisk = new QMenu(this->contextMenu);
    this->menu_PlayGameWithSlot = new QMenu(this->contextMenu);
    this->action_RefreshRomList = new QAction(this);
    this->action_OpenRomDirectory = new QAction(this);
    this->action_ChangeRomDirectory = new QAction(this);
    this->action_RomInformation = new QAction(this);
    this->action_EditGameSettings = new QAction(this);
    this->action_EditGameInputSettings = new QAction(this);
    this->action_EditCheats = new QAction(this);
    this->action_ResetColumnSizes = new QAction(this);
    this->action_SetCoverImage = new QAction(this);
    this->action_RemoveCoverImage = new QAction(this);
    this->action_ToggleFavorite = new QAction(this);

    // define columns menu and its contents
    this->menu_Columns = new QMenu(this->contextMenu);
    this->action_ColumnsMenuEntry = new QAction(this);

    // define the sort menu, shown here and in the View menu (favorites are
    // always first, see RomBrowserSortProxy)
    this->menu_SortBy = new QMenu(tr("Sort By"), this);
    this->action_SortByName = this->menu_SortBy->addAction(tr("Name"));
    this->action_SortByLastPlayed = this->menu_SortBy->addAction(tr("Last Played"));
    this->sortActionGroup = new QActionGroup(this);
    this->sortActionGroup->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
    for (QAction* action : { this->action_SortByName, this->action_SortByLastPlayed })
    {
        action->setCheckable(true);
        this->sortActionGroup->addAction(action);
    }
    connect(this->action_SortByName, &QAction::triggered, this, [this]()
    {
        this->sortListBy(RomBrowserColumn::Name, Qt::AscendingOrder);
    });
    connect(this->action_SortByLastPlayed, &QAction::triggered, this, [this]()
    {
        this->sortListBy(RomBrowserColumn::LastPlayed, Qt::DescendingOrder);
    });

    // configure context menu contents
    this->action_PlayGame->setText(tr("Play Game"));
    this->action_PlayGame->setIcon(QIcon::fromTheme("gamepad-line"));
    this->action_PlayGameWith->setText(tr("Play Game with Disk"));
    this->action_PlayGameWith->setIcon(QIcon::fromTheme("hard-drive-line"));
    this->menu_PlayGameWithDisk->menuAction()->setText(tr("Play Game with Disk"));
    this->menu_PlayGameWithDisk->menuAction()->setIcon(QIcon::fromTheme("hard-drive-line"));
    this->menu_PlayGameWithSlot->menuAction()->setText(tr("Play Game with State"));
    this->menu_PlayGameWithSlot->menuAction()->setIcon(QIcon::fromTheme("save-3-line"));
    this->action_RefreshRomList->setText(tr("Refresh ROM List"));
    this->action_RefreshRomList->setIcon(QIcon::fromTheme("refresh-line"));
    this->action_OpenRomDirectory->setText(tr("Open ROM Directory"));
    this->action_OpenRomDirectory->setIcon(QIcon::fromTheme("folder-open-line"));
    this->action_ChangeRomDirectory->setText(tr("Change ROM Directory..."));
    this->action_ChangeRomDirectory->setIcon(QIcon::fromTheme("pencil-line"));
    this->action_RomInformation->setText(tr("ROM Information"));
    this->action_RomInformation->setIcon(QIcon::fromTheme("information-line"));
    this->action_EditGameSettings->setText(tr("Edit Game Settings"));
    this->action_EditGameSettings->setIcon(QIcon::fromTheme("settings-3-line"));
    this->action_EditGameInputSettings->setText(tr("Edit Game Input Settings"));
    this->action_EditGameInputSettings->setIcon(QIcon::fromTheme("gamepad-line"));
    this->action_EditCheats->setText(tr("Edit Cheats"));
    this->action_EditCheats->setIcon(QIcon::fromTheme("code-box-line"));
    this->action_ResetColumnSizes->setText(tr("Reset Column Sizes"));
    this->action_ResetColumnSizes->setIcon(QIcon::fromTheme("restart-line"));
    this->menu_Columns->menuAction()->setText(tr("Show/Hide Columns"));
    this->menu_Columns->menuAction()->setIcon(QIcon::fromTheme("eye-line"));
    this->action_SetCoverImage->setText(tr("Set Cover Image..."));
    this->action_SetCoverImage->setIcon(QIcon::fromTheme("file-line"));
    this->action_RemoveCoverImage->setText(tr("Remove Cover Image"));
    this->action_RemoveCoverImage->setIcon(QIcon::fromTheme("delete-bin-line"));
    this->action_ToggleFavorite->setText(tr("Add to Favorites"));
    this->action_ToggleFavorite->setIcon(QIcon::fromTheme("star"));
    connect(this->action_PlayGame, &QAction::triggered, this, &RomBrowserWidget::on_Action_PlayGame);
    connect(this->action_PlayGameWith, &QAction::triggered, this, &RomBrowserWidget::on_Action_PlayGameWith);
    connect(this->menu_PlayGameWithDisk, &QMenu::triggered, this, &RomBrowserWidget::on_Menu_PlayGameWithDisk);
    connect(this->action_RefreshRomList, &QAction::triggered, this, &RomBrowserWidget::on_Action_RefreshRomList);
    connect(this->action_OpenRomDirectory, &QAction::triggered, this, &RomBrowserWidget::on_Action_OpenRomDirectory);
    connect(this->action_ChangeRomDirectory, &QAction::triggered, this, &RomBrowserWidget::on_Action_ChangeRomDirectory);
    connect(this->action_RomInformation, &QAction::triggered, this, &RomBrowserWidget::on_Action_RomInformation);
    connect(this->action_EditGameSettings, &QAction::triggered, this, &RomBrowserWidget::on_Action_EditGameSettings);
    connect(this->action_EditGameInputSettings, &QAction::triggered, this, &RomBrowserWidget::on_Action_EditGameInputSettings);
    connect(this->action_EditCheats, &QAction::triggered, this, &RomBrowserWidget::on_Action_EditCheats);
    connect(this->action_ResetColumnSizes, &QAction::triggered, this, &RomBrowserWidget::on_Action_ResetColumnSizes);
    connect(this->action_SetCoverImage, &QAction::triggered, this, &RomBrowserWidget::on_Action_SetCoverImage);
    connect(this->action_RemoveCoverImage, &QAction::triggered, this, &RomBrowserWidget::on_Action_RemoveCoverImage);
    connect(this->action_ToggleFavorite, &QAction::triggered, this, &RomBrowserWidget::on_Action_ToggleFavorite);
    connect(RomLibrary::Instance(), &RomLibrary::Changed, this, &RomBrowserWidget::on_RomLibrary_Changed);

    // configure context menu
    this->contextMenu->addAction(this->action_PlayGame);
    this->contextMenu->addAction(this->action_PlayGameWith);
    this->contextMenu->addMenu(this->menu_PlayGameWithDisk);
    this->contextMenu->addMenu(this->menu_PlayGameWithSlot);
    this->contextMenu->addSeparator();
    this->contextMenu->addAction(this->action_ToggleFavorite);
    this->contextMenu->addSeparator();
    this->contextMenu->addAction(this->action_RefreshRomList);
    this->contextMenu->addSeparator();
    this->contextMenu->addAction(this->action_OpenRomDirectory);
    this->contextMenu->addAction(this->action_ChangeRomDirectory);
    this->contextMenu->addSeparator();
    this->contextMenu->addAction(this->action_RomInformation);
    this->contextMenu->addSeparator();
    this->contextMenu->addAction(this->action_EditGameSettings);
    this->contextMenu->addAction(this->action_EditGameInputSettings);
    this->contextMenu->addAction(this->action_EditCheats);
    this->contextMenu->addSeparator();
    this->contextMenu->addMenu(this->menu_SortBy);
    this->contextMenu->addAction(this->action_ResetColumnSizes);
    this->contextMenu->addMenu(this->menu_Columns);

    // the list's row height: here, in the header's menu, and Ctrl+scroll
    this->menu_RowHeight = new QMenu(tr("Row Height"), this);
    QActionGroup* rowHeightGroup = new QActionGroup(this);
    rowHeightGroup->setExclusionPolicy(QActionGroup::ExclusionPolicy::ExclusiveOptional);
    const std::pair<QAction**, std::pair<QString, int>> rowHeights[] = {
        { &this->action_RowHeightCompact, { tr("Compact"), RomListDelegate::CompactRowHeight } },
        { &this->action_RowHeightDefault, { tr("Default"), RomListDelegate::RowHeight } },
        { &this->action_RowHeightRoomy, { tr("Roomy"), RomListDelegate::RoomyRowHeight } },
    };
    for (const auto& [action, choice] : rowHeights)
    {
        const int height = choice.second;
        *action = this->menu_RowHeight->addAction(choice.first);
        (*action)->setCheckable(true);
        (*action)->setData(height);
        rowHeightGroup->addAction(*action);
        connect(*action, &QAction::triggered, this, [this, height]() { this->setListRowHeight(height); });
    }
    this->menu_RowHeight->addSeparator();
    QAction* rowHeightHint = this->menu_RowHeight->addAction(tr("Ctrl+Scroll over the list to fine-tune"));
    rowHeightHint->setEnabled(false);
    this->contextMenu->addMenu(this->menu_RowHeight);
    this->setListRowHeight(this->listViewWidget->verticalHeader()->defaultSectionSize());

    this->contextMenu->addAction(this->action_SetCoverImage);
    this->contextMenu->addAction(this->action_RemoveCoverImage);

    // configure current view widget
    int currentView = CoreSettingsGetIntValue(SettingsID::RomBrowser_ViewMode);
    if (currentView == 0)
    {
        this->currentViewWidget = this->listViewWidget;
    }
    else
    {
        this->currentViewWidget = this->gridViewWidget;
    }

    this->listViewSortSection = CoreSettingsGetIntValue(SettingsID::RomBrowser_ListViewSortSection);
    this->listViewSortOrder   = CoreSettingsGetIntValue(SettingsID::RomBrowser_ListViewSortOrder);
    this->updateSortActions();
    this->applyStyleSheet();
}

RomBrowserWidget::~RomBrowserWidget()
{
}

void RomBrowserWidget::RefreshRomList(void)
{
    this->listViewModel->removeRows(0, this->listViewModel->rowCount());
    this->gridViewModel->removeRows(0, this->gridViewModel->rowCount());

    this->menu_PlayGameWithDisk->clear();

    this->coversDirectory = QString::fromStdString(CoreGetUserDataDirectory().string());
    this->coversDirectory += CORE_DIR_SEPERATOR_STR;
    this->coversDirectory += "Covers";

    this->listViewSortSection = CoreSettingsGetIntValue(SettingsID::RomBrowser_ListViewSortSection);
    this->listViewSortOrder   = CoreSettingsGetIntValue(SettingsID::RomBrowser_ListViewSortOrder);

    this->emitGameCount();

    QString directory = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::RomBrowser_Directory));
    if (directory.isEmpty())
    {
        this->stackedWidget->setCurrentWidget(this->emptyWidget);
        return;
    }

    this->stackedWidget->setCurrentWidget(this->loadingWidget);

    this->romSearcherTimer.start();

    this->romSearcherThread->SetMaximumFiles(CoreSettingsGetIntValue(SettingsID::RomBrowser_MaxItems));
    this->romSearcherThread->SetRecursive(CoreSettingsGetBoolValue(SettingsID::RomBrowser_Recursive));
    this->romSearcherThread->SetDirectory(directory);
    this->romSearcherThread->start();
}

bool RomBrowserWidget::IsRefreshingRomList(void)
{
    return this->romSearcherThread->isRunning();
}

void RomBrowserWidget::StopRefreshRomList(void)
{
    return this->romSearcherThread->Stop();
}

void RomBrowserWidget::ShowList(void)
{
    this->currentViewWidget = this->listViewWidget;

    // only change widget now when we're not refreshing
    if (!this->IsRefreshingRomList() &&
        this->stackedWidget->currentWidget() != this->emptyWidget)
    {
        this->stackedWidget->setCurrentWidget(this->listViewWidget);
    }
}

void RomBrowserWidget::ShowGrid(void)
{
    this->currentViewWidget = this->gridViewWidget;

    // only change widget now when we're not refreshing
    if (!this->IsRefreshingRomList() &&
        this->stackedWidget->currentWidget() != this->emptyWidget)
    {
        this->stackedWidget->setCurrentWidget(this->gridViewWidget);
    }
}

void RomBrowserWidget::SetGridViewUniformSizes(bool value)
{
    // Same-size tiles: every tile has room for two lines of its name, cut
    // short past that; otherwise a tile grows to show its whole name.
    // Laying the grid out again is enough (no need to scan the ROMs again).
    if (this->gridViewWidget->uniformItemSizes() == value)
    {
        return;
    }
    this->gridViewWidget->setUniformItemSizes(value);
    this->gridViewWidget->doItemsLayout();
}

void RomBrowserWidget::SetSearchText(const QString& text)
{
    this->on_searchWidget_SearchTextChanged(text);
}

QString RomBrowserWidget::GetSearchText(void) const
{
    return this->searchText;
}

QMenu* RomBrowserWidget::GetSortMenu(void)
{
    return this->menu_SortBy;
}

void RomBrowserWidget::RefreshTheme(void)
{
    this->applyStyleSheet();
    this->listViewWidget->viewport()->update();
    this->gridViewWidget->viewport()->update();
}

void RomBrowserWidget::changeEvent(QEvent* event)
{
    QWidget::changeEvent(event);

    // the application's light or dark can change while it runs
    if (event->type() == QEvent::PaletteChange ||
        event->type() == QEvent::ApplicationPaletteChange ||
        event->type() == QEvent::StyleChange)
    {
        this->applyStyleSheet();
    }
}

void RomBrowserWidget::applyStyleSheet(void)
{
    if (this->listViewWidget == nullptr || this->gridViewWidget == nullptr)
    {
        return;
    }

    // light or dark, and the color scheme
    const int key = UserInterface::Dialog::LobbyTheme::styleKey(UserInterface::Dialog::LobbyTheme::appIsDark());
    if (key == this->styledDark)
    {
        return;
    }
    this->styledDark = key;

    const QString styleSheet = RomBrowserStyleSheet();
    this->listViewWidget->setStyleSheet(styleSheet);
    this->gridViewWidget->setStyleSheet(styleSheet);
    this->listViewWidget->horizontalHeader()->viewport()->update();
}

QStandardItem* RomBrowserWidget::dataItem(QStandardItemModel* model, int row)
{
    return model->item(row, model == this->listViewModel ? static_cast<int>(RomBrowserColumn::Name) : 0);
}

void RomBrowserWidget::migrateColumnSettings(void)
{
    // Two older layouts: the original nine columns (Name first), and the
    // twelve of an earlier test build of this refit, which had a cartridge
    // column in front of the favorite star.
    constexpr size_t legacyCount = 9;
    constexpr size_t cartridgeCount = 12;
    constexpr size_t count = RomBrowserColumn::Count;

    std::vector<int> sizes = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnSizes);
    std::vector<int> order = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnOrder);
    std::vector<int> visibility = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnVisibility);

    // which layout the settings were saved with
    size_t from = 0;
    for (size_t size : { sizes.size(), order.size(), visibility.size() })
    {
        if (size == legacyCount || size == cartridgeCount)
        {
            from = size;
            break;
        }
    }
    if (from == 0)
    {
        return;
    }

    if (sizes.size() == legacyCount)
    {
        std::vector<int> newSizes = { RomListDelegate::FavoriteWidth };
        newSizes.insert(newSizes.end(), sizes.begin(), sizes.end());
        newSizes.push_back(-1);
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnSizes, newSizes);
    }
    else if (sizes.size() == cartridgeCount)
    {
        std::vector<int> newSizes(sizes.begin() + 1, sizes.end());
        newSizes.front() = RomListDelegate::FavoriteWidth;
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnSizes, newSizes);
    }

    // order holds each column's place on screen
    if (order.size() == legacyCount)
    {
        std::vector<int> newOrder = { RomBrowserColumn::Favorite };
        for (int place : order)
        {
            newOrder.push_back(place + 1);
        }
        newOrder.push_back(RomBrowserColumn::LastPlayed);
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnOrder, newOrder);
    }
    else if (order.size() == cartridgeCount)
    {
        // without the cartridge, the others keep their order on screen
        std::vector<int> places(order.begin() + 1, order.end());
        std::vector<int> sorted = places;
        std::sort(sorted.begin(), sorted.end());
        std::vector<int> newOrder;
        for (int place : places)
        {
            newOrder.push_back(static_cast<int>(std::lower_bound(sorted.begin(), sorted.end(), place) - sorted.begin()));
        }
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnOrder, newOrder);
    }

    if (visibility.size() == legacyCount)
    {
        std::vector<int> newVisibility = { 1 };
        newVisibility.insert(newVisibility.end(), visibility.begin(), visibility.end());
        newVisibility.push_back(1);
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnVisibility, newVisibility);
    }
    else if (visibility.size() == cartridgeCount)
    {
        std::vector<int> newVisibility(visibility.begin() + 1, visibility.end());
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnVisibility, newVisibility);
    }

    const int section = CoreSettingsGetIntValue(SettingsID::RomBrowser_ListViewSortSection);
    int newSection = RomBrowserColumn::Name;
    if (from == legacyCount && section >= 0 && section < static_cast<int>(legacyCount))
    {
        newSection = section + 1;
    }
    else if (from == cartridgeCount && section >= 1 && section < static_cast<int>(cartridgeCount))
    {
        // the cartridge sorted by name; the rest move down one
        newSection = section - 1;
    }
    if (newSection < 0 || newSection >= static_cast<int>(count))
    {
        newSection = RomBrowserColumn::Name;
    }
    CoreSettingsSetValue(SettingsID::RomBrowser_ListViewSortSection, newSection);
}

void RomBrowserWidget::applyColumnDefaults(void)
{
    // The default columns were the name, internal name, MD5 and last played;
    // now they're the name, region and last played (the others stay in the
    // header's menu). A list still showing the old default, never changed,
    // takes the new one, once; columns someone picked stay as they are.
    constexpr int version = 1;
    if (CoreSettingsGetIntValue(SettingsID::RomBrowser_ColumnDefaultsVersion) >= version)
    {
        return;
    }

    const std::vector<int> oldDefault = { 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1 };
    if (CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnVisibility) == oldDefault)
    {
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnVisibility,
                             CoreSettingsGetDefaultIntListValue(SettingsID::RomBrowser_ColumnVisibility));
    }
    CoreSettingsSetValue(SettingsID::RomBrowser_ColumnDefaultsVersion, version);
}

void RomBrowserWidget::fixStarColumnWidth(void)
{
    this->listViewWidget->horizontalHeader()->resizeSection(RomBrowserColumn::Favorite, RomListDelegate::FavoriteWidth);
}

void RomBrowserWidget::setListRowHeight(int height)
{
    height = std::clamp(height, RomListDelegate::MinimumRowHeight, RomListDelegate::MaximumRowHeight);
    QHeaderView* rows = this->listViewWidget->verticalHeader();
    if (rows->defaultSectionSize() != height)
    {
        rows->setDefaultSectionSize(height);
    }
    if (CoreSettingsGetIntValue(SettingsID::RomBrowser_ListRowHeight) != height)
    {
        CoreSettingsSetValue(SettingsID::RomBrowser_ListRowHeight, height);
    }
    // the menu marks the size it's at, or none between them
    for (QAction* action : { this->action_RowHeightCompact, this->action_RowHeightDefault, this->action_RowHeightRoomy })
    {
        if (action != nullptr)
        {
            action->setChecked(action->data().toInt() == height);
        }
    }
}

void RomBrowserWidget::toggleFavorite(const QString& md5)
{
    if (md5.isEmpty())
    {
        return;
    }

    RomLibrary* library = RomLibrary::Instance();
    library->SetFavorite(md5, !library->IsFavorite(md5));
}

void RomBrowserWidget::sortListBy(int column, Qt::SortOrder order)
{
    // the header's sortIndicatorChanged sorts, saves it and updates the grid
    this->listViewWidget->sortByColumn(column, order);
    this->on_listViewWidget_sortIndicatorChanged(column, order);
}

void RomBrowserWidget::applyGridSort(void)
{
    if (this->gridViewProxyModel == nullptr)
    {
        return;
    }

    RomBrowserSortField field = RomBrowserSortField::Name;
    Qt::SortOrder order = Qt::AscendingOrder;
    switch (this->listViewSortSection)
    {
        case RomBrowserColumn::Favorite:
            field = RomBrowserSortField::Favorite;
            order = static_cast<Qt::SortOrder>(this->listViewSortOrder);
            break;
        case RomBrowserColumn::LastPlayed:
            field = RomBrowserSortField::LastPlayed;
            order = static_cast<Qt::SortOrder>(this->listViewSortOrder);
            break;
        case RomBrowserColumn::Name:
            order = static_cast<Qt::SortOrder>(this->listViewSortOrder);
            break;
        default:
            // sorted by a column the grid doesn't show: names, A to Z
            break;
    }

    this->gridViewProxyModel->SetGridSortField(field);
    this->gridViewProxyModel->sort(0, order);
}

void RomBrowserWidget::updateSortActions(void)
{
    if (this->sortActionGroup == nullptr)
    {
        return;
    }

    QAction* action = nullptr;
    switch (this->listViewSortSection)
    {
        case RomBrowserColumn::Name:
            action = this->action_SortByName;
            break;
        case RomBrowserColumn::LastPlayed:
            action = this->action_SortByLastPlayed;
            break;
        default:
            break;
    }

    if (action != nullptr)
    {
        action->setChecked(true);
    }
    else if (this->sortActionGroup->checkedAction() != nullptr)
    {
        this->sortActionGroup->checkedAction()->setChecked(false);
    }
}

void RomBrowserWidget::emitGameCount(void)
{
    emit this->GameCountChanged(this->listViewProxyModel->rowCount(), this->listViewModel->rowCount());
}

QMap<QString, CoreRomSettings> RomBrowserWidget::GetModelData(void)
{
    QMap<QString, CoreRomSettings> data;
    QPair<QStandardItemModel*, QSortFilterProxyModel*> model = this->getCurrentModel();
    RomBrowserModelData modelData;

    if (model.first == nullptr)
    {
        return data;
    }

    for (int i = 0; i < model.first->rowCount(); i++)
    {
        modelData = this->dataItem(model.first, i)->data().value<RomBrowserModelData>();
        // only add cartridges, 64dd disks aren't supported
        if (modelData.type == CoreRomType::Cartridge)
        {
            data.insert(modelData.file, modelData.settings);
        }
    }

    return data;
}

QPair<QStandardItemModel*, QSortFilterProxyModel*> RomBrowserWidget::getCurrentModel(void)
{
    QWidget* currentWidget = this->stackedWidget->currentWidget();
    if (currentWidget == this->loadingWidget)
    {
        currentWidget = this->currentViewWidget;
    }

    if (currentWidget == this->listViewWidget)
    {
        return qMakePair(this->listViewModel, this->listViewProxyModel);
    }
    else if (currentWidget == this->gridViewWidget)
    {
        return qMakePair(this->gridViewModel, this->gridViewProxyModel);
    }

    return qMakePair(nullptr, nullptr);
}

QAbstractItemView* RomBrowserWidget::getCurrentModelView(void)
{
    QWidget* currentWidget = this->stackedWidget->currentWidget();
    if (currentWidget == this->loadingWidget)
    {
        currentWidget = this->currentViewWidget;
    }

    if (currentWidget == this->listViewWidget)
    {
        return this->listViewWidget;
    }
    else if (currentWidget == this->gridViewWidget)
    {
        return this->gridViewWidget;
    }

    return nullptr;
}

bool RomBrowserWidget::getCurrentData(RomBrowserModelData& data)
{
    QPair<QStandardItemModel*, QSortFilterProxyModel*> model = this->getCurrentModel();
    QAbstractItemView* view = this->getCurrentModelView();

    if (model.first == nullptr || model.second == nullptr || view == nullptr)
    {
        return false;
    }

    QModelIndex    index = model.second->mapToSource(view->currentIndex());
    QStandardItem* item  = this->dataItem(model.first, index.row());

    if (item == nullptr)
    {
        return false;
    }

    data = item->data().value<RomBrowserModelData>();
    return true;
}


QString RomBrowserWidget::getCurrentRom(void)
{
    RomBrowserModelData data;

    if (!this->getCurrentData(data))
    {
        return "";
    }

    return data.file;
}

void RomBrowserWidget::addRomData(QString file, CoreRomType type, CoreRomHeader header, CoreRomSettings settings)
{
    QString name;
    QString gameFormat;
    float fileSize;
    QString fileSizeString;
    QString coverFile;
    QIcon   coverIcon;
    QVariant itemData;
    RomBrowserModelData modelData;

    // create item data
    modelData = RomBrowserModelData(file, type, header, settings);

    // generate name to use in UI
    name = QString::fromStdString(settings.GoodName);
    if (name.endsWith("(unknown rom)") ||
        name.endsWith("(unknown disk)"))
    {
        name = QFileInfo(file).fileName();
    }

    // generate game format to use in UI
    if (type == CoreRomType::Disk)
    {
        gameFormat = "Disk";
    }
    else
    {
        gameFormat = "Cartridge";
    }

    // generate file size to use in UI
    fileSize = QFileInfo(file).size()/1048576.0;
    fileSizeString = (QString::number(fileSize, 'f', 2)).append(" MB");
    if (fileSizeString.size() == 7)
    {
        fileSizeString = fileSizeString.prepend("  ");
    }

    // retrieve cover image
    coverIcon = this->getCurrentCover(file, header, settings, coverFile);
    modelData.coverFile = coverFile;

    // create item data
    itemData = QVariant::fromValue<RomBrowserModelData>(modelData);

    // favorite and last played, kept apart from the ROM cache
    const QString md5 = QString::fromStdString(settings.MD5);
    const bool favorite = RomLibrary::Instance()->IsFavorite(md5);
    const qint64 lastPlayed = RomLibrary::Instance()->LastPlayed(md5);

    QList<QStandardItem*> listViewRow;
    // favorite
    QStandardItem* listViewFavoriteItem = new QStandardItem();
    listViewFavoriteItem->setData(favorite, RomBrowserFavoriteRole);
    listViewFavoriteItem->setToolTip(favorite ? tr("Remove from Favorites") : tr("Add to Favorites"));
    listViewRow.append(listViewFavoriteItem);
    // goodname (it holds the row's data, see dataItem)
    QStandardItem* listViewItem1 = new QStandardItem();
    listViewItem1->setText(name);
    listViewItem1->setData(itemData);
    listViewRow.append(listViewItem1);
    // internal name
    QStandardItem* listViewItem2 = new QStandardItem();
    listViewItem2->setText(QString::fromStdString(header.Name));
    listViewRow.append(listViewItem2);
    // MD5
    QStandardItem* listViewItem3 = new QStandardItem();
    listViewItem3->setText(QString::fromStdString(settings.MD5));
    listViewRow.append(listViewItem3);
    // game format
    QStandardItem* listViewItem4 = new QStandardItem();
    listViewItem4->setText(gameFormat);
    listViewRow.append(listViewItem4);
    // file name
    QStandardItem* listViewItem5 = new QStandardItem();
    listViewItem5->setText(QFileInfo(file).completeBaseName());
    listViewRow.append(listViewItem5);
    // file extension
    QStandardItem* listViewItem6 = new QStandardItem();
    listViewItem6->setText(((QFileInfo(file).suffix()).prepend(".")).toUpper());
    listViewRow.append(listViewItem6);
    // file size
    QStandardItem* listViewItem7 = new QStandardItem();
    listViewItem7->setText(fileSizeString);
    listViewRow.append(listViewItem7);
    // game i.d.
    QStandardItem* listViewItem8 = new QStandardItem();
    listViewItem8->setText(QString::fromStdString(header.GameID));
    listViewRow.append(listViewItem8);
    // region
    QStandardItem* listViewItem9 = new QStandardItem();
    listViewItem9->setText(QString::fromStdString(header.Region));
    listViewRow.append(listViewItem9);
    // last played
    QStandardItem* listViewLastPlayedItem = new QStandardItem();
    listViewLastPlayedItem->setText(RomLibrary::LastPlayedText(lastPlayed));
    listViewLastPlayedItem->setData(lastPlayed, RomBrowserLastPlayedRole);
    listViewLastPlayedItem->setToolTip(RomLibrary::LastPlayedToolTip(lastPlayed));
    listViewRow.append(listViewLastPlayedItem);
    this->listViewModel->appendRow(listViewRow);

    QStandardItem* gridViewItem = new QStandardItem();
    gridViewItem->setIcon(coverIcon);
    gridViewItem->setText(name);
    gridViewItem->setData(itemData);
    gridViewItem->setData(favorite, RomBrowserFavoriteRole);
    gridViewItem->setData(lastPlayed, RomBrowserLastPlayedRole);
    this->gridViewModel->appendRow(gridViewItem);
}

QIcon RomBrowserWidget::getCurrentCover(QString file, CoreRomHeader header, CoreRomSettings settings, QString& coverFileName)
{
    QPixmap pixmap;

    // construct basename of file,
    // by retrieving the last index of '.'
    // and removing all characters from that index
    // until the end of the string
    QString baseName         = QFileInfo(file).fileName();
    qsizetype lastIndexOfDot = baseName.lastIndexOf(".");
    if (lastIndexOfDot != -1)
    { // only remove when index was found
        baseName.remove(lastIndexOfDot, baseName.size() - lastIndexOfDot);
    }

    // try to load cover using
    // 1) basename of file
    // 2) MD5
    // 3) good name
    // 4) internal name
    bool foundCover = false;
    for (QString name : { 
        baseName,
        QString::fromStdString(settings.MD5), 
        QString::fromStdString(settings.GoodName), 
        QString::fromStdString(header.Name) })
    {
        // fixup file name
        QString fixedName = name;
        for (const QChar c : QString(":<>\"/\\|?*"))
        {
            fixedName.replace(c, "_");
        }

        // skip empty names,
        // this can i.e happen
        // when ROMs don't have 
        // an internal ROM name
        if (fixedName.isEmpty())
        {
            continue;
        }

        // we support jpg & png as file extensions
        for (QString ext : { ".png", ".jpg", ".jpeg" })
        {
            QString coverPath = this->coversDirectory;
            coverPath += CORE_DIR_SEPERATOR_STR;
            coverPath += fixedName;
            coverPath += ext;

            if (QFile::exists(coverPath) && 
                pixmap.load(coverPath))
            {
                coverFileName = coverPath;
                foundCover = true;
                break;
            }
        }

        if (foundCover)
        {
            break;
        }
    }
    // fallback
    if (!foundCover)
    {
        // the lobby's cartridge, by the name it uses too (the file's when the
        // game isn't known), so the initials and color are the same in both
        QString gameName = QString::fromStdString(settings.GoodName).trimmed();
        if (gameName.isEmpty() ||
            gameName.endsWith("(unknown rom)") ||
            gameName.endsWith("(unknown disk)"))
        {
            gameName = QFileInfo(file).fileName();
        }
        return RomCartridgeIcon(gameName);
    }

    return QIcon(pixmap);
}

void RomBrowserWidget::timerEvent(QTimerEvent* event)
{
    this->killTimer(event->timerId());
    this->stackedWidget->setCurrentWidget(this->currentViewWidget);
}

void RomBrowserWidget::on_DoubleClicked(const QModelIndex& index)
{
    // two quick clicks on the star are two toggles, not a launch
    if (this->getCurrentModelView() == this->listViewWidget &&
        index.column() == RomBrowserColumn::Favorite)
    {
        return;
    }

    emit this->PlayGame(this->getCurrentRom());
}

void RomBrowserWidget::customContextMenuRequested(QPoint position)
{
    QAbstractItemView* view = this->getCurrentModelView();
    if (view == nullptr)
    {
        return;
    }

    RomBrowserModelData data;
    bool hasSelection = view->selectionModel()->hasSelection();
    bool showPlayWithDiskMenu;

    if (!this->getCurrentData(data))
    {
        return;
    }

    showPlayWithDiskMenu = data.type == CoreRomType::Cartridge && !this->menu_PlayGameWithDisk->isEmpty();

    this->action_PlayGame->setEnabled(hasSelection);
    this->action_PlayGameWith->setEnabled(hasSelection);
    this->action_PlayGameWith->setVisible(!showPlayWithDiskMenu);
    this->menu_PlayGameWithDisk->menuAction()->setVisible(showPlayWithDiskMenu);
    this->menu_PlayGameWithSlot->menuAction()->setEnabled(hasSelection);
    this->action_RomInformation->setEnabled(hasSelection);
    this->action_EditGameSettings->setEnabled(hasSelection);
    this->action_EditGameInputSettings->setEnabled(hasSelection && CorePluginsHasROMConfig(CorePluginType::Input));
    this->action_EditCheats->setEnabled(hasSelection);
    this->action_ResetColumnSizes->setVisible(view == this->listViewWidget);
    this->menu_Columns->menuAction()->setVisible(view == this->listViewWidget);
    this->menu_RowHeight->menuAction()->setVisible(view == this->listViewWidget);
    this->action_SetCoverImage->setEnabled(hasSelection);
    this->action_SetCoverImage->setVisible(view == this->gridViewWidget);
    this->action_RemoveCoverImage->setEnabled(hasSelection && !data.coverFile.isEmpty());
    this->action_RemoveCoverImage->setVisible(view == this->gridViewWidget);
    const bool favorite = RomLibrary::Instance()->IsFavorite(QString::fromStdString(data.settings.MD5));
    this->action_ToggleFavorite->setEnabled(hasSelection && !data.settings.MD5.empty());
    this->action_ToggleFavorite->setText(favorite ? tr("Remove from Favorites") : tr("Add to Favorites"));
    this->action_ToggleFavorite->setIcon(QIcon::fromTheme(favorite ? "star-fill" : "star"));

    if (hasSelection)
    {
        this->generateStateMenu();
    }

    if (hasSelection && data.type == CoreRomType::Disk)
    { // disk selected
        this->action_PlayGameWith->setText(tr("Play Game with Cartridge..."));
    }
    else
    { // cartridge selected
        this->action_PlayGameWith->setText(tr("Play Game with Disk..."));
    }

    if (view == this->listViewWidget)
    { // list view
        this->generateColumnsMenu();
    }

    if (view == this->gridViewWidget)
    { // grid view
        if (data.coverFile.isEmpty())
        {
            this->action_SetCoverImage->setText(tr("Set Cover Image..."));
        }
        else
        {
            this->action_SetCoverImage->setText(tr("Change Cover Image..."));
        }
    }

    this->contextMenu->popup(this->mapToGlobal(position));
}

void RomBrowserWidget::generateColumnsMenu(void)
{
    this->menu_Columns->clear();

    for (int i = 0; i < this->listViewModel->columnCount(); i++)
    {
        int column = this->listViewWidget->horizontalHeader()->logicalIndex(i);

        // the star is always shown
        if (column == RomBrowserColumn::Favorite)
        {
            continue;
        }

        this->action_ColumnsMenuEntry = menu_Columns->addAction(this->columnNames.at(column));
        this->action_ColumnsMenuEntry->setCheckable(true);
        this->action_ColumnsMenuEntry->setChecked(!this->listViewWidget->horizontalHeader()->isSectionHidden(column));
        connect(this->action_ColumnsMenuEntry, &QAction::toggled, [this, column](bool checked)
        {
            this->listViewWidget->horizontalHeader()->setSectionHidden(column, !checked);
        });
    }
}

void RomBrowserWidget::generatePlayWithDiskMenu(void)
{
    QAction* playGameWithAction;
    QPair<QStandardItemModel*, QSortFilterProxyModel*> model = this->getCurrentModel();
    RomBrowserModelData modelData;
    int count = 0;

    this->menu_PlayGameWithDisk->clear();

    if (model.first == nullptr)
    {
        return;
    }

    for (int i = 0; i < model.first->rowCount(); i++)
    {
        QStandardItem* item = this->dataItem(model.first, i);
        modelData = item->data().value<RomBrowserModelData>();
        if (modelData.type == CoreRomType::Disk)
        {
            if (count == 0)
            { // only add 'Browse...' action when there are disks
                this->menu_PlayGameWithDisk->addAction(tr("Browse..."));
                this->menu_PlayGameWithDisk->addSeparator();
            }

            playGameWithAction = new QAction(this);
            playGameWithAction->setText(item->text());
            playGameWithAction->setData(item->data());
            this->menu_PlayGameWithDisk->addAction(playGameWithAction);

            // only add 10 disks to menu,
            // to prevent an overwhelming amount
            // of menu items
            if (count++ >= 10)
            {
                return;
            }
        }
    }
}

void RomBrowserWidget::generateStateMenu(void)
{
    this->menu_PlayGameWithSlot->clear();

    RomBrowserModelData data;

    if (!this->getCurrentData(data))
    {
        return;
    }

    std::filesystem::path saveStatePath;
    QString saveStateSlotText;

    for (int i = 0; i < 10; i++)
    {
        if (!CoreGetSaveStatePath(data.header, data.settings, i, saveStatePath))
        {
            continue;
        }

        QFileInfo saveStateFileInfo(QString::fromStdWString(saveStatePath.wstring()));
        if (!saveStatePath.empty() && saveStateFileInfo.exists())
        {
            saveStateSlotText = tr("Slot %1 - %2")
                .arg(i)
                .arg(saveStateFileInfo.lastModified().toString("dd/MM/yyyy hh:mm"));

            QAction* slotAction = this->menu_PlayGameWithSlot->addAction(saveStateSlotText);
            connect(slotAction, &QAction::triggered, [this, i]()
            {
                this->on_Action_PlayGameWithSlot(i);
            });
        }
    }

    this->menu_PlayGameWithSlot->setDisabled(this->menu_PlayGameWithSlot->isEmpty());
}

void RomBrowserWidget::on_searchWidget_SearchTextChanged(const QString& text)
{
    // TODO: I should really make a custom data
    // model at this point to save memory & CPU cycles...
    this->listViewProxyModel->setFilterCaseSensitivity(Qt::CaseInsensitive);
    this->listViewProxyModel->setFilterWildcard(text);
    this->listViewProxyModel->setFilterKeyColumn(RomBrowserColumn::Name);

    this->gridViewProxyModel->setFilterCaseSensitivity(Qt::CaseInsensitive);
    this->gridViewProxyModel->setFilterWildcard(text);
    this->gridViewProxyModel->setFilterKeyColumn(0);

    if (this->searchText != text)
    {
        this->searchText = text;
        emit this->SearchTextChanged(text);
    }
    this->emitGameCount();
}

void RomBrowserWidget::on_listViewWidget_clicked(const QModelIndex& index)
{
    if (index.column() != RomBrowserColumn::Favorite)
    {
        return;
    }

    const QModelIndex source = this->listViewProxyModel->mapToSource(index);
    QStandardItem* item = this->dataItem(this->listViewModel, source.row());
    if (item == nullptr)
    {
        return;
    }

    this->toggleFavorite(QString::fromStdString(item->data().value<RomBrowserModelData>().settings.MD5));
}

void RomBrowserWidget::on_listViewWidget_sortIndicatorChanged(int logicalIndex, Qt::SortOrder sortOrder)
{
    CoreSettingsSetValue(SettingsID::RomBrowser_ListViewSortSection, logicalIndex);
    CoreSettingsSetValue(SettingsID::RomBrowser_ListViewSortOrder, static_cast<int>(sortOrder));

    this->listViewSortSection = logicalIndex;
    this->listViewSortOrder = static_cast<int>(sortOrder);
    this->applyGridSort();
    this->updateSortActions();
}

void RomBrowserWidget::on_listViewWidget_sectionResized(int logicalIndex, int oldWidth, int newWidth)
{
    std::vector<int> columnSizes = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnSizes);

    // this only happens when the ROM browser is
    // refreshing and the user exits
    if (columnSizes.empty() ||
        logicalIndex < 0 || static_cast<size_t>(logicalIndex) >= columnSizes.size())
    {
        return;
    }

    // (the column filling the width keeps the width it had before)
    auto* header = static_cast<LobbyListHeader*>(this->listViewWidget->horizontalHeader());
    if (!header->FillsLastSection())
    {
        columnSizes.at(logicalIndex) = newWidth;
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnSizes, columnSizes);
    }
    else
    {
        std::vector<int> columnVisibility = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnVisibility);
        if (static_cast<size_t>(logicalIndex) >= columnVisibility.size())
        {
            return;
        }

        if (newWidth == 0)
        {
            columnVisibility.at(logicalIndex) = 0;
            CoreSettingsSetValue(SettingsID::RomBrowser_ColumnVisibility, columnVisibility);
        }
        else
        {
            columnVisibility.at(logicalIndex) = 1;
            CoreSettingsSetValue(SettingsID::RomBrowser_ColumnVisibility, columnVisibility);

            int lastVisibleColumn = -1;
            for (int i = 0; i < this->listViewModel->columnCount(); i++)
            {
                int column = this->listViewWidget->horizontalHeader()->logicalIndex(i);
                if (!this->listViewWidget->horizontalHeader()->isSectionHidden(column))
                {
                    lastVisibleColumn = column;
                }
            }

            if (logicalIndex != lastVisibleColumn && logicalIndex != header->FilledSection())
            {
                columnSizes.at(logicalIndex) = newWidth;
                CoreSettingsSetValue(SettingsID::RomBrowser_ColumnSizes, columnSizes);
            }
        }
    }
}

void RomBrowserWidget::on_listViewWidget_sectionMoved(int logicalIndex, int oldVisualIndex, int newVisualIndex)
{
    QHeaderView* header = this->listViewWidget->horizontalHeader();

    // the star stays in front
    if (header->visualIndex(RomBrowserColumn::Favorite) != 0)
    {
        header->moveSection(header->visualIndex(RomBrowserColumn::Favorite), 0);
        return;
    }

    std::vector<int> columnOrder = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnOrder);

    for (size_t i = 0; i < columnOrder.size(); i++)
    {
        columnOrder.at(i) = this->listViewWidget->horizontalHeader()->visualIndex(i);
    }

    CoreSettingsSetValue(SettingsID::RomBrowser_ColumnOrder, columnOrder);
}

void RomBrowserWidget::on_listViewWidget_headerContextMenuRequested(QPoint position)
{
    // the columns, then the row height (generateColumnsMenu clears it again
    // for the list's own menu)
    this->generateColumnsMenu();
    this->menu_Columns->addSeparator();
    this->menu_Columns->addMenu(this->menu_RowHeight);
    this->menu_Columns->popup(this->mapToGlobal(position));
}

void RomBrowserWidget::on_gridViewWidget_iconSizeChanged(const QSize& size)
{
    CoreSettingsSetValue(SettingsID::RomBrowser_GridViewIconWidth, size.width());
    CoreSettingsSetValue(SettingsID::RomBrowser_GridViewIconHeight, size.height());
}

void RomBrowserWidget::on_ZoomIn(void)
{
    QAbstractItemView* view = this->getCurrentModelView();
    if (view == nullptr)
    {
        return;
    }

    // the list has no covers: taller rows
    if (view == this->listViewWidget)
    {
        this->setListRowHeight(this->listViewWidget->verticalHeader()->defaultSectionSize() + RomListDelegate::RowHeightStep);
        return;
    }

    view->setIconSize(view->iconSize() + QSize(10, 10));
}

void RomBrowserWidget::on_ZoomOut(void)
{
    QAbstractItemView* view = this->getCurrentModelView();
    if (view == nullptr)
    {
        return;
    }

    // the list has no covers: shorter rows
    if (view == this->listViewWidget)
    {
        this->setListRowHeight(this->listViewWidget->verticalHeader()->defaultSectionSize() - RomListDelegate::RowHeightStep);
        return;
    }

    view->setIconSize(view->iconSize() - QSize(10, 10));
}

void RomBrowserWidget::on_RomBrowserThread_RomsFound(QList<RomSearcherThreadData> data, int index, int count)
{
    // add every item to our dataset
    for (qsizetype i = 0; i < data.size(); i++)
    {
        this->addRomData(data[i].File, data[i].Type, data[i].Header, data[i].Settings);
    }

    // update loading widget
    this->loadingWidget->SetCurrentRomIndex(index, count);
}

void RomBrowserWidget::on_RomBrowserThread_Finished(bool canceled)
{
    // sort data (through the header, so its sort arrow agrees)
    if (this->listViewSortSection < 0 || this->listViewSortSection >= this->listViewModel->columnCount())
    {
        this->listViewSortSection = RomBrowserColumn::Name;
    }
    this->listViewWidget->sortByColumn(this->listViewSortSection, static_cast<Qt::SortOrder>(this->listViewSortOrder));
    this->applyGridSort();
    this->updateSortActions();

    // retrieve column settings
    std::vector<int> columnSizes = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnSizes);
    std::vector<int> columnOrder = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnOrder);
    std::vector<int> columnVisibility = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnVisibility);

    // the last column stops filling the width while the saved ones are set
    auto* header = static_cast<LobbyListHeader*>(this->listViewWidget->horizontalHeader());
    header->SetFillLastSection(false);

    // reset column sizes setting in config file if number of values is incorrect
    if (!columnSizes.empty() && 
        columnSizes.size() != this->listViewModel->columnCount())
    {
        columnSizes.clear();
        columnSizes.resize(this->listViewModel->columnCount(), -1);
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnSizes, columnSizes);
    }

    // update list view's column sizes when
    // we have any rows in our list view
    if (this->listViewModel->rowCount() != 0)
    {
        for (size_t i = 0; i < columnSizes.size(); i++)
        {
            // set column widths to values specified in config file (or resize to content if not already specified)
            if (columnSizes.at(i) == -1)
            {
                this->listViewWidget->resizeColumnToContents(i);
            }
            else
            {
                this->listViewWidget->setColumnWidth(i, columnSizes.at(i));
            }
        }
    }

    // the star column keeps its width
    this->fixStarColumnWidth();

    // the last visible column fills the width (LobbyListHeader)
    header->SetFillLastSection(true);

    // reset column order setting in config file if number of values is incorrect
    if (!columnOrder.empty() &&
        columnOrder.size() != this->listViewModel->columnCount())
    {
        columnOrder.clear();
        for (int i = 0; i < this->listViewModel->columnCount(); i++)
        {
            columnOrder.push_back(i);
        }
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnOrder, columnOrder);
    }

    // update list view's column order
    for (size_t i = 0; i < columnOrder.size(); i++)
    {
        this->listViewWidget->horizontalHeader()->moveSection(this->listViewWidget->horizontalHeader()->visualIndex(i), columnOrder.at(i));
    }

    // reset column visibility setting in config file if number of values is incorrect
    if (!columnVisibility.empty() &&
        columnVisibility.size() != this->listViewModel->columnCount())
    {
        columnVisibility = CoreSettingsGetDefaultIntListValue(SettingsID::RomBrowser_ColumnVisibility);
        columnVisibility.resize(this->listViewModel->columnCount(), 0);
        CoreSettingsSetValue(SettingsID::RomBrowser_ColumnVisibility, columnVisibility);
    }

    // update list view's column visibilities
    // (the star is always shown)
    for (size_t i = 0; i < columnVisibility.size(); i++)
    {
        if (columnVisibility.at(i) == 0 && i != RomBrowserColumn::Favorite)
        {
            this->listViewWidget->horizontalHeader()->setSectionHidden(i, true);
        }
    }

    // generate 'Play Game with Disk' menu here
    // instead of when a context menu has been requested,
    // this should save a lot of otherwise wasted CPU cycles
    this->generatePlayWithDiskMenu();

    this->emitGameCount();

    // when canceled, we shouldn't switch to the grid/list view
    // because that can cause some flicker, so just return here
    // and don't do anything because a refresh will be triggered
    // later on anyways
    if (canceled)
    {
        emit this->RomListRefreshFinished(true);
        return;
    }

    if (this->listViewModel->rowCount() == 0)
    {
        this->stackedWidget->setCurrentWidget(this->emptyWidget);
        emit this->RomListRefreshFinished(false);
        return;
    }

    // prevent flicker by forcing the loading screen
    // to be shown at least 300ms
    qint64 elapsedTime = this->romSearcherTimer.elapsed();
    if (elapsedTime < 300)
    {
        this->startTimer(300 - elapsedTime);
        emit this->RomListRefreshFinished(false);
        return;
    }

    this->stackedWidget->setCurrentWidget(this->currentViewWidget);
    emit this->RomListRefreshFinished(false);
}

void RomBrowserWidget::on_Action_PlayGame(void)
{
    emit this->PlayGame(this->getCurrentRom());
}

void RomBrowserWidget::on_Action_PlayGameWith(void)
{
    RomBrowserModelData data;

    if (!this->getCurrentData(data))
    {
        return;
    }

    emit this->PlayGameWith(data.type, data.file);
}

void RomBrowserWidget::on_Menu_PlayGameWithDisk(QAction* action)
{
    RomBrowserModelData cartridgeData;
    RomBrowserModelData diskData;
    bool hasDiskData = !action->data().isNull();

    if (!this->getCurrentData(cartridgeData))
    {
        return;
    }

    if (hasDiskData)
    {
        diskData = action->data().value<RomBrowserModelData>();
        emit this->PlayGameWithDisk(cartridgeData.file, diskData.file);
    }
    else
    {
        emit this->PlayGameWith(CoreRomType::Cartridge, cartridgeData.file);
    }
}

void RomBrowserWidget::on_Action_PlayGameWithSlot(int slot)
{
    RomBrowserModelData data;

    if (!this->getCurrentData(data))
    {
        return;
    }

    emit this->PlayGameWithSlot(data.file, slot);
}

void RomBrowserWidget::on_Action_RefreshRomList(void)
{
    this->RefreshRomList();
}

void RomBrowserWidget::on_Action_OpenRomDirectory(void)
{
    QString directory = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::RomBrowser_Directory));

    if (directory.isEmpty())
    {
        return;
    }

    QDesktopServices::openUrl(QUrl("file:///" + directory));
}   

void RomBrowserWidget::on_Action_ChangeRomDirectory(void)
{
    emit this->ChangeRomDirectory();
}

void RomBrowserWidget::on_Action_RomInformation(void)
{
    emit this->RomInformation(this->getCurrentRom());
}

void RomBrowserWidget::on_Action_EditGameSettings(void)
{
    emit this->EditGameSettings(this->getCurrentRom());
}

void RomBrowserWidget::on_Action_EditGameInputSettings(void)
{
    emit this->EditGameInputSettings(this->getCurrentRom());
}

void RomBrowserWidget::on_Action_EditCheats(void)
{
    emit this->Cheats(this->getCurrentRom());
}

void RomBrowserWidget::on_Action_ResetColumnSizes(void)
{
    std::vector<int> columnVisibility = CoreSettingsGetIntListValue(SettingsID::RomBrowser_ColumnVisibility);
    auto* header = static_cast<LobbyListHeader*>(this->listViewWidget->horizontalHeader());
    header->SetFillLastSection(false);

    for (int i = 0; i < this->listViewModel->columnCount(); i++)
    {
        this->listViewWidget->horizontalHeader()->setSectionHidden(i, false);
    }

    this->listViewWidget->resizeColumnsToContents();
    this->fixStarColumnWidth();
    header->SetFillLastSection(true);

    for (size_t i = 0; i < columnVisibility.size(); i++)
    {
        if (columnVisibility.at(i) == 0 && i != RomBrowserColumn::Favorite)
        {
            this->listViewWidget->horizontalHeader()->setSectionHidden(i, true);
        }
    }
}

void RomBrowserWidget::on_Action_SetCoverImage(void)
{
    QString sourceFile;
    QFileInfo sourceFileInfo;
    QString coverFile;

    QPair<QStandardItemModel*, QSortFilterProxyModel*> model = this->getCurrentModel();
    QAbstractItemView* view  = this->getCurrentModelView();
    if (model.first == nullptr || model.second == nullptr || view == nullptr)
    {
        return;
    }

    if (this->coversDirectory.isEmpty())
    {
        return;
    }

    sourceFile = QFileDialog::getOpenFileName(this, tr("Open Cover Image"), "", tr("Cover Image (*.png *.jpeg *.jpg)"));
    if (sourceFile.isEmpty())
    {
        return;
    }

    // retrieve file info
    sourceFileInfo = QFileInfo(sourceFile);

    QModelIndex         index = model.second->mapToSource(view->currentIndex());
    QStandardItem*      item  = model.first->item(index.row(), index.column());
    if (item == nullptr)
    {
        return;
    }
    // (the item has favorite and last played data after this, in higher roles)
    RomBrowserModelData data  = item->data().value<RomBrowserModelData>();

    // construct new file name (for the cover)
    QString newFileName = this->coversDirectory;
    newFileName += CORE_DIR_SEPERATOR_STR;
    newFileName += QString::fromStdString(data.settings.MD5);
    newFileName += ".";
    newFileName += sourceFileInfo.suffix();

    // create covers directory when needed
    if (!QDir().exists(this->coversDirectory))
    {
        QDir().mkdir(this->coversDirectory);
    }

    // remove old cover when
    // cover file exists
    // and contains the MD5
    if (!data.coverFile.isEmpty() && 
        QFile::exists(data.coverFile) &&
        data.coverFile.contains(QString::fromStdString(data.settings.MD5)))
    {
        QFile::remove(data.coverFile);
    }

    // copy new one
    QFile::copy(sourceFile, newFileName);

    // update item
    item->setIcon(this->getCurrentCover(data.file, data.header, data.settings, coverFile));
    data.coverFile = coverFile;
    item->setData(QVariant::fromValue<RomBrowserModelData>(data));
}

void RomBrowserWidget::on_Action_RemoveCoverImage(void)
{
    QPair<QStandardItemModel*, QSortFilterProxyModel*> model = this->getCurrentModel();
    QAbstractItemView*  view  = this->getCurrentModelView();
    if (model.first == nullptr || model.second == nullptr || view == nullptr)
    {
        return;
    }

    QModelIndex         index = model.second->mapToSource(view->currentIndex());
    QStandardItem*      item  = model.first->item(index.row(), index.column());
    if (item == nullptr)
    {
        return;
    }
    RomBrowserModelData data  = item->data().value<RomBrowserModelData>();
    QString coverFile;

    if (!data.coverFile.isEmpty() && QFile::exists(data.coverFile))
    {
        QFile::remove(data.coverFile);
    }

    // update item
    item->setIcon(this->getCurrentCover(data.file, data.header, data.settings, coverFile));
    data.coverFile = coverFile;
    item->setData(QVariant::fromValue<RomBrowserModelData>(data));
}

void RomBrowserWidget::on_Action_ToggleFavorite(void)
{
    RomBrowserModelData data;
    if (!this->getCurrentData(data))
    {
        return;
    }

    this->toggleFavorite(QString::fromStdString(data.settings.MD5));
}

void RomBrowserWidget::on_RomLibrary_Changed(const QString& md5)
{
    RomLibrary* library = RomLibrary::Instance();
    const bool favorite = library->IsFavorite(md5);
    const qint64 lastPlayed = library->LastPlayed(md5);

    for (int row = 0; row < this->listViewModel->rowCount(); row++)
    {
        QStandardItem* item = this->dataItem(this->listViewModel, row);
        if (item == nullptr ||
            QString::fromStdString(item->data().value<RomBrowserModelData>().settings.MD5).compare(md5, Qt::CaseInsensitive) != 0)
        {
            continue;
        }

        QStandardItem* favoriteItem = this->listViewModel->item(row, RomBrowserColumn::Favorite);
        if (favoriteItem != nullptr)
        {
            favoriteItem->setData(favorite, RomBrowserFavoriteRole);
            favoriteItem->setToolTip(favorite ? tr("Remove from Favorites") : tr("Add to Favorites"));
        }

        QStandardItem* lastPlayedItem = this->listViewModel->item(row, RomBrowserColumn::LastPlayed);
        if (lastPlayedItem != nullptr)
        {
            lastPlayedItem->setText(RomLibrary::LastPlayedText(lastPlayed));
            lastPlayedItem->setData(lastPlayed, RomBrowserLastPlayedRole);
            lastPlayedItem->setToolTip(RomLibrary::LastPlayedToolTip(lastPlayed));
        }
    }

    for (int row = 0; row < this->gridViewModel->rowCount(); row++)
    {
        QStandardItem* item = this->gridViewModel->item(row);
        if (item == nullptr ||
            QString::fromStdString(item->data().value<RomBrowserModelData>().settings.MD5).compare(md5, Qt::CaseInsensitive) != 0)
        {
            continue;
        }

        item->setData(favorite, RomBrowserFavoriteRole);
        item->setData(lastPlayed, RomBrowserLastPlayedRole);
    }

    // The game moves to its place at once (a favorite to the top): the
    // proxies only re-sort by themselves when the sorted column changes. The
    // selection goes with it, and stays in view.
    for (QSortFilterProxyModel* proxy : { static_cast<QSortFilterProxyModel*>(this->listViewProxyModel),
                                          static_cast<QSortFilterProxyModel*>(this->gridViewProxyModel) })
    {
        proxy->invalidate();
    }
    QAbstractItemView* view = this->getCurrentModelView();
    if (view != nullptr && view->currentIndex().isValid())
    {
        view->scrollTo(view->currentIndex());
    }
}
