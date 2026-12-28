#ifdef NETPLAY

#include "LobbyBrowsePanels.hpp"
#include "LobbySocialWidgets.hpp"

#include <QActionGroup>
#include <QContextMenuEvent>
#include <QDateTime>
#include <QEvent>
#include <QGraphicsOpacityEffect>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QLinearGradient>
#include <QLocale>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QVBoxLayout>

#include <algorithm>
#include <initializer_list>
#include <utility>

namespace UserInterface
{
namespace Dialog
{

using LobbyTheme::Role;
using LobbyTheme::Tokens;

namespace
{
    constexpr int kListMargin = 12;        // where rows start their content, and the featured match its panel
    constexpr int kFeaturedMinWidth = 460; // narrower, the most watched match is just the first row

    QString formatDuration(qint64 startedAtMs)
    {
        if (startedAtMs <= 0)
            return QStringLiteral("—");
        const qint64 elapsedMs = QDateTime::currentMSecsSinceEpoch() - startedAtMs;
        const qint64 total = elapsedMs > 0 ? elapsedMs / 1000 : 0;
        const qint64 h = total / 3600;
        const qint64 m = (total % 3600) / 60;
        const qint64 s = total % 60;
        if (h > 0)
            return QString("%1:%2:%3").arg(h).arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
        return QString("%1:%2").arg(m, 2, 10, QChar('0')).arg(s, 2, 10, QChar('0'));
    }

    QWidget* makeNote(QLabel*& title, QLabel*& body, QWidget* parent)
    {
        auto* note = new QWidget(parent);
        auto* layout = new QVBoxLayout(note);
        layout->setContentsMargins(16, 16, 16, 16);
        layout->setSpacing(5);
        title = new QLabel(note);
        title->setFont(LobbyTheme::pixelFont(11, 0.6));
        title->setAlignment(Qt::AlignCenter);
        title->setWordWrap(true);
        title->setProperty("role", "heading");
        body = new QLabel(note);
        body->setFont(LobbyTheme::uiFont(12));
        body->setAlignment(Qt::AlignCenter);
        body->setWordWrap(true);
        body->setProperty("role", "muted");
        layout->addWidget(title);
        layout->addWidget(body);
        layout->addStretch(1);
        return note;
    }

    // QSettings("RMG-K", "n02") keys: each list drawn a line a row. A list that
    // hasn't been switched starts as the old setting for both had it.
    const char* const kMinimalListsSetting = "RollbackLobby/MinimalLists";
    const char* const kMinimalLiveSetting = "RollbackLobby/MinimalLive";
    const char* const kMinimalRoomsSetting = "RollbackLobby/MinimalRooms";

    bool savedMinimal(const char* key)
    {
        QSettings settings("RMG-K", "n02");
        return settings.value(key, settings.value(kMinimalListsSetting, false)).toBool();
    }

    // The two sides select full or compact rows. The regular toggle supplies
    // the sliding animation, reduced-motion handling and keyboard activation.
    class ListViewSwitch final : public ToggleSwitch
    {
    public:
        explicit ListViewSwitch(QWidget* parent) : ToggleSwitch(QString(), parent)
        {
            setFixedSize(48, 26);
            setToolTip(LiveGallery::tr("Full or compact rows"));
        }

        QSize sizeHint() const override { return size(); }
        QSize minimumSizeHint() const override { return size(); }

    protected:
        void mouseReleaseEvent(QMouseEvent* event) override
        {
            // The release side also handles dragging from one option to the other.
            if (event->button() == Qt::LeftButton && isDown() && rect().contains(event->pos()) &&
                isChecked() == (event->pos().x() >= width() / 2))
            {
                setDown(false);
                event->accept();
                return;
            }
            ToggleSwitch::mouseReleaseEvent(event);
        }

        void keyPressEvent(QKeyEvent* event) override
        {
            if (event->key() == Qt::Key_Left || event->key() == Qt::Key_Right)
            {
                setChecked(event->key() == Qt::Key_Right);
                event->accept();
                return;
            }
            ToggleSwitch::keyPressEvent(event);
        }

        void paintEvent(QPaintEvent*) override
        {
            const Tokens& t = LobbyTheme::tokens();
            QPainter painter(this);
            painter.setRenderHint(QPainter::Antialiasing);
            const QRectF track = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.raise);
            painter.drawRoundedRect(track, 7, 7);
            const QRectF thumb(0.5 + knobPosition() * 23, 0.5, 24, 25);
            painter.setBrush(t.panel);
            painter.setPen(QPen(underMouse() ? t.muted : t.line2, 1));
            painter.drawRoundedRect(thumb, 7, 7);

            painter.setBrush(Qt::NoBrush);
            // Snap both icons to the same pixel rows at fractional display scales.
            const qreal scale = painter.deviceTransform().m22();
            const auto row = [scale](int y) { return qRound(y * scale) / scale; };
            const qreal rows[] = {row(7), row(11), row(15), row(19)};
            QPen iconPen(isChecked() ? t.muted : t.ink, 1.4, Qt::SolidLine, Qt::RoundCap);
            painter.setPen(iconPen);
            painter.drawRoundedRect(QRectF(6, rows[0], 13, rows[3] - rows[0]), 2, 2);
            for (qreal y : {rows[1], rows[2]})
                painter.drawLine(QLineF(6, y, 19, y));
            iconPen.setColor(isChecked() ? t.ink : t.muted);
            painter.setPen(iconPen);
            for (qreal y : rows)
                painter.drawLine(QLineF(29, y, 42, y));
            if (hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange))
            {
                painter.setPen(QPen(t.accent, 1));
                painter.drawRoundedRect(track, 7, 7);
            }
        }
    };

    // A list's search box, under its header: the button opens it, and closes
    // and clears it, as Escape does.
    class SearchEdit : public QLineEdit
    {
    public:
        SearchEdit(IconButton* button, const QString& placeholder, QWidget* parent)
            : QLineEdit(parent), m_button(button)
        {
            setPlaceholderText(placeholder);
            setClearButtonEnabled(true);
            setVisible(false);
            button->setCheckable(true);
        }

        void addTo(QVBoxLayout* column)
        {
            auto* wrap = new QVBoxLayout;
            wrap->setContentsMargins(8, 0, 8, 0);
            wrap->addWidget(this);
            column->addLayout(wrap);
            connect(m_button, &QToolButton::toggled, this, [this, wrap](bool on) {
                setVisible(on);
                wrap->setContentsMargins(8, on ? 6 : 0, 8, on ? 6 : 0);
                if (on)
                    setFocus();
                else
                    clear();
            });
        }

    protected:
        void keyPressEvent(QKeyEvent* event) override
        {
            if (event->key() == Qt::Key_Escape)
                m_button->setChecked(false);
            else
                QLineEdit::keyPressEvent(event);
        }

    private:
        IconButton* m_button;
    };

    void applyTag(StatusTag* badge, const BrowseGameSettings::Tag& tag)
    {
        badge->setTag(tag.color, tag.text, tag.icon);
        badge->setAccessibleName(tag.text);
    }

    // The title and numbers stay on the first line. Move the middle columns
    // together so their labels, tooltips and actions survive a resize.
    class CompactRow : public QWidget
    {
    public:
        CompactRow(QWidget* parent, int gap) : QWidget(parent)
        {
            auto* lines = new QVBoxLayout(this);
            lines->setContentsMargins(0, 0, 0, 0);
            lines->setSpacing(0);
            for (auto* line : {m_top, m_bottom})
            {
                line->setSpacing(gap);
                lines->addLayout(line);
            }
        }

        QHBoxLayout* top() const { return m_top; }

        void addDetail(QWidget* widget)
        {
            if (m_details.isEmpty())
                m_index = m_top->count();
            m_details.append(widget);
            m_top->addWidget(widget);
        }

        bool wrapped() const { return m_bottom->count() > 0; }

        // All rows use the same text proportions and reserve the same space
        // for fixed columns, even when a particular room has no tag.
        void setColumns(std::initializer_list<std::pair<QWidget*, int>> columns)
        {
            for (const auto& [widget, width] : columns)
            {
                auto* line = m_top->indexOf(widget) >= 0 ? m_top : m_bottom;
                const int index = line->indexOf(widget);
                if (line->stretch(index) != width)
                    line->setStretch(index, width);
            }
            const int gap = m_top->spacing();
            m_needed = -gap;
            for (auto* line : {m_top, m_bottom})
            {
                for (int i = 0; i < line->count(); ++i)
                {
                    const auto* item = line->itemAt(i);
                    if (!item->isEmpty())
                        m_needed += gap + std::max(line->stretch(i), item->sizeHint().width());
                }
            }
        }

        void fit(int available)
        {
            const bool wrap = m_needed > available;
            if (wrap == wrapped())
                return;
            auto* source = wrap ? m_top : m_bottom;
            auto* target = wrap ? m_bottom : m_top;
            int index = wrap ? 0 : m_index;
            for (QWidget* widget : m_details)
            {
                const int stretch = source->stretch(source->indexOf(widget));
                source->removeWidget(widget);
                target->insertWidget(index++, widget, stretch);
            }
        }

    private:
        QHBoxLayout* m_top = new QHBoxLayout;
        QHBoxLayout* m_bottom = new QHBoxLayout;
        QList<QWidget*> m_details;
        int m_index = 0;
        int m_needed = 0;
    };

    // Include an expanded row in the measurements too, so opening its
    // details doesn't move the columns or change the height of its neighbors.
    template<typename Row>
    void alignCompactRows(const QHash<quint64, Row*>& rows)
    {
        typename Row::Columns columns;
        for (const Row* row : rows)
            row->measureColumns(columns);
        for (Row* row : rows)
            row->setColumns(columns);
    }

    // Keep whole tags in priority order when space runs out.
    class GameOptionTags : public QWidget
    {
    public:
        explicit GameOptionTags(QWidget* parent) : QWidget(parent)
        {
            setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        }

        void setTags(const BrowseGameSettings& settings, bool compact = false)
        {
            m_count = settings.tags.size();
            if (compact)
                m_count = settings.hasRoster ? 1 : 0;
            setToolTip(settings.tip);
            setAccessibleName(settings.tip);
            for (int i = 0; i < m_count; ++i)
            {
                const auto& tag = settings.tags[i];
                if (i == m_tags.size())
                    m_tags.append(new StatusTag(tag.color, this));
                applyTag(m_tags[i], tag);
            }
            updateGeometry();
            fit(width());
            setVisible(m_count > 0);
        }

        void reserveColumn(int width)
        {
            setFixedWidth(width);
            setVisible(width > 0);
        }

        // The full room row can grow to show every tag, even a mixed set
        // with all three badges on a narrow panel.
        int wrapTo(int available)
        {
            m_wrap = true;
            const int needed = fit(available);
            setFixedHeight(needed);
            return needed;
        }

        QSize minimumSizeHint() const override
        {
            return m_count ? m_tags.first()->sizeHint() : QSize(0, 0);
        }

        QSize sizeHint() const override
        {
            QSize size = minimumSizeHint();
            for (int i = 1; i < m_count; ++i)
                size.rwidth() += kGap + m_tags[i]->sizeHint().width();
            return size;
        }

    protected:
        void resizeEvent(QResizeEvent*) override { fit(width()); }

    private:
        int fit(int available)
        {
            int x = 0, y = 0;
            for (int i = 0; i < m_tags.size(); ++i)
            {
                if (i >= m_count)
                {
                    m_tags[i]->hide();
                    continue;
                }
                const QSize size = m_tags[i]->sizeHint();
                if (m_wrap && x && x + size.width() > available)
                {
                    x = 0;
                    y += size.height() + kGap;
                }
                m_tags[i]->setGeometry(x, y, size.width(), size.height());
                m_tags[i]->setVisible(x + size.width() <= available);
                x += size.width() + kGap;
            }
            return y + minimumSizeHint().height();
        }

        static constexpr int kGap = 4;
        QList<StatusTag*> m_tags;
        int m_count = 0;
        bool m_wrap = false;
    };
} // namespace

ToggleSwitch* makeListViewSwitch(QWidget* parent)
{
    return new ListViewSwitch(parent);
}

// ── Live matches ─────────────────────────────────────────────────────

namespace
{
    // Whose name, if anyone's, is under pos. The widgets showing one carry it in
    // a "playerName" property.
    QString playerNameAt(QWidget* root, const QPoint& pos)
    {
        for (QWidget* widget = root->childAt(pos); widget && widget != root; widget = widget->parentWidget())
        {
            const QVariant name = widget->property("playerName");
            if (name.isValid())
                return name.toString();
        }
        return QString();
    }

    QString countryName(const QString& code)
    {
        if (code.isEmpty())
            return QString();
        const QLocale::Territory territory = QLocale::codeToTerritory(code);
        return territory != QLocale::AnyTerritory ? QLocale::territoryToString(territory) : code;
    }
} // namespace

// A player's flag and name.
class PlayerTag : public QWidget
{
public:
    explicit PlayerTag(QWidget* parent)
        : QWidget(parent)
    {
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(5);
        m_flag = new CountryFlag(this);
        m_name = new ElidedLabel(Role::Ink, this);
        layout->addWidget(m_flag);
        layout->addWidget(m_name);
    }

    void set(const LiveMatchView::Player& player, const QFont& font)
    {
        m_flag->setCountry(player.country);
        m_hasFlag = !m_flag->isHidden();
        m_flag->setVisible(m_hasFlag && m_flagShown);
        m_name->setFont(font);
        m_name->setText(player.name);
        setProperty("playerName", player.name);
    }

    void setFlagShown(bool shown)
    {
        m_flagShown = shown;
        m_flag->setVisible(m_hasFlag && shown);
    }

    // The width that shows the whole name and the flag.
    int fullWidth() const
    {
        return (m_hasFlag ? m_flag->width() + layout()->spacing() : 0) + m_name->sizeHint().width();
    }

private:
    CountryFlag* m_flag;
    ElidedLabel* m_name;
    bool m_hasFlag = false;
    bool m_flagShown = true;
};

// Everyone in a match on one line: "Ann vs Bo" for two players, the names side
// by side for more. Long names elide rather than widen the list.
class PlayersLine : public QWidget
{
public:
    explicit PlayersLine(QWidget* parent)
        : QWidget(parent)
    {
        auto* layout = new QHBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        layout->setSizeConstraint(QLayout::SetNoConstraint);
        for (int i = 0; i < 4; ++i)
        {
            if (i > 0)
            {
                QLabel*& gap = m_gaps[i - 1];
                gap = new QLabel(this);
                gap->setFont(LobbyTheme::pixelFont(10));
                gap->setProperty("role", "faint");
                gap->setAlignment(Qt::AlignCenter);
                layout->addWidget(gap);
            }
            m_tags[i] = new PlayerTag(this);
            layout->addWidget(m_tags[i]);
        }
        m_fallback = new ElidedLabel(Role::Ink, this);
        layout->addWidget(m_fallback);
        layout->addStretch(1);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    // fallback stands in when the room lists no players.
    void set(const QList<LiveMatchView::Player>& players, const QString& fallback, const QFont& font)
    {
        const int shown = std::min<int>(players.size(), 4);
        for (int i = 0; i < 4; ++i)
        {
            m_tags[i]->setVisible(i < shown);
            if (i < shown)
                m_tags[i]->set(players.at(i), font);
            if (i > 0)
            {
                m_gaps[i - 1]->setVisible(i < shown);
                m_gaps[i - 1]->setText(shown == 2 ? QStringLiteral("vs") : QString());
                m_gaps[i - 1]->setFixedWidth(shown == 2 ? 28 : 12);
            }
        }
        m_fallback->setFont(font);
        m_fallback->setText(fallback);
        m_fallback->setVisible(shown == 0);
        m_lineHeight = std::max(16, QFontMetrics(font).height());
        updateGeometry();
        fitFlags();
    }

    QSize sizeHint() const override { return QSize(40, m_lineHeight); }
    QSize minimumSizeHint() const override { return QSize(0, m_lineHeight); }

    int fullWidth() const
    {
        if (!m_fallback->isHidden())
            return m_fallback->sizeHint().width();
        int needed = 0;
        for (int i = 0; i < 4; ++i)
        {
            if (m_tags[i]->isHidden())
                continue;
            needed += m_tags[i]->fullWidth() + (i > 0 ? m_gaps[i - 1]->maximumWidth() : 0);
        }
        return needed;
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        fitFlags();
    }

private:
    // The names matter more: when the line is too short for both, the flags go.
    void fitFlags()
    {
        const bool fits = fullWidth() <= width();
        for (auto* tag : m_tags)
            tag->setFlagShown(fits);
    }

    PlayerTag* m_tags[4] = {};
    QLabel* m_gaps[3] = {};
    ElidedLabel* m_fallback = nullptr;
    int m_lineHeight = 16;
};

// Tags and short words on one line that never sets its row's width. Short of
// room for all of them, it keeps the most important ones that fit and hides
// the rest whole, so no tag is cut and the row's buttons always show.
class FittingLine : public QWidget
{
public:
    explicit FittingLine(QWidget* parent)
        : QWidget(parent)
    {
        m_layout = new QHBoxLayout(this);
        m_layout->setContentsMargins(0, 0, 0, 0);
        m_layout->setSpacing(6);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    }

    QHBoxLayout* lineLayout() const { return m_layout; }

    // Who stays when there isn't room for everyone, most important first. A
    // label that elides can be named twice: first for its minimum, then for
    // the width setReadable() gives it, before whatever is ranked below.
    void setRanking(const QList<QWidget*>& ranking) { m_ranking = ranking; }

    // A secondary badge can require an earlier badge to have fit first.
    void setWanted(QWidget* item, bool wanted, QWidget* prerequisite = nullptr)
    {
        if (wanted)
            m_wanted.insert(item, prerequisite);
        else
            m_wanted.remove(item);
    }

    void setReadable(QWidget* item, int width) { m_readable.insert(item, width); }

    // Shows what fits: on every resize, and again after an item's text changes.
    void fit()
    {
        int room = width();
        QHash<QWidget*, int> shown; // and the room each has taken
        QList<QWidget*> seen;
        for (QWidget* item : m_ranking)
        {
            const bool again = seen.contains(item);
            seen.append(item);
            if (!m_wanted.contains(item) || (again && !shown.contains(item)))
                continue;
            if (QWidget* prerequisite = m_wanted.value(item); prerequisite && !shown.contains(prerequisite))
                continue;
            if (again)
            {
                // As much more of its text as there's room for, up to readable.
                const int more = std::min(item->sizeHint().width(), m_readable.value(item)) - shown.value(item);
                room -= std::clamp(more, 0, std::max(room, 0));
                continue;
            }
            // As narrow as the layout would make it: a label that elides
            // needs only its minimum.
            const bool shrinks = int(item->sizePolicy().horizontalPolicy()) & QSizePolicy::ShrinkFlag;
            const int least = std::max(item->minimumWidth(), shrinks ? item->minimumSizeHint().width()
                                                                     : item->sizeHint().width());
            const int need = least + (shown.isEmpty() ? 0 : m_layout->spacing());
            if (need <= room)
            {
                room -= need;
                shown.insert(item, least);
            }
        }
        for (QWidget* item : m_ranking)
        {
            const bool show = shown.contains(item);
            if (item->isHidden() == show)
                item->setVisible(show);
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        fit();
    }

private:
    QHBoxLayout* m_layout = nullptr;
    QList<QWidget*> m_ranking;
    QHash<QWidget*, QWidget*> m_wanted;
    QHash<QWidget*, int> m_readable;
};

// What a row and the featured match share: the watch button, fading out a
// match there's nothing to do with, and the mouse.
class LiveMatchBase : public QFrame
{
    Q_OBJECT

public:
    explicit LiveMatchBase(QWidget* parent)
        : QFrame(parent)
    {
        setAttribute(Qt::WA_Hover);
        setContextMenuPolicy(Qt::DefaultContextMenu);
    }

    quint64 roomId() const { return m_view.roomId; }

    virtual void apply(const LiveMatchView& view)
    {
        m_view = view;
        update();
    }

    virtual void updateDuration() = 0;

signals:
    void watchRequested(quint64 roomId);
    void watchInWindowRequested(quint64 roomId);
    void stopWatchingRequested(quint64 roomId);
    void joinRequested(quint64 roomId);
    void contextMenuRequested(quint64 roomId, const QPoint& globalPos);
    void playerMenuRequested(const QString& name, const QPoint& globalPos);

protected:
    bool canWatch() const
    {
        return m_view.matchId != 0 && m_view.hasRom && !m_view.inRoom && !m_view.watching && !m_view.mine;
    }

    // A window of its own can open from inside a room, or beside a game; never
    // on this client's own match.
    bool canWatchInWindow() const
    {
        return m_view.matchId != 0 && m_view.hasRom && !m_view.mine;
    }

    // Watch's own way in (kWatchOpensViewerWindow): a window, or the main window.
    bool canWatchByDefault() const
    {
        return kWatchOpensViewerWindow ? canWatchInWindow() : canWatch();
    }

    // The button beside Watch, there only while Watch plays in the main window.
    bool showsWindowButton() const
    {
        return !kWatchOpensViewerWindow && canWatchInWindow();
    }

    // The main window shows a live replay, this one or another.
    bool watchingHere() const
    {
        return (m_view.watching && !m_view.watchingInWindow) || m_view.watchingOther;
    }

    bool canJoin() const
    {
        return m_view.openSeats > 0 && m_view.openSeats >= m_view.seatsNeeded && m_view.hasRom &&
               (!m_view.inRoom || m_view.canSwitchRooms) &&
               !watchingHere();
    }

    // The button beside Watch that opens the match in a window of its own.
    void applyWindowButton(IconButton* button) const
    {
        button->setVisible(showsWindowButton());
        button->setToolTip(m_view.watchingInWindow
            ? tr("Bring its window to the front")
            : tr("Watch in a new window (Ctrl+double-click)"));
        // An icon alone says nothing to a screen reader.
        button->setAccessibleName(button->toolTip());
    }

    // The watch button's face for this match's state, shared so the row and the
    // featured match can't disagree. A match that can't be watched says why,
    // unless there's a seat to take instead.
    void applyWatchButton(LobbyButton* button) const
    {
        button->setVisible(true);
        button->setEnabled(true);
        button->setDashed(false);
        button->setKind(LobbyButton::Kind::Secondary);
        button->setIconName(QStringLiteral("eye-line"));
        button->setToolTip(QString());
        if (m_view.matchId == 0 || !m_view.hasRom)
        {
            const bool noReplay = m_view.matchId == 0;
            button->setVisible(!canJoin());
            button->setText(noReplay ? tr("No replay") : tr("Missing ROM"));
            button->setIconName(QString());
            button->setEnabled(false);
            button->setDashed(true);
            button->setToolTip(noReplay ? tr("This room doesn't allow spectators.")
                                        : QString());
        }
        else if (m_view.watching)
        {
            button->setText(tr("Stop"));
            button->setIconName(QStringLiteral("stop-fill"));
            button->setToolTip(m_view.watchingInWindow ? tr("Stop watching this match and close its window.")
                                                       : QString());
        }
        else if (m_view.mine)
        {
            button->setText(tr("Watch"));
            button->setEnabled(false);
            button->setToolTip(tr("You're in this match."));
        }
        else if (kWatchOpensViewerWindow)
        {
            // A window of its own opens from a room too, and beside another watch.
            button->setText(tr("Watch"));
            button->setToolTip(tr("Right-click the match to watch in the main window."));
        }
        else if (m_view.inRoom)
        {
            button->setText(tr("Watch"));
            button->setEnabled(false);
            button->setToolTip(tr("Leave your room to watch a match."));
        }
        else if (m_view.watchingOther)
        {
            button->setText(tr("Switch"));
            button->setToolTip(tr("Stop what you're watching and watch this match instead."));
        }
        else
        {
            button->setText(tr("Watch"));
        }
    }

    // Wide enough for every face applyWatchButton gives it, so the columns
    // beside it line up from row to row.
    int widestWatchFace(LobbyButton* button) const
    {
        const std::pair<QString, QString> faces[] = {
            {tr("Watch"), QStringLiteral("eye-line")}, {tr("Switch"), QStringLiteral("eye-line")},
            {tr("Stop"), QStringLiteral("stop-fill")}, {tr("No replay"), QString()}, {tr("Missing ROM"), QString()},
        };
        int widest = 0;
        for (const auto& [text, icon] : faces)
        {
            button->setText(text);
            button->setIconName(icon);
            widest = std::max(widest, button->sizeHint().width());
        }
        return widest;
    }

    void onWatchClicked()
    {
        if (m_view.watching)
            emit stopWatchingRequested(m_view.roomId);
        else
            emit watchRequested(m_view.roomId);
    }

    void applyDim()
    {
        const bool dim = (m_view.matchId == 0 || !m_view.hasRom) && !canJoin();
        if (dim && !graphicsEffect())
        {
            auto* effect = new QGraphicsOpacityEffect(this);
            effect->setOpacity(0.6);
            setGraphicsEffect(effect);
        }
        else if (!dim && graphicsEffect())
        {
            setGraphicsEffect(nullptr);
        }
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton)
            return;
        // Ctrl opens a window of its own. A match already being watched
        // brings its window forward, wherever that is.
        if ((event->modifiers() & Qt::ControlModifier) && canWatchInWindow())
            emit watchInWindowRequested(m_view.roomId);
        else if (canWatchByDefault() || (m_view.watching && canWatchInWindow()))
            emit watchRequested(m_view.roomId);
    }

    // Taken, so the release that opens the window comes here too.
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::MiddleButton)
        {
            event->accept();
            return;
        }
        QFrame::mousePressEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::MiddleButton && canWatchInWindow() &&
            rect().contains(event->position().toPoint()))
        {
            emit watchInWindowRequested(m_view.roomId);
            return;
        }
        QFrame::mouseReleaseEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        const QString player = playerNameAt(this, event->pos());
        if (!player.isEmpty())
            emit playerMenuRequested(player, event->globalPos());
        else
            emit contextMenuRequested(m_view.roomId, event->globalPos());
    }

    LiveMatchView m_view;
};

// One match as a compact row: the game, who's playing, for how long and to how
// many. A click opens the rest (in the minimal list, only the chevron): the
// room, each player's country and connection, and when it started.
class LiveMatchRow : public LiveMatchBase
{
    Q_OBJECT

public:
    explicit LiveMatchRow(QWidget* parent)
        : LiveMatchBase(parent)
    {
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(kListMargin, 8, kListMargin - 4, 8);
        root->setSpacing(0);

        auto* line = new QHBoxLayout;
        line->setSpacing(10);
        m_badge = new GameBadge(32, this);
        line->addWidget(m_badge);

        auto* text = new QVBoxLayout;
        text->setSpacing(1);
        m_players = new PlayersLine(this);
        text->addWidget(m_players);
        // Only as wide as the buttons leave it: in a narrow list what's on it
        // gives way, rather than the row growing past the panel's edge.
        m_sub = new FittingLine(this);
        QHBoxLayout* sub = m_sub->lineLayout();
        m_watchingTag = new StatusTag(StatusTag::Kind::Purple, m_sub);
        m_watchingTag->setTag(StatusTag::Kind::Purple, tr("Watching"));
        m_modded = new IconLabel(QStringLiteral("wrench"), Role::Warn, 12, m_sub);
        m_game = new ElidedLabel(Role::Ink2, m_sub);
        setToolTipWhenElided(m_badge, [this]() { return !m_game->isVisible() || m_game->isElided(); });
        m_game->setFont(LobbyTheme::uiFont(11));
        m_noReplayTag = new StatusTag(StatusTag::Kind::Neutral, m_sub);
        m_noReplayTag->setTag(StatusTag::Kind::Neutral, tr("No replay"));
        m_seats = new ElidedLabel(Role::Ok, m_sub);
        m_seats->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        // With a game options tag on the line too, the game's name gives way first.
        m_seats->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
        sub->addWidget(m_watchingTag);
        sub->addWidget(m_modded);
        sub->addWidget(m_game);
        // Let FittingLine budget each badge separately so the game name
        // can use all the space left over after the last badge that fits.
        QList<QWidget*> ranking = {m_modded, m_watchingTag, m_noReplayTag, m_seats};
        for (auto& tag : m_settingsTags)
        {
            tag = new StatusTag(StatusTag::Kind::Accent, m_sub);
            sub->addWidget(tag);
            ranking.append(tag);
        }
        sub->addWidget(m_noReplayTag);
        sub->addWidget(m_seats);
        sub->addStretch(1);
        // Short of room, the state tags stay, then the open seats (what Join
        // is for), then the game's settings; the game's name goes first, as
        // the badge still says which.
        ranking.append(m_game);
        m_sub->setRanking(ranking);
        m_sub->setWanted(m_game, true);
        // As tall with nothing left on it as with the game's name.
        m_sub->setMinimumHeight(m_game->sizeHint().height());
        text->addWidget(m_sub);
        line->addLayout(text, 1);

        // How long, over how many watching, like the two lines beside the badge.
        m_meta = new QWidget(this);
        auto* meta = new QVBoxLayout(m_meta);
        meta->setContentsMargins(0, 0, 0, 0);
        meta->setSpacing(2);
        m_time = new QLabel(m_meta);
        m_time->setFont(LobbyTheme::uiFont(12, QFont::Bold));
        m_time->setProperty("role", "heading");
        m_time->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        meta->addWidget(m_time);
        m_viewerBox = new QWidget(m_meta);
        auto* viewers = new QHBoxLayout(m_viewerBox);
        viewers->setContentsMargins(0, 0, 0, 0);
        viewers->setSpacing(3);
        m_viewerIcon = new IconLabel(QStringLiteral("eye-line"), Role::Muted, 12, m_viewerBox);
        m_viewers = new ElidedLabel(Role::Muted, m_viewerBox);
        m_viewers->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        m_viewers->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        viewers->addStretch(1);
        viewers->addWidget(m_viewerIcon);
        viewers->addWidget(m_viewers);
        meta->addWidget(m_viewerBox);
        m_meta->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
        m_meta->setMinimumWidth(QFontMetrics(m_time->font()).horizontalAdvance(QStringLiteral("00:00")) + 2);
        line->addWidget(m_meta);

        auto* actions = new QHBoxLayout;
        actions->setSpacing(6);
        m_join = new LobbyButton(tr("Join"), LobbyButton::Kind::Secondary, this);
        m_join->setObjectName("MatchJoinButton");
        m_join->setButtonSize(LobbyButton::Size::Small);
        m_join->setToolTip(tr("Take the free seat. The host can then add you to the game."));
        actions->addWidget(m_join);
        m_watch = new LobbyButton(tr("Watch"), LobbyButton::Kind::Secondary, this);
        m_watch->setObjectName("MatchWatchButton");
        m_watch->setButtonSize(LobbyButton::Size::Small);
        m_watch->setMinimumWidth(widestWatchFace(m_watch));
        actions->addWidget(m_watch);
        m_watchWindow = new IconButton(QStringLiteral("external-link-line"), 22, this);
        m_watchWindow->setObjectName("MatchWatchWindowButton");
        // Kept in the layout while hidden, so the columns still line up; not
        // when Watch opens a window itself, and the button never shows.
        QSizePolicy windowPolicy = m_watchWindow->sizePolicy();
        windowPolicy.setRetainSizeWhenHidden(!kWatchOpensViewerWindow);
        m_watchWindow->setSizePolicy(windowPolicy);
        actions->addWidget(m_watchWindow);
        m_more = new IconButton(QStringLiteral("arrow-right-s-line"), 22, this);
        m_more->setObjectName("MatchMoreButton");
        m_more->setAccessibleName(tr("Show details"));
        actions->addWidget(m_more);
        line->addLayout(actions);
        // In the minimal list this line is part of what a click opens; until
        // then the single line below stands in for it.
        m_full = new QWidget(this);
        line->setContentsMargins(0, 0, 0, 0);
        m_full->setLayout(line);
        root->addWidget(m_full);

        // The minimal line: the game, who's playing, seats, for how long, to how many.
        m_compact = new CompactRow(this, 8);
        auto* compact = m_compact->top();
        m_compactBadge = new GameBadge(20, m_compact);
        compact->addWidget(m_compactBadge);
        m_compactModded = new IconLabel(QStringLiteral("wrench"), Role::Warn, 12, m_compact);
        compact->addWidget(m_compactModded);
        m_compactPlayers = new PlayersLine(m_compact);
        compact->addWidget(m_compactPlayers, 3);
        // The game and its open seats share a column.
        m_compactGameBox = new QWidget(m_compact);
        m_compactGameBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* gameLine = new QHBoxLayout(m_compactGameBox);
        gameLine->setContentsMargins(0, 0, 0, 0);
        gameLine->setSpacing(8);
        m_compactGame = new ElidedLabel(Role::Ink2, m_compactGameBox);
        setToolTipWhenElided(m_compactBadge, [this]() { return !m_compactGame->isVisible() || m_compactGame->isElided(); });
        m_compactGame->setFont(LobbyTheme::uiFont(11));
        m_compactGame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        gameLine->addWidget(m_compactGame, 1);
        // The pointer's Watch or Join goes here, before the seats, so the text
        // under it elides and nothing else on the line moves. As tall as the
        // chevron, so the row keeps its height.
        m_hoverJoin = new LobbyButton(tr("Join"), LobbyButton::Kind::Secondary, m_compactGameBox);
        m_hoverJoin->setObjectName("MatchHoverJoinButton");
        m_hoverJoin->setToolTip(m_join->toolTip());
        m_hoverWatch = new LobbyButton(tr("Watch"), LobbyButton::Kind::Secondary, m_compactGameBox);
        m_hoverWatch->setObjectName("MatchHoverWatchButton");
        for (LobbyButton* button : {m_hoverJoin, m_hoverWatch})
        {
            button->setButtonSize(LobbyButton::Size::Compact);
            button->setFixedHeight(22);
            button->setVisible(false);
            gameLine->addWidget(button);
        }
        m_hoverWatchWindow = new IconButton(QStringLiteral("external-link-line"), 22, m_compactGameBox);
        m_hoverWatchWindow->setObjectName("MatchHoverWatchWindowButton");
        m_hoverWatchWindow->setVisible(false);
        gameLine->addWidget(m_hoverWatchWindow);
        m_compactSeats = new ElidedLabel(Role::Ok, m_compactGameBox);
        m_compactSeats->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        // Let the seat count elide before clipping the hover action.
        gameLine->addWidget(m_compactSeats);
        m_compact->addDetail(m_compactGameBox);
        m_compactTags = new GameOptionTags(m_compact);
        m_compact->addDetail(m_compactTags);
        m_compactMeta = new QWidget(m_compact);
        auto* compactMeta = new QHBoxLayout(m_compactMeta);
        compactMeta->setContentsMargins(0, 0, 0, 0);
        compactMeta->setSpacing(3);
        m_compactTime = new QLabel(m_compactMeta);
        m_compactTime->setFont(LobbyTheme::uiFont(12, QFont::Bold));
        m_compactTime->setProperty("role", "heading");
        compactMeta->addWidget(m_compactTime);
        compactMeta->addSpacing(7);
        m_compactViewerIcon = new IconLabel(QStringLiteral("eye-line"), Role::Muted, 12, m_compactMeta);
        compactMeta->addWidget(m_compactViewerIcon);
        m_compactViewers = new ElidedLabel(Role::Muted, m_compactMeta);
        m_compactViewers->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        compactMeta->addWidget(m_compactViewers);
        // A match without a replay keeps the space, so its time lines up with the rest.
        for (QWidget* keep : {static_cast<QWidget*>(m_compactViewerIcon), static_cast<QWidget*>(m_compactViewers)})
        {
            QSizePolicy policy = keep->sizePolicy();
            policy.setRetainSizeWhenHidden(true);
            keep->setSizePolicy(policy);
        }
        compact->addWidget(m_compactMeta);
        m_compactMore = new IconButton(QStringLiteral("arrow-right-s-line"), 22, m_compact);
        m_compactMore->setObjectName("MatchMoreButton");
        m_compactMore->setAccessibleName(tr("Show details"));
        compact->addWidget(m_compactMore);
        root->addWidget(m_compact);
        m_compact->setVisible(false);

        // The details line up under the names.
        m_details = new QWidget(this);
        auto* details = new QVBoxLayout(m_details);
        details->setContentsMargins(32 + 10, 9, 6, 1);
        details->setSpacing(7);
        auto* grid = new QGridLayout;
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setHorizontalSpacing(7);
        grid->setVerticalSpacing(5);
        for (int i = 0; i < 4; ++i)
        {
            DetailLine& d = m_lines[i];
            d.chip = new PortChip(i + 1, m_details);
            d.flag = new CountryFlag(m_details);
            d.name = new ElidedLabel(Role::Ink, m_details);
            d.name->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
            d.country = new ElidedLabel(Role::Muted, m_details);
            d.country->setFont(LobbyTheme::uiFont(11));
            d.connectionIcon = new ConnectionGlyph(m_details);
            d.connection = new ElidedLabel(Role::Muted, m_details);
            d.connection->setFont(LobbyTheme::uiFont(11));
            grid->addWidget(d.chip, i, 0);
            grid->addWidget(d.flag, i, 1);
            grid->addWidget(d.name, i, 2);
            grid->addWidget(d.country, i, 3);
            grid->addWidget(d.connectionIcon, i, 4);
            grid->addWidget(d.connection, i, 5);
        }
        grid->setColumnMinimumWidth(3, 20);
        grid->setColumnStretch(6, 1);
        details->addLayout(grid);
        m_roomLine = new ElidedLabel(Role::Muted, m_details);
        m_roomLine->setFont(LobbyTheme::uiFont(11));
        m_roomLine->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        details->addWidget(m_roomLine);
        root->addWidget(m_details);
        m_details->setVisible(false);

        connect(m_watch, &QPushButton::clicked, this, [this]() { onWatchClicked(); });
        connect(m_watchWindow, &QToolButton::clicked, this, [this]() { emit watchInWindowRequested(m_view.roomId); });
        connect(m_join, &QPushButton::clicked, this, [this]() { emit joinRequested(m_view.roomId); });
        connect(m_hoverWatch, &QPushButton::clicked, m_watch, &QPushButton::click);
        connect(m_hoverWatchWindow, &QToolButton::clicked, m_watchWindow, &QToolButton::click);
        connect(m_hoverJoin, &QPushButton::clicked, m_join, &QPushButton::click);
        connect(m_more, &QToolButton::clicked, this, [this]() { emit toggled(m_view.roomId); });
        connect(m_compactMore, &QToolButton::clicked, this, [this]() { emit toggled(m_view.roomId); });
    }

    void apply(const LiveMatchView& view) override
    {
        LiveMatchBase::apply(view);
        m_badge->setGame(view.game, view.coverPath);
        m_badge->setToolTip(view.game);
        // Three or four names share the line, so they come down a size.
        const int namePx = view.players.size() > 2 ? 12 : 13;
        m_players->set(view.players, view.roomName, LobbyTheme::uiFont(namePx, QFont::DemiBold));
        m_game->setText(view.game);

        const bool joinable = canJoin();
        int index = 0;
        StatusTag* previous = nullptr;
        for (StatusTag* tag : m_settingsTags)
        {
            const bool wanted = index < view.settings.tags.size();
            m_sub->setWanted(tag, wanted, previous);
            if (wanted)
            {
                applyTag(tag, view.settings.tags[index]);
                tag->setToolTip(view.settings.tip);
            }
            previous = tag;
            ++index;
        }
        m_compactTags->setTags(view.settings, true);
        m_sub->setWanted(m_modded, view.settings.modded);
        m_modded->setToolTip(view.settings.tip);
        m_compactModded->setVisible(view.settings.modded);
        m_compactModded->setToolTip(view.settings.tip);
        m_seats->setText(view.openSeats == 1 ? tr("1 seat open") : tr("%1 seats open").arg(view.openSeats));
        m_sub->setWanted(m_watchingTag, view.watching);
        m_sub->setWanted(m_noReplayTag, view.matchId == 0 && joinable);
        m_sub->setWanted(m_seats, view.openSeats > 0);
        m_sub->fit();

        m_streaming = view.matchId != 0;
        m_viewerIcon->setVisible(m_streaming);
        m_viewers->setVisible(m_streaming);
        m_viewers->setText(QString::number(view.viewers));
        m_viewerIcon->setRole(view.viewers > 0 ? Role::Muted : Role::Faint);
        m_viewers->setRole(view.viewers > 0 ? Role::Muted : Role::Faint);
        updateDuration();

        applyWatchButton(m_watch);
        applyWindowButton(m_watchWindow);
        m_hoverWatchWindow->setToolTip(m_watchWindow->toolTip());
        m_hoverWatchWindow->setAccessibleName(m_watchWindow->toolTip());
        m_join->setVisible(joinable);
        applyDim();

        for (int i = 0; i < 4; ++i)
        {
            DetailLine& d = m_lines[i];
            const bool known = i < view.players.size();
            for (QWidget* w : {static_cast<QWidget*>(d.chip), static_cast<QWidget*>(d.name),
                               static_cast<QWidget*>(d.country), static_cast<QWidget*>(d.connection)})
                w->setVisible(known);
            if (!known)
            {
                d.flag->setVisible(false);
                d.connectionIcon->setVisible(false);
                continue;
            }
            const LiveMatchView::Player& player = view.players.at(i);
            d.flag->setCountry(player.country);
            d.name->setText(player.name);
            d.name->setProperty("playerName", player.name);
            d.country->setText(countryName(player.country));
            d.connectionIcon->setConnection(player.connection);
            d.connectionIcon->setVisible(!player.connection.isEmpty());
            d.connection->setText(ConnectionGlyph::displayName(player.connection));
        }

        QStringList room;
        if (!view.host.isEmpty())
            room << tr("hosted by %1").arg(view.host);
        if (view.startedAtMs > 0)
            room << tr("started %1").arg(QLocale().toString(
                QDateTime::fromMSecsSinceEpoch(view.startedAtMs).time(), QLocale::ShortFormat));
        const bool named = !view.roomName.isEmpty() && view.roomName != view.game;
        m_roomLine->setLead(named ? view.roomName : QString());
        m_roomLine->setText((named && !room.isEmpty() ? QStringLiteral(" · ") : QString()) +
                            room.join(QStringLiteral(" · ")));
        m_roomLine->setVisible(named || !room.isEmpty());

        m_compactBadge->setGame(view.game, view.coverPath);
        m_compactBadge->setToolTip(view.game);
        m_compactPlayers->set(view.players, view.roomName, LobbyTheme::uiFont(12, QFont::DemiBold));
        m_compactGame->setText(view.game);
        m_compactSeats->setVisible(view.openSeats > 0);
        m_compactSeats->setText(m_seats->text());
        m_compactViewerIcon->setVisible(m_streaming);
        m_compactViewers->setVisible(m_streaming);
        m_compactViewers->setText(QString::number(view.viewers));
        m_compactViewerIcon->setRole(view.viewers > 0 ? Role::Muted : Role::Faint);
        m_compactViewers->setRole(view.viewers > 0 ? Role::Muted : Role::Faint);

        m_hoverWatch->setText(m_watch->text());
        m_hoverWatch->setIconName(m_view.watching ? QStringLiteral("stop-fill") : QStringLiteral("eye-line"));
        m_hoverWatch->setToolTip(m_watch->toolTip());

        refreshColumns();
        refreshHover();
    }

    void updateDuration() override
    {
        m_time->setText(formatDuration(m_view.startedAtMs));
        m_compactTime->setText(m_time->text());
    }

    void setExpanded(bool expanded)
    {
        if (m_expanded == expanded)
            return;
        m_expanded = expanded;
        m_details->setVisible(expanded);
        m_more->setIconName(expanded ? QStringLiteral("arrow-down-s-line") : QStringLiteral("arrow-right-s-line"));
        m_more->setAccessibleName(expanded ? tr("Hide details") : tr("Show details"));
        refreshDensity();
        update();
    }

    bool clockNeedsSpace() const
    {
        return m_compactTime->fontMetrics().horizontalAdvance(m_compactTime->text()) > m_compactTime->width();
    }

    struct Columns
    {
        bool modded = false;
        int players = 110;
        int game = 84;
        int tags = 0;
        int time = 0;
        int viewers = 0;
    };

    void measureColumns(Columns& widths) const
    {
        widths.modded = widths.modded || m_view.settings.modded;
        widths.players = std::max(widths.players, std::min(m_compactPlayers->fullWidth(), 260));
        int game = std::clamp(m_compactGame->sizeHint().width(), 84, 144);
        if (m_view.openSeats > 0)
            game += m_compactSeats->sizeHint().width() + 8;
        widths.game = std::max(widths.game, game);
        widths.tags = std::max(widths.tags, m_compactTags->sizeHint().width());
        widths.time = std::max(widths.time, m_compactTime->fontMetrics().horizontalAdvance(m_compactTime->text()) + 1);
        widths.viewers = std::max(widths.viewers, m_compactViewers->sizeHint().width());
    }

    void setColumns(const Columns& widths)
    {
        auto policy = m_compactModded->sizePolicy();
        policy.setRetainSizeWhenHidden(widths.modded);
        m_compactModded->setSizePolicy(policy);
        m_compactTags->reserveColumn(widths.tags);
        m_compactTime->setFixedWidth(widths.time);
        const int twoDigits = m_compactViewers->fontMetrics().horizontalAdvance(QStringLiteral("00"));
        m_compactViewers->setFixedWidth(std::max(widths.viewers, twoDigits));
        m_compact->setColumns({{m_compactPlayers, widths.players}, {m_compactGameBox, widths.game}});
        refreshColumns();
    }

    // Compact until the match is opened.
    void setMinimal(bool minimal)
    {
        if (m_minimal == minimal)
            return;
        m_minimal = minimal;
        refreshDensity();
    }

signals:
    void toggled(quint64 roomId);

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const Tokens& t = LobbyTheme::tokens();
        if (!m_view.watching && !m_expanded && !underMouse())
        {
            painter.fillRect(QRect(kListMargin, height() - 1, width() - 2 * kListMargin, 1), t.line);
            return;
        }

        painter.setRenderHint(QPainter::Antialiasing);
        constexpr qreal radius = LobbyCard::kRadius - 5;
        const QRectF box = QRectF(rect()).adjusted(5.5, 1.5, -5.5, -1.5);
        QPainterPath path;
        path.addRoundedRect(box, radius, radius);
        if (m_view.watching)
        {
            painter.fillPath(path, t.watchTint);
            painter.setClipPath(path);
            painter.fillRect(QRectF(box.left(), box.top(), 3, box.height()), t.stateWatch);
        }
        else
        {
            painter.fillPath(path, t.tint);
            if (m_expanded)
                painter.strokePath(path, QPen(t.line, 1.0));
        }
    }

    // The minimal list opens a row only from its chevron.
    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::MiddleButton)
            LiveMatchBase::mousePressEvent(event);
        else if (event->button() == Qt::LeftButton && !m_minimal)
            emit toggled(m_view.roomId);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        LiveMatchBase::resizeEvent(event);
        refreshColumns();
    }

    void enterEvent(QEnterEvent* event) override
    {
        LiveMatchBase::enterEvent(event);
        refreshHover();
    }

    void leaveEvent(QEvent* event) override
    {
        LiveMatchBase::leaveEvent(event);
        refreshHover();
    }

private:
    struct DetailLine
    {
        PortChip* chip = nullptr;
        CountryFlag* flag = nullptr;
        ElidedLabel* name = nullptr;
        ElidedLabel* country = nullptr;
        ConnectionGlyph* connectionIcon = nullptr;
        ElidedLabel* connection = nullptr;
    };

    // The full layout drops the numbers. Compact rows wrap their details instead.
    void refreshColumns()
    {
        m_meta->setVisible(width() >= 360);
        m_full->setToolTip(m_streaming && m_meta->isHidden() ? tr("%1 watching").arg(m_view.viewers) : QString());
        m_compact->fit(width() - 2 * kListMargin + 4);
        // Reserve the hover action's height to avoid shifting the next match.
        m_compactGameBox->setMinimumHeight(m_compact->wrapped() ? 22 : 0);
    }

    void refreshDensity()
    {
        const bool compact = m_minimal && !m_expanded;
        m_full->setVisible(!compact);
        m_compact->setVisible(compact);
        layout()->setContentsMargins(kListMargin, compact ? 4 : 8, kListMargin - 4, compact ? 4 : 8);
        refreshHover();
    }

    // The minimal line's one button while the pointer is over it: Watch when
    // the match can be watched, as a double-click would, else Join when it has
    // a seat to take, else none. The opened row shows both.
    void refreshHover()
    {
        const bool hovered = m_minimal && !m_expanded && underMouse();
        const bool watch = !m_watch->isHidden() && m_watch->isEnabled();
        m_hoverWatch->setVisible(hovered && watch);
        m_hoverWatchWindow->setVisible(hovered && showsWindowButton());
        m_hoverJoin->setVisible(hovered && !watch && canJoin());
    }

    bool m_expanded = false;
    bool m_minimal = false;
    bool m_streaming = false;
    GameBadge* m_badge = nullptr;
    PlayersLine* m_players = nullptr;
    FittingLine* m_sub = nullptr;
    StatusTag* m_watchingTag = nullptr;
    IconLabel* m_modded = nullptr;
    IconLabel* m_compactModded = nullptr;
    ElidedLabel* m_game = nullptr;
    StatusTag* m_settingsTags[3] = {};
    GameOptionTags* m_compactTags = nullptr;
    StatusTag* m_noReplayTag = nullptr;
    ElidedLabel* m_seats = nullptr;
    QWidget* m_meta = nullptr;
    QLabel* m_time = nullptr;
    QWidget* m_viewerBox = nullptr;
    IconLabel* m_viewerIcon = nullptr;
    ElidedLabel* m_viewers = nullptr;
    LobbyButton* m_join = nullptr;
    LobbyButton* m_watch = nullptr;
    IconButton* m_watchWindow = nullptr;
    IconButton* m_more = nullptr;
    QWidget* m_details = nullptr;
    DetailLine m_lines[4];
    ElidedLabel* m_roomLine = nullptr;
    QWidget* m_full = nullptr;
    CompactRow* m_compact = nullptr;
    GameBadge* m_compactBadge = nullptr;
    PlayersLine* m_compactPlayers = nullptr;
    QWidget* m_compactGameBox = nullptr;
    ElidedLabel* m_compactGame = nullptr;
    LobbyButton* m_hoverJoin = nullptr;
    LobbyButton* m_hoverWatch = nullptr;
    IconButton* m_hoverWatchWindow = nullptr;
    ElidedLabel* m_compactSeats = nullptr;
    QWidget* m_compactMeta = nullptr;
    QLabel* m_compactTime = nullptr;
    IconLabel* m_compactViewerIcon = nullptr;
    ElidedLabel* m_compactViewers = nullptr;
    IconButton* m_compactMore = nullptr;
};

// The match with the biggest audience, above the list.
class FeaturedMatch : public LiveMatchBase
{
    Q_OBJECT

public:
    explicit FeaturedMatch(QWidget* parent)
        : LiveMatchBase(parent)
    {
        auto* outer = new QHBoxLayout(this);
        outer->setContentsMargins(14, 14, 14, 12);
        outer->setSpacing(12);

        m_badge = new GameBadge(44, this);
        outer->addWidget(m_badge);

        auto* middle = new QVBoxLayout;
        middle->setSpacing(5);
        auto* top = new QHBoxLayout;
        top->setSpacing(6);
        // Most watched is in the color scheme's color; Watching keeps the
        // watching purple, as it's where you are.
        m_markIcon = new IconLabel(QStringLiteral("vip-crown-fill"), Role::Accent, 12, this);
        m_mark = new ElidedLabel(Role::Accent, this);
        m_mark->setFont(LobbyTheme::pixelFont(10, 1.0));
        m_game = new ElidedLabel(Role::Ink2, this);
        setToolTipWhenElided(m_badge, [this]() { return !m_game->isVisible() || m_game->isElided(); });
        m_game->setFont(LobbyTheme::uiFont(11));
        m_game->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        m_gameOptionsTag = new GameOptionTags(this);
        m_gameOptionsTag->setVisible(false);
        top->addWidget(m_markIcon);
        top->addWidget(m_mark);
        top->addSpacing(2);
        top->addWidget(m_game, 1);
        top->addWidget(m_gameOptionsTag);
        middle->addLayout(top);
        m_players = new PlayersLine(this);
        middle->addWidget(m_players);
        outer->addLayout(middle, 1);

        auto* right = new QVBoxLayout;
        right->setSpacing(6);
        auto* stats = new QHBoxLayout;
        stats->setSpacing(4);
        stats->addStretch(1);
        stats->addWidget(new IconLabel(QStringLiteral("eye-line"), Role::Muted, 14, this));
        m_viewers = new QLabel(this);
        m_viewers->setFont(LobbyTheme::uiFont(12));
        m_viewers->setProperty("role", "muted");
        stats->addWidget(m_viewers);
        stats->addSpacing(10);
        m_time = new QLabel(this);
        m_time->setFont(LobbyTheme::uiFont(13, QFont::Bold));
        stats->addWidget(m_time);
        right->addLayout(stats);
        m_watch = new LobbyButton(tr("Watch"), LobbyButton::Kind::Secondary, this);
        m_watch->setObjectName("MatchWatchButton");
        m_watch->setButtonSize(LobbyButton::Size::Medium);
        m_watchWindow = new IconButton(QStringLiteral("external-link-line"), 28, this);
        m_watchWindow->setObjectName("MatchWatchWindowButton");
        auto* buttons = new QHBoxLayout;
        buttons->setSpacing(6);
        buttons->addStretch(1);
        buttons->addWidget(m_watchWindow);
        buttons->addWidget(m_watch);
        right->addLayout(buttons);
        outer->addLayout(right);

        connect(m_watch, &QPushButton::clicked, this, [this]() { onWatchClicked(); });
        connect(m_watchWindow, &QToolButton::clicked, this, [this]() { emit watchInWindowRequested(m_view.roomId); });
    }

    void apply(const LiveMatchView& view) override
    {
        LiveMatchBase::apply(view);
        m_badge->setGame(view.game, view.coverPath);
        m_badge->setToolTip(view.game);
        m_markIcon->setIconName(view.watching ? QStringLiteral("eye-line") : QStringLiteral("vip-crown-fill"));
        m_markIcon->setRole(view.watching ? Role::Watch : Role::Accent);
        m_mark->setRole(view.watching ? Role::Watch : Role::Accent);
        m_mark->setText((view.watching ? tr("Watching") : tr("Most watched")).toUpper());
        m_game->setText(view.roomName.isEmpty() || view.roomName == view.game
            ? view.game : view.game + QStringLiteral(" · ") + view.roomName);
        m_gameOptionsTag->setTags(view.settings);
        m_players->set(view.players, view.roomName, LobbyTheme::uiFont(17, QFont::Bold));
        m_viewers->setText(tr("%1 watching").arg(view.viewers));
        updateDuration();
        applyWatchButton(m_watch);
        applyWindowButton(m_watchWindow);
    }

    void updateDuration() override
    {
        m_time->setText(formatDuration(m_view.startedAtMs));
    }

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const Tokens& t = LobbyTheme::tokens();
        const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        QPainterPath path;
        path.addRoundedRect(box, 10, 10);

        QColor clear = t.tint;
        clear.setAlpha(0);
        QLinearGradient fill(box.topLeft(), box.bottomLeft());
        fill.setColorAt(0, m_view.watching ? t.watchTint : t.tint);
        fill.setColorAt(1, clear);
        painter.fillPath(path, fill);

        // The four port colours along the top edge.
        painter.save();
        painter.setClipPath(path);
        const qreal quarter = box.width() / 4;
        for (int i = 0; i < 4; ++i)
            painter.fillRect(QRectF(box.left() + i * quarter, box.top(), quarter + 0.5, 2), LobbyTheme::portColor(i + 1));
        painter.restore();

        QColor border = t.line;
        if (m_view.watching)
            border = t.stateWatch;
        else if (underMouse() && canWatchByDefault())
            border = t.line2.lighter(t.dark ? 130 : 90);
        painter.strokePath(path, QPen(border, 1.0));
    }

private:
    GameBadge* m_badge = nullptr;
    IconLabel* m_markIcon = nullptr;
    ElidedLabel* m_mark = nullptr;
    ElidedLabel* m_game = nullptr;
    GameOptionTags* m_gameOptionsTag = nullptr;
    PlayersLine* m_players = nullptr;
    QLabel* m_viewers = nullptr;
    QLabel* m_time = nullptr;
    LobbyButton* m_watch = nullptr;
    IconButton* m_watchWindow = nullptr;
};

// ── LiveGallery ──────────────────────────────────────────────────────

LiveGallery::LiveGallery(QWidget* parent)
    : LobbyCard(parent)
{
    setObjectName("LiveGallery");

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* header = new PanelHeader(this, "LiveHeader");
    auto* head = new QHBoxLayout(header);
    head->setContentsMargins(12, 0, 0, 0);
    head->setSpacing(6);
    head->addWidget(new SectionMarker(SectionMarker::Kind::OnAir, header));
    head->addWidget(makeSectionLabel(tr("Playing"), header));
    m_countLabel = new QLabel(header);
    m_countLabel->setFont(LobbyTheme::uiFont(11, QFont::Bold));
    m_countLabel->setProperty("role", "muted");
    head->addWidget(m_countLabel);
    head->addStretch(1);

    const int saved = QSettings("RMG-K", "n02").value("RollbackLobby/LiveSort", 0).toInt();
    if (saved >= 0 && saved <= static_cast<int>(Sort::Longest))
        m_sort = static_cast<Sort>(saved);
    m_minimal = savedMinimal(kMinimalLiveSetting);

    QHBoxLayout* icons = addHeaderIcons(head);
    m_compactButton = makeListViewSwitch(header);
    m_compactButton->setObjectName("LiveCompactButton");
    m_compactButton->setAccessibleName(tr("Compact live list"));
    icons->addWidget(m_compactButton);
    connect(m_compactButton, &QCheckBox::toggled, this, [this](bool compact) {
        if (compact == m_minimal)
            return;
        setMinimal(compact);
        QSettings("RMG-K", "n02").setValue(kMinimalLiveSetting, m_minimal);
    });
    m_filterButton = new IconButton(QStringLiteral("filter-3-line"), kHeaderIconSide, header);
    m_filterButton->setDropdown();
    m_filterButton->setObjectName("LiveFilterButton");
    m_filterButton->setToolTip(tr("Filter and sort live matches"));
    m_filterButton->setAccessibleName(m_filterButton->toolTip());
    icons->addWidget(m_filterButton);
    connect(m_filterButton, &QToolButton::clicked, this, &LiveGallery::showFilterMenu);
    auto* searchButton = new IconButton(QStringLiteral("search-line"), kHeaderIconSide, header);
    searchButton->setObjectName("LiveSearchButton");
    searchButton->setAccessibleName(tr("Search live matches"));
    icons->addWidget(searchButton);
    root->addWidget(header);

    auto* search = new SearchEdit(searchButton, tr("Player, room or game…"), this);
    search->setObjectName("LiveSearch");
    search->addTo(root);
    m_searchEdit = search;
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this]() { rebuild(); });

    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName("LiveScroll");
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_list = new QWidget(m_scroll);
    m_list->setObjectName("LiveList");
    m_list->setAttribute(Qt::WA_Hover);
    m_list->installEventFilter(this);
    m_listLayout = new QVBoxLayout(m_list);
    m_listLayout->setContentsMargins(0, 0, 0, 6);
    m_listLayout->setSpacing(0);

    m_featuredHolder = new QWidget(m_list);
    auto* holder = new QVBoxLayout(m_featuredHolder);
    holder->setContentsMargins(kListMargin, 2, kListMargin, 8);
    m_featured = new FeaturedMatch(m_featuredHolder);
    connectMatch(m_featured);
    holder->addWidget(m_featured);
    m_featuredHolder->setVisible(false);
    m_listLayout->addWidget(m_featuredHolder);

    m_note = makeNote(m_noteTitle, m_noteBody, m_list);
    m_listLayout->addWidget(m_note);
    m_listLayout->addStretch(1);
    m_scroll->setWidget(m_list);
    m_list->setAutoFillBackground(false); // setWidget turns it on
    m_scroll->viewport()->installEventFilter(this);
    root->addWidget(m_scroll, 1);

    rebuild();
}

void LiveGallery::connectMatch(LiveMatchBase* match)
{
    connect(match, &LiveMatchBase::watchRequested, this, &LiveGallery::watchRequested);
    connect(match, &LiveMatchBase::watchInWindowRequested, this, &LiveGallery::watchInWindowRequested);
    connect(match, &LiveMatchBase::stopWatchingRequested, this, &LiveGallery::stopWatchingRequested);
    connect(match, &LiveMatchBase::joinRequested, this, &LiveGallery::joinRequested);
    connect(match, &LiveMatchBase::contextMenuRequested, this, &LiveGallery::contextMenuRequested);
    connect(match, &LiveMatchBase::playerMenuRequested, this, &LiveGallery::playerMenuRequested);
}

void LiveGallery::setMatches(const QList<LiveMatchView>& matches)
{
    m_matches = matches;
    rebuild();
    emit filterOptionsChanged();
}

void LiveGallery::setThisGameAvailable(bool available)
{
    if (m_thisGameAvailable == available)
        return;
    m_thisGameAvailable = available;
    if (!available && m_thisGameOnly)
    {
        m_thisGameOnly = false;
        rebuild();
    }
    emit filterOptionsChanged();
}

void LiveGallery::showFilterMenu()
{
    LobbyMenu menu(this);
    menu.addHeading(QString(), tr("Show"), false);
    auto* games = new QActionGroup(&menu);
    QAction* all = menu.addCheckItem(QString(), QString(), !m_thisGameOnly, games);
    QAction* selected = menu.addCheckItem(QString(), QString(), m_thisGameOnly, games);
    const auto refreshGames = [this, all, selected]() {
        const auto sameGame = std::count_if(m_matches.cbegin(), m_matches.cend(),
            [](const LiveMatchView& match) { return match.sameGame; });
        all->setText(tr("All (%1)").arg(m_matches.size()));
        selected->setText(tr("This game (%1)").arg(sameGame));
        selected->setEnabled(m_thisGameAvailable);
        if (!m_thisGameOnly)
            all->setChecked(true);
    };
    refreshGames();
    connect(this, &LiveGallery::filterOptionsChanged, &menu, refreshGames);
    connect(games, &QActionGroup::triggered, this, [this, selected](QAction* choice) {
        m_thisGameOnly = choice == selected;
        rebuild();
    });

    menu.addHeading(QString(), tr("Sort"), false);
    auto* sorts = new QActionGroup(&menu);
    const auto addSort = [&](const QString& label, Sort sort) {
        QAction* action = menu.addCheckItem(QString(), label, m_sort == sort, sorts);
        connect(action, &QAction::toggled, this, [this, sort](bool on) {
            if (!on)
                return;
            m_sort = sort;
            QSettings("RMG-K", "n02").setValue("RollbackLobby/LiveSort", static_cast<int>(sort));
            m_order.clear();
            rebuild();
        });
    };
    addSort(tr("Most watched"), Sort::MostWatched);
    addSort(tr("Newest"), Sort::Newest);
    addSort(tr("Longest running"), Sort::Longest);
    menu.execBelow(m_filterButton);
}

void LiveGallery::setOffline(bool offline)
{
    m_offline = offline;
    rebuild();
}

void LiveGallery::setMinimal(bool minimal)
{
    if (m_minimal == minimal)
        return;
    m_minimal = minimal;
    rebuild();
}

void LiveGallery::updateDurations()
{
    if (m_featuredRoomId != 0)
        m_featured->updateDuration();
    // Only remeasure the list when a clock grows (for example, at 1:00:00).
    bool refit = false;
    for (auto* row : m_rows)
    {
        row->updateDuration();
        if (m_minimal && row->clockNeedsSpace())
            refit = true;
    }
    if (refit)
        alignCompactRows(m_rows);
}

QList<LiveMatchView> LiveGallery::visibleMatches() const
{
    const QString search = m_searchEdit->text().trimmed();
    const auto found = [&search](const LiveMatchView& match) {
        return search.isEmpty() || match.roomName.contains(search, Qt::CaseInsensitive) ||
            match.game.contains(search, Qt::CaseInsensitive) ||
            std::any_of(match.players.cbegin(), match.players.cend(), [&search](const LiveMatchView::Player& player) {
                return player.name.contains(search, Qt::CaseInsensitive);
            });
    };
    QList<LiveMatchView> visible;
    for (const auto& match : m_matches)
    {
        if ((!m_thisGameOnly || match.sameGame) && found(match))
            visible.append(match);
    }

    const Sort sort = m_sort;
    std::stable_sort(visible.begin(), visible.end(), [sort](const LiveMatchView& a, const LiveMatchView& b) {
        if (sort == Sort::Newest && a.startedAtMs != b.startedAtMs)
            return a.startedAtMs > b.startedAtMs;
        if (sort == Sort::Longest && a.startedAtMs != b.startedAtMs)
            return a.startedAtMs < b.startedAtMs;
        // Matches you can't watch sink below every one you can, even an empty one.
        const int viewersA = a.matchId != 0 ? a.viewers : -1;
        const int viewersB = b.matchId != 0 ? b.viewers : -1;
        if (viewersA != viewersB)
            return viewersA > viewersB;
        if (a.startedAtMs != b.startedAtMs)
            return a.startedAtMs < b.startedAtMs;
        return a.roomId < b.roomId;
    });

    // While the pointer is over the list, a viewer count ticking up mustn't
    // slide a row out from under it. Known matches hold their places and new
    // ones join the end; the real order comes back once the pointer leaves.
    if (m_list->underMouse() && !m_order.isEmpty())
    {
        QList<LiveMatchView> held;
        for (const quint64 id : m_order)
        {
            const auto it = std::find_if(visible.cbegin(), visible.cend(),
                                         [id](const LiveMatchView& m) { return m.roomId == id; });
            if (it != visible.cend())
                held.append(*it);
        }
        for (const auto& match : visible)
        {
            if (!m_order.contains(match.roomId))
                held.append(match);
        }
        return held;
    }
    return visible;
}

bool LiveGallery::wideEnoughToFeature() const
{
    return m_scroll->viewport()->width() >= kFeaturedMinWidth;
}

void LiveGallery::rebuild()
{
    const QList<LiveMatchView> visible = visibleMatches();
    m_builtWide = wideEnoughToFeature();
    m_compactButton->setChecked(m_minimal);

    m_order.clear();
    for (const auto& match : visible)
        m_order.append(match.roomId);

    m_filterButton->setIconColorOverride(m_thisGameOnly ? LobbyTheme::tokens().accentInk : QColor());
    m_countLabel->setText(m_thisGameOnly ? tr("%1 of %2").arg(visible.size()).arg(m_matches.size())
                                         : QString::number(m_matches.size()));
    fitHeader();

    // The most watched 1v1 is featured above the list, when the list is wide
    // enough for it and somebody is actually watching. Not in the minimal list.
    quint64 featuredId = 0;
    if (m_sort == Sort::MostWatched && m_builtWide && !m_minimal && !visible.isEmpty())
    {
        const LiveMatchView& top = visible.first();
        if (top.matchId != 0 && top.viewers > 0 && top.players.size() == 2 && top.hasRom)
            featuredId = top.roomId;
    }
    m_featuredRoomId = featuredId;
    m_featuredHolder->setVisible(featuredId != 0);

    QHash<quint64, LiveMatchRow*> kept;
    for (const auto& match : visible)
    {
        if (match.roomId == featuredId)
        {
            m_featured->apply(match);
            continue;
        }
        LiveMatchRow* row = m_rows.take(match.roomId);
        if (row == nullptr)
        {
            row = new LiveMatchRow(m_list);
            connectMatch(row);
            connect(row, &LiveMatchRow::toggled, this, [this](quint64 roomId) {
                setExpandedRoom(m_expandedRoomId == roomId ? 0 : roomId);
            });
        }
        row->setMinimal(m_minimal);
        row->apply(match);
        kept.insert(match.roomId, row);
    }
    // Later, not now: this can run inside a click on the very row being dropped.
    for (auto* row : m_rows)
    {
        m_listLayout->removeWidget(row);
        row->hide();
        row->deleteLater();
    }
    m_rows = kept;

    // Lay the rows out in order, after the featured match and ahead of the note.
    for (auto* row : m_rows)
        m_listLayout->removeWidget(row);
    int index = m_listLayout->indexOf(m_featuredHolder) + 1;
    for (const quint64 id : m_order)
    {
        if (LiveMatchRow* row = m_rows.value(id))
        {
            m_listLayout->insertWidget(index++, row);
            row->setVisible(true);
        }
    }
    if (!m_rows.contains(m_expandedRoomId))
        m_expandedRoomId = 0;
    for (auto* row : m_rows)
        row->setExpanded(row->roomId() == m_expandedRoomId);

    if (m_minimal)
        alignCompactRows(m_rows);

    // Explain an empty list, including when the game filter or the search
    // hides other matches.
    const bool searched = visible.isEmpty() && !m_matches.isEmpty() && !m_searchEdit->text().trimmed().isEmpty();
    if (m_offline)
    {
        m_noteTitle->setText(tr("Not connected").toUpper());
        m_noteBody->setText(tr("Connect to the lobby to see running matches."));
    }
    else if (searched)
    {
        m_noteTitle->setText(tr("No matches found").toUpper());
        m_noteBody->setText(tr("Clear the search to see every match."));
    }
    else if (visible.isEmpty())
    {
        m_noteTitle->setText((m_thisGameOnly && !m_matches.isEmpty()
            ? tr("Nothing live for this game") : tr("No Running Games")).toUpper());
    }
    m_noteBody->setVisible(m_offline || searched);
    m_note->setVisible(m_offline || visible.isEmpty());
}

void LiveGallery::setExpandedRoom(quint64 roomId)
{
    m_expandedRoomId = roomId;
    for (auto* row : m_rows)
        row->setExpanded(row->roomId() == roomId);
}

void LiveGallery::fitHeader()
{
    QLayout* header = m_countLabel->parentWidget()->layout();
    m_countLabel->show();
    header->invalidate();
    m_countLabel->setVisible(header->minimumSize().width() <= width());
}

void LiveGallery::resizeEvent(QResizeEvent* event)
{
    LobbyCard::resizeEvent(event);
    fitHeader();
}

bool LiveGallery::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_scroll->viewport() && event->type() == QEvent::Resize)
    {
        if (wideEnoughToFeature() != m_builtWide)
            rebuild();
    }
    else if (watched == m_list && event->type() == QEvent::Leave)
    {
        // The real order was on hold while the pointer was here. Queued: hiding
        // a row under the pointer sends this from inside rebuild(), and a rebuild
        // run there would leave the outer one holding rows it has deleted.
        QMetaObject::invokeMethod(this, &LiveGallery::rebuild, Qt::QueuedConnection);
    }
    return LobbyCard::eventFilter(watched, event);
}

// ── Room rows ────────────────────────────────────────────────────────

class RoomRow : public QFrame
{
    Q_OBJECT

public:
    explicit RoomRow(QWidget* parent)
        : QFrame(parent)
    {
        setAttribute(Qt::WA_Hover);
        setFixedHeight(kFullHeight);

        // The whole row; in the minimal list, what its chevron opens.
        auto* pages = new QVBoxLayout(this);
        pages->setContentsMargins(0, 0, 0, 0);
        pages->setSpacing(0);
        m_full = new QWidget(this);
        pages->addWidget(m_full);
        auto* grid = new QGridLayout(m_full);
        grid->setContentsMargins(12, 7, 10, 7);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(1);

        // Only as wide as Join leaves it: in a narrow list the markers give
        // way, rather than the row growing past the panel's edge.
        m_nameLine = new FittingLine(this);
        QHBoxLayout* nameRow = m_nameLine->lineLayout();
        nameRow->setSpacing(5);
        m_lock = new IconLabel(QStringLiteral("lock-fill"), Role::Muted, 12, m_nameLine);
        m_modded = new IconLabel(QStringLiteral("wrench"), Role::Warn, 12, m_nameLine);
        // in the accent: news about the room, not the red of something live
        m_inGame = new StatusTag(StatusTag::Kind::Accent, m_nameLine);
        m_inGame->setTag(StatusTag::Kind::Accent, tr("In game"));
        m_name = new ElidedLabel(Role::Ink, m_nameLine);
        m_name->setFont(LobbyTheme::uiFont(13, QFont::DemiBold));
        m_name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        nameRow->addWidget(m_lock);
        nameRow->addWidget(m_modded);
        nameRow->addWidget(m_inGame);
        nameRow->addWidget(m_name, 1);
        // Short of room, the room's name always stays, then the wrench, In game and the lock.
        m_nameLine->setRanking({ m_name, m_modded, m_inGame, m_lock });
        m_nameLine->setWanted(m_name, true);
        // Never shorter than the name, whatever gives way.
        m_nameLine->setMinimumHeight(m_name->sizeHint().height());
        grid->addWidget(m_nameLine, 0, 0);

        m_game = new ElidedLabel(Role::Ink2, this);
        m_game->setFont(LobbyTheme::uiFont(11));
        m_game->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        grid->addWidget(m_game, 1, 0);

        // The game's settings and the room's join limits, when it has any,
        // level with Join: wired only (an Ethernet port, as the players list
        // shows a wired player), and the ping limit's bars and number. Short
        // of room they go, the settings first (Join says so when a limit
        // turns you away; refreshLimits).
        auto* beside = new QWidget(this);
        m_beside = beside;
        auto* besideLine = new QHBoxLayout(beside);
        besideLine->setContentsMargins(0, 0, 0, 0);
        besideLine->setSpacing(8);
        m_gameOptionsTag = new GameOptionTags(beside);
        m_gameOptionsTag->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        besideLine->addWidget(m_gameOptionsTag, 0, Qt::AlignVCenter);
        m_limits = new QWidget(beside);
        besideLine->addWidget(m_limits, 0, Qt::AlignVCenter);
        auto* limits = new QHBoxLayout(m_limits);
        limits->setContentsMargins(0, 0, 0, 0);
        limits->setSpacing(6);
        m_wired = new IconLabel(ConnectionGlyph::iconName(QStringLiteral("lan")), Role::Muted, 14, m_limits);
        m_wired->setToolTip(tr("Wired only: players on Wi-Fi can't join."));
        // The ping limit's icon and number come and go together.
        m_pingLimitBox = new QWidget(m_limits);
        auto* pingLimit = new QHBoxLayout(m_pingLimitBox);
        pingLimit->setContentsMargins(0, 0, 0, 0);
        pingLimit->setSpacing(5);
        m_pingLimitBars = new QLabel(m_pingLimitBox);
        m_pingLimit = new QLabel(m_pingLimitBox);
        m_pingLimit->setFont(LobbyTheme::uiFont(11));
        m_pingLimit->setProperty("role", "muted");
        pingLimit->addWidget(m_pingLimitBars, 0, Qt::AlignVCenter);
        pingLimit->addWidget(m_pingLimit, 0, Qt::AlignVCenter);
        limits->addWidget(m_wired, 0, Qt::AlignVCenter);
        limits->addWidget(m_pingLimitBox, 0, Qt::AlignVCenter);
        grid->addWidget(beside, 0, 1, 2, 1, Qt::AlignVCenter | Qt::AlignRight);

        m_join = new LobbyButton(tr("Join"), LobbyButton::Kind::Secondary, this);
        m_join->setObjectName("RoomJoinButton");
        m_join->setButtonSize(LobbyButton::Size::Small);
        grid->addWidget(m_join, 0, 2, 2, 1, Qt::AlignVCenter | Qt::AlignRight);
        // The minimal list's way to close the row again.
        m_less = new IconButton(QStringLiteral("arrow-down-s-line"), 22, this);
        m_less->setObjectName("RoomMoreButton");
        m_less->setAccessibleName(tr("Hide details"));
        m_less->setVisible(false);
        grid->addWidget(m_less, 0, 3, 2, 1, Qt::AlignVCenter);

        auto* meta = new QHBoxLayout;
        meta->setSpacing(6);
        m_flag = new CountryFlag(this);
        m_host = new ElidedLabel(Role::Ink, this);
        m_host->setFont(LobbyTheme::uiFont(11));
        m_host->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        m_pips = new SeatPips(this);
        m_seats = new QLabel(this);
        m_seats->setFont(LobbyTheme::uiFont(11));
        m_seats->setProperty("role", "muted");
        m_seats->setMinimumWidth(22);
        m_bars = new SignalBars(this);
        m_ping = new QLabel(this);
        m_ping->setFont(LobbyTheme::uiFont(11));
        m_ping->setProperty("role", "muted");
        m_ping->setMinimumWidth(22);
        meta->addWidget(m_flag);
        meta->addWidget(m_host, 1);
        meta->addWidget(m_pips);
        meta->addWidget(m_seats);
        meta->addWidget(m_bars);
        meta->addWidget(m_ping);
        grid->addLayout(meta, 2, 0, 1, 3);
        m_extraTags = new GameOptionTags(m_full);
        grid->addWidget(m_extraTags, 3, 0, 1, 4, Qt::AlignLeft);
        grid->setColumnStretch(0, 1);

        connect(m_join, &QPushButton::clicked, this, [this]() {
            if (m_view.mine)
                emit returnRequested();
            else
                emit joinRequested(m_view.roomId);
        });

        // The minimal line: the room, its host, its game, its seats and your ping.
        m_compact = new CompactRow(this, 6);
        m_compact->setContentsMargins(12, 0, 10, 0);
        auto* compact = m_compact->top();
        // Keep the name at the leading edge, with any status markers after it.
        m_compactNameBox = new QWidget(m_compact);
        m_compactNameBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* nameLine = new QHBoxLayout(m_compactNameBox);
        nameLine->setContentsMargins(0, 0, 0, 0);
        nameLine->setSpacing(5);
        m_compactLock = new IconLabel(QStringLiteral("lock-fill"), Role::Muted, 12, m_compactNameBox);
        m_compactModded = new IconLabel(QStringLiteral("wrench"), Role::Warn, 12, m_compactNameBox);
        m_compactInGame = new StatusTag(StatusTag::Kind::Accent, m_compactNameBox);
        m_compactInGame->setTag(StatusTag::Kind::Accent, tr("In game"));
        m_compactName = new ElidedLabel(Role::Ink, m_compactNameBox);
        m_compactName->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        nameLine->addWidget(m_compactName);
        nameLine->addWidget(m_compactLock);
        nameLine->addWidget(m_compactModded);
        nameLine->addWidget(m_compactInGame);
        nameLine->addStretch(1);
        compact->addWidget(m_compactNameBox, 3);
        // Who hosts it, flag and name as the whole row has them.
        m_compactHostBox = new QWidget(m_compact);
        m_compactHostBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* hostLine = new QHBoxLayout(m_compactHostBox);
        hostLine->setContentsMargins(0, 0, 0, 0);
        hostLine->setSpacing(5);
        m_compactFlag = new CountryFlag(m_compactHostBox);
        hostLine->addWidget(m_compactFlag);
        m_compactHost = new ElidedLabel(Role::Ink, m_compactHostBox);
        m_compactHost->setFont(LobbyTheme::uiFont(11));
        m_compactHost->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        hostLine->addWidget(m_compactHost, 1);
        m_compact->addDetail(m_compactHostBox);
        // Keep the hover action inside the game column so it cannot trigger a wrap.
        m_compactGameBox = new QWidget(m_compact);
        m_compactGameBox->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto* gameLine = new QHBoxLayout(m_compactGameBox);
        gameLine->setContentsMargins(0, 0, 0, 0);
        gameLine->setSpacing(6);
        m_compactGame = new ElidedLabel(Role::Ink2, m_compactGameBox);
        m_compactGame->setFont(LobbyTheme::uiFont(11));
        m_compactGame->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        gameLine->addWidget(m_compactGame, 1);
        m_hoverJoin = new LobbyButton(tr("Join"), LobbyButton::Kind::Secondary, m_compactGameBox);
        m_hoverJoin->setObjectName("RoomHoverJoinButton");
        m_hoverJoin->setButtonSize(LobbyButton::Size::Compact);
        // Keep both lines at the same positions when the hover action appears.
        m_compactGameBox->setMinimumHeight(m_hoverJoin->sizeHint().height());
        m_hoverJoin->setVisible(false);
        gameLine->addWidget(m_hoverJoin);
        m_compact->addDetail(m_compactGameBox);
        m_compactTags = new GameOptionTags(m_compact);
        m_compact->addDetail(m_compactTags);
        m_compactSeats = new QLabel(m_compact);
        m_compactSeats->setFont(LobbyTheme::uiFont(11));
        m_compactSeats->setProperty("role", "muted");
        m_compactSeats->setMinimumWidth(22);
        compact->addWidget(m_compactSeats);
        m_compactBars = new SignalBars(m_compact);
        compact->addWidget(m_compactBars);
        m_compactPing = new QLabel(m_compact);
        m_compactPing->setFont(LobbyTheme::uiFont(11));
        m_compactPing->setProperty("role", "muted");
        m_compactPing->setMinimumWidth(22);
        compact->addWidget(m_compactPing);
        m_more = new IconButton(QStringLiteral("arrow-right-s-line"), 22, m_compact);
        m_more->setObjectName("RoomMoreButton");
        m_more->setAccessibleName(tr("Show details"));
        compact->addWidget(m_more);
        pages->addWidget(m_compact);
        m_compact->setVisible(false);

        // Only these open and close the row: a click on the row just selects it.
        connect(m_more, &QToolButton::clicked, this, [this]() { emit expandToggled(m_view.roomId); });
        connect(m_less, &QToolButton::clicked, this, [this]() { emit expandToggled(m_view.roomId); });
        connect(m_hoverJoin, &QPushButton::clicked, m_join, &QPushButton::click);
    }

    void apply(const RoomRowView& view, bool roomAlongside)
    {
        m_view = view;
        // Names show whole as tooltips only while cut off (ElidedLabel).
        m_name->setText(view.name);
        m_gameOptionsTag->setTags(view.settings);
        m_extraTags->setTags(view.settings);
        m_compactTags->setTags(view.settings, true);
        if (view.maxPing > 0)
        {
            m_pingLimitBars->setPixmap(LobbyTheme::pingLimitIcon(view.maxPing, QColor(), devicePixelRatioF()));
            m_pingLimit->setText(tr("≤%1 ms").arg(view.maxPing));
            const QString tip = tr("Only players within %1 ms of the host can join.").arg(view.maxPing);
            m_pingLimitBars->setToolTip(tip);
            m_pingLimit->setToolTip(tip);
        }
        m_nameLine->setWanted(m_lock, view.hasPassword);
        m_nameLine->setWanted(m_modded, view.settings.modded);
        m_modded->setToolTip(view.settings.tip);
        m_nameLine->setWanted(m_inGame, view.inGame);
        m_nameLine->fit();
        m_game->setText(view.game);
        m_flag->setCountry(view.hostCountry);
        m_host->setText(view.host);
        m_host->setProperty("playerName", view.host);
        m_pips->setSeats(view.players, view.maxPlayers);
        m_seats->setText(QString("%1/%2").arg(view.players).arg(view.maxPlayers));
        m_bars->setPing(view.pingMs, !view.pingMeasured);
        m_ping->setText(view.pingMs >= 0
            ? QString(view.pingMeasured ? "%1" : "~%1").arg(view.pingMs)
            : QStringLiteral("—"));
        const QString pingTip =
            view.pingMeasured ? tr("Your measured ping to the host")
            : view.pingMs >= 0 ? tr("Estimated from regions")
                               : QString();
        m_bars->setToolTip(pingTip);
        m_ping->setToolTip(pingTip);

        m_compactLock->setVisible(view.hasPassword);
        m_compactModded->setVisible(view.settings.modded);
        m_compactModded->setToolTip(view.settings.tip);
        m_compactInGame->setVisible(view.inGame);
        m_compactName->setText(view.name);
        m_compactFlag->setCountry(view.hostCountry);
        m_compactHost->setText(view.host);
        m_compactHost->setProperty("playerName", view.host);
        m_compactGame->setText(view.game);
        m_compactSeats->setText(m_seats->text());
        m_compactBars->setPing(view.pingMs, !view.pingMeasured);
        m_compactPing->setText(m_ping->text());
        m_compactBars->setToolTip(pingTip);
        m_compactPing->setToolTip(pingTip);

        const bool full = view.maxPlayers > 0 && view.players >= view.maxPlayers;
        // Everyone on this PC sits down together or nobody does.
        const int freeSeats = view.maxPlayers - view.players;
        const bool tooFewSeats = view.maxPlayers > 0 && !full && view.seatsNeeded > freeSeats;
        const bool refused = view.refusal != RoomRowView::Refusal::None;
        const bool blocked = !view.hasRom || tooFewSeats || refused;
        m_name->setRole(view.mine ? Role::Accent : view.hasRom ? Role::Ink : Role::Muted);
        m_game->setRole(view.hasRom ? Role::Ink2 : Role::Muted);
        m_compactName->setRole(view.mine ? Role::Accent : view.hasRom ? Role::Ink : Role::Muted);
        m_compactGame->setRole(view.hasRom ? Role::Ink2 : Role::Muted);
        m_join->setDashed(!view.mine && blocked);
        const QString joinIcon = view.hasPassword && !view.mine && !blocked && !full
            ? QStringLiteral("lock-line") : QString();
        m_join->setIconName(joinIcon);
        m_hoverJoin->setIconName(joinIcon);
        m_join->setVisible(!view.mine || !roomAlongside);
        m_join->setEnabled(view.mine || (!blocked && !full && !view.measuring));
        if (view.mine)
        {
            m_join->setText(tr("Return"));
            m_join->setToolTip(QString());
        }
        else if (view.measuring && !blocked && !full)
        {
            m_join->setText(tr("Measuring…"));
            m_join->setToolTip(QString());
        }
        else if (!view.hasRom)
        {
            m_join->setText(tr("Missing ROM"));
            m_join->setToolTip(QString());
        }
        else if (full)
        {
            m_join->setText(tr("Full"));
            m_join->setToolTip(QString());
        }
        else if (view.refusal == RoomRowView::Refusal::WiredOnly)
        {
            m_join->setText(tr("Wired only"));
            m_join->setToolTip(tr("You're on Wi-Fi."));
        }
        else if (view.refusal == RoomRowView::Refusal::PingTooHigh)
        {
            m_join->setText(tr("Too far"));
            m_join->setToolTip(view.pingMs >= 0
                ? tr("This room takes players within %1 ms of the host. Your ping to them is %2 ms.")
                      .arg(view.maxPing).arg(view.pingMs)
                : tr("This room takes players within %1 ms of the host.").arg(view.maxPing));
        }
        else if (tooFewSeats)
        {
            m_join->setText(tr("Needs %1 seats").arg(view.seatsNeeded));
            m_join->setToolTip(tr("You have %1 players on this PC.").arg(view.seatsNeeded));
        }
        else
        {
            m_join->setText(tr("Join"));
            m_join->setToolTip(!view.inGame ? QString()
                : view.otherBuild
                ? tr("You're on a different RMG-K version, so the host can't add you to this match.")
                : tr("Match in progress. Join, and the host can add you to the game."));
        }
        m_hoverJoin->setText(m_join->text());
        m_hoverJoin->setToolTip(m_join->toolTip());
        refreshLimits();
        refreshSelection();
        refreshHover();
        update();
    }

    void setSelected(bool selected)
    {
        m_selected = selected;
        refreshSelection();
        update();
    }

    struct Columns
    {
        int name = kNameReadable;
        int flag = 0;
        int host = 64;
        int game = 80;
        int tags = 0;
        int seats = 22;
        int ping = 22;
    };

    void measureColumns(Columns& widths) const
    {
        int name = std::min(m_compactName->sizeHint().width(), 180);
        if (m_view.hasPassword)
            name += m_compactLock->width() + 5;
        if (m_view.settings.modded)
            name += m_compactModded->width() + 5;
        if (m_view.inGame)
            name += m_compactInGame->sizeHint().width() + 5;
        widths.name = std::max(widths.name, name);
        if (!m_compactFlag->isHidden())
            widths.flag = m_compactFlag->width() + 5;
        widths.host = std::max(widths.host, std::min(m_compactHost->sizeHint().width(), 128));
        widths.game = std::max(widths.game, std::min(m_compactGame->sizeHint().width(), 144));
        widths.tags = std::max(widths.tags, m_compactTags->sizeHint().width());
        widths.seats = std::max(widths.seats, m_compactSeats->fontMetrics().horizontalAdvance(m_compactSeats->text()) + 1);
        widths.ping = std::max(widths.ping, m_compactPing->fontMetrics().horizontalAdvance(m_compactPing->text()) + 1);
    }

    void setColumns(const Columns& widths)
    {
        auto policy = m_compactFlag->sizePolicy();
        policy.setRetainSizeWhenHidden(widths.flag > 0);
        m_compactFlag->setSizePolicy(policy);
        m_compactTags->reserveColumn(widths.tags);
        m_compactSeats->setFixedWidth(widths.seats);
        m_compactPing->setFixedWidth(widths.ping);
        m_compact->setColumns({{m_compactNameBox, widths.name}, {m_compactHostBox, widths.host + widths.flag},
                               {m_compactGameBox, widths.game}});
        if (!m_expanded)
            refreshCompactColumns();
    }

    // Compact until the room is opened.
    void setMinimal(bool minimal)
    {
        if (m_minimal == minimal)
            return;
        m_minimal = minimal;
        refreshDensity();
    }

    void setExpanded(bool expanded)
    {
        if (m_expanded == expanded)
            return;
        m_expanded = expanded;
        refreshDensity();
    }

    const RoomRowView& view() const { return m_view; }

signals:
    void joinRequested(quint64 roomId);
    void returnRequested();
    void clicked(quint64 roomId);
    // The minimal list's chevrons: open or close this row.
    void expandToggled(quint64 roomId);
    void contextMenuRequested(quint64 roomId, const QPoint& globalPos);
    void playerMenuRequested(const QString& name, const QPoint& globalPos);

protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        const Tokens& t = LobbyTheme::tokens();
        if (m_selected)
        {
            QColor clear = t.accentTint;
            clear.setAlpha(0);
            QLinearGradient fill(0, 0, width(), 0);
            fill.setColorAt(0, t.accentTint);
            fill.setColorAt(1, clear);
            painter.fillRect(rect(), fill);
            painter.fillRect(QRect(0, 0, 3, height()), t.accent);
        }
        else if (underMouse())
        {
            painter.fillRect(rect(), t.tint);
        }
        painter.fillRect(QRect(0, height() - 1, width(), 1), t.line);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (event->button() == Qt::LeftButton)
            emit clicked(m_view.roomId);
    }

    void resizeEvent(QResizeEvent* event) override
    {
        QFrame::resizeEvent(event);
        refreshLimits();
    }

    void enterEvent(QEnterEvent* event) override
    {
        QFrame::enterEvent(event);
        refreshHover();
    }

    void leaveEvent(QEvent* event) override
    {
        QFrame::leaveEvent(event);
        refreshHover();
    }

    void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        if (event->button() != Qt::LeftButton)
            return;
        if (m_view.mine)
            emit returnRequested();
        else
            emit joinRequested(m_view.roomId);
    }

private:
    // The game's settings and the join limits beside Join, while the room's
    // name keeps a readable width: the settings go first, then the ping
    // limit's number, then the limits.
    void refreshLimits()
    {
        if (m_minimal && !m_expanded)
        {
            refreshCompactColumns();
            return;
        }
        const bool wired = m_view.wiredOnly;
        const bool ping = m_view.maxPing > 0;
        const int w = width();
        const bool all = w >= kLimitsAllFrom;
        const bool some = w >= kLimitsFrom;
        m_wired->setVisible(wired && some);
        m_pingLimitBox->setVisible(ping && some);
        m_pingLimit->setVisible(all);
        m_limits->setVisible((wired || ping) && some);

        // If Smash tags would crowd out the name, give them a line.
        bool tag = !m_view.settings.tags.isEmpty() && (all || m_view.settings.hasRoster);
        if (tag)
        {
            constexpr int kGap = 8;
            int room = w - 22 - kGap - m_gameOptionsTag->sizeHint().width();
            if (!m_join->isHidden())
                room -= m_join->sizeHint().width() + kGap;
            if (!m_limits->isHidden())
                room -= m_limits->sizeHint().width() + kGap;
            if (m_minimal)
                room -= m_less->width() + kGap;
            if (m_view.hasPassword)
                room -= m_lock->width() + 5;
            if (m_view.settings.modded)
                room -= m_modded->width() + 5;
            if (m_view.inGame)
                room -= m_inGame->sizeHint().width() + 5;
            tag = room >= std::min(m_name->sizeHint().width(), kNameReadable);
        }
        m_gameOptionsTag->setVisible(tag);
        m_beside->setVisible(tag || !m_limits->isHidden());
        const bool wrapped = !tag && m_view.settings.hasRoster;
        m_extraTags->setVisible(wrapped);
        const int extra = wrapped ? m_extraTags->wrapTo(w - 22) + 4 : 0;
        setFixedHeight(kFullHeight + extra);
    }

    static constexpr int kLimitsFrom = 300;    // narrower, the limits go
    static constexpr int kLimitsAllFrom = 360; // narrower, the ping limit's number goes

protected:

    void contextMenuEvent(QContextMenuEvent* event) override
    {
        const QString player = playerNameAt(this, event->pos());
        if (!player.isEmpty())
            emit playerMenuRequested(player, event->globalPos());
        else
            emit contextMenuRequested(m_view.roomId, event->globalPos());
    }

private:
    static constexpr int kFullHeight = 68;
    static constexpr int kCompactHeight = 32;
    static constexpr int kNameReadable = 88; // about eleven letters of a room's name

    void refreshSelection()
    {
        const LobbyButton::Kind kind = m_selected ? LobbyButton::Kind::Primary : LobbyButton::Kind::Secondary;
        m_join->setKind(kind);
        m_hoverJoin->setKind(kind);
    }

    void refreshDensity()
    {
        const bool compact = m_minimal && !m_expanded;
        m_compact->setVisible(compact);
        m_full->setVisible(!compact);
        m_less->setVisible(m_minimal && !compact);
        refreshLimits();
        refreshHover();
    }

    // The minimal line's Join while the pointer is over it, when there's a seat
    // to take or a room to go back to; a row you can't join shows none.
    void refreshHover()
    {
        m_hoverJoin->setVisible(m_minimal && !m_expanded && underMouse() && !m_join->isHidden() && m_join->isEnabled());
    }

    void refreshCompactColumns()
    {
        m_compact->fit(rect().marginsRemoved(m_compact->contentsMargins()).width());
        setFixedHeight(m_compact->wrapped() ? 48 : kCompactHeight);
    }

    RoomRowView m_view;
    bool m_selected = false;
    bool m_minimal = false;
    bool m_expanded = false;
    QWidget* m_full = nullptr;
    CompactRow* m_compact = nullptr;
    IconLabel* m_compactLock = nullptr;
    IconLabel* m_compactModded = nullptr;
    StatusTag* m_compactInGame = nullptr;
    ElidedLabel* m_compactName = nullptr;
    QWidget* m_compactNameBox = nullptr;
    QWidget* m_compactHostBox = nullptr;
    CountryFlag* m_compactFlag = nullptr;
    ElidedLabel* m_compactHost = nullptr;
    QWidget* m_compactGameBox = nullptr;
    ElidedLabel* m_compactGame = nullptr;
    LobbyButton* m_hoverJoin = nullptr;
    QLabel* m_compactSeats = nullptr;
    SignalBars* m_compactBars = nullptr;
    QLabel* m_compactPing = nullptr;
    IconButton* m_more = nullptr;
    IconButton* m_less = nullptr;
    FittingLine* m_nameLine = nullptr;
    IconLabel* m_lock = nullptr;
    IconLabel* m_modded = nullptr;
    StatusTag* m_inGame = nullptr;
    ElidedLabel* m_name = nullptr;
    GameOptionTags* m_gameOptionsTag = nullptr;
    GameOptionTags* m_extraTags = nullptr;
    GameOptionTags* m_compactTags = nullptr;
    QWidget* m_beside = nullptr;
    QWidget* m_limits = nullptr;
    IconLabel* m_wired = nullptr;
    QWidget* m_pingLimitBox = nullptr;
    QLabel* m_pingLimitBars = nullptr;
    QLabel* m_pingLimit = nullptr;
    ElidedLabel* m_game = nullptr;
    LobbyButton* m_join = nullptr;
    CountryFlag* m_flag = nullptr;
    ElidedLabel* m_host = nullptr;
    SeatPips* m_pips = nullptr;
    QLabel* m_seats = nullptr;
    SignalBars* m_bars = nullptr;
    QLabel* m_ping = nullptr;
};

// ── RoomsColumn ──────────────────────────────────────────────────────

RoomsColumn::RoomsColumn(QWidget* parent)
    : LobbyCard(parent)
{
    setObjectName("RoomsColumn");
    {
        QSettings settings("RMG-K", "n02");
        // "This game first" used to be the sort saved as Default. Whoever had it
        // keeps it, on top of the lowest ping first.
        const int saved = settings.value("RollbackLobby/RoomsSort", 0).toInt();
        if (saved > static_cast<int>(Sort::Default) && saved <= static_cast<int>(Sort::Name))
            m_sort = static_cast<Sort>(saved);
        m_thisGameFirst = settings.value("RollbackLobby/RoomsThisGameFirst",
                                         saved == static_cast<int>(Sort::Default)).toBool();
        m_minimal = savedMinimal(kMinimalRoomsSetting);
        settings.beginGroup("RollbackLobby/RoomFilters");
        m_inLibraryOnly = settings.value("InLibrary", false).toBool();
        m_hideFull = settings.value("HideFull", false).toBool();
        m_hidePassword = settings.value("HidePassword", false).toBool();
        m_hideWifi = settings.value("HideWifi", false).toBool();
        m_maxPing = std::max(0, settings.value("MaxPing", 0).toInt());
        settings.endGroup();
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* header = new PanelHeader(this, "FieldHeader");
    auto* head = new QHBoxLayout(header);
    head->setContentsMargins(12, 0, 0, 0);
    head->setSpacing(6);
    head->addWidget(new SectionMarker(SectionMarker::Kind::Plain, header));
    m_title = makeSectionLabel(tr("Open rooms"), header);
    head->addWidget(m_title);
    m_countLabel = new QLabel(header);
    m_countLabel->setFont(LobbyTheme::uiFont(11, QFont::Bold));
    m_countLabel->setProperty("role", "muted");
    head->addWidget(m_countLabel);
    head->addStretch(1);
    QHBoxLayout* icons = addHeaderIcons(head);
    m_compactButton = makeListViewSwitch(header);
    m_compactButton->setObjectName("RoomsCompactButton");
    m_compactButton->setAccessibleName(tr("Compact room list"));
    icons->addWidget(m_compactButton);
    connect(m_compactButton, &QCheckBox::toggled, this, [this](bool compact) {
        if (compact == m_minimal)
            return;
        setMinimal(compact);
        QSettings("RMG-K", "n02").setValue(kMinimalRoomsSetting, m_minimal);
    });
    m_filterButton = new IconButton(QStringLiteral("filter-3-line"), kHeaderIconSide, header);
    m_filterButton->setDropdown();
    m_filterButton->setObjectName("RoomsFilterButton");
    m_filterButton->setToolTip(tr("Filter and sort rooms"));
    m_filterButton->setAccessibleName(tr("Filter and sort rooms"));
    icons->addWidget(m_filterButton);
    auto* searchButton = new IconButton(QStringLiteral("search-line"), kHeaderIconSide, header);
    searchButton->setAccessibleName(tr("Search rooms"));
    icons->addWidget(searchButton);
    root->addWidget(header);

    auto* search = new SearchEdit(searchButton, tr("Room, host or game…"), this);
    search->setObjectName("RoomsSearch");
    search->addTo(root);
    m_searchEdit = search;
    connect(m_searchEdit, &QLineEdit::textChanged, this, [this]() { rebuild(); });

    connect(m_filterButton, &QToolButton::clicked, this, &RoomsColumn::showFilterMenu);

    m_scroll = new QScrollArea(this);
    m_scroll->setObjectName("RoomsScroll");
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_list = new QWidget(m_scroll);
    m_listLayout = new QVBoxLayout(m_list);
    m_listLayout->setContentsMargins(0, 0, 0, 0);
    m_listLayout->setSpacing(0);
    m_note = makeNote(m_noteTitle, m_noteBody, m_list);
    m_listLayout->addWidget(m_note);
    m_listLayout->addStretch(1);
    m_scroll->setWidget(m_list);
    m_list->setAutoFillBackground(false); // setWidget turns it on
    root->addWidget(m_scroll, 1);

    rebuild();
}

bool RoomsColumn::filtering() const
{
    return m_thisGameOnly || m_inLibraryOnly || m_hideFull || m_hidePassword || m_hideWifi || m_maxPing > 0;
}

void RoomsColumn::saveFilters() const
{
    QSettings settings("RMG-K", "n02");
    settings.setValue("RollbackLobby/RoomsSort", static_cast<int>(m_sort));
    settings.setValue("RollbackLobby/RoomsThisGameFirst", m_thisGameFirst);
    settings.beginGroup("RollbackLobby/RoomFilters");
    settings.setValue("InLibrary", m_inLibraryOnly);
    settings.setValue("HideFull", m_hideFull);
    settings.setValue("HidePassword", m_hidePassword);
    settings.setValue("HideWifi", m_hideWifi);
    settings.setValue("MaxPing", m_maxPing);
    settings.endGroup();
}

// Every choice applies as it's ticked, with the menu still open.
void RoomsColumn::showFilterMenu()
{
    LobbyMenu menu(this);
    const auto applied = [this]() {
        saveFilters();
        rebuild();
    };
    const auto addToggle = [&](const QString& label, bool* value) {
        QAction* action = menu.addCheckItem(QString(), label, *value);
        connect(action, &QAction::toggled, this, [value, applied](bool on) {
            *value = on;
            applied();
        });
        return action;
    };

    menu.addHeading(QString(), tr("Show only"), false);
    QAction* thisGame = addToggle(tr("Selected game"), &m_thisGameOnly);
    thisGame->setEnabled(m_thisGameAvailable);
    addToggle(tr("In my library"), &m_inLibraryOnly);

    menu.addHeading(QString(), tr("Hide"), false);
    addToggle(tr("Full rooms"), &m_hideFull);
    addToggle(tr("Password rooms"), &m_hidePassword);
    addToggle(tr("Rooms with Wi-Fi players"), &m_hideWifi);

    menu.addHeading(QString(), tr("Your ping to the host"), false);
    auto* pings = new QActionGroup(&menu);
    for (const int limit : { 0, 50, 100, 150 })
    {
        QAction* action = menu.addPingItem(limit, limit == 0 ? tr("Any ping") : tr("≤ %1 ms").arg(limit),
                                           m_maxPing == limit, pings);
        connect(action, &QAction::toggled, this, [this, limit, applied](bool on) {
            if (!on)
                return;
            m_maxPing = limit;
            applied();
        });
    }

    menu.addHeading(QString(), tr("Sort"), false);
    // Not one of the sorts: it splits the list in two, and the sort picked
    // below orders each part.
    QAction* thisGameFirst = addToggle(tr("This game first"), &m_thisGameFirst);
    thisGameFirst->setEnabled(m_thisGameAvailable);
    menu.addSeparator();
    auto* sorts = new QActionGroup(&menu);
    const auto addSort = [&](const QString& label, Sort sort) {
        QAction* action = menu.addCheckItem(QString(), label, m_sort == sort, sorts);
        connect(action, &QAction::toggled, this, [this, sort, applied](bool on) {
            if (!on)
                return;
            m_sort = sort;
            applied();
        });
    };
    addSort(tr("Lowest ping"), Sort::Ping);
    addSort(tr("Most players"), Sort::Players);
    addSort(tr("Name"), Sort::Name);

    menu.execBelow(m_filterButton);
}

void RoomsColumn::setRooms(const QList<RoomRowView>& rooms)
{
    m_rooms = rooms;
    rebuild();
}

void RoomsColumn::setRoomAlongside(bool alongside)
{
    if (m_roomAlongside == alongside)
        return;
    m_roomAlongside = alongside;
    rebuild();
}

void RoomsColumn::setThisGameAvailable(bool available)
{
    m_thisGameAvailable = available;
    if (!available && m_thisGameOnly)
    {
        m_thisGameOnly = false;
        rebuild();
    }
}

void RoomsColumn::setOffline(bool offline)
{
    m_offline = offline;
    rebuild();
}

void RoomsColumn::setMinimal(bool minimal)
{
    if (m_minimal == minimal)
        return;
    m_minimal = minimal;
    m_expandedRoomId = 0;
    rebuild();
}

void RoomsColumn::fitHeader()
{
    // Drop the count first, then shorten the title at the narrowest widths.
    QLayout* header = m_countLabel->parentWidget()->layout();
    m_title->setText(tr("Open rooms").toUpper());
    m_countLabel->setVisible(true);
    header->invalidate();
    m_countLabel->setVisible(header->minimumSize().width() <= width());
    if (header->minimumSize().width() > width())
        m_title->setText(tr("Rooms").toUpper());
}

void RoomsColumn::resizeEvent(QResizeEvent* event)
{
    LobbyCard::resizeEvent(event);
    fitHeader();
}

void RoomsColumn::selectRow(quint64 roomId)
{
    m_selectedRoomId = roomId;
    for (auto* row : m_rows)
        row->setSelected(row->view().roomId == roomId);
}

void RoomsColumn::rebuild()
{
    const QString search = m_searchEdit->text().trimmed();
    QList<RoomRowView> visible;
    for (const auto& room : m_rooms)
    {
        // Your own room always shows: it's how you get back to it.
        const bool full = room.maxPlayers > 0 && room.players >= room.maxPlayers;
        if (!room.mine && ((m_thisGameOnly && !room.sameGame) ||
                           (m_inLibraryOnly && !room.hasRom) ||
                           (m_hideFull && full) ||
                           (m_hidePassword && room.hasPassword) ||
                           (m_hideWifi && room.anyWifi) ||
                           (m_maxPing > 0 && (room.pingMs < 0 || room.pingMs > m_maxPing))))
            continue;
        if (!search.isEmpty() && !room.name.contains(search, Qt::CaseInsensitive) &&
            !room.host.contains(search, Qt::CaseInsensitive) &&
            !room.game.contains(search, Qt::CaseInsensitive))
            continue;
        visible.append(room);
    }

    const Sort sort = m_sort;
    const bool thisGameFirst = m_thisGameFirst;
    std::stable_sort(visible.begin(), visible.end(), [sort, thisGameFirst](const RoomRowView& a, const RoomRowView& b) {
        if (a.mine != b.mine)
            return a.mine;
        // The selected game's rooms, then everything else as one group, not game by game.
        if (thisGameFirst && a.sameGame != b.sameGame)
            return a.sameGame;
        switch (sort)
        {
            case Sort::Ping:
            {
                const int pingA = a.pingMs < 0 ? 1'000'000 : a.pingMs;
                const int pingB = b.pingMs < 0 ? 1'000'000 : b.pingMs;
                if (pingA != pingB)
                    return pingA < pingB;
                break;
            }
            case Sort::Players:
                if (a.players != b.players)
                    return a.players > b.players;
                break;
            case Sort::Name:
            {
                const int order = a.name.compare(b.name, Qt::CaseInsensitive);
                if (order != 0)
                    return order < 0;
                break;
            }
            case Sort::Default:
                // No longer offered: it's m_thisGameFirst now (see the constructor).
                break;
        }
        return a.roomId < b.roomId;
    });

    // Reuse rows so hover and the scroll position survive a refresh.
    QHash<quint64, RoomRow*> kept;
    for (const auto& room : visible)
    {
        RoomRow* row = m_rows.take(room.roomId);
        if (row == nullptr)
        {
            row = new RoomRow(m_list);
            connect(row, &RoomRow::joinRequested, this, &RoomsColumn::joinRequested);
            connect(row, &RoomRow::returnRequested, this, &RoomsColumn::returnRequested);
            connect(row, &RoomRow::contextMenuRequested, this, &RoomsColumn::contextMenuRequested);
            connect(row, &RoomRow::playerMenuRequested, this, &RoomsColumn::playerMenuRequested);
            const auto select = [this](quint64 roomId) { selectRow(roomId); };
            connect(row, &RoomRow::clicked, this, select);
            // The minimal list opens one row at a time, like the Live list, and
            // only from the row's chevron.
            connect(row, &RoomRow::expandToggled, this, [this, select](quint64 roomId) {
                select(roomId);
                m_expandedRoomId = m_expandedRoomId == roomId ? 0 : roomId;
                for (auto* other : m_rows)
                    other->setExpanded(other->view().roomId == m_expandedRoomId);
            });
        }
        row->apply(room, m_roomAlongside);
        row->setSelected(room.roomId == m_selectedRoomId);
        row->setMinimal(m_minimal);
        row->setExpanded(room.roomId == m_expandedRoomId);
        kept.insert(room.roomId, row);
    }
    // Later, not now: this can run inside a click on the very row being dropped.
    for (auto* row : m_rows)
    {
        m_listLayout->removeWidget(row);
        row->hide();
        row->deleteLater();
    }
    m_rows = kept;
    if (m_minimal)
        alignCompactRows(m_rows);
    if (!m_rows.contains(m_expandedRoomId))
        m_expandedRoomId = 0;

    // Lay the rows out in order, ahead of the note and the stretch.
    for (auto* row : m_rows)
        m_listLayout->removeWidget(row);
    int index = 0;
    for (const auto& room : visible)
    {
        RoomRow* row = m_rows.value(room.roomId);
        m_listLayout->insertWidget(index++, row);
        row->setVisible(true);
    }

    m_compactButton->setChecked(m_minimal);
    m_filterButton->setIconColorOverride(filtering() ? LobbyTheme::tokens().accentInk : QColor());
    m_countLabel->setText(filtering() ? tr("%1 of %2").arg(visible.size()).arg(m_rooms.size())
                                      : QString::number(m_rooms.size()));
    fitHeader();
    if (m_offline)
    {
        m_noteTitle->setText(tr("Not connected").toUpper());
        m_noteBody->setText(QString());
    }
    else if (visible.isEmpty() && !m_rooms.isEmpty())
    {
        m_noteTitle->setText(tr("No rooms match").toUpper());
        m_noteBody->setText(tr("Clear the search or filter to see every room."));
    }
    else if (visible.isEmpty())
    {
        m_noteTitle->setText(tr("No open rooms").toUpper());
        m_noteBody->setText(tr("Create a room, or press Quick Match"));
    }
    m_noteBody->setVisible(!m_noteBody->text().isEmpty());
    m_note->setVisible(m_offline || visible.isEmpty());
}

} // namespace Dialog
} // namespace UserInterface

#include "LobbyBrowsePanels.moc"

#endif // NETPLAY
