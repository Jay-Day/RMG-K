/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 * Copyright (C) 2020 Rosalie Wanders <rosalie@mailbox.org>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "KailleraPlaybackDialog.hpp"
#include "KailleraTableStyle.hpp"
#include "PlaybackTimeline.hpp"
#include "UserInterface/MainWindow.hpp"
#include "Utilities/KailleraExport/FfmpegEncoder.hpp"
#include "Utilities/KailleraExport/KrecParser.hpp"

#ifdef NETPLAY

#include <RMG-Core/Archive.hpp>
#include <RMG-Core/Directories.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Kaillera.hpp>
#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/Error.hpp>
#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/GameOptions.hpp>
#include <RMG-Core/SpeedFactor.hpp>

#include "n02_client.h"

#include "UserInterface/Dialog/Lobby/GameSettingsDialog.hpp"
#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"
#include "UserInterface/Dialog/Lobby/LobbyWidgets.hpp"
#include "UserInterface/Widget/RomBrowser/RomBrowserItems.hpp"

#include <QApplication>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QMessageBox>
#include <QDesktopServices>
#include <QUrl>
#include <QDir>
#include <QFileInfo>
#include <QFileDialog>
#include <QCoreApplication>
#include <QProgressBar>
#include <QRegularExpression>
#include <QNetworkAccessManager>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QEventLoop>
#include <QCryptographicHash>
#include <QFile>
#include <QStandardPaths>
#include <QLineEdit>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFrame>
#include <QCheckBox>
#include <QComboBox>
#include <QListView>
#include <QStringList>
#include <QInputDialog>
#include <QJsonDocument>
#include <QLocale>
#include <QMenu>
#include <QScrollBar>
#include <QHelpEvent>
#include <QStyledItemDelegate>
#include <QToolTip>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>

// the playback speeds offered, in percent
static constexpr int kPlaybackSpeeds[] = {25, 50, 75, 100, 150, 200, 300, 400};
// how far the back / forward buttons jump, in records (10 s)
static constexpr int kPlaybackJumpRecords = 600;
static constexpr int kBookmarkLabelMaxLength = 60;

namespace LobbyTheme = UserInterface::Dialog::LobbyTheme;
using UserInterface::Dialog::CartridgeTile;
using UserInterface::Dialog::ElidedLabel;
using UserInterface::Dialog::GameBadge;
using UserInterface::Dialog::GameSettingsCatalog;
using UserInterface::Dialog::IconButton;
using UserInterface::Dialog::LobbyBand;
using UserInterface::Dialog::LobbyButton;
using UserInterface::Dialog::SectionMarker;
using UserInterface::Dialog::ToggleSwitch;

static constexpr const char* kManagedFfmpegPackageName = "ffmpeg-8.1-essentials_build";
static constexpr const char* kManagedFfmpegArchiveName = "ffmpeg-8.1-essentials_build.7z";
static constexpr const char* kManagedFfmpegUrl =
    "https://github.com/GyanD/codexffmpeg/releases/download/8.1/ffmpeg-8.1-essentials_build.7z";
static constexpr const char* kManagedFfmpegSha256 =
    "9b299a21fc1ca36ac22e4911f8958404c228e4059583c4651743122a8d0a7e56";

static QString getKailleraRecordsDirectory()
{
    return QString::fromStdString(CoreGetKailleraRecordsDirectory());
}

// The Replays window is drawn in the main window's design language: the
// lobby's tokens, fonts and buttons, in the application's light or dark.
static const LobbyTheme::Tokens& playbackTokens()
{
    return LobbyTheme::appTokens();
}

static constexpr int kPlaybackRowHeight = 36;
static constexpr int kPlaybackHeaderHeight = 30;
// a medium lobby button's face: its 34 px less the 3 px lip under it
static constexpr int kPlaybackFaceHeight = 31;
// the lobby's panel headings (Open rooms, Players)
static constexpr int kPlaybackPanelHeaderHeight = 42;

// What the application's sheet (AppTheme) doesn't already draw the lobby's
// way: the two cards, the rules in them, and the recordings list, whose rows
// are painted by hand. Every window this one opens (export, message boxes,
// bookmark names) inherits it, so it styles nothing they'd want from the
// application's sheet: their buttons, fields and boxes look like every other
// window's.
static QString buildPlaybackStyleSheet()
{
    const LobbyTheme::Tokens& t = playbackTokens();
    const QString icons = t.dark ? QStringLiteral(":/icons/white/svg/") : QStringLiteral(":/icons/black/svg/");

    QString qss = QStringLiteral(R"(
        QLabel#KailleraPaneMeta { color: @muted; }
        QLabel#PlaybackCaption { color: @heading; }

        QFrame#KailleraPaneGameList, QFrame#PlaybackPlayerCard {
            background-color: @panel; border: 1px solid @line; border-radius: 10px;
        }
        QFrame#FieldRule { background-color: @line; max-height: 1px; min-height: 1px; border: none; }
        QTableWidget#KailleraSurface {
            background: transparent; border: none; border-radius: 0; outline: 0; gridline-color: transparent;
            color: @ink; selection-background-color: transparent; selection-color: @ink;
        }
        QTableWidget#KailleraSurface QHeaderView { background: transparent; border: none; }
        /* Under the card's heading: quiet column names on the card itself.
           2px of the height on top: the display font's capitals sit high in their line.
           A name runs to 4px short of its column's edge, where it's elided, as a
           cell's text ends; Qt keeps the sort arrow's room off the sorted one. */
        QTableWidget#KailleraSurface QHeaderView::section {
            background-color: transparent; color: @muted; border: none; border-bottom: 1px solid @line;
            padding: 2px 4px 0 8px;
        }
        QTableWidget#KailleraSurface QHeaderView::section:hover { color: @ink2; }
        QTableWidget#KailleraSurface QHeaderView::down-arrow {
            image: url(@iconsarrow-down-s-line.svg); width: 12px; height: 12px;
            subcontrol-origin: padding; subcontrol-position: center right; right: 2px;
        }
        QTableWidget#KailleraSurface QHeaderView::up-arrow {
            image: url(@iconsarrow-up-s-line.svg); width: 12px; height: 12px;
            subcontrol-origin: padding; subcontrol-position: center right; right: 2px;
        }
    )");

    const std::pair<const char*, QColor> colors[] = {
        // Longest names first, so @panel2 isn't half-replaced by @panel.
        // small display-font captions, as the lobby's: light uses full ink
        {"@heading", t.dark ? t.ink2 : t.ink},
        {"@panel", t.panel}, {"@line", t.line},
        {"@ink2", t.ink2}, {"@ink", t.ink}, {"@muted", t.muted},
    };
    qss.replace(QStringLiteral("@icons"), icons);
    for (const auto& [name, color] : colors)
    {
        qss.replace(QLatin1String(name), LobbyTheme::css(color));
    }
    return qss;
}

// Tooltip text as it is: the names in it come from a file or another player,
// and a tooltip would show anything that looks like HTML as rich text.
static QString plainToolTip(const QString& text)
{
    return Qt::mightBeRichText(text) ? text.toHtmlEscaped().prepend(QStringLiteral("<span>")).append(QStringLiteral("</span>")) : text;
}

// The recordings list, drawn as the main window's ROM list is: rules between
// rows, the accent's tint on the selection, the players and the game in ink
// and the rest quieter.
class PlaybackListDelegate final : public QStyledItemDelegate
{
  public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        const LobbyTheme::Tokens& t = playbackTokens();
        const QRect rect = option.rect;
        painter->save();
        if (option.state & QStyle::State_Selected)
        {
            painter->fillRect(rect, t.accentTint);
        }
        else if (option.state & QStyle::State_MouseOver)
        {
            painter->fillRect(rect, t.tint);
        }
        painter->fillRect(QRect(rect.left(), rect.bottom(), rect.width(), 1), t.line);

        const QFont font = cellFont(option, index.column());
        QColor color = t.ink2;
        switch (index.column())
        {
            case 1: // players
            case 2: // game
                color = t.ink;
                break;
            case 5: // file name
                color = t.muted;
                break;
            default:
                break;
        }
        const QRect area = rect.adjusted(8, 0, -8, -1);
        painter->setFont(font);
        painter->setPen(color);
        painter->drawText(area, Qt::AlignLeft | Qt::AlignVCenter,
                          QFontMetrics(font).elidedText(index.data(Qt::DisplayRole).toString(), Qt::ElideRight, area.width()));
        painter->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override
    {
        QSize size = QStyledItemDelegate::sizeHint(option, index);
        size.setHeight(kPlaybackRowHeight);
        return size;
    }

    // A cell's text as its tooltip, only where it's cut short.
    bool helpEvent(QHelpEvent* event, QAbstractItemView* view, const QStyleOptionViewItem& option,
                   const QModelIndex& index) override
    {
        if (event == nullptr || event->type() != QEvent::ToolTip || !index.isValid())
        {
            return QStyledItemDelegate::helpEvent(event, view, option, index);
        }
        const QString text = index.data(Qt::DisplayRole).toString();
        const QRect area = option.rect.adjusted(8, 0, -8, -1);
        if (!text.isEmpty() && QFontMetrics(cellFont(option, index.column())).horizontalAdvance(text) > area.width())
        {
            QToolTip::showText(event->globalPos(), plainToolTip(text), view->viewport(), option.rect);
        }
        else
        {
            QToolTip::hideText();
        }
        return true;
    }

  private:
    static QFont cellFont(const QStyleOptionViewItem& option, int column)
    {
        QFont font = option.font;
        font.setPixelSize(column == 5 ? 12 : 13); // the file name smaller
        if (column == 1) // the players
        {
            font.setWeight(QFont::DemiBold);
        }
        return font;
    }
};

// An ElidedLabel's text as its tooltip, only when it's cut short.
class ElidedToolTipFilter final : public QObject
{
  public:
    using QObject::QObject;

  protected:
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* label = qobject_cast<ElidedLabel*>(watched);
        if (label == nullptr || event->type() != QEvent::ToolTip)
        {
            return QObject::eventFilter(watched, event);
        }
        const QString text = label->text();
        if (!text.isEmpty() && QFontMetrics(label->font()).horizontalAdvance(text) > label->width())
        {
            QToolTip::showText(static_cast<QHelpEvent*>(event)->globalPos(), plainToolTip(text), label);
        }
        else
        {
            QToolTip::hideText();
        }
        return true;
    }
};

// running or paused (CoreIsEmulationRunning() is false while paused)
static bool emulationAlive()
{
    return CoreIsEmulationRunning() || CoreIsEmulationPaused();
}

// the selected recording's row, -1 for none: the selection, which
// accessibility tools can move without the current cell
static int selectedPlaybackRow(const QTableWidget* table)
{
    if (table == nullptr)
    {
        return -1;
    }
    const QList<QTableWidgetSelectionRange> ranges = table->selectedRanges();
    return ranges.isEmpty() ? table->currentRow() : ranges.first().topRow();
}

// A button of the Replays window and the windows it opens: the lobby's raised
// button, in the application's light or dark, its label centered on its icon.
static LobbyButton* makePlaybackButton(const QString& text, LobbyButton::Kind kind, const QString& iconName,
                                       QWidget* parent, LobbyButton::Size size = LobbyButton::Size::Medium)
{
    auto* button = new LobbyButton(text, kind, parent);
    button->setAppChrome(true);
    button->setButtonSize(size);
    if (!iconName.isEmpty())
    {
        button->setIconName(iconName);
    }
    return button;
}

// A small display-font caption ("SPEED", "JUMP TO"), as the lobby labels its
// fields: as tall as the buttons beside it, its capitals on their faces'
// middle (above the lip).
static QLabel* makePlaybackCaption(const QString& text, int buttonHeight, int lip, QWidget* parent)
{
    auto* label = new QLabel(text.toUpper(), parent);
    label->setObjectName("PlaybackCaption");
    const QFont font = LobbyTheme::pixelFont(11, 0.8);
    label->setFont(font);
    label->setFixedHeight(buttonHeight);
    // the display font's capitals sit high in its line box: room on top moves
    // the centered line down by half of it
    label->setContentsMargins(0, static_cast<int>(std::lround(2 * LobbyTheme::pixelTextDrop(font))), 0, lip);
    return label;
}

// The pieces of a window opened from Replays, as the lobby's dialogs build
// theirs (Create Room, the save data windows): a band with an icon and a
// display-font title over a muted line, rules between the parts, small
// capitals over each field, and Cancel then the main action at the right.
static QWidget* makePlaybackDialogHeader(QWidget* lead, const QString& title, const QString& subtitle, QWidget* parent)
{
    auto* header = new LobbyBand(parent);
    auto* layout = new QHBoxLayout(header);
    layout->setContentsMargins(18, 12, 18, 12);
    layout->setSpacing(12);
    lead->setParent(header);
    layout->addWidget(lead);
    auto* words = new QVBoxLayout();
    words->setSpacing(1);
    auto* titleLabel = new QLabel(title.toUpper(), header);
    titleLabel->setFont(LobbyTheme::pixelFont(15, 0.5));
    words->addWidget(titleLabel);
    auto* subtitleLabel = new ElidedLabel(LobbyTheme::Role::Muted, header);
    subtitleLabel->setText(subtitle.isEmpty() ? QStringLiteral("—") : subtitle);
    subtitleLabel->setFont(LobbyTheme::uiFont(11));
    subtitleLabel->installEventFilter(new ElidedToolTipFilter(subtitleLabel));
    words->addWidget(subtitleLabel);
    layout->addLayout(words, 1);
    return header;
}

static QFrame* makePlaybackRule(QWidget* parent)
{
    auto* rule = new QFrame(parent);
    rule->setObjectName("FieldRule");
    return rule;
}

static QLabel* makePlaybackFieldLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text.toUpper(), parent);
    QFont font = LobbyTheme::uiFont(10, QFont::DemiBold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
    label->setFont(font);
    label->setProperty("role", "muted");
    return label;
}

// The badge a window's band leads with: an icon on a tint of the accent, as
// the lobby's IconBadge, in the colors of the moment (it repaints with them).
class PlaybackBadge final : public QWidget
{
  public:
    PlaybackBadge(const QString& iconName, QWidget* parent) : QWidget(parent), m_iconName(iconName)
    {
        setFixedSize(42, 42);
    }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        const LobbyTheme::Tokens& t = playbackTokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        painter.setBrush(t.accentTint);
        painter.drawRoundedRect(QRectF(rect()), 10, 10);
        constexpr int side = 22;
        painter.drawPixmap(QPointF((width() - side) / 2.0, (height() - side) / 2.0),
                           LobbyTheme::icon(m_iconName, t.accentInk, side, devicePixelRatioF()));
    }

  private:
    QString m_iconName;
};

// A message box button's look from the application's sheet (AppTheme's
// "kind"). The box has polished its buttons already, so this re-polishes.
static void setMessageBoxButtonKind(QAbstractButton* button, const char* kind)
{
    if (button == nullptr)
    {
        return;
    }
    button->setProperty("kind", QString::fromLatin1(kind));
    button->style()->unpolish(button);
    button->style()->polish(button);
}

// The combo box's list as a plain list view, so the sheet's item rules apply.
static void configurePlaybackComboPopup(QComboBox* combo)
{
    if (combo == nullptr)
    {
        return;
    }

    auto* popupView = new QListView(combo);
    popupView->setUniformItemSizes(true);
    popupView->setEditTriggers(QAbstractItemView::NoEditTriggers);
    popupView->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    combo->setView(popupView);
}

static QString ensureMp4Extension(QString path)
{
    if (!path.endsWith(".mp4", Qt::CaseInsensitive))
    {
        path += ".mp4";
    }
    return path;
}

static QString pathFromFilesystem(const std::filesystem::path& path)
{
    return QString::fromStdString(path.string());
}

static std::filesystem::path managedFfmpegRootDirectory()
{
    return CoreGetUserDataDirectory() / "Tools" / "ffmpeg";
}

static QString managedFfmpegExecutablePath()
{
    return pathFromFilesystem(
        managedFfmpegRootDirectory() / kManagedFfmpegPackageName / "bin" / "ffmpeg.exe");
}

static bool isExecutableFile(const QString& path)
{
    const QFileInfo fileInfo(path);
    return fileInfo.exists() && fileInfo.isFile() && fileInfo.isExecutable();
}

static QString findPathFfmpeg()
{
    QString executable = QStandardPaths::findExecutable("ffmpeg");
    if (!executable.isEmpty())
    {
        return executable;
    }

#ifdef _WIN32
    executable = QStandardPaths::findExecutable("ffmpeg.exe");
    if (!executable.isEmpty())
    {
        return executable;
    }
#endif

    return {};
}

static bool validateFfmpegPath(const QString& path, QString* errorMessage = nullptr)
{
    std::string error;
    if (KailleraExport::CheckFfmpegExecutable(path.toStdString(), &error))
    {
        return true;
    }

    if (errorMessage != nullptr)
    {
        *errorMessage = QString::fromStdString(error);
    }
    return false;
}

static QString formatExportDuration(double totalSeconds)
{
    if (!(totalSeconds >= 0.0))
    {
        return "--:--";
    }

    const qint64 roundedSeconds = static_cast<qint64>(std::llround(totalSeconds));
    const qint64 hours = roundedSeconds / 3600;
    const qint64 minutes = (roundedSeconds / 60) % 60;
    const qint64 seconds = roundedSeconds % 60;

    if (hours > 0)
    {
        return QString("%1:%2:%3")
            .arg(hours)
            .arg(minutes, 2, 10, QChar('0'))
            .arg(seconds, 2, 10, QChar('0'));
    }

    return QString("%1:%2")
        .arg(minutes, 2, 10, QChar('0'))
        .arg(seconds, 2, 10, QChar('0'));
}

static QString summarizeExportLog(const QString& log)
{
    QString normalizedLog = log;
    normalizedLog.replace('\r', '\n');

    const QStringList lines = normalizedLog.split('\n', Qt::SkipEmptyParts);
    if (lines.isEmpty())
    {
        return {};
    }

    QStringList summaryLines;
    const qsizetype startIndex = std::max<qsizetype>(0, lines.size() - 12);
    for (qsizetype i = startIndex; i < lines.size(); ++i)
    {
        const QString line = lines.at(i).trimmed();
        if (!line.isEmpty())
        {
            summaryLines.append(line);
        }
    }

    return summaryLines.join('\n');
}

// The export's progress lines laid out as the lobby shows stats (Lag Stats):
// the first line as the heading, then each "Name: value" as a muted name
// beside its value. In the colors of the moment: it's rebuilt as it updates.
static QString exportSummaryHtml(const QString& summary)
{
    const LobbyTheme::Tokens& t = playbackTokens();
    QStringList lines = summary.split('\n');
    const QString heading = lines.isEmpty() ? QString() : lines.takeFirst();
    QString html = QStringLiteral("<div style=\"font-size:13px; font-weight:600; color:%1;\">%2</div>")
                       .arg(t.ink.name(), heading.toHtmlEscaped());
    html += QStringLiteral("<table cellspacing=\"0\" cellpadding=\"0\" style=\"margin-top:8px;\">");
    for (const QString& line : lines)
    {
        if (line.trimmed().isEmpty())
        {
            continue;
        }
        const int colon = line.indexOf(QStringLiteral(": "));
        const QString name = colon > 0 ? line.left(colon) : QString();
        const QString value = colon > 0 ? line.mid(colon + 2) : line;
        html += QStringLiteral("<tr><td style=\"color:%1; padding:0 16px 3px 0;\">%2</td>"
                               "<td style=\"color:%3; padding:0 0 3px 0;\">%4</td></tr>")
                    .arg(t.muted.name(), name.toHtmlEscaped(), t.ink.name(), value.toHtmlEscaped());
    }
    html += QStringLiteral("</table>");
    return html;
}

static bool isExportNoiseLine(const QString& line)
{
    return line.startsWith("[m64p] No version number") ||
           line == "[m64p] Input plugin does not contain VRU support.";
}

static QString normalizeStatusLine(QString line)
{
    line = line.trimmed();
    if (line.length() > 140)
    {
        line = line.left(137) + "...";
    }
    return line;
}

static constexpr double kExportCapturePhaseFraction = 0.95;
static constexpr double kExportFinalizingMaxFraction = 0.99;
static constexpr double kExportFinalizeEstimateRatio = 0.015;
static constexpr double kExportMinFinalizeSeconds = 1.5;
static constexpr double kExportMaxFinalizeSeconds = 5.0;

KailleraPlaybackDialog::KailleraPlaybackDialog(QWidget* parent)
    : QDialog(parent)
{
    setWindowIcon(QIcon(":Resource/Kaillera.svg"));
    setupUI();

    // Timer to detect playback ending naturally
    m_playbackTimer = new QTimer(this);
    connect(m_playbackTimer, &QTimer::timeout, this, &KailleraPlaybackDialog::onPlaybackTimer);
    m_playbackTimer->start(50);
}

KailleraPlaybackDialog::~KailleraPlaybackDialog()
{
    if (m_playbackTimer)
    {
        m_playbackTimer->stop();
    }

    if (m_exportProcess != nullptr)
    {
        m_exportProcess->disconnect(this);
        m_exportProcess->kill();
        m_exportProcess->waitForFinished(1000);
    }
}

void KailleraPlaybackDialog::setupUI()
{
    setWindowTitle(tr("Replays"));
    setMinimumSize(560, 460);
    resize(860, 600);
    setObjectName("KailleraPlaybackDialog");
    applyPlaybackTheme();

    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(14, 14, 14, 14);
    mainLayout->setSpacing(12);

    // The recordings, on a card headed as the lobby's lists are (Open rooms):
    // a marker, the name in the display font, the count, the tools at the right
    auto* tablePane = new QFrame(this);
    tablePane->setObjectName("KailleraPaneGameList");
    auto* tablePaneLayout = new QVBoxLayout(tablePane);
    tablePaneLayout->setContentsMargins(1, 1, 1, 1);
    tablePaneLayout->setSpacing(0);

    auto* listHeader = new QWidget(tablePane);
    listHeader->setFixedHeight(kPlaybackPanelHeaderHeight);
    auto* listHead = new QHBoxLayout(listHeader);
    listHead->setContentsMargins(12, 0, 8, 0);
    listHead->setSpacing(6);
    listHead->addWidget(new SectionMarker(SectionMarker::Kind::Plain, listHeader));
    listHead->addWidget(UserInterface::Dialog::makeSectionLabel(tr("Replays"), listHeader));
    m_countLabel = new QLabel(listHeader);
    m_countLabel->setFont(LobbyTheme::uiFont(11, QFont::Bold));
    m_countLabel->setProperty("role", "muted");
    listHead->addWidget(m_countLabel);
    listHead->addStretch(1);
    auto* refreshButton = new IconButton(QStringLiteral(":/icons/white/svg/refresh-line.svg"), 26, listHeader);
    refreshButton->setToolTip(tr("Refresh"));
    refreshButton->setAccessibleName(tr("Refresh"));
    m_btnPBRefresh = refreshButton;
    listHead->addWidget(refreshButton);
    tablePaneLayout->addWidget(listHeader);
    tablePaneLayout->addWidget(makePlaybackRule(tablePane));

    // Recordings table
    m_playbackTable = new QTableWidget(0, 6, tablePane);
    m_playbackTable->setObjectName("KailleraSurface");
    m_playbackTable->setProperty("playbackList", true);
    // the column names end in an ellipsis where a column is too narrow, as the ROM list's do
    m_playbackTable->setHorizontalHeader(new UserInterface::Widget::LobbyListHeader(m_playbackTable));
    // the column names in the display font's capitals, as the ROM list has them
    QStringList headerLabels;
    for (const QString& label : {tr("Date"), tr("Players"), tr("Game"), tr("Duration"), tr("Size"), tr("Filename")})
    {
        headerLabels << label.toUpper();
    }
    m_playbackTable->setHorizontalHeaderLabels(headerLabels);
    m_playbackTable->horizontalHeader()->setStretchLastSection(true);
    m_playbackTable->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_playbackTable->horizontalHeader()->setFixedHeight(kPlaybackHeaderHeight);
    m_playbackTable->horizontalHeader()->setFont(LobbyTheme::pixelFont(11, 1.0));
    m_playbackTable->horizontalHeader()->setHighlightSections(false);
    m_playbackTable->verticalHeader()->setVisible(false);
    m_playbackTable->verticalHeader()->setDefaultSectionSize(kPlaybackRowHeight);
    m_playbackTable->setShowGrid(false);
    m_playbackTable->setWordWrap(false);
    m_playbackTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_playbackTable->setSelectionMode(QAbstractItemView::SingleSelection);
    m_playbackTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_playbackTable->setSortingEnabled(true);
    m_playbackTable->horizontalHeader()->setMinimumSectionSize(16);
    // wide enough for the capitals of the column names
    m_playbackTable->setColumnWidth(0, 112);
    m_playbackTable->setColumnWidth(1, 160);
    m_playbackTable->setColumnWidth(2, 150);
    m_playbackTable->setColumnWidth(3, 92);
    m_playbackTable->setColumnWidth(4, 72);
    applyNoAccentStyle(m_playbackTable);
    // the rows drawn by hand, in place of the plain no-accent delegate
    QAbstractItemDelegate* plainDelegate = m_playbackTable->itemDelegate();
    m_playbackTable->setItemDelegate(new PlaybackListDelegate(m_playbackTable));
    delete plainDelegate;
    m_playbackTable->setMouseTracking(true);
    installHeaderDoubleClickSortToggle(m_playbackTable);
    connect(m_playbackTable, &QTableWidget::cellDoubleClicked, this, &KailleraPlaybackDialog::onPlaybackDoubleClicked);
    connect(m_playbackTable, &QTableWidget::itemSelectionChanged, this, &KailleraPlaybackDialog::onPlaybackSelectionChanged);
    tablePaneLayout->addWidget(m_playbackTable);
    mainLayout->addWidget(tablePane, 1);

    // What an empty list says, as the lobby's empty lists do: a heading in
    // the display font and a muted line under it, near the top
    m_emptyNote = new QWidget(m_playbackTable->viewport());
    m_emptyNote->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto* noteLayout = new QVBoxLayout(m_emptyNote);
    noteLayout->setContentsMargins(16, 28, 16, 16);
    noteLayout->setSpacing(5);
    auto* noteTitle = new QLabel(tr("No replays yet").toUpper(), m_emptyNote);
    noteTitle->setFont(LobbyTheme::pixelFont(11, 0.6));
    noteTitle->setAlignment(Qt::AlignCenter);
    noteTitle->setWordWrap(true);
    noteTitle->setProperty("role", "heading");
    noteLayout->addWidget(noteTitle);
    auto* noteBody = new QLabel(tr("Netplay matches you play with Record session on show up here."), m_emptyNote);
    noteBody->setFont(LobbyTheme::uiFont(12));
    noteBody->setAlignment(Qt::AlignCenter);
    noteBody->setWordWrap(true);
    noteBody->setProperty("role", "muted");
    noteLayout->addWidget(noteBody);
    auto* viewportLayout = new QVBoxLayout(m_playbackTable->viewport());
    viewportLayout->setContentsMargins(0, 0, 0, 0);
    viewportLayout->addWidget(m_emptyNote);
    viewportLayout->addStretch(1);
    m_emptyNote->hide();

    // The recording the timeline is for (the one playing, else the one
    // selected) and its controls, on a card of their own as the lobby's room
    // has its session and its actions
    auto* playerCard = new QFrame(this);
    playerCard->setObjectName("PlaybackPlayerCard");
    auto* playerLayout = new QVBoxLayout(playerCard);
    playerLayout->setContentsMargins(14, 12, 14, 12);
    playerLayout->setSpacing(10);

    auto* nowRow = new QHBoxLayout();
    nowRow->setSpacing(10);
    m_gameBadge = new GameBadge(34, playerCard);
    nowRow->addWidget(m_gameBadge);
    auto* nowWords = new QVBoxLayout();
    nowWords->setSpacing(2);
    m_titleLabel = new ElidedLabel(LobbyTheme::Role::Ink, playerCard);
    m_titleLabel->setFont(LobbyTheme::uiFont(13, QFont::DemiBold));
    nowWords->addWidget(m_titleLabel);
    m_subtitleLabel = new ElidedLabel(LobbyTheme::Role::Muted, playerCard);
    m_subtitleLabel->setFont(LobbyTheme::uiFont(11));
    nowWords->addWidget(m_subtitleLabel);
    // the players and the game in full, when they're cut short
    auto* elidedToolTips = new ElidedToolTipFilter(this);
    m_titleLabel->installEventFilter(elidedToolTips);
    m_subtitleLabel->installEventFilter(elidedToolTips);
    nowRow->addLayout(nowWords, 1);
    // Where the playback is (time first, the frames it comes from after),
    // where a drag would jump, or the selected recording's length
    m_frameLabel = new QLabel("", playerCard);
    m_frameLabel->setObjectName("KailleraPaneMeta");
    m_frameLabel->setFont(LobbyTheme::uiFont(12));
    m_frameLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    nowRow->addWidget(m_frameLabel);
    playerLayout->addLayout(nowRow);

    // The selected or playing recording's timeline: click or drag to jump
    m_timeline = new PlaybackTimeline(playerCard);
    connect(m_timeline, &PlaybackTimeline::seekRequested, this, &KailleraPlaybackDialog::seekTo);
    connect(m_timeline, &PlaybackTimeline::dragPreview, this, [this](int record) {
        m_frameLabel->setText(tr("Jump to %1").arg(PlaybackTimeText(record)));
    });
    playerLayout->addWidget(m_timeline);

    // Playback controls: the lobby's buttons, each with its icon
    auto* btnLayout = new QHBoxLayout();
    btnLayout->setSpacing(8);
    m_btnPlay = makePlaybackButton(tr("Play"), LobbyButton::Kind::Primary, QStringLiteral("header-play"), playerCard);
    m_btnPause = makePlaybackButton(tr("Pause"), LobbyButton::Kind::Secondary, QStringLiteral("header-pause"), playerCard);
    m_btnBack = makePlaybackButton(tr("« 10s"), LobbyButton::Kind::Secondary, QString(), playerCard);
    m_btnForward = makePlaybackButton(tr("10s »"), LobbyButton::Kind::Secondary, QString(), playerCard);
    m_btnStepForward = makePlaybackButton(tr("Step"), LobbyButton::Kind::Secondary,
                                          QStringLiteral(":/icons/white/svg/arrow-bar-right-line.svg"), playerCard);
    m_btnStop = makePlaybackButton(tr("Stop"), LobbyButton::Kind::Secondary, QStringLiteral("stop-circle-line"), playerCard);
    m_btnAddBookmark = makePlaybackButton(tr("Add Bookmark"), LobbyButton::Kind::Secondary, QStringLiteral("add-line"),
                                          playerCard);
    // what deletes a file is drawn as the lobby draws Leave Room
    m_btnPBDelete = makePlaybackButton(tr("Delete"), LobbyButton::Kind::Danger,
                                       QStringLiteral(":/icons/white/svg/delete-bin-line.svg"), this);
    m_btnExport = makePlaybackButton(tr("Export MP4"), LobbyButton::Kind::Secondary,
                                     QStringLiteral(":/icons/white/svg/clapperboard-line.svg"), this);
    m_btnOpenFolder = makePlaybackButton(tr("Open Folder"), LobbyButton::Kind::Secondary,
                                         QStringLiteral(":/icons/white/svg/folder-open-line.svg"), this);

    m_btnBack->setAccessibleName(tr("Jump back 10 seconds"));
    m_btnForward->setAccessibleName(tr("Jump forward 10 seconds"));
    m_btnStepForward->setToolTip(tr("Advance one frame"));

    m_speedLabel = makePlaybackCaption(tr("Speed"), kPlaybackFaceHeight + 3, 3, playerCard);
    m_speedCombo = new QComboBox(playerCard);
    for (int speed : kPlaybackSpeeds)
    {
        m_speedCombo->addItem(QString("%1%").arg(speed), speed);
    }
    m_speedCombo->setCurrentIndex(m_speedCombo->findData(m_speed));
    // (no tooltip: the Speed caption beside it says what it is)
    m_speedCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    m_speedCombo->setCursor(Qt::PointingHandCursor);
    m_speedLabel->setBuddy(m_speedCombo);
    configurePlaybackComboPopup(m_speedCombo);
    connect(m_speedCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
            &KailleraPlaybackDialog::onPlaybackSpeedChanged);
    // as tall as the buttons' faces and level with them (their lip hangs below)
    m_speedCombo->setFixedHeight(kPlaybackFaceHeight);

    connect(m_btnPlay, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackPlay);
    connect(m_btnPause, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackPause);
    connect(m_btnStepForward, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackStepForward);
    connect(m_btnBack, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackBack);
    connect(m_btnForward, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackForward);
    connect(m_btnAddBookmark, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackAddBookmark);
    connect(m_btnStop, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackStop);
    connect(m_btnPBDelete, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackDelete);
    connect(m_btnPBRefresh, &QAbstractButton::clicked, this, &KailleraPlaybackDialog::onPlaybackRefresh);
    connect(m_btnExport, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackExport);
    connect(m_btnOpenFolder, &QPushButton::clicked, this, &KailleraPlaybackDialog::onPlaybackOpenFolder);

    btnLayout->addWidget(m_btnPlay);
    btnLayout->addWidget(m_btnPause);
    btnLayout->addWidget(m_btnBack);
    btnLayout->addWidget(m_btnForward);
    btnLayout->addWidget(m_btnStepForward);
    btnLayout->addWidget(m_btnStop);
    btnLayout->addStretch();
    btnLayout->addWidget(m_speedLabel);
    btnLayout->addWidget(m_speedCombo, 0, Qt::AlignTop);
    btnLayout->addWidget(m_btnAddBookmark);
    playerLayout->addLayout(btnLayout);

    // The recording's bookmarks (ranked replays mark each game): one button
    // each, scrolling sideways when there are many
    m_bookmarkRow = new QWidget();
    m_bookmarkLayout = new QHBoxLayout(m_bookmarkRow);
    m_bookmarkLayout->setContentsMargins(0, 0, 0, 0);
    m_bookmarkLayout->setSpacing(6);
    m_bookmarkScroll = new QScrollArea(playerCard);
    m_bookmarkScroll->setWidget(m_bookmarkRow);
    m_bookmarkScroll->setWidgetResizable(true);
    m_bookmarkScroll->setFrameShape(QFrame::NoFrame);
    m_bookmarkScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_bookmarkScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_bookmarkScroll->viewport()->setAutoFillBackground(false);
    m_bookmarkRow->setAutoFillBackground(false);
    m_bookmarkScroll->hide();
    playerLayout->addWidget(m_bookmarkScroll);
    mainLayout->addWidget(playerCard);

    // What's done with the selected recording at the left, the window's own
    // at the right
    auto* bottomLayout = new QHBoxLayout();
    bottomLayout->setSpacing(8);
    bottomLayout->addWidget(m_btnPBDelete);
    bottomLayout->addWidget(m_btnExport);
    bottomLayout->addStretch();
    bottomLayout->addWidget(m_btnOpenFolder);
    auto* btnClose = makePlaybackButton(tr("Close"), LobbyButton::Kind::Secondary, QString(), this);
    connect(btnClose, &QPushButton::clicked, this, &QDialog::reject);
    bottomLayout->addWidget(btnClose);
    mainLayout->addLayout(bottomLayout);

    // Populate on creation
    populatePlaybackList();
    updatePlaybackControls();
    refreshBookmarks();
}

int KailleraPlaybackDialog::rowForRecording(const QString& krecPath) const
{
    if (m_playbackTable == nullptr || krecPath.isEmpty())
    {
        return -1;
    }
    const QString fileName = QFileInfo(krecPath).fileName();
    for (int row = 0; row < m_playbackTable->rowCount(); row++)
    {
        const QTableWidgetItem* item = m_playbackTable->item(row, 5);
        if (item != nullptr && item->text() == fileName)
        {
            return row;
        }
    }
    return -1;
}

void KailleraPlaybackDialog::updateNowShowing()
{
    if (m_titleLabel == nullptr)
    {
        return;
    }

    const QString path = timelineRecordingPath();
    if (path.isEmpty())
    {
        m_gameBadge->hide();
        m_titleLabel->setLead(QString());
        m_titleLabel->setText(tr("No replay selected"));
        m_titleLabel->setRole(LobbyTheme::Role::Muted);
        m_subtitleLabel->setText(m_playbackTable != nullptr && m_playbackTable->rowCount() > 0
                                     ? tr("Double-click one to watch it.")
                                     : QString());
        m_subtitleLabel->setRole(LobbyTheme::Role::Faint);
        return;
    }

    // the players, and the game under them; a recording that's left the list
    // (deleted while it plays) by its file's name
    const int row = rowForRecording(path);
    const auto text = [this, row](int column) {
        const QTableWidgetItem* item = row >= 0 ? m_playbackTable->item(row, column) : nullptr;
        return item != nullptr ? item->text() : QString();
    };
    const QString players = text(1);
    const QString game = text(2);
    m_gameBadge->setVisible(!game.isEmpty());
    m_gameBadge->setGame(game);
    m_titleLabel->setLead(QString());
    m_titleLabel->setText(players.isEmpty() || players == QLatin1String("?") ? QFileInfo(path).completeBaseName() : players);
    m_titleLabel->setRole(LobbyTheme::Role::Ink);
    m_subtitleLabel->setText(game);
    m_subtitleLabel->setRole(LobbyTheme::Role::Muted);
}

void KailleraPlaybackDialog::updateListState()
{
    if (m_playbackTable == nullptr)
    {
        return;
    }

    const int rows = m_playbackTable->rowCount();
    if (m_countLabel != nullptr)
    {
        m_countLabel->setText(QString::number(rows));
    }
    if (m_emptyNote != nullptr)
    {
        m_emptyNote->setVisible(rows == 0);
    }

    // what needs a recording picked waits for one (Export also for the one
    // already exporting)
    const bool selected = selectedPlaybackRow(m_playbackTable) >= 0;
    if (m_btnPlay != nullptr)
    {
        m_btnPlay->setEnabled(selected);
    }
    if (m_btnPBDelete != nullptr)
    {
        m_btnPBDelete->setEnabled(selected);
    }
    if (m_btnExport != nullptr)
    {
        m_btnExport->setEnabled(selected && m_exportProcess == nullptr);
    }
}

void KailleraPlaybackDialog::applyPlaybackTheme()
{
    // the painted parts (buttons, rows, timeline) read the tokens as they
    // paint; the sheet is rebuilt when the application turns light or dark,
    // or the color scheme changes
    const int key = LobbyTheme::styleKey(LobbyTheme::appIsDark());
    if (key == m_styledDark)
    {
        return;
    }
    m_styledDark = key;
    setStyleSheet(buildPlaybackStyleSheet());
    update();
}

void KailleraPlaybackDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    if (event->type() == QEvent::PaletteChange || event->type() == QEvent::ApplicationPaletteChange)
    {
        applyPlaybackTheme();
    }
}

void KailleraPlaybackDialog::onPlaybackTimer()
{
    // Drive the KSSDFA state machine so that KSSDFA_START_GAME (set by
    // player_play) transitions to state 1->2 and fires gameCallback,
    // which ultimately starts emulation.
    n02::processStateMachineStep();

    // A jump back replays from the start once the old session is gone.
    if (m_restartSeekTarget >= 0 && !m_playbackWasActive && !n02::isPlaybackActive() &&
        !emulationAlive())
    {
        const int target = m_restartSeekTarget;
        m_restartSeekTarget = -1;
        startPlayback(m_activeRecordingPath);
        if (m_playbackWasActive)
        {
            m_seekTarget = target;
        }
        else
        {
            m_seekPause = false;
            m_activeRecordingPath.clear();
            refreshBookmarks();
        }
    }

    const bool running = n02::isPlaybackActive() && emulationAlive();

    // the speed picked here, on each emulation (the core puts its own back
    // when a playback stops); later changes from the main window are kept
    if (running && !m_speedApplied)
    {
        m_speedApplied = true;
        if (CoreGetSpeedFactor() != m_speed)
        {
            CoreSetSpeedFactor(m_speed);
        }
    }
    else if (running && CoreGetSpeedFactor() != m_speed)
    {
        m_speed = CoreGetSpeedFactor();
        syncSpeedCombo();
    }

    // Seeking: the core fast-forwards to the target record and stops there; a
    // seek it no longer runs either arrived or can't start
    if (m_seekTarget >= 0 && running && !CoreIsPlaybackSeeking() &&
        !CoreStartPlaybackSeek(m_seekTarget, m_seekPause))
    {
        if (m_seekPause && !CoreIsEmulationPaused())
        {
            CorePauseEmulation(); // a jump to where playback already was
        }
        m_seekTarget = -1;
        m_seekPause = false;
    }

    // pauses from the main window (menu, hotkey) show here too
    if (running && !m_stepping && CoreIsEmulationPaused() != m_isPaused)
    {
        m_isPaused = !m_isPaused;
        updatePlaybackControls();
    }

    if (n02::isPlaybackActive())
    {
        m_playbackTotal = n02::playbackGetTotalFrames();
    }

    // Update frame counter display
    if (m_frameLabel && m_timeline != nullptr && m_timeline->isDragging())
    {
        // showing where the drag would jump
    }
    else if (n02::isPlaybackActive() && m_frameLabel)
    {
        const int cur = n02::playbackGetCurrentFrame();
        const int total = n02::playbackGetTotalFrames();
        // time first, the frames it comes from in parentheses
        QString text = tr("%1 / %2  (frame %3 / %4)").arg(PlaybackTimeText(cur), PlaybackTimeText(total))
            .arg(QLocale().toString(cur), QLocale().toString(total));
        if (m_seekTarget >= 0)
        {
            const int span = m_seekTarget - m_seekFrom;
            text += tr("  —  jumping (%1%)").arg(
                span > 0 ? std::clamp((cur - m_seekFrom) * 100 / span, 0, 100) : 100);
        }
        m_frameLabel->setText(text);
    }
    else if (m_frameLabel && m_restartSeekTarget >= 0)
    {
        m_frameLabel->setText(tr("Jumping back to %1...").arg(PlaybackTimeText(m_restartSeekTarget)));
    }
    else if (m_frameLabel)
    {
        // stopped: how long the selected recording runs
        const int frames = m_playbackWasActive ? 0 : selectedRecordingFrames();
        m_frameLabel->setText(frames > 0 ? PlaybackTimeText(frames) : QString());
    }
    updateTimeline();

    if (m_exportProcess != nullptr && m_exportProgressDialog != nullptr)
    {
        updateExportProgressDialog();
    }

    // Detect playback ending naturally (recording ran out).
    if (m_playbackWasActive && !n02::isPlaybackActive())
    {
        finishSeek();
        m_seekPause = false;
        m_playbackWasActive = false;
        m_isPaused = false;
        m_activeRecordingPath.clear();
        CoreMarkKailleraGameInactive();
        CoreStopEmulation();
        updatePlaybackControls();
        refreshBookmarks();
    }
}

void KailleraPlaybackDialog::updatePlaybackControls()
{
    // a jump back keeps the controls while the playback restarts
    const bool playbackSessionOpen = m_playbackWasActive || n02::isPlaybackActive() || m_restartSeekTarget >= 0;

    if (m_btnPlay != nullptr)
    {
        m_btnPlay->setVisible(!playbackSessionOpen);
    }

    if (m_btnPause != nullptr)
    {
        m_btnPause->setVisible(playbackSessionOpen);
        m_btnPause->setText(m_isPaused ? tr("Play") : tr("Pause"));
        if (auto* lobbyButton = qobject_cast<LobbyButton*>(m_btnPause))
        {
            lobbyButton->setIconName(m_isPaused ? QStringLiteral("header-play") : QStringLiteral("header-pause"));
            // paused, going on is the thing to do: Play's own look
            lobbyButton->setKind(m_isPaused ? LobbyButton::Kind::Primary : LobbyButton::Kind::Secondary);
        }
    }

    for (QPushButton* button : {m_btnStepForward, m_btnBack, m_btnForward, m_btnStop, m_btnAddBookmark})
    {
        if (button != nullptr)
        {
            button->setVisible(playbackSessionOpen);
        }
    }
}

void KailleraPlaybackDialog::populatePlaybackList()
{
    if (!m_playbackTable) return;

    m_playbackTable->setSortingEnabled(false);
    m_playbackTable->setRowCount(0);

    const QString recordsPath = getKailleraRecordsDirectory();
    QDir recordsDir(recordsPath);
    if (!recordsDir.exists())
    {
        QDir().mkpath(recordsPath);
        m_playbackTable->setSortingEnabled(true);
        updateListState();
        updateNowShowing();
        return;
    }

    QStringList filters;
    filters << "*.krec";
    QFileInfoList files = recordsDir.entryInfoList(filters, QDir::Files, QDir::Name | QDir::Reversed);

    for (const QFileInfo& fi : files)
    {
        // a wide path: player names in file names can be in any script
        std::ifstream file(std::filesystem::path(fi.absoluteFilePath().toStdU32String()), std::ios::binary | std::ios::ate);
        if (!file.is_open()) continue;

        std::streamsize len = file.tellg();
        if (len < 272)
        {
            file.close();
            continue;
        }

        file.seekg(0, std::ios::beg);
        char* filebuf = (char*)malloc((size_t)len + 1);
        if (!filebuf) { file.close(); continue; }
        file.read(filebuf, len);
        file.close();

        char VER[5];
        memcpy(VER, filebuf, 4);
        VER[4] = 0;
        bool isKRC1 = (strcmp(VER, "KRC1") == 0);
        if (strcmp(VER, "KRC0") != 0 && !isKRC1)
        {
            free(filebuf);
            continue;
        }

        size_t headerSize = isKRC1 ? 400 : 272;
        if ((size_t)len < headerSize)
        {
            free(filebuf);
            continue;
        }

        // Parse game name (offset 132, 128 bytes)
        char gameName[129];
        memcpy(gameName, filebuf + 132, 128);
        gameName[128] = 0;

        // Parse timestamp, player number, numplayers (offset 260)
        int32_t timestamp = 0;
        memcpy(&timestamp, filebuf + 260, 4);
        int32_t recPlayerNo = 0;
        memcpy(&recPlayerNo, filebuf + 264, 4);
        int32_t recNumPlayers = 0;
        memcpy(&recNumPlayers, filebuf + 268, 4);

        // Column 0: Date
        QString dateStr;
        {
            bool parsed = false;
            QByteArray fn = fi.fileName().toUtf8();
            if (!isKRC1 && fn.size() > 13)
            {
                bool allDigits = true;
                for (int d = 0; d < 12; d++)
                {
                    if (!isdigit((unsigned char)fn[d])) { allDigits = false; break; }
                }
                if (allDigits)
                {
                    // YYMMDDHHMMSS format
                    dateStr = QString("%1/%2/%3 %4:%5")
                        .arg(QString::fromUtf8(fn.mid(0, 2)))
                        .arg(QString::fromUtf8(fn.mid(2, 2)))
                        .arg(QString::fromUtf8(fn.mid(4, 2)))
                        .arg(QString::fromUtf8(fn.mid(6, 2)))
                        .arg(QString::fromUtf8(fn.mid(8, 2)));
                    parsed = true;
                }
            }
            if (!parsed)
            {
                time_t t = (time_t)timestamp;
                tm* lt = localtime(&t);
                if (lt)
                {
                    char buf[32];
                    snprintf(buf, sizeof(buf), "%02d/%02d/%02d %02d:%02d",
                             lt->tm_year % 100, lt->tm_mon + 1, lt->tm_mday,
                             lt->tm_hour, lt->tm_min);
                    dateStr = QString::fromUtf8(buf);
                }
                else
                {
                    dateStr = "?";
                }
            }
        }

        // Column 1: Players
        QString playersStr;
        {
            if (isKRC1)
            {
                QStringList names;
                for (int p = 0; p < recNumPlayers && p < 4; p++)
                {
                    char name[33];
                    memcpy(name, filebuf + 272 + p * 32, 32);
                    name[32] = 0;
                    if (name[0] != 0)
                        names.append(QString::fromUtf8(name));
                }
                playersStr = names.isEmpty() ? "?" : names.join(", ");
            }
            else
            {
                // KRC0: try to parse player names from filename
                QByteArray fn = fi.fileName().toUtf8();
                int nameStart = 0;
                if (fn.size() > 13)
                {
                    bool allDigits = true;
                    for (int d = 0; d < 12; d++)
                    {
                        if (!isdigit((unsigned char)fn[d])) { allDigits = false; break; }
                    }
                    if (allDigits && fn[12] == '-') nameStart = 13;
                }
                if (nameStart > 0)
                {
                    int extIdx = fn.indexOf(".krec");
                    if (extIdx < 0) extIdx = fn.size();
                    // Find last dash before extension — that separates players from game
                    int lastDash = -1;
                    for (int s = nameStart; s < extIdx; s++)
                    {
                        if (fn[s] == '-') lastDash = s;
                    }
                    if (lastDash > nameStart)
                    {
                        QByteArray playerPart = fn.mid(nameStart, lastDash - nameStart);
                        playersStr = QString::fromUtf8(playerPart).replace('-', ", ");
                    }
                    else
                    {
                        playersStr = "?";
                    }
                }
                else
                {
                    playersStr = "?";
                }
            }
        }

        // Column 3: Duration — count 0x12 records
        int frames = 0;
        QStringList gameLabels;
        {
            char* scan = filebuf + headerSize;
            char* scanEnd = filebuf + len;
            while (scan + 1 < scanEnd)
            {
                unsigned char type = (unsigned char)*scan++;
                if (type == 0x12)
                {
                    if (scan + 2 > scanEnd) break;
                    unsigned short rlen = *(unsigned short*)scan;
                    scan += 2;
                    if (rlen > 0)
                    {
                        if (scan + rlen > scanEnd) break;
                        scan += rlen;
                    }
                    frames++;
                }
                else if (type == 0x14)
                {
                    while (scan < scanEnd && *scan != 0) scan++;
                    if (scan < scanEnd) scan++;
                    scan += 4;
                }
                else if (type == 0x08)
                {
                    while (scan < scanEnd && *scan != 0) scan++;
                    if (scan < scanEnd) scan++;
                    while (scan < scanEnd && *scan != 0) scan++;
                    if (scan < scanEnd) scan++;
                }
                else if (type == n02::KREC_CONTROLLERS_RECORD)
                {
                    // The match's controllers, after the records below.
                    if (scan + 4 > scanEnd) break;
                    unsigned int slen = *(unsigned int*)scan;
                    scan += 4;
                    if ((size_t)(scanEnd - scan) < slen) break;
                    scan += slen;
                }
                else if (type == n02::KREC_SAVE_DATA_RECORD || type == n02::KREC_GAME_OPTIONS_RECORD ||
                         type == n02::KREC_ROM_SETTINGS_RECORD || type == n02::KREC_GAME_FIXES_RECORD ||
                         type == n02::KREC_CHEATS_RECORD || type == n02::KREC_JOIN_STATE_RECORD)
                {
                    // The match's starting save, game options, host's ROM
                    // settings, game fixes and host's cheats, right after
                    // the header, and a late joiner's state.
                    if (scan + 4 > scanEnd) break;
                    unsigned int slen = *(unsigned int*)scan;
                    scan += 4;
                    if ((size_t)(scanEnd - scan) < slen) break;
                    CoreNetplayGameOptions gameOptions;
                    if (type == n02::KREC_GAME_OPTIONS_RECORD &&
                        CoreDeserializeNetplayGameOptions(std::string(scan, slen), gameOptions))
                    {
                        for (const CoreNetplayGameOption& option : gameOptions.Options)
                            gameLabels << GameSettingsCatalog::markedName(QString::fromStdString(option.Id),
                                                                  QString::fromStdString(option.Label));
                    }
                    std::vector<CoreCheat> cheats;
                    if (type == n02::KREC_CHEATS_RECORD &&
                        CoreDeserializeReplayCheats(std::string(scan, slen), cheats))
                    {
                        // a few names, cut short: a host can turn on any number of them
                        constexpr size_t maxNames = 3;
                        constexpr int maxNameLength = 40;
                        for (size_t i = 0; i < std::min(cheats.size(), maxNames); i++)
                        {
                            QString name = QString::fromStdString(cheats[i].Name).split('\\').last();
                            if (name.size() > maxNameLength)
                                name = name.left(maxNameLength - 1) + QChar(0x2026);
                            gameLabels << name;
                        }
                        if (cheats.size() > maxNames)
                            gameLabels << tr("+%1 more").arg(cheats.size() - maxNames);
                    }
                    scan += slen;
                }
                else
                {
                    break;
                }
            }
        }
        int totalSec = frames / 60;
        int mins = totalSec / 60;
        int secs = totalSec % 60;
        QString durationStr = QString("%1:%2").arg(mins).arg(secs, 2, 10, QChar('0'));

        // Column 4: Size
        QString sizeStr;
        {
            qint64 sz = static_cast<qint64>(len);
            if (sz <= 1024)
                sizeStr = QString::number(sz) + " B";
            else if (sz < 1024 * 1000)
                sizeStr = QString::number(sz / 1024) + " kB";
            else
                sizeStr = QString("%1.%2 MB").arg(sz / (1024 * 1000)).arg((sz % (1024 * 1000)) / (1024 * 100));
        }

        // Add row
        int row = m_playbackTable->rowCount();
        m_playbackTable->insertRow(row);
        m_playbackTable->setItem(row, 0, new QTableWidgetItem(dateStr));
        m_playbackTable->setItem(row, 1, new QTableWidgetItem(playersStr));
        // A match played with game options or cheats names them: "Smash Remix 2.0.1 (Vanilla CSS)".
        QString gameStr = QString::fromUtf8(gameName);
        if (!gameLabels.isEmpty())
            gameStr = QStringLiteral("%1 (%2)").arg(gameStr, gameLabels.join(QStringLiteral(", ")));
        // (the column is narrow: cut short, the whole name shows as the
        // cell's tooltip, see PlaybackListDelegate)
        auto* gameItem = new QTableWidgetItem(gameStr);
        m_playbackTable->setItem(row, 2, gameItem);
        auto* durationItem = new QTableWidgetItem(durationStr);
        durationItem->setData(Qt::UserRole, frames);
        m_playbackTable->setItem(row, 3, durationItem);
        m_playbackTable->setItem(row, 4, new QTableWidgetItem(sizeStr));
        m_playbackTable->setItem(row, 5, new QTableWidgetItem(fi.fileName()));

        free(filebuf);
    }

    m_playbackTable->setSortingEnabled(true);

    // Default sort: date descending (newest first)
    m_playbackTable->sortByColumn(0, Qt::DescendingOrder);

    updateListState();
    updateNowShowing();
}

QString KailleraPlaybackDialog::getSelectedRecordingPath() const
{
    if (m_playbackTable == nullptr)
    {
        return {};
    }

    const int row = selectedPlaybackRow(m_playbackTable);
    if (row < 0)
    {
        return {};
    }

    QTableWidgetItem* fileNameItem = m_playbackTable->item(row, 5);
    if (fileNameItem == nullptr)
    {
        return {};
    }

    return QDir(getKailleraRecordsDirectory()).filePath(fileNameItem->text());
}

QString KailleraPlaybackDialog::getSelectedRecordingGameName(QString* recordingPath, int* totalFrames) const
{
    const QString selectedPath = getSelectedRecordingPath();
    if (recordingPath != nullptr)
    {
        *recordingPath = selectedPath;
    }
    if (totalFrames != nullptr)
    {
        *totalFrames = 0;
    }

    if (selectedPath.isEmpty())
    {
        return {};
    }

    KailleraExport::KrecData krecData;
    std::string errorMessage;
    if (!KailleraExport::ParseKrecFile(std::filesystem::path(selectedPath.toStdString()), krecData, &errorMessage))
    {
        return {};
    }

    if (totalFrames != nullptr)
    {
        *totalFrames = krecData.totalInputFrames;
    }

    return QString::fromStdString(krecData.header.gameName);
}

bool KailleraPlaybackDialog::promptForExportSettings(const QString& defaultOutputPath,
                                                     const QString& recordingTitle,
                                                     const QString& gameName,
                                                     ExportSettings& settings)
{
    // Laid out as the lobby's dialogs are: the game's tile and the window's
    // name on a band, the fields under small capitals, Cancel and the main
    // action at the right. The Replays window's sheet reaches it as its child.
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Export MP4"));
    dialog.setModal(true);
    dialog.setMinimumWidth(560);

    auto* mainLayout = new QVBoxLayout(&dialog);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    auto* tile = new CartridgeTile(CartridgeTile::Size::Small);
    tile->setGame(gameName);
    mainLayout->addWidget(makePlaybackDialogHeader(tile, tr("Export MP4"), recordingTitle, &dialog));
    mainLayout->addWidget(makePlaybackRule(&dialog));

    auto* body = new QVBoxLayout();
    body->setContentsMargins(18, 14, 18, 16);
    body->setSpacing(13);

    auto* pathBox = new QVBoxLayout();
    pathBox->setSpacing(6);
    pathBox->addWidget(makePlaybackFieldLabel(tr("Export path"), &dialog));
    auto* pathLayout = new QHBoxLayout();
    pathLayout->setContentsMargins(0, 0, 0, 0);
    pathLayout->setSpacing(8);

    auto* pathLineEdit = new QLineEdit(ensureMp4Extension(defaultOutputPath), &dialog);
    pathLineEdit->setMinimumWidth(360);
    pathLineEdit->setFixedHeight(kPlaybackFaceHeight);
    pathLayout->addWidget(pathLineEdit, 1, Qt::AlignTop);

    QPushButton* browseButton = makePlaybackButton(tr("Browse..."), LobbyButton::Kind::Secondary,
                                                   QStringLiteral(":/icons/white/svg/folder-open-line.svg"), &dialog);
    pathLayout->addWidget(browseButton);
    pathBox->addLayout(pathLayout);
    body->addLayout(pathBox);

    auto* resolutionBox = new QVBoxLayout();
    resolutionBox->setSpacing(6);
    resolutionBox->addWidget(makePlaybackFieldLabel(tr("Resolution"), &dialog));
    auto* resolutionComboBox = new QComboBox(&dialog);
    resolutionComboBox->addItem("480p (640x480)", QSize(640, 480));
    resolutionComboBox->addItem("720p (960x720)", QSize(960, 720));
    resolutionComboBox->setCurrentIndex(1);
    resolutionComboBox->setSizeAdjustPolicy(QComboBox::AdjustToContentsOnFirstShow);
    resolutionComboBox->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    resolutionComboBox->setFixedHeight(kPlaybackFaceHeight);
    resolutionComboBox->setCursor(Qt::PointingHandCursor);
    configurePlaybackComboPopup(resolutionComboBox);
    resolutionBox->addWidget(resolutionComboBox, 0, Qt::AlignLeft);
    body->addLayout(resolutionBox);

    // the lobby's switches, as Create Room's Allow spectators
    auto* includeChatCheckBox = new ToggleSwitch(tr("Show chat"), &dialog);
    includeChatCheckBox->setChecked(CoreSettingsGetBoolValue(SettingsID::Kaillera_ExportShowChat));
    body->addWidget(includeChatCheckBox);

    auto* labelPortsCheckBox = new ToggleSwitch(tr("Label ports"), &dialog);
    labelPortsCheckBox->setChecked(CoreSettingsGetBoolValue(SettingsID::Kaillera_ExportLabelPorts));
    body->addWidget(labelPortsCheckBox);

    mainLayout->addLayout(body);
    mainLayout->addStretch(1);
    mainLayout->addWidget(makePlaybackRule(&dialog));

    auto* footer = new QHBoxLayout();
    footer->setContentsMargins(18, 11, 18, 15);
    footer->setSpacing(10);
    footer->addStretch(1);
    QPushButton* cancelButton = makePlaybackButton(tr("Cancel"), LobbyButton::Kind::Ghost, QString(), &dialog);
    QPushButton* exportButton = makePlaybackButton(tr("Export"), LobbyButton::Kind::Primary,
                                                   QStringLiteral(":/icons/white/svg/clapperboard-line.svg"), &dialog);
    footer->addWidget(cancelButton);
    footer->addWidget(exportButton);
    mainLayout->addLayout(footer);

    connect(browseButton, &QPushButton::clicked, &dialog, [this, pathLineEdit]() {
        const QString currentPath = pathLineEdit->text().trimmed();
        const QString pickerPath = currentPath.isEmpty()
            ? getKailleraRecordsDirectory()
            : currentPath;
        const QString chosenPath = QFileDialog::getSaveFileName(
            this,
            "Export MP4",
            pickerPath,
            "MP4 Video (*.mp4)");
        if (!chosenPath.isEmpty())
        {
            pathLineEdit->setText(ensureMp4Extension(chosenPath));
        }
    });

    connect(exportButton,
            &QPushButton::clicked,
            &dialog,
            [&dialog, pathLineEdit, resolutionComboBox, includeChatCheckBox, labelPortsCheckBox, &settings]() {
        const QString rawOutputPath = pathLineEdit->text().trimmed();
        if (rawOutputPath.isEmpty())
        {
            QMessageBox::warning(&dialog, "Export MP4", "Choose an export path first.");
            return;
        }

        const QString outputPath = ensureMp4Extension(rawOutputPath);
        const QFileInfo outputFileInfo(outputPath);
        if (outputFileInfo.absolutePath().isEmpty() ||
            !QDir(outputFileInfo.absolutePath()).exists())
        {
            QMessageBox::warning(&dialog, "Export MP4", "The export folder does not exist.");
            return;
        }

        if (outputFileInfo.exists() &&
            QMessageBox::question(&dialog,
                                  "Export MP4",
                                  "Replace the existing file?",
                                  QMessageBox::Yes | QMessageBox::No,
                                  QMessageBox::No) != QMessageBox::Yes)
        {
            return;
        }

        settings.outputPath = outputPath;
        const QSize renderSize = resolutionComboBox->currentData().toSize();
        settings.renderWidth = renderSize.width();
        settings.renderHeight = renderSize.height();
        settings.includeChat = includeChatCheckBox->isChecked();
        settings.labelPorts = labelPortsCheckBox->isChecked();
        CoreSettingsSetValue(SettingsID::Kaillera_ExportShowChat, settings.includeChat);
        CoreSettingsSetValue(SettingsID::Kaillera_ExportLabelPorts, settings.labelPorts);
        CoreSettingsSave();
        dialog.accept();
    });

    connect(cancelButton, &QPushButton::clicked, &dialog, &QDialog::reject);

    if (dialog.exec() != QDialog::Accepted)
    {
        return false;
    }

    return true;
}

QString KailleraPlaybackDialog::resolveExportFfmpegPath()
{
    const QString savedPath =
        QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Kaillera_FfmpegPath));
    if (isExecutableFile(savedPath) && validateFfmpegPath(savedPath))
    {
        return savedPath;
    }

#ifdef _WIN32
    const QString applicationFfmpeg =
        QDir(QCoreApplication::applicationDirPath()).filePath("ffmpeg.exe");
    if (isExecutableFile(applicationFfmpeg) && validateFfmpegPath(applicationFfmpeg))
    {
        return applicationFfmpeg;
    }

    const QString managedFfmpeg = managedFfmpegExecutablePath();
    if (isExecutableFile(managedFfmpeg) && validateFfmpegPath(managedFfmpeg))
    {
        CoreSettingsSetValue(SettingsID::Kaillera_FfmpegPath, managedFfmpeg.toStdString());
        CoreSettingsSave();
        return managedFfmpeg;
    }
#endif

    const QString pathFfmpeg = findPathFfmpeg();
    if (isExecutableFile(pathFfmpeg) && validateFfmpegPath(pathFfmpeg))
    {
        return pathFfmpeg;
    }

    return promptForFfmpegPath();
}

QString KailleraPlaybackDialog::promptForFfmpegPath()
{
    QMessageBox messageBox(this);
    messageBox.setIcon(QMessageBox::Question);
    messageBox.setWindowTitle("Export MP4");
    messageBox.setText("MP4 export requires FFmpeg.");

#ifdef _WIN32
    messageBox.setInformativeText(
        "RMG-K can download a GPL FFmpeg essentials build for replay export, or you can choose an existing ffmpeg.exe.");
#else
    messageBox.setInformativeText("Choose an existing ffmpeg executable on your system.");
#endif

#ifdef _WIN32
    QPushButton* downloadButton = messageBox.addButton("Download FFmpeg", QMessageBox::AcceptRole);
    QPushButton* chooseButton = messageBox.addButton("Choose ffmpeg.exe", QMessageBox::ActionRole);
    messageBox.addButton(QMessageBox::Cancel);
    messageBox.setDefaultButton(downloadButton);
#else
    QPushButton* chooseButton = messageBox.addButton("Choose ffmpeg executable", QMessageBox::ActionRole);
    messageBox.addButton(QMessageBox::Cancel);
    messageBox.setDefaultButton(chooseButton);
#endif
    messageBox.exec();

#ifdef _WIN32
    if (messageBox.clickedButton() == downloadButton)
    {
        return downloadManagedFfmpeg();
    }
#endif

    if (messageBox.clickedButton() != chooseButton)
    {
        return {};
    }

    const QString path = QFileDialog::getOpenFileName(
        this,
        "Choose FFmpeg",
        QString(),
#ifdef _WIN32
        "FFmpeg (ffmpeg.exe);;Executables (*.exe)");
#else
        "All Files (*)");
#endif

    if (path.isEmpty())
    {
        return {};
    }

    QString errorMessage;
    if (!validateFfmpegPath(path, &errorMessage))
    {
        QMessageBox::warning(this,
                             "Export MP4",
                             "The selected FFmpeg executable cannot be used for MP4 export.\n\n" + errorMessage);
        return {};
    }

    CoreSettingsSetValue(SettingsID::Kaillera_FfmpegPath, path.toStdString());
    CoreSettingsSave();
    return path;
}

QString KailleraPlaybackDialog::downloadManagedFfmpeg()
{
    const std::filesystem::path installRoot = managedFfmpegRootDirectory();
    const std::filesystem::path archivePath =
        CoreGetUserCacheDirectory() / kManagedFfmpegArchiveName;

    std::error_code errorCode;
    std::filesystem::create_directories(installRoot, errorCode);
    std::filesystem::create_directories(archivePath.parent_path(), errorCode);
    if (errorCode)
    {
        QMessageBox::warning(this,
                             "Export MP4",
                             "Failed to create the FFmpeg download directory.\n\n" +
                                 QString::fromStdString(errorCode.message()));
        return {};
    }

    QNetworkAccessManager networkAccessManager(this);
    const QUrl ffmpegUrl(QString::fromLatin1(kManagedFfmpegUrl));
    QNetworkRequest request(ffmpegUrl);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);

    QNetworkReply* reply = networkAccessManager.get(request);
    QProgressDialog progressDialog("Downloading FFmpeg...", "Cancel", 0, 0, this);
    progressDialog.setWindowTitle("Download FFmpeg");
    progressDialog.setWindowModality(Qt::WindowModal);
    progressDialog.setMinimumDuration(0);
    progressDialog.setAutoClose(false);
    progressDialog.setAutoReset(false);
    progressDialog.setMinimumWidth(480);
    // the export's progress window's bar and button
    auto* downloadBar = new QProgressBar(&progressDialog);
    downloadBar->setFixedHeight(22);
    progressDialog.setBar(downloadBar);
    progressDialog.setCancelButton(makePlaybackButton(tr("Cancel"), LobbyButton::Kind::Secondary, QString(),
                                                      &progressDialog));

    connect(reply, &QNetworkReply::downloadProgress, this, [&progressDialog](qint64 received, qint64 total) {
        if (total > 0)
        {
            progressDialog.setRange(0, static_cast<int>(std::min<qint64>(total, INT_MAX)));
            progressDialog.setValue(static_cast<int>(std::min<qint64>(received, INT_MAX)));
        }
    });

    QEventLoop eventLoop;
    connect(reply, &QNetworkReply::finished, &eventLoop, &QEventLoop::quit);
    connect(&progressDialog, &QProgressDialog::canceled, this, [reply]() {
        reply->abort();
    });

    progressDialog.show();
    eventLoop.exec();
    progressDialog.close();

    if (reply->error() != QNetworkReply::NoError)
    {
        const QString errorString = reply->errorString();
        reply->deleteLater();
        QMessageBox::warning(this, "Download FFmpeg", "Failed to download FFmpeg.\n\n" + errorString);
        return {};
    }

    const QByteArray archiveBytes = reply->readAll();
    reply->deleteLater();

    const QString actualHash =
        QString::fromLatin1(QCryptographicHash::hash(archiveBytes, QCryptographicHash::Sha256).toHex());
    if (actualHash.compare(QString::fromLatin1(kManagedFfmpegSha256), Qt::CaseInsensitive) != 0)
    {
        QMessageBox::warning(this,
                             "Download FFmpeg",
                             "The FFmpeg download did not match the expected checksum.");
        return {};
    }

    QFile archiveFile(pathFromFilesystem(archivePath));
    const qint64 expectedArchiveSize = static_cast<qint64>(archiveBytes.size());
    if (!archiveFile.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        archiveFile.write(archiveBytes) != expectedArchiveSize)
    {
        QMessageBox::warning(this, "Download FFmpeg", "Failed to save the FFmpeg download.");
        return {};
    }
    archiveFile.close();

    if (!CoreExtract7zip(archivePath, installRoot))
    {
        QMessageBox::warning(this,
                             "Download FFmpeg",
                             "Failed to extract FFmpeg.\n\n" + QString::fromStdString(CoreGetError()));
        return {};
    }

    const QString ffmpegPath = managedFfmpegExecutablePath();
    QString errorMessage;
    if (!isExecutableFile(ffmpegPath) || !validateFfmpegPath(ffmpegPath, &errorMessage))
    {
        QMessageBox::warning(this,
                             "Download FFmpeg",
                             "The downloaded FFmpeg executable cannot be used for MP4 export.\n\n" + errorMessage);
        return {};
    }

    CoreSettingsSetValue(SettingsID::Kaillera_FfmpegPath, ffmpegPath.toStdString());
    CoreSettingsSave();
    return ffmpegPath;
}

void KailleraPlaybackDialog::showExportFinishedDialog(const QString& outputPath, const QString& incomplete)
{
    // the lobby's dialog: a band saying it's done, where the file went, and
    // what to do with it
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Export MP4"));
    dialog.setModal(true);
    dialog.setMinimumWidth(520);

    auto* mainLayout = new QVBoxLayout(&dialog);
    mainLayout->setContentsMargins(0, 0, 0, 0);
    mainLayout->setSpacing(0);

    mainLayout->addWidget(makePlaybackDialogHeader(new PlaybackBadge(incomplete.isEmpty() ? QStringLiteral("check-line")
                                                                                          : QStringLiteral("error-warning-line"), nullptr),
                                                   incomplete.isEmpty() ? tr("Export finished") : tr("Export ended early"), QFileInfo(outputPath).fileName(), &dialog));
    mainLayout->addWidget(makePlaybackRule(&dialog));

    auto* body = new QVBoxLayout();
    body->setContentsMargins(18, 14, 18, 16);
    body->setSpacing(6);
    if (!incomplete.isEmpty())
    {
        auto* incompleteLabel = new QLabel(incomplete, &dialog);
        incompleteLabel->setWordWrap(true);
        body->addWidget(incompleteLabel);
        body->addSpacing(6);
    }
    body->addWidget(makePlaybackFieldLabel(tr("Saved to"), &dialog));
    // a path breaks badly over lines: one read-only field, to copy it from
    auto* pathField = new QLineEdit(QDir::toNativeSeparators(outputPath), &dialog);
    pathField->setReadOnly(true);
    pathField->setFixedHeight(kPlaybackFaceHeight);
    pathField->setCursorPosition(0);
    pathField->setToolTip(QDir::toNativeSeparators(outputPath));
    body->addWidget(pathField);
    mainLayout->addLayout(body);
    // a taller window keeps the band and the path together, the buttons at the bottom
    mainLayout->addStretch(1);
    mainLayout->addWidget(makePlaybackRule(&dialog));

    auto* buttonLayout = new QHBoxLayout();
    buttonLayout->setContentsMargins(18, 11, 18, 15);
    buttonLayout->setSpacing(8);

    QPushButton* openFolderButton = makePlaybackButton(tr("Open Folder"), LobbyButton::Kind::Secondary,
                                                       QStringLiteral(":/icons/white/svg/folder-open-line.svg"), &dialog);
    QPushButton* openFileButton = makePlaybackButton(tr("Open File"), LobbyButton::Kind::Secondary,
                                                     QStringLiteral(":/icons/white/svg/clapperboard-line.svg"), &dialog);
    QPushButton* okButton = makePlaybackButton(tr("OK"), LobbyButton::Kind::Primary,
                                               QStringLiteral("check-line"), &dialog);

    buttonLayout->addWidget(openFolderButton);
    buttonLayout->addWidget(openFileButton);
    buttonLayout->addStretch(1);
    buttonLayout->addWidget(okButton);
    mainLayout->addLayout(buttonLayout);

    connect(openFolderButton, &QPushButton::clicked, &dialog, [outputPath]() {
        const QString folderPath = QFileInfo(outputPath).absolutePath();
        QDesktopServices::openUrl(QUrl::fromLocalFile(folderPath));
    });
    connect(openFileButton, &QPushButton::clicked, &dialog, [outputPath]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(outputPath));
    });
    connect(okButton, &QPushButton::clicked, &dialog, &QDialog::accept);

    dialog.exec();
}

void KailleraPlaybackDialog::resetExportUi()
{
    m_exportPendingOutput.clear();
    m_exportStatusLine.clear();
    m_exportVideoEncoder.clear();
    m_exportIncomplete.clear();
    m_exportCapturedFrames = 0;
    m_exportTotalFrames = 0;
    m_exportCaptureCompleteElapsedMs = -1;

    if (m_exportProgressDialog != nullptr)
    {
        m_exportProgressDialog->close();
        m_exportProgressDialog->deleteLater();
        m_exportProgressDialog = nullptr;
    }

    if (m_exportProcess != nullptr)
    {
        m_exportProcess->deleteLater();
        m_exportProcess = nullptr;
    }

    // Export MP4 again, with a recording selected
    updateListState();
}

void KailleraPlaybackDialog::startExportProcess(const QString& recordingPath,
                                                const QString& romPath,
                                                const QString& outputPath,
                                                const QString& ffmpegPath,
                                                int renderWidth,
                                                int renderHeight,
                                                bool includeChat,
                                                bool labelPorts,
                                                int totalFrames)
{
    if (m_exportProcess != nullptr)
    {
        return;
    }

    m_exportCanceled = false;
    m_exportLog.clear();
    m_exportPendingOutput.clear();
    m_exportStatusLine = "Starting export...";
    m_exportVideoEncoder.clear();
    m_exportIncomplete.clear();
    m_exportCapturedFrames = 0;
    m_exportTotalFrames = std::max(0, totalFrames);
    m_exportCaptureCompleteElapsedMs = -1;
    m_exportOutputPath = outputPath;
    m_exportElapsedTimer.start();

    m_exportProcess = new QProcess(this);
    m_exportProcess->setProcessChannelMode(QProcess::MergedChannels);

    QString program = QCoreApplication::applicationFilePath();

    /* Hack for AppImages - this normally runs the RMG-K binary directly, which doesn't have the environment
     * that would be set by AppRun and thus fails to load libRMG-Core
     *
     * This is also true for upstream RMG, but they don't invoke a separate process like this
     * so it's a problem only in this case
     *
     * Thus if it's the AppImage, run AppRun inside the AppImage instead of the RMG-K binary
     * The "APPIMAGE" and "APPDIR" envvars are set for app images
     */
    if (getenv("APPIMAGE"))
    {
        //APPDIR is the root directory inside the app image
        program = QString(getenv("APPDIR")) + "/AppRun";
    }

    m_exportProcess->setProgram(program);

    QStringList exportArguments = {
        "--export-krec", recordingPath,
        "--export-rom", romPath,
        "--export-output", outputPath,
        "--export-ffmpeg", ffmpegPath,
        "--export-width", QString::number(renderWidth),
        "--export-height", QString::number(renderHeight)
    };
    if (includeChat)
    {
        exportArguments << "--export-chat";
    }
    if (labelPorts)
    {
        exportArguments << "--export-label-ports";
    }
    m_exportProcess->setArguments(exportArguments);

    connect(m_exportProcess, &QProcess::readyRead, this, &KailleraPlaybackDialog::onExportProcessOutput);
    connect(m_exportProcess,
            qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
            this,
            &KailleraPlaybackDialog::onExportProcessFinished);

    m_exportProgressDialog = new QProgressDialog("Exporting recording to MP4...", "Cancel", 0, 0, this);
    m_exportProgressDialog->setWindowTitle("Export MP4");
    m_exportProgressDialog->setWindowModality(Qt::WindowModal);
    m_exportProgressDialog->setMinimumDuration(0);
    m_exportProgressDialog->setAutoClose(false);
    m_exportProgressDialog->setAutoReset(false);
    m_exportProgressDialog->setMinimumWidth(520);
    m_exportProgressDialog->setMaximumWidth(700);
    {
        // The application's bar and the lobby's button; the Replays window's
        // sheet reaches it as its child, and restyles it with the window.
        m_exportProgressDialog->setObjectName("KailleraPlaybackExportDialog");

        auto* progressLabel = new QLabel(m_exportProgressDialog);
        progressLabel->setObjectName("KailleraPlaybackProgressLabel");
        progressLabel->setWordWrap(true);
        progressLabel->setFont(LobbyTheme::uiFont(12));
        progressLabel->setTextFormat(Qt::RichText); // exportSummaryHtml
        m_exportProgressDialog->setLabel(progressLabel);

        auto* progressBar = new QProgressBar(m_exportProgressDialog);
        progressBar->setObjectName("KailleraPlaybackExportBar");
        progressBar->setTextVisible(true);
        progressBar->setFixedHeight(22);
        m_exportProgressDialog->setBar(progressBar);

        auto* cancelButton = makePlaybackButton(tr("Cancel"), LobbyButton::Kind::Secondary, QString(),
                                                m_exportProgressDialog);
        m_exportProgressDialog->setCancelButton(cancelButton);
    }
    if (m_exportTotalFrames > 0)
    {
        m_exportProgressDialog->setRange(0, m_exportTotalFrames);
        m_exportProgressDialog->setValue(0);
    }
    else
    {
        m_exportProgressDialog->setRange(0, 0);
    }
    connect(m_exportProgressDialog, &QProgressDialog::canceled, this, [this]() {
        m_exportCanceled = true;
        if (m_exportProcess != nullptr)
        {
            m_exportProcess->kill();
        }
    });

    if (m_btnExport != nullptr)
    {
        m_btnExport->setEnabled(false);
    }

    m_exportProcess->start();
    if (!m_exportProcess->waitForStarted())
    {
        const QString message = m_exportProcess->errorString();
        resetExportUi();
        QMessageBox::warning(this, "Export MP4", "Failed to start export process.\n\n" + message);
        return;
    }

    updateExportProgressDialog();
    m_exportProgressDialog->show();
}

void KailleraPlaybackDialog::onPlaybackPlay()
{
    if (!m_playbackTable) return;
    if (n02::isPlaybackActive() || m_restartSeekTarget >= 0) return;

    const QString filename = getSelectedRecordingPath();
    if (filename.isEmpty()) return;

    m_seekTarget = -1;
    m_seekPause = false;
    startPlayback(filename);
}

void KailleraPlaybackDialog::startPlayback(const QString& krecPath)
{
    QByteArray pathBytes = krecPath.toUtf8();

    // Ensure playback mode is active
    n02::activateMode(2);

    if (n02::playbackLoad(pathBytes.constData()))
    {
        m_activeRecordingPath = krecPath;
        m_playbackWasActive = true;
        m_isPaused = false;
        m_speedApplied = false;
        m_playbackTotal = n02::playbackGetTotalFrames();
        updatePlaybackControls();
        refreshBookmarks();
    }
    else
    {
        QMessageBox::warning(this, tr("Replays"), tr("Failed to load recording: %1").arg(QFileInfo(krecPath).fileName()));
    }
}

void KailleraPlaybackDialog::onPlaybackStop()
{
    m_seekPause = false;
    stopPlayback(false);
}

void KailleraPlaybackDialog::stopPlayback(bool restarting)
{
    finishSeek();
    m_restartSeekTarget = -1;

    // Resume first if paused, so emulation can shut down cleanly
    if (m_isPaused)
    {
        CoreResumeEmulation();
        m_isPaused = false;
    }

    if (n02::isPlaybackActive())
    {
        n02::endGame();
    }
    m_playbackWasActive = false;
    m_isPaused = false;
    CoreMarkKailleraGameInactive();
    CoreStopEmulation();
    if (!restarting)
    {
        m_activeRecordingPath.clear();
        refreshBookmarks();
    }
    updatePlaybackControls();
}

void KailleraPlaybackDialog::seekTo(int record)
{
    int target = std::max(0, record);

    // already restarting for a jump back: just aim elsewhere
    if (m_restartSeekTarget >= 0)
    {
        m_restartSeekTarget = target;
        return;
    }

    if (!n02::isPlaybackActive())
    {
        if (m_playbackWasActive)
        {
            m_seekFrom = 0;
            m_seekTarget = target; // still starting up
            return;
        }
        // not playing yet: start the selected recording, then seek
        onPlaybackPlay();
        if (m_playbackWasActive && target > 0)
        {
            m_seekFrom = 0;
            m_seekTarget = std::min(target, std::max(0, m_playbackTotal - 1));
        }
        return;
    }

    // the last record at most: playing it all ends the playback
    const int total = n02::playbackGetTotalFrames();
    if (total > 0)
    {
        target = std::min(target, total - 1);
    }

    const int current = n02::playbackGetCurrentFrame();
    const bool seeking = m_seekTarget >= 0;
    // a jump started while paused lands paused, frame-exact
    if (!seeking)
    {
        m_seekPause = m_isPaused || CoreIsEmulationPaused();
    }

    if (target == current && !seeking)
    {
        return;
    }

    if (target >= current)
    {
        if (m_isPaused || CoreIsEmulationPaused())
        {
            CoreResumeEmulation();
            m_isPaused = false;
            updatePlaybackControls();
        }
        if (!seeking)
        {
            m_seekFrom = current;
        }
        m_seekTarget = target;
        // already jumping: retarget, or stop when already there
        if (CoreIsPlaybackSeeking() && !CoreStartPlaybackSeek(target, m_seekPause))
        {
            finishSeek();
            if (m_seekPause)
            {
                CorePauseEmulation();
                m_seekPause = false;
            }
        }
        return;
    }

    // Inputs can only be replayed forwards: restart from the beginning and
    // fast-forward (onPlaybackTimer starts the new session).
    const QString path = m_activeRecordingPath;
    stopPlayback(true);
    m_activeRecordingPath = path;
    m_restartSeekTarget = target;
    m_seekFrom = 0;
    updatePlaybackControls();
}

void KailleraPlaybackDialog::finishSeek()
{
    if (m_seekTarget < 0)
    {
        return;
    }
    m_seekTarget = -1;
    CoreStopPlaybackSeek();
}

void KailleraPlaybackDialog::onPlaybackBack()
{
    const int from = m_restartSeekTarget >= 0 ? m_restartSeekTarget
        : m_seekTarget >= 0 ? m_seekTarget : n02::playbackGetCurrentFrame();
    seekTo(std::max(0, from - kPlaybackJumpRecords));
}

void KailleraPlaybackDialog::onPlaybackForward()
{
    const int from = m_restartSeekTarget >= 0 ? m_restartSeekTarget
        : m_seekTarget >= 0 ? m_seekTarget : n02::playbackGetCurrentFrame();
    seekTo(from + kPlaybackJumpRecords);
}

void KailleraPlaybackDialog::onPlaybackSpeedChanged(int index)
{
    if (m_speedCombo == nullptr || index < 0)
    {
        return;
    }
    m_speed = m_speedCombo->itemData(index).toInt();
    if (n02::isPlaybackActive() && emulationAlive())
    {
        CoreSetSpeedFactor(m_speed);
        m_speedApplied = true;
    }
}

void KailleraPlaybackDialog::syncSpeedCombo()
{
    if (m_speedCombo == nullptr)
    {
        return;
    }
    int index = m_speedCombo->findData(m_speed);
    const QSignalBlocker blocker(m_speedCombo);
    if (index < 0)
    {
        // a speed from the main window's menu or hotkeys that isn't listed
        index = 0;
        while (index < m_speedCombo->count() && m_speedCombo->itemData(index).toInt() < m_speed)
        {
            index++;
        }
        m_speedCombo->insertItem(index, QString("%1%").arg(m_speed), m_speed);
    }
    m_speedCombo->setCurrentIndex(index);
}

bool KailleraPlaybackDialog::loadReplayMetadata(const QString& krecPath, QJsonObject& metadata)
{
    std::string json;
    if (!KailleraExport::ReadKrecMetadata(std::filesystem::path(krecPath.toStdU32String()), json))
    {
        return false;
    }
    metadata = QJsonDocument::fromJson(QByteArray::fromStdString(json)).object();
    return metadata.value("schema").toInt() == 1;
}

bool KailleraPlaybackDialog::editBookmarks(const QString& krecPath, const std::function<void(QJsonArray&)>& edit)
{
    const std::filesystem::path path(krecPath.toStdU32String());
    QJsonObject metadata;
    std::string json;
    if (KailleraExport::ReadKrecMetadata(path, json))
    {
        // keep everything else in it (a ranked replay's module and journal)
        QJsonParseError parseError;
        const QJsonDocument document = QJsonDocument::fromJson(QByteArray::fromStdString(json), &parseError);
        if (parseError.error != QJsonParseError::NoError || !document.isObject() ||
            document.object().value("schema").toInt() != 1)
        {
            QMessageBox::warning(this, tr("Bookmarks"),
                tr("This recording's extra data comes from a newer version of RMG-K, so its bookmarks can't be changed here."));
            return false;
        }
        metadata = document.object();
    }
    else
    {
        metadata.insert("schema", 1);
    }

    QJsonArray marks = metadata.value("bookmarks").toArray();
    edit(marks);
    // in playback order
    QList<QJsonValue> sorted(marks.begin(), marks.end());
    std::stable_sort(sorted.begin(), sorted.end(), [](const QJsonValue& a, const QJsonValue& b) {
        return a.toObject().value("record").toInt() < b.toObject().value("record").toInt();
    });
    marks = QJsonArray();
    for (const QJsonValue& mark : sorted)
    {
        marks.append(mark);
    }
    metadata.insert("bookmarks", marks);

    std::string error;
    if (!KailleraExport::WriteKrecMetadata(path, QJsonDocument(metadata).toJson(QJsonDocument::Compact).toStdString(), &error))
    {
        QMessageBox::warning(this, tr("Bookmarks"),
            tr("The bookmarks couldn't be saved: %1").arg(QString::fromStdString(error)));
        return false;
    }
    return true;
}

void KailleraPlaybackDialog::onPlaybackAddBookmark()
{
    if (m_activeRecordingPath.isEmpty())
    {
        return;
    }

    // where a jump is heading, else where playback is
    const int record = m_restartSeekTarget >= 0 ? m_restartSeekTarget
        : m_seekTarget >= 0 ? m_seekTarget : n02::playbackGetCurrentFrame();
    const QString path = m_activeRecordingPath;

    int userMarks = 0;
    for (const Bookmark& bookmark : m_bookmarks)
    {
        userMarks += bookmark.kind == "user" ? 1 : 0;
    }
    const QString suggested = tr("Bookmark %1").arg(userMarks + 1);

    QInputDialog input(this);
    input.setWindowTitle(tr("Add Bookmark"));
    input.setLabelText(tr("Name the bookmark at %1:").arg(PlaybackTimeText(record)));
    input.setTextValue(suggested);
    input.setOkButtonText(tr("Add"));
    if (auto* edit = input.findChild<QLineEdit*>())
    {
        edit->setMaxLength(kBookmarkLabelMaxLength);
    }
    if (input.exec() != QDialog::Accepted)
    {
        return;
    }
    QString label = input.textValue().simplified();
    if (label.isEmpty())
    {
        label = suggested;
    }

    if (editBookmarks(path, [record, &label](QJsonArray& marks) {
            QJsonObject mark;
            mark.insert("record", record);
            mark.insert("label", label);
            mark.insert("kind", "user");
            marks.append(mark);
        }))
    {
        refreshBookmarks();
    }
}

// the stored bookmark still matches what the row shows (the file may have
// changed since)
static bool sameBookmark(const QJsonArray& marks, int index, int record, const QString& kind)
{
    if (index < 0 || index >= marks.size())
    {
        return false;
    }
    const QJsonObject mark = marks[index].toObject();
    return mark.value("record").toInt(-1) == record && mark.value("kind").toString() == kind;
}

void KailleraPlaybackDialog::renameBookmark(const Bookmark& bookmark)
{
    QInputDialog input(this);
    input.setWindowTitle(tr("Rename Bookmark"));
    input.setLabelText(tr("Name the bookmark at %1:").arg(PlaybackTimeText(bookmark.record)));
    input.setTextValue(bookmark.label);
    if (auto* edit = input.findChild<QLineEdit*>())
    {
        edit->setMaxLength(kBookmarkLabelMaxLength);
    }
    if (input.exec() != QDialog::Accepted)
    {
        return;
    }
    const QString label = input.textValue().simplified();
    if (label.isEmpty() || label == bookmark.label)
    {
        return;
    }

    bool found = false;
    const bool saved = editBookmarks(m_bookmarksPath, [&](QJsonArray& marks) {
        if (sameBookmark(marks, bookmark.index, bookmark.record, bookmark.kind))
        {
            QJsonObject mark = marks[bookmark.index].toObject();
            mark.insert("label", label);
            marks[bookmark.index] = mark;
            found = true;
        }
    });
    if (saved && !found)
    {
        QMessageBox::information(this, tr("Bookmarks"), tr("The recording's bookmarks changed; they're shown again."));
    }
    refreshBookmarks();
}

void KailleraPlaybackDialog::deleteBookmark(const Bookmark& bookmark)
{
    // Yes deletes, drawn as the lobby draws a destructive button; No stays
    // the one Enter presses, without the main action's fill
    QMessageBox confirm(QMessageBox::Question, tr("Delete Bookmark"),
                        tr("Delete the bookmark \"%1\" at %2?").arg(bookmark.label, PlaybackTimeText(bookmark.record)),
                        QMessageBox::Yes | QMessageBox::No, this);
    confirm.setDefaultButton(QMessageBox::No);
    setMessageBoxButtonKind(confirm.button(QMessageBox::Yes), "danger");
    setMessageBoxButtonKind(confirm.button(QMessageBox::No), "secondary");
    if (confirm.exec() != QMessageBox::Yes)
    {
        return;
    }

    editBookmarks(m_bookmarksPath, [&](QJsonArray& marks) {
        if (sameBookmark(marks, bookmark.index, bookmark.record, bookmark.kind))
        {
            marks.removeAt(bookmark.index);
        }
    });
    refreshBookmarks();
}

QString KailleraPlaybackDialog::timelineRecordingPath() const
{
    const bool playing = m_playbackWasActive || n02::isPlaybackActive() || m_restartSeekTarget >= 0;
    return playing && !m_activeRecordingPath.isEmpty() ? m_activeRecordingPath : getSelectedRecordingPath();
}

int KailleraPlaybackDialog::selectedRecordingFrames() const
{
    const int row = selectedPlaybackRow(m_playbackTable);
    if (row < 0)
    {
        return 0;
    }
    QTableWidgetItem* item = m_playbackTable->item(row, 3);
    return item != nullptr ? item->data(Qt::UserRole).toInt() : 0;
}

void KailleraPlaybackDialog::onPlaybackSelectionChanged()
{
    // while playing, the bookmarks and timeline stay the playing recording's
    if (timelineRecordingPath() != m_bookmarksPath)
    {
        refreshBookmarks();
    }
    updateTimeline();
    updateListState();
    updateNowShowing();
}

void KailleraPlaybackDialog::refreshBookmarks()
{
    if (m_bookmarkLayout == nullptr || m_bookmarkScroll == nullptr)
    {
        return;
    }

    m_bookmarksPath = timelineRecordingPath();
    m_bookmarks.clear();
    QJsonObject metadata;
    if (!m_bookmarksPath.isEmpty() && loadReplayMetadata(m_bookmarksPath, metadata))
    {
        const QJsonArray marks = metadata.value("bookmarks").toArray();
        for (int i = 0; i < marks.size(); i++)
        {
            const QJsonObject mark = marks[i].toObject();
            Bookmark bookmark;
            bookmark.record = mark.value("record").toInt(-1);
            bookmark.kind = mark.value("kind").toString();
            bookmark.index = i;
            // a game's end is the next one's start
            if (bookmark.record < 0 || bookmark.kind == "game_end")
            {
                continue;
            }
            // game starts are labelled here (translated); other bookmarks keep their label
            const int game = mark.value("game").toInt();
            bookmark.label = game > 0 && bookmark.kind == "game_start"
                ? tr("Game %1").arg(game) : mark.value("label").toString();
            if (bookmark.label.isEmpty())
            {
                bookmark.label = tr("Bookmark");
            }
            m_bookmarks.append(bookmark);
        }
    }

    while (QLayoutItem* item = m_bookmarkLayout->takeAt(0))
    {
        delete item->widget();
        delete item;
    }
    auto addButton = [this](const QString& text, const QString& tip, int record) {
        QPushButton* button = makePlaybackButton(text, LobbyButton::Kind::Secondary, QString(), m_bookmarkRow,
                                                 LobbyButton::Size::Small);
        button->setToolTip(tip);
        connect(button, &QPushButton::clicked, this, [this, record]() { seekTo(record); });
        m_bookmarkLayout->addWidget(button);
        return button;
    };

    QVector<PlaybackTimeline::Mark> marks;
    if (!m_bookmarks.isEmpty())
    {
        // level with the small buttons (28 px, a 2 px lip)
        m_bookmarkLayout->addWidget(makePlaybackCaption(tr("Jump to:"), 28, 2, m_bookmarkRow));
        addButton(tr("Start"), QString(), 0);
        for (const Bookmark& bookmark : m_bookmarks)
        {
            const QString time = PlaybackTimeText(bookmark.record);
            // the button says where it jumps; only a bookmark of one's own
            // has more to say
            QPushButton* button = addButton(bookmark.label + "  " + time,
                bookmark.kind == "user" ? tr("Right-click to rename or delete this bookmark") : QString(),
                bookmark.record);
            if (bookmark.kind == "user")
            {
                button->setContextMenuPolicy(Qt::CustomContextMenu);
                connect(button, &QWidget::customContextMenuRequested, this, [this, button, bookmark](const QPoint& pos) {
                    QMenu menu(this);
                    QAction* rename = menu.addAction(tr("Rename..."));
                    QAction* remove = menu.addAction(tr("Delete"));
                    QAction* chosen = menu.exec(button->mapToGlobal(pos));
                    // the row is rebuilt after either, deleting this button: leave the lambda first
                    if (chosen == rename)
                    {
                        QTimer::singleShot(0, this, [this, bookmark]() { renameBookmark(bookmark); });
                    }
                    else if (chosen == remove)
                    {
                        QTimer::singleShot(0, this, [this, bookmark]() { deleteBookmark(bookmark); });
                    }
                });
            }
            marks.append({bookmark.record, bookmark.label});
        }
        m_bookmarkLayout->addStretch();
    }
    m_bookmarkScroll->setVisible(!m_bookmarks.isEmpty());
    // Widgets added to a shown row stay hidden until Qt shows them later, and
    // a layout leaves hidden widgets out of its size: show them now so the
    // row measures them (polished, with the style sheet's size).
    for (QWidget* widget : m_bookmarkRow->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
    {
        widget->show();
    }
    m_bookmarkRow->ensurePolished();
    m_bookmarkLayout->activate();
    m_bookmarkScroll->setFixedHeight(m_bookmarkRow->sizeHint().height() +
        m_bookmarkScroll->horizontalScrollBar()->sizeHint().height());
    if (m_timeline != nullptr)
    {
        m_timeline->setMarks(marks);
    }
    updateTimeline();
    updateNowShowing();
}

void KailleraPlaybackDialog::updateTimeline()
{
    if (m_timeline == nullptr)
    {
        return;
    }

    // Always there, so the card keeps its size: an empty groove until a
    // recording is picked
    const bool playing = n02::isPlaybackActive();
    const bool restarting = m_restartSeekTarget >= 0;

    if (playing || restarting || m_playbackWasActive)
    {
        m_timeline->setTotal(m_playbackTotal);
        if (!m_timeline->isDragging())
        {
            m_timeline->setPosition(playing ? n02::playbackGetCurrentFrame() : 0);
        }
        m_timeline->setSeekTarget(restarting ? m_restartSeekTarget : m_seekTarget);
    }
    else
    {
        // the selected recording: a click starts it from there
        m_timeline->setTotal(selectedRecordingFrames());
        if (!m_timeline->isDragging())
        {
            m_timeline->setPosition(0);
        }
        m_timeline->setSeekTarget(-1);
    }
}

void KailleraPlaybackDialog::onPlaybackPause()
{
    if (!n02::isPlaybackActive()) return;

    if (!m_isPaused)
    {
        if (CorePauseEmulation())
        {
            m_isPaused = true;
            updatePlaybackControls();
        }
    }
    else
    {
        if (CoreResumeEmulation())
        {
            m_isPaused = false;
            updatePlaybackControls();
        }
    }
}

void KailleraPlaybackDialog::onPlaybackStepForward()
{
    if (!n02::isPlaybackActive() || m_stepping) return;

    // Pause first if running
    if (!m_isPaused)
    {
        CorePauseEmulation();
        m_isPaused = true;
        updatePlaybackControls();
        return;
    }

    // Use M64CMD_ADVANCE_FRAME for precise single-frame stepping,
    // then nudge with resume+pause to force the display to update.
    m_stepping = true;
    CoreAdvanceFrame();
    QTimer::singleShot(50, this, [this]() {
        CoreResumeEmulation();
        QTimer::singleShot(17, this, [this]() {
            CorePauseEmulation();
            m_stepping = false;
        });
    });
}

void KailleraPlaybackDialog::onPlaybackDelete()
{
    if (!m_playbackTable) return;

    int row = selectedPlaybackRow(m_playbackTable);
    if (row < 0) return;

    QTableWidgetItem* fnItem = m_playbackTable->item(row, 5);
    if (!fnItem) return;

    QString filename = fnItem->text();
    // Yes deletes the file: drawn as the lobby draws a destructive button,
    // and still the one Enter presses, as before
    QMessageBox confirm(QMessageBox::Question, "Delete Recording", "Delete \"" + filename + "\"?",
                        QMessageBox::Yes | QMessageBox::No, this);
    confirm.setDefaultButton(QMessageBox::Yes);
    setMessageBoxButtonKind(confirm.button(QMessageBox::Yes), "danger");
    if (confirm.exec() != QMessageBox::Yes)
    {
        return;
    }

    QString fullPath = QDir(getKailleraRecordsDirectory()).filePath(filename);
    QFile::remove(fullPath);
    populatePlaybackList();
}

void KailleraPlaybackDialog::onPlaybackRefresh()
{
    populatePlaybackList();
}

void KailleraPlaybackDialog::onPlaybackOpenFolder()
{
    const QString recordsPath = getKailleraRecordsDirectory();
    QDir().mkpath(recordsPath);
    QDesktopServices::openUrl(QUrl::fromLocalFile(QDir(recordsPath).absolutePath()));
}

void KailleraPlaybackDialog::onPlaybackExport()
{
    if (m_exportProcess != nullptr)
    {
        return;
    }

    if (CoreIsEmulationRunning() || n02::isPlaybackActive())
    {
        QMessageBox::information(this,
                                 "Export MP4",
                                 "Stop playback before exporting a recording.");
        return;
    }

    QString recordingPath;
    int totalFrames = 0;
    const QString gameName = getSelectedRecordingGameName(&recordingPath, &totalFrames);
    if (recordingPath.isEmpty())
    {
        QMessageBox::information(this, "Export MP4", "Select a recording to export first.");
        return;
    }

    if (gameName.isEmpty())
    {
        QMessageBox::warning(this, "Export MP4", "Failed to read the selected recording.");
        return;
    }

    auto* mainWindow = qobject_cast<UserInterface::MainWindow*>(parentWidget());
    if (mainWindow == nullptr)
    {
        QMessageBox::warning(this, "Export MP4", "Unable to resolve the current ROM directory.");
        return;
    }

    const QString romPath = mainWindow->ResolveKailleraRomByName(gameName);
    if (romPath.isEmpty())
    {
        QMessageBox::warning(this,
                             "Export MP4",
                             "Could not find a ROM for:\n" + gameName +
                             "\n\nMake sure the ROM is in the selected ROM directory and the ROM list is refreshed.");
        return;
    }

    const QFileInfo recordingFileInfo(recordingPath);
    QString defaultOutputPath = QDir::toNativeSeparators(
        recordingFileInfo.absoluteDir().filePath(recordingFileInfo.completeBaseName() + ".mp4"));
    // the export window's heading: who played, and the game as the list names it
    QString recordingTitle = gameName;
    const int row = rowForRecording(recordingPath);
    if (row >= 0 && m_playbackTable->item(row, 1) != nullptr && m_playbackTable->item(row, 2) != nullptr)
    {
        recordingTitle = QStringLiteral("%1  ·  %2").arg(m_playbackTable->item(row, 1)->text(),
                                                          m_playbackTable->item(row, 2)->text());
    }
    ExportSettings exportSettings;
    if (!promptForExportSettings(defaultOutputPath, recordingTitle, gameName, exportSettings))
    {
        return;
    }

    const QString ffmpegPath = resolveExportFfmpegPath();
    if (ffmpegPath.isEmpty())
    {
        return;
    }

    startExportProcess(recordingPath,
                       romPath,
                       exportSettings.outputPath,
                       ffmpegPath,
                       exportSettings.renderWidth,
                       exportSettings.renderHeight,
                       exportSettings.includeChat,
                       exportSettings.labelPorts,
                       totalFrames);
}

void KailleraPlaybackDialog::onExportProcessOutput()
{
    if (m_exportProcess == nullptr)
    {
        return;
    }

    processExportOutputText(QString::fromLocal8Bit(m_exportProcess->readAll()));
    updateExportProgressDialog();
}

void KailleraPlaybackDialog::onExportProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    onExportProcessOutput();
    processExportOutputText(QString(), true);
    updateExportProgressDialog();

    const bool canceled = m_exportCanceled;
    const QString outputPath = m_exportOutputPath;
    const QString incomplete = m_exportIncomplete;
    const QString logSummary = summarizeExportLog(m_exportLog);

    resetExportUi();

    if (canceled)
    {
        QMessageBox::information(this, "Export MP4", "Export canceled.");
        return;
    }

    if (exitStatus == QProcess::NormalExit && exitCode == 0)
    {
        showExportFinishedDialog(outputPath, incomplete);
        return;
    }

    QString message = "Export failed.";
    if (!logSummary.isEmpty())
    {
        message += "\n\n" + logSummary;
    }

    QMessageBox::warning(this, "Export MP4", message);
}

void KailleraPlaybackDialog::processExportOutputText(const QString& text, bool finalizePartialLine)
{
    QString normalizedText = text;
    normalizedText.replace('\r', '\n');
    if (!normalizedText.isEmpty())
    {
        m_exportLog += normalizedText;
        m_exportPendingOutput += normalizedText;
    }

    for (;;)
    {
        const int newlineIndex = m_exportPendingOutput.indexOf('\n');
        if (newlineIndex < 0)
        {
            break;
        }

        const QString line = m_exportPendingOutput.left(newlineIndex);
        m_exportPendingOutput.remove(0, newlineIndex + 1);
        processExportOutputLine(line);
    }

    if (finalizePartialLine && !m_exportPendingOutput.trimmed().isEmpty())
    {
        processExportOutputLine(m_exportPendingOutput);
        m_exportPendingOutput.clear();
    }
}

void KailleraPlaybackDialog::processExportOutputLine(const QString& rawLine)
{
    const QString line = rawLine.trimmed();
    if (line.isEmpty() || isExportNoiseLine(line))
    {
        return;
    }

    static const QRegularExpression progressWithTotalRegex("^Captured\\s+(\\d+)\\s*/\\s*(\\d+)\\s+frames\\.\\.\\.$");
    static const QRegularExpression progressWithoutTotalRegex("^Captured\\s+(\\d+)\\s+frames\\.\\.\\.$");

    const QRegularExpressionMatch totalMatch = progressWithTotalRegex.match(line);
    if (totalMatch.hasMatch())
    {
        m_exportCapturedFrames = totalMatch.captured(1).toInt();
        m_exportTotalFrames = std::max(m_exportTotalFrames, totalMatch.captured(2).toInt());
        m_exportStatusLine = "Capturing frames...";
        return;
    }

    const QRegularExpressionMatch partialMatch = progressWithoutTotalRegex.match(line);
    if (partialMatch.hasMatch())
    {
        m_exportCapturedFrames = std::max(m_exportCapturedFrames, partialMatch.captured(1).toInt());
        m_exportStatusLine = "Capturing frames...";
        return;
    }

    if (line.startsWith("Using FFmpeg video encoder: "))
    {
        m_exportVideoEncoder = normalizeStatusLine(line.mid(QString("Using FFmpeg video encoder: ").size()));
        return;
    }

    static const QRegularExpression incompleteRegex("^Replay export incomplete: (\\d+) of (\\d+) inputs$");
    const QRegularExpressionMatch incompleteMatch = incompleteRegex.match(line);
    if (incompleteMatch.hasMatch())
    {
        m_exportIncomplete = tr("The game stopped reading its controllers after %1 of %2 inputs, so the video "
                                "ends there. The replay probably didn't play as the match did.")
                                 .arg(QLocale().toString(incompleteMatch.captured(1).toInt()),
                                      QLocale().toString(incompleteMatch.captured(2).toInt()));
        return;
    }

    if (line.startsWith("Replay export finished: "))
    {
        m_exportStatusLine = "Finalizing MP4...";
        return;
    }

    m_exportStatusLine = normalizeStatusLine(line);
}

double KailleraPlaybackDialog::estimateExportFinalizeSeconds() const
{
    if (!m_exportElapsedTimer.isValid())
    {
        return kExportMinFinalizeSeconds;
    }

    const double elapsedSeconds =
        static_cast<double>(m_exportElapsedTimer.elapsed()) / 1000.0;

    return std::clamp(elapsedSeconds * kExportFinalizeEstimateRatio,
                      kExportMinFinalizeSeconds,
                      kExportMaxFinalizeSeconds);
}

bool KailleraPlaybackDialog::isExportCaptureComplete() const
{
    return m_exportTotalFrames > 0 && m_exportCapturedFrames >= m_exportTotalFrames;
}

bool KailleraPlaybackDialog::isExportFinalizing() const
{
    return isExportCaptureComplete()
        && m_exportProcess != nullptr
        && m_exportProcess->state() != QProcess::NotRunning;
}

double KailleraPlaybackDialog::exportProgressFraction() const
{
    if (m_exportProcess != nullptr && m_exportProcess->state() == QProcess::NotRunning)
    {
        return 1.0;
    }

    if (m_exportTotalFrames <= 0)
    {
        return 0.0;
    }

    const int boundedFrames = std::clamp(m_exportCapturedFrames, 0, m_exportTotalFrames);
    const double captureFraction =
        static_cast<double>(boundedFrames) / static_cast<double>(m_exportTotalFrames);

    if (!isExportFinalizing() || m_exportCaptureCompleteElapsedMs < 0)
    {
        return std::clamp(captureFraction * kExportCapturePhaseFraction, 0.0, 1.0);
    }

    const qint64 finalizingElapsedMs =
        std::max<qint64>(0, m_exportElapsedTimer.elapsed() - m_exportCaptureCompleteElapsedMs);
    const double finalizeFraction = std::clamp(
        static_cast<double>(finalizingElapsedMs) / (estimateExportFinalizeSeconds() * 1000.0),
        0.0,
        1.0);

    const double finalizingRange = kExportFinalizingMaxFraction - kExportCapturePhaseFraction;
    return kExportCapturePhaseFraction + finalizingRange * finalizeFraction;
}

QString KailleraPlaybackDialog::buildExportProgressSummary() const
{
    QStringList lines;
    lines << "Exporting recording to MP4..." << "";

    const double elapsedSeconds = m_exportElapsedTimer.isValid()
        ? static_cast<double>(m_exportElapsedTimer.elapsed()) / 1000.0
        : 0.0;

    if (m_exportTotalFrames > 0)
    {
        const int boundedFrames = std::clamp(m_exportCapturedFrames, 0, m_exportTotalFrames);
        const double percent = exportProgressFraction() * 100.0;
        lines << QString("Progress: %1 / %2 frames (%3%)")
                     .arg(boundedFrames)
                     .arg(m_exportTotalFrames)
                     .arg(QString::number(percent, 'f', 1));
    }
    else if (m_exportCapturedFrames > 0)
    {
        lines << QString("Progress: %1 frames").arg(m_exportCapturedFrames);
    }
    else
    {
        lines << "Progress: starting...";
    }

    lines << QString("Elapsed: %1").arg(formatExportDuration(elapsedSeconds));

    if (elapsedSeconds >= 0.25 && m_exportCapturedFrames > 0)
    {
        const double exportFps = static_cast<double>(m_exportCapturedFrames) / elapsedSeconds;
        const double realtimeMultiplier = exportFps / 60.0;
        lines << QString("Actual rate: %1 fps (%2x realtime)")
                     .arg(QString::number(exportFps, 'f', 1))
                     .arg(QString::number(realtimeMultiplier, 'f', 2));

        if (isExportFinalizing())
        {
            const double finalizeSeconds = estimateExportFinalizeSeconds();
            const double finalizingElapsedSeconds =
                std::max(0.0,
                         elapsedSeconds -
                             (static_cast<double>(m_exportCaptureCompleteElapsedMs) / 1000.0));
            const double etaSeconds = std::max(0.0, finalizeSeconds - finalizingElapsedSeconds);
            lines << QString("ETA: %1").arg(formatExportDuration(etaSeconds));
        }
        else if (m_exportTotalFrames > 0 && m_exportCapturedFrames < m_exportTotalFrames)
        {
            const double remainingFrames = static_cast<double>(m_exportTotalFrames - m_exportCapturedFrames);
            const double etaSeconds = (remainingFrames / exportFps) + estimateExportFinalizeSeconds();
            lines << QString("ETA: %1").arg(formatExportDuration(etaSeconds));
        }
        else if (m_exportTotalFrames > 0)
        {
            lines << QString("ETA: %1").arg(formatExportDuration(estimateExportFinalizeSeconds()));
        }
        else
        {
            lines << "ETA: calculating...";
        }
    }
    else
    {
        lines << "Actual rate: measuring...";
        lines << "ETA: calculating...";
    }

    if (!m_exportVideoEncoder.isEmpty())
    {
        lines << "Encoder: " + m_exportVideoEncoder;
    }

    QString statusLine = m_exportStatusLine;
    if (isExportFinalizing() && (statusLine.isEmpty() || statusLine == "Capturing frames..."))
    {
        statusLine = "Finalizing MP4...";
    }

    if (!statusLine.isEmpty())
    {
        lines << "Status: " + statusLine;
    }
    else
    {
        lines << "Status: Working...";
    }

    return lines.join('\n');
}

void KailleraPlaybackDialog::updateExportProgressDialog()
{
    if (m_exportProgressDialog == nullptr)
    {
        return;
    }

    if (m_exportCaptureCompleteElapsedMs < 0 && isExportCaptureComplete() && m_exportElapsedTimer.isValid())
    {
        m_exportCaptureCompleteElapsedMs = m_exportElapsedTimer.elapsed();
    }

    if (m_exportTotalFrames > 0)
    {
        const int boundedValue = static_cast<int>(std::llround(
            exportProgressFraction() * static_cast<double>(m_exportTotalFrames)));
        if (m_exportProgressDialog->maximum() != m_exportTotalFrames)
        {
            m_exportProgressDialog->setRange(0, m_exportTotalFrames);
        }
        if (m_exportProgressDialog->value() != boundedValue)
        {
            m_exportProgressDialog->setValue(boundedValue);
        }
    }
    else if (m_exportProgressDialog->maximum() != 0)
    {
        m_exportProgressDialog->setRange(0, 0);
    }

    const QString summary = exportSummaryHtml(buildExportProgressSummary());
    if (m_exportProgressDialog->labelText() != summary)
    {
        m_exportProgressDialog->setLabelText(summary);
    }
}

void KailleraPlaybackDialog::onPlaybackDoubleClicked(int row, int column)
{
    (void)column;
    if (row >= 0)
    {
        onPlaybackPlay();
    }
}

#endif // NETPLAY
