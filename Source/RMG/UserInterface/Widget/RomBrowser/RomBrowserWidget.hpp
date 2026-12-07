/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2020-2025 Rosalie Wanders <rosalie@mailbox.org>
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef ROMBROWSERWIDGET_HPP
#define ROMBROWSERWIDGET_HPP

#include "Thread/RomSearcherThread.hpp"
#include "UserInterface/NoFocusDelegate.hpp"

#include "RomBrowserListViewWidget.hpp"
#include "RomBrowserGridViewWidget.hpp"
#include "RomBrowserLoadingWidget.hpp"
#include "RomBrowserEmptyWidget.hpp"
#include "RomBrowserItems.hpp"

#include <QSortFilterProxyModel>
#include <QActionGroup>
#include <QStandardItemModel>
#include <QStackedWidget>
#include <QGridLayout>
#include <QListWidget>
#include <QHeaderView>
#include <QTableView>
#include <QLineEdit>
#include <QAction>
#include <QString>
#include <QList>
#include <QMenu>
#include <QPair>
#include <QMap>

// forward declaration of internal struct
struct RomBrowserModelData;

namespace UserInterface
{
namespace Widget
{
class RomBrowserWidget : public QWidget
{
    Q_OBJECT

  public:
    RomBrowserWidget(QWidget *);
    ~RomBrowserWidget(void);

    void RefreshRomList(void);
    bool IsRefreshingRomList(void);
    void StopRefreshRomList(void);

    void ShowList(void);
    void ShowGrid(void);

    void SetGridViewUniformSizes(bool value);

    // Filters the games by name (the main window's search field).
    void SetSearchText(const QString& text);
    QString GetSearchText(void) const;

    // Name and Last Played, for the View menu.
    QMenu* GetSortMenu(void);

    // Restyles the list and grid for the application's light or dark.
    void RefreshTheme(void);

    QMap<QString, CoreRomSettings> GetModelData(void);

  protected:
    void changeEvent(QEvent* event) Q_DECL_OVERRIDE;

  private:
    QStackedWidget* stackedWidget = nullptr;
    Widget::RomBrowserEmptyWidget*    emptyWidget    = nullptr;
    Widget::RomBrowserLoadingWidget*  loadingWidget  = nullptr;

    Widget::RomBrowserListViewWidget* listViewWidget = nullptr;
    QStandardItemModel* listViewModel                = nullptr;
    RomBrowserSortProxy* listViewProxyModel          = nullptr;
    Widget::RomBrowserGridViewWidget* gridViewWidget = nullptr;
    QStandardItemModel* gridViewModel                = nullptr;
    RomBrowserSortProxy* gridViewProxyModel          = nullptr;

    QString searchText;
    // The theme the list and grid were last styled for.
    int styledDark = -1;

    QWidget* currentViewWidget = nullptr;

    QElapsedTimer romSearcherTimer;
    Thread::RomSearcherThread* romSearcherThread = nullptr;
  
    int listViewSortSection = 0;
    int listViewSortOrder = 0;

    QStringList columnNames;

    QMenu*   contextMenu;
    QAction* action_PlayGame;
    QAction* action_PlayGameWith;
    QAction* action_RefreshRomList;
    QAction* action_OpenRomDirectory;
    QAction* action_ChangeRomDirectory;
    QAction* action_RomInformation;
    QAction* action_EditGameSettings;
    QAction* action_EditGameInputSettings;
    QAction* action_EditCheats;
    QAction* action_ResetColumnSizes;
    QAction* action_SetCoverImage;
    QAction* action_RemoveCoverImage;
    QAction* action_ToggleFavorite;

    QMenu*   menu_PlayGameWithDisk;
    QMenu*   menu_PlayGameWithSlot;
    QMenu*   menu_Columns;
    QAction* action_ColumnsMenuEntry;

    QMenu*        menu_SortBy             = nullptr;
    QActionGroup* sortActionGroup         = nullptr;
    QAction*      action_SortByName       = nullptr;
    QAction*      action_SortByLastPlayed = nullptr;

    // The header's Row Height menu: three sizes; Ctrl+scroll over the list
    // steps between them (RomListDelegate's limits)
    QMenu*   menu_RowHeight         = nullptr;
    QAction* action_RowHeightCompact = nullptr;
    QAction* action_RowHeightDefault = nullptr;
    QAction* action_RowHeightRoomy   = nullptr;

    QString coversDirectory;

    QPair<QStandardItemModel*, QSortFilterProxyModel*> getCurrentModel(void);
    QAbstractItemView*  getCurrentModelView(void);
    bool getCurrentData(RomBrowserModelData& data);

    QString getCurrentRom(void);

    void addRomData(QString file, CoreRomType type, CoreRomHeader header, CoreRomSettings settings);

    QIcon getCurrentCover(QString file, CoreRomHeader header, CoreRomSettings settings, QString& coverFileName);

    // The item holding a row's RomBrowserModelData: the list's name column,
    // or the grid's only one.
    QStandardItem* dataItem(QStandardItemModel* model, int row);

    // Moves column settings saved by older layouts onto the current one:
    // the original nine columns, and the twelve of an earlier test build
    // that had a cartridge column in front.
    void migrateColumnSettings(void);
    // Moves a list still on the old default columns onto the new default.
    void applyColumnDefaults(void);
    void fixStarColumnWidth(void);
    // The list's rows this tall (within RomListDelegate's limits), saved.
    void setListRowHeight(int height);
    void applyStyleSheet(void);

    void toggleFavorite(const QString& md5);
    void sortListBy(int column, Qt::SortOrder order);
    void applyGridSort(void);
    void updateSortActions(void);
    void emitGameCount(void);

  protected:
    void timerEvent(QTimerEvent *event) Q_DECL_OVERRIDE;

  private slots:
    void on_DoubleClicked(const QModelIndex& index);
    void customContextMenuRequested(QPoint position);
    void generateColumnsMenu(void);
    void generatePlayWithDiskMenu(void);
    void generateStateMenu(void);

    void on_searchWidget_SearchTextChanged(const QString& text);

    void on_listViewWidget_clicked(const QModelIndex& index);
    void on_listViewWidget_sortIndicatorChanged(int logicalIndex, Qt::SortOrder sortOrder);
    void on_listViewWidget_sectionResized(int logicalIndex, int oldWidth, int newWidth);
    void on_listViewWidget_sectionMoved(int logicalIndex, int oldVisualIndex, int newVisualIndex);
    void on_listViewWidget_headerContextMenuRequested(QPoint position);
  
    void on_gridViewWidget_iconSizeChanged(const QSize& size);

    void on_ZoomIn(void);
    void on_ZoomOut(void);

    void on_RomBrowserThread_RomsFound(QList<RomSearcherThreadData> data, int index, int count);
    void on_RomBrowserThread_Finished(bool canceled);

    void on_Action_PlayGame(void);
    void on_Action_PlayGameWith(void);
    void on_Menu_PlayGameWithDisk(QAction* action);
    void on_Action_PlayGameWithSlot(int);
    void on_Action_RefreshRomList(void);
    void on_Action_OpenRomDirectory(void);
    void on_Action_ChangeRomDirectory(void);
    void on_Action_RomInformation(void);
    void on_Action_EditGameSettings(void);
    void on_Action_EditGameInputSettings(void);
    void on_Action_EditCheats(void);
    void on_Action_ResetColumnSizes(void);
    void on_Action_SetCoverImage(void);
    void on_Action_RemoveCoverImage(void);
    void on_Action_ToggleFavorite(void);

    void on_RomLibrary_Changed(const QString& md5);

  signals:
    void PlayGame(QString file);
    void PlayGameWith(CoreRomType type, QString file);
    void PlayGameWithDisk(QString cartridge, QString disk);
    void PlayGameWithSlot(QString file, int slot);
    void EditGameSettings(QString file);
    void EditGameInputSettings(QString file);
    void Cheats(QString file);
    void ChangeRomDirectory(void);
    void RomInformation(QString file);

    void FileDropped(QDropEvent* event);

    void RomListRefreshFinished(bool canceled);

    // The filter's text changed.
    void SearchTextChanged(const QString& text);
    // How many games the list shows (after the search) of how many it has.
    void GameCountChanged(int shown, int total);
};
} // namespace Widget
} // namespace UserInterface

#endif // ROMBROWSERWIDGET_HPP
