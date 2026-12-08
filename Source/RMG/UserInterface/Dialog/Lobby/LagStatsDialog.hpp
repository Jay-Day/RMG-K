#ifndef LAGSTATSDIALOG_HPP
#define LAGSTATSDIALOG_HPP

#ifdef NETPLAY

#include "LagStats.hpp"

#include <QDialog>
#include <QPointer>

#include <functional>

class QGridLayout;
class QLabel;
class QPushButton;
class QTimer;
class QWidget;

namespace UserInterface
{
namespace Dialog
{

class IconBadge;
class LobbyButton;

// The Lag Stats window: who is holding the rollback match up, and every
// player's numbers. It refreshes once a second while open.
//
// A top-level window of its own, like the lobby: its own taskbar button
// (grouped with RMG-K's other windows), minimized and stacked on its own, so
// it can stay open beside the game. It isn't the owner's child for that, so it
// takes the lobby's look itself and follows the owner's: it hides when the
// owner closes, and goes when the owner does.
class LagStatsDialog : public QDialog
{
    Q_OBJECT

  public:
    using ReportSource = std::function<LagReport(bool wholeMatch)>;
    LagStatsDialog(ReportSource source, QWidget* owner = nullptr);
    ~LagStatsDialog() override;

    // Shows the window where it was left, or brings it to the front.
    void showAndRaise(const QWidget* over);

  protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool eventFilter(QObject* watched, QEvent* event) override;

  private:
    void refresh();
    void showWindow(bool wholeMatch);
    void fillPlayers();
    void fillLinks();
    void applyTheme();
    void saveGeometrySetting();

    ReportSource m_source;
    QPointer<QWidget> m_owner;
    QString m_appliedStyleSheet;
    bool m_placed = false; // has a place on screen: saved, or given on first show
    LagReport m_report;
    bool m_wholeMatch = false;
    QPushButton* m_recentChip = nullptr;
    QPushButton* m_matchChip = nullptr;
    IconBadge* m_badge = nullptr;
    QLabel* m_headline = nullptr;
    QLabel* m_details = nullptr;
    QWidget* m_playersBox = nullptr;
    QGridLayout* m_players = nullptr;
    QWidget* m_linksBox = nullptr;
    QGridLayout* m_links = nullptr;
    QLabel* m_notes = nullptr;
    LobbyButton* m_copyButton = nullptr;
    QTimer* m_timer = nullptr;
};

} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // LAGSTATSDIALOG_HPP
