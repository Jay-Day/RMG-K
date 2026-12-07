#ifdef NETPLAY

#include "StageListDialog.hpp"

#include "CreateRoomDialog.hpp"
#include "GameSettingsDialog.hpp"
#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <RMG-Core/Callback.hpp>
#include <RMG-Core/Error.hpp>

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDrag>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFocusEvent>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPointer>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyle>
#include <QTimer>
#include <QToolTip>
#include <QVBoxLayout>
#include <QWindow>

#include <QKeySequence>

#include <algorithm>
#include <cmath>
#include <map>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

//
// Shared helpers
//

std::vector<CoreStageListEntry> UserInterface::Dialog::stageListEntries(const CoreStageListInfo& info, const QString& code)
{
    std::vector<CoreStageListEntry> entries;
    if (code.isEmpty() || CoreDecodeStageList(info, code.toStdString(), entries) != CoreStageListProblem::None)
        entries.clear();
    return entries;
}

const QHash<int, QImage>& UserInterface::Dialog::stageListIcons(const QString& romMd5, const QString& optionId,
                                                                 const QString& romPath)
{
    // Read once per ROM file and session; a failure is kept too, so a ROM
    // that can't be read isn't read again every time a view opens.
    static QHash<QString, QHash<int, QImage>> cache;
    const QString key = romMd5.toUpper() + QLatin1Char('/') + optionId + QLatin1Char('/') + romPath;
    auto it = cache.find(key);
    if (it != cache.end())
        return *it;

    QHash<int, QImage> icons;
    if (!romPath.isEmpty())
    {
        std::map<int, CoreStageIcon> raw;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const bool ok = CoreReadStageListIcons(romPath.toStdU32String(), romMd5.toStdString(), optionId.toStdString(), raw);
        QApplication::restoreOverrideCursor();
        for (const auto& [id, icon] : raw)
        {
            QImage image(icon.Rgba.data(), icon.Width, icon.Height, icon.Width * 4, QImage::Format_RGBA8888);
            icons.insert(id, image.copy());
        }
        CoreAddCallbackMessage(ok ? CoreDebugMessageType::Info : CoreDebugMessageType::Warning,
            ok ? QString("Stage list: read %1 stage icons from the ROM").arg(icons.size()).toStdString()
               : "Stage list: no stage icons, names only: " + CoreGetError());
    }
    return *cache.insert(key, icons);
}

QString UserInterface::Dialog::stageCountText(int stages)
{
    return stages == 1 ? StageListDialog::tr("1 stage") : StageListDialog::tr("%1 stages").arg(stages);
}

QString UserInterface::Dialog::stageListNameText(const QString& name, int stages)
{
    return StageListDialog::tr("%1 (%2)").arg(name, QString::number(stages));
}

static QString countText(int stages, int pages)
{
    if (stages <= 0)
        return StageListDialog::tr("No stages yet");
    return pages == 1 ? StageListDialog::tr("%1 on 1 page").arg(stageCountText(stages))
                      : StageListDialog::tr("%1 on %2 pages").arg(stageCountText(stages)).arg(pages);
}

QString UserInterface::Dialog::stageListCountText(const CoreStageListInfo& info, int stages)
{
    return countText(stages, info.pagesFor(stages));
}

QString UserInterface::Dialog::stageListCountText(const CoreStageListInfo& info, const std::vector<CoreStageListEntry>& entries)
{
    return countText(info.stageCount(entries), info.pagesFor(int(entries.size())));
}

std::vector<CoreStageListEntry> UserInterface::Dialog::stageListStages(const CoreStageListInfo& info,
                                                                       std::vector<CoreStageListEntry> entries)
{
    entries.erase(std::remove_if(entries.begin(), entries.end(), [&info](const CoreStageListEntry& e) { return info.isRandom(e); }),
                  entries.end());
    return entries;
}

namespace
{
constexpr int kIconW = 40;
constexpr int kIconH = 30;
constexpr int kCardWidth = 118;
constexpr int kCardIconScale = 2;
const char* const kRowMime = "application/x-rmgk-stage-row";

// A row of widgets that wraps, like words on a page.
class FlowLayout : public QLayout
{
  public:
    FlowLayout(QWidget* parent, int hSpacing, int vSpacing) : QLayout(parent), m_h(hSpacing), m_v(vSpacing)
    {
        setContentsMargins(0, 0, 0, 0);
    }
    explicit FlowLayout(int hSpacing, int vSpacing) : m_h(hSpacing), m_v(vSpacing)
    {
        setContentsMargins(0, 0, 0, 0);
    }
    ~FlowLayout() override
    {
        while (QLayoutItem* item = takeAt(0))
            delete item;
    }

    void addItem(QLayoutItem* item) override { m_items.append(item); }
    int count() const override { return int(m_items.size()); }
    QLayoutItem* itemAt(int index) const override { return m_items.value(index); }
    QLayoutItem* takeAt(int index) override
    {
        return index >= 0 && index < m_items.size() ? m_items.takeAt(index) : nullptr;
    }
    // Adds a widget that has a line to itself.
    void addLine(QWidget* widget)
    {
        addWidget(widget);
        m_lines << widget;
    }
    // An only item goes in the middle.
    void setCenterOne(bool center) { m_centerOne = center; }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), true); }
    void setGeometry(const QRect& rect) override
    {
        QLayout::setGeometry(rect);
        arrange(rect, false);
    }
    QSize sizeHint() const override { return minimumSize(); }
    QSize minimumSize() const override
    {
        QSize size;
        for (QLayoutItem* item : m_items)
        {
            if (!item->isEmpty())
                size = size.expandedTo(item->minimumSize());
        }
        const QMargins m = contentsMargins();
        return size + QSize(m.left() + m.right(), m.top() + m.bottom());
    }

  private:
    int arrange(const QRect& rect, bool testOnly) const
    {
        const QMargins m = contentsMargins();
        const QRect area = rect.adjusted(m.left(), m.top(), -m.right(), -m.bottom());
        int x = area.x();
        int y = area.y();
        int line = 0;
        if (m_centerOne)
        {
            const auto shown = [](const QLayoutItem* item) { return !item->isEmpty(); };
            const auto only = std::find_if(m_items.begin(), m_items.end(), shown);
            if (only != m_items.end() && std::none_of(only + 1, m_items.end(), shown))
                x += std::max(0, (area.width() - (*only)->sizeHint().width()) / 2);
        }
        for (QLayoutItem* item : m_items)
        {
            if (item->isEmpty())
                continue;
            const QSize hint = item->sizeHint();
            const bool wholeLine = m_lines.contains(item->widget());
            if (x > area.x() && (wholeLine || x + hint.width() > area.right() + 1))
            {
                x = area.x();
                y += line + m_v;
                line = 0;
            }
            if (!testOnly)
                item->setGeometry(QRect(QPoint(x, y), hint));
            x += (wholeLine ? area.width() : hint.width()) + m_h;
            line = std::max(line, hint.height());
        }
        return y + line - rect.y() + m.bottom();
    }

    QList<QLayoutItem*> m_items;
    QList<QWidget*> m_lines;
    int m_h;
    int m_v;
    bool m_centerOne = false;
};

QLabel* heading(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text.toUpper(), parent);
    QFont font = LobbyTheme::uiFont(10, QFont::DemiBold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
    label->setFont(font);
    label->setProperty("role", "muted");
    return label;
}

QLabel* small(const QString& text, const char* role, QWidget* parent)
{
    auto* label = new QLabel(text, parent);
    label->setFont(LobbyTheme::uiFont(11));
    label->setProperty("role", role);
    label->setWordWrap(true);
    label->setTextFormat(Qt::PlainText);
    return label;
}

QFrame* rule(QWidget* parent)
{
    auto* line = new QFrame(parent);
    line->setObjectName("FieldRule");
    return line;
}

void setRole(QLabel* label, const char* role)
{
    if (label->property("role").toString() == QLatin1String(role))
        return;
    label->setProperty("role", role);
    label->style()->unpolish(label);
    label->style()->polish(label);
}

LobbyButton* button(const QString& text, LobbyButton::Kind kind, LobbyButton::Size size, const char* name, QWidget* parent)
{
    auto* b = new LobbyButton(text, kind, parent);
    b->setObjectName(name);
    b->setButtonSize(size);
    return b;
}

// Named remixes, including named Dream Land layouts, have their own tiles.
bool layoutChip(const CoreStageListStage& stage)
{
    return stage.VariantOf >= 0 && ((stage.Kind == "dl" && stage.Short == "DL") ||
                                    (stage.Kind == "omega" && stage.Short == "Ω"));
}

void setLayoutIcon(QPushButton* button, bool dreamLand)
{
    const QString name = dreamLand ? QStringLiteral("stage-triplat") : QStringLiteral("stage-flat");
    const qreal dpr = button->devicePixelRatioF();
    const QPixmap plain = LobbyTheme::icon(name, LobbyTheme::tokens().ink, 22, dpr);
    button->setIcon(button->property("seg").toBool()
        ? LobbyTheme::segmentIcon(plain, LobbyTheme::icon(name, LobbyTheme::tokens().accentInk, 22, dpr))
        : QIcon(plain));
    button->setIconSize(QSize(22, 22));
}

// An icon drawn into rect: the game's own, its pixels kept sharp at any size
// (repeated up to the next whole size, then smoothed down from it), or the
// stage's initials on a plain tile when the ROM couldn't be read.
void paintStageIcon(QPainter& painter, const QRectF& rect, const QImage& image, const QString& name)
{
    const Tokens& t = LobbyTheme::tokens();
    painter.save();
    QPainterPath clip;
    clip.addRoundedRect(rect, 3, 3);
    painter.setClipPath(clip);
    if (!image.isNull())
    {
        const QSize size = (rect.size() * painter.device()->devicePixelRatioF()).toSize();
        const int times = std::max(1, int(std::ceil(qreal(size.width()) / image.width() - 0.01)));
        painter.drawImage(rect, image.scaled(image.size() * times)
                                    .scaled(size, Qt::IgnoreAspectRatio, Qt::SmoothTransformation));
    }
    else
    {
        painter.fillRect(rect, t.well);
        QStringList words = name.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        QString initials;
        for (const QString& word : words)
        {
            if (initials.size() < 2 && word.at(0).isLetterOrNumber())
                initials += word.at(0).toUpper();
        }
        painter.setPen(t.muted);
        painter.setFont(LobbyTheme::uiFont(int(std::max<qreal>(9, rect.height() / 3)), QFont::DemiBold));
        painter.drawText(rect, Qt::AlignCenter, initials);
    }
    painter.restore();
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(QPen(t.line2, 1));
    painter.setBrush(Qt::NoBrush);
    painter.drawRoundedRect(rect.adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
    painter.restore();
}

// A stage's icon as a widget, for the list's rows.
class Thumb : public QWidget
{
  public:
    Thumb(const QImage& image, const QString& name, QWidget* parent) : QWidget(parent), m_image(image), m_name(name)
    {
        setFixedSize(kIconW, kIconH);
        setAttribute(Qt::WA_TransparentForMouseEvents);
    }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        QPainter painter(this);
        paintStageIcon(painter, QRectF(rect()), m_image, m_name);
    }

  private:
    QImage m_image;
    QString m_name;
};

QString ordinalText(int position)
{
    return QString::number(position);
}
} // namespace

//
// StageStrip
//

StageStrip::StageStrip(QWidget* parent) : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void StageStrip::setStages(const QHash<int, QImage>& icons, const std::vector<CoreStageListEntry>& entries)
{
    constexpr int shown = 9;
    m_icons.clear();
    for (size_t i = 0; i < entries.size() && i < size_t(shown); i++)
        m_icons << icons.value(entries[i].Stage);
    m_more = std::max(0, int(entries.size()) - shown);
    updateGeometry();
    update();
}

QSize StageStrip::sizeHint() const
{
    return QSize(int(m_icons.size()) * (kIconW + 4) + (m_more > 0 ? 34 : 0), m_icons.isEmpty() ? 0 : kIconH);
}

void StageStrip::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    qreal x = 0;
    for (const QImage& image : std::as_const(m_icons))
    {
        paintStageIcon(painter, QRectF(x, 0, kIconW, kIconH), image, QStringLiteral("?"));
        x += kIconW + 4;
    }
    if (m_more > 0)
    {
        painter.setPen(LobbyTheme::tokens().muted);
        painter.setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        painter.drawText(QRectF(x, 0, 34, kIconH), Qt::AlignLeft | Qt::AlignVCenter, QStringLiteral("+%1").arg(m_more));
    }
}

//
// The browse panel's cards: a base stage with its variants as chips.
//

class StageListDialog::Card : public QAbstractButton
{
  public:
    Card(const CoreStageListStage& base, const QImage& image, QWidget* parent)
        : QAbstractButton(parent), m_base(base), m_image(image)
    {
        setCheckable(true);
        setCursor(Qt::PointingHandCursor);
        setFocusPolicy(Qt::StrongFocus);
        setObjectName("StageCard");
        setAccessibleName(QString::fromStdString(base.Name));
        const QFontMetrics name(LobbyTheme::uiFont(11, QFont::DemiBold));
        const QRect bound = name.boundingRect(QRect(0, 0, kCardWidth - 12, 1000), Qt::TextWordWrap | Qt::AlignHCenter,
                                              QString::fromStdString(base.Name));
        m_nameHeight = std::min(bound.height(), name.lineSpacing() * 2);
        const int top = 8 + kIconH * kCardIconScale + 6 + m_nameHeight + 6;
        auto* lay = new QVBoxLayout(this);
        lay->setContentsMargins(7, top, 7, 8);
        m_chips = new FlowLayout(4, 4);
        m_chips->setCenterOne(true);
        lay->addLayout(m_chips);
        setFixedWidth(kCardWidth);
    }

    // A variant's chip.
    QPushButton* addChip(const CoreStageListStage& variant, const QString& tip)
    {
        auto* chip = new QPushButton(this);
        chip->setProperty("chip", true);
        chip->setCheckable(true);
        chip->setCursor(Qt::PointingHandCursor);
        chip->setFont(LobbyTheme::uiFont(10));
        setLayoutIcon(chip, variant.Kind == "dl");
        chip->setToolTip(tip);
        chip->setAccessibleName(QString::fromStdString(variant.Name));
        chip->setObjectName("StageVariantChip");
        chip->setProperty("stageId", int(variant.Id));
        m_chips->addWidget(chip);
        m_chipIds << variant.Id;
        m_chipList << chip;
        return chip;
    }

    void setPosition(int position)
    {
        const bool on = position > 0;
        if (on != isChecked())
        {
            const QSignalBlocker blocker(this);
            setChecked(on);
        }
        if (position != m_position)
        {
            m_position = position;
            update();
        }
        setAccessibleDescription(on ? StageListDialog::tr("Number %1 on your list").arg(position) : QString());
    }

    const CoreStageListStage& base() const { return m_base; }
    const QList<int>& chipIds() const { return m_chipIds; }
    const QList<QPushButton*>& chips() const { return m_chipList; }

    QSize sizeHint() const override { return QSize(kCardWidth, layout()->heightForWidth(kCardWidth)); }
    QSize minimumSizeHint() const override { return sizeHint(); }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        const Tokens& t = LobbyTheme::tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRectF box = QRectF(rect()).adjusted(1, 1, -1, -1);
        const bool on = isChecked();
        const bool keyboardFocus = hasFocus() && window()->testAttribute(Qt::WA_KeyboardFocusChange);
        painter.setPen(QPen(on || keyboardFocus ? t.accent : t.line, on || keyboardFocus ? 2 : 1));
        painter.setBrush(on ? LobbyTheme::mix(t.accentTint, t.panel, 0.7) : t.panel);
        painter.drawRoundedRect(box, 9, 9);

        const QRectF icon((width() - kIconW * kCardIconScale) / 2.0, 8, kIconW * kCardIconScale, kIconH * kCardIconScale);
        paintStageIcon(painter, icon, m_image, QString::fromStdString(m_base.Name));

        // Its place on the list, on the icon's corner.
        if (on && m_position > 0)
        {
            const QRectF badge(icon.right() - 13, icon.top() - 5, 20, 20);
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.accent);
            painter.drawEllipse(badge);
            painter.setPen(t.onAccent);
            painter.setFont(LobbyTheme::uiFont(10, QFont::Bold));
            painter.drawText(badge, Qt::AlignCenter, ordinalText(m_position));
        }

        painter.setPen(t.ink);
        painter.setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        const QRectF name(6, icon.bottom() + 6, width() - 12, m_nameHeight);
        const QFontMetrics fm(painter.font());
        QString text = QString::fromStdString(m_base.Name);
        if (fm.boundingRect(name.toRect(), Qt::TextWordWrap | Qt::AlignHCenter, text).height() > m_nameHeight)
            text = fm.elidedText(text, Qt::ElideRight, int(name.width()) * 2 - 8);
        painter.drawText(name, Qt::TextWordWrap | Qt::AlignHCenter | Qt::AlignTop, text);
    }

  private:
    CoreStageListStage m_base;
    QImage m_image;
    int m_nameHeight = 0;
    int m_position = 0;
    FlowLayout* m_chips = nullptr;
    QList<int> m_chipIds;
    QList<QPushButton*> m_chipList;
};

//
// The list's rows, the view that takes drops, and the stage select preview.
//

class StageListDialog::Row : public QWidget
{
  public:
    Row(StageListDialog* dialog, int index, int position, const CoreStageListStage& stage, const CoreStageListStage* base, uint8_t mode,
        const QImage& image, bool editable, int count, QWidget* parent)
        : QWidget(parent), m_dialog(dialog), m_index(index)
    {
        setObjectName("StageListRow");
        setFocusPolicy(editable ? Qt::StrongFocus : Qt::NoFocus);
        setAccessibleName(StageListDialog::tr("%1, number %2").arg(QString::fromStdString(stage.Name)).arg(position + 1));
        auto* lay = new QHBoxLayout(this);
        lay->setContentsMargins(6, 5, 6, 5);
        lay->setSpacing(7);
        if (editable)
        {
            // It's dragged from anywhere but its switches and buttons.
            setCursor(Qt::OpenHandCursor);
            lay->addWidget(new IconLabel(QStringLiteral("draggable"), LobbyTheme::Role::Faint, 14, this), 0, Qt::AlignVCenter);
        }
        auto* number = new QLabel(QString::number(position + 1), this);
        number->setFont(LobbyTheme::uiFont(11, QFont::DemiBold));
        number->setProperty("role", "muted");
        number->setFixedWidth(20);
        number->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        lay->addWidget(number, 0, Qt::AlignVCenter);
        lay->addWidget(new Thumb(image, QString::fromStdString(stage.Name), this), 0, Qt::AlignVCenter);

        auto* column = new QVBoxLayout;
        column->setSpacing(2);
        auto* name = new ElidedLabel(LobbyTheme::Role::Muted, this);
        name->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        name->setLead(QString::fromStdString(stage.Name));
        // A variant whose name doesn't say whose it is gets its base's.
        if (base && stage.Name.find(base->Name) == std::string::npos)
            name->setText(QStringLiteral("  ·  ") + QString::fromStdString(base->Name));
        column->addWidget(name);
        auto* switches = new FlowLayout(8, 3);
        const auto addSwitch = [&](const QString& title, uint8_t bit) {
            auto* toggle = new ToggleSwitch(title, this);
            toggle->setObjectName(bit == CoreStageModeHazardsOff ? "StageHazardsSwitch" : "StageMovementSwitch");
            toggle->setChecked(!(mode & bit));
            toggle->setAccessibleName(StageListDialog::tr("%1 on %2").arg(title, QString::fromStdString(stage.Name)));
            toggle->setFixedWidth(toggle->sizeHint().width());
            if (editable)
            {
                connect(toggle, &QCheckBox::toggled, this, [this, bit](bool on) {
                    m_mode = on ? uint8_t(m_mode & ~bit) : uint8_t(m_mode | bit);
                    m_dialog->setMode(m_index, m_mode);
                });
            }
            else
            {
                toggle->setAttribute(Qt::WA_TransparentForMouseEvents);
                toggle->setFocusPolicy(Qt::NoFocus);
                toggle->setCursor(Qt::ArrowCursor);
            }
            switches->addWidget(toggle);
        };
        m_mode = mode;
        if (stage.Hazards)
            addSwitch(StageListDialog::tr("Hazards"), CoreStageModeHazardsOff);
        if (stage.Movement)
            addSwitch(StageListDialog::tr("Movement"), CoreStageModeMovementOff);
        if (stage.Hazards || stage.Movement)
        {
            column->addLayout(switches);
        }
        else
            delete switches;
        lay->addLayout(column, 1);

        if (editable)
        {
            const QString stageName = QString::fromStdString(stage.Name);
            m_up = new IconButton(QStringLiteral("arrow-up-s-line"), 24, this);
            m_up->setObjectName("StageMoveUp");
            m_up->setAccessibleName(StageListDialog::tr("Move %1 up").arg(stageName));
            m_up->setEnabled(position > 0);
            m_down = new IconButton(QStringLiteral("arrow-down-s-line"), 24, this);
            m_down->setObjectName("StageMoveDown");
            m_down->setAccessibleName(StageListDialog::tr("Move %1 down").arg(stageName));
            m_down->setEnabled(position < count - 1);
            m_remove = new IconButton(QStringLiteral("close-line"), 24, this);
            m_remove->setObjectName("StageRemove");
            m_remove->setAccessibleName(StageListDialog::tr("Take %1 off the list").arg(stageName));
            lay->addWidget(m_up, 0, Qt::AlignVCenter);
            lay->addWidget(m_down, 0, Qt::AlignVCenter);
            lay->addWidget(m_remove, 0, Qt::AlignVCenter);
            connect(m_up, &QToolButton::clicked, this, [this]() { moveAlongList(-1, 1); });
            connect(m_down, &QToolButton::clicked, this, [this]() { moveAlongList(+1, 2); });
            connect(m_remove, &QToolButton::clicked, this, [this]() { m_dialog->removeAt(m_index); });
        }
        m_editable = editable;
    }

    int index() const { return m_index; }

    void moveAlongList(int direction, int part)
    {
        const int to = m_dialog->adjacentStage(m_index, direction);
        if (to < 0)
            return;
        m_dialog->move(m_index, to);
        m_dialog->focusRow(to, part);
    }
    void setLifted(bool lifted)
    {
        if (lifted == m_lifted)
            return;
        m_lifted = lifted;
        update();
    }
    void setCurrent(bool current)
    {
        if (current == m_current)
            return;
        m_current = current;
        update();
    }
    // part: 0 the row, 1 its up button, 2 its down button.
    void focusPart(int part)
    {
        QWidget* target = part == 1 && m_up && m_up->isEnabled() ? static_cast<QWidget*>(m_up)
                        : part == 2 && m_down && m_down->isEnabled() ? static_cast<QWidget*>(m_down)
                                                                     : this;
        target->setFocus();
    }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        const Tokens& t = LobbyTheme::tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        if (m_lifted)
            painter.setOpacity(0.35);
        painter.setPen(QPen(hasFocus() || m_current ? t.accent : t.line, 1));
        painter.setBrush(t.panel);
        painter.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 7, 7);
    }

    void focusInEvent(QFocusEvent* event) override
    {
        QWidget::focusInEvent(event);
        m_dialog->showPage(m_index / std::max(1, m_dialog->m_info.PageStages));
        if (m_editable)
            m_dialog->setCurrent(m_index);
        update();
    }
    void focusOutEvent(QFocusEvent* event) override
    {
        QWidget::focusOutEvent(event);
        update();
    }

    void keyPressEvent(QKeyEvent* event) override
    {
        if (!m_editable)
            return QWidget::keyPressEvent(event);
        const bool alt = event->modifiers() & Qt::AltModifier;
        if (alt && event->key() == Qt::Key_Up && m_index > 0)
        {
            moveAlongList(-1, 0);
        }
        else if (alt && event->key() == Qt::Key_Down)
        {
            moveAlongList(+1, 0);
        }
        else if (event->key() == Qt::Key_Up)
            m_dialog->focusRow(m_dialog->adjacentStage(m_index, -1), 0);
        else if (event->key() == Qt::Key_Down)
            m_dialog->focusRow(m_dialog->adjacentStage(m_index, +1), 0);
        else if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace)
            m_dialog->removeAt(m_index);
        else
            return QWidget::keyPressEvent(event);
        event->accept();
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        if (m_editable && event->button() == Qt::LeftButton)
        {
            m_pressAt = event->position().toPoint();
            setCursor(Qt::ClosedHandCursor);
        }
        QWidget::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!m_editable || !(event->buttons() & Qt::LeftButton) || m_pressAt.isNull() ||
            (event->position().toPoint() - m_pressAt).manhattanLength() < QApplication::startDragDistance())
            return QWidget::mouseMoveEvent(event);
        auto* mime = new QMimeData;
        mime->setData(kRowMime, QByteArray::number(m_index));
        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        QPixmap picture = grab();
        drag->setPixmap(picture);
        drag->setHotSpot(m_pressAt);
        m_pressAt = QPoint();
        setCursor(Qt::OpenHandCursor);
        StageListDialog* dialog = m_dialog;
        dialog->setDragging(m_index);
        drag->exec(Qt::MoveAction);
        // The drop rebuilds the rows after this returns; the dialog stays.
        dialog->setDragging(-1);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        m_pressAt = QPoint();
        if (m_editable)
            setCursor(Qt::OpenHandCursor);
        QWidget::mouseReleaseEvent(event);
    }

  private:
    StageListDialog* m_dialog;
    int m_index;
    uint8_t m_mode = 0;
    bool m_editable = false;
    bool m_lifted = false;
    bool m_current = false;
    QPoint m_pressAt;
    IconButton* m_up = nullptr;
    IconButton* m_down = nullptr;
    IconButton* m_remove = nullptr;
};

class StageListDialog::ListView : public QWidget
{
  public:
    ListView(StageListDialog* dialog, QScrollArea* scroll, QWidget* parent)
        : QWidget(parent), m_dialog(dialog), m_scroll(scroll)
    {
        setAcceptDrops(true);
        m_lay = new QVBoxLayout(this);
        m_lay->setContentsMargins(2, 0, 4, 0);
        m_lay->setSpacing(5);
        m_indicator = new QWidget(this);
        m_indicator->setFixedHeight(3);
        m_indicator->setAttribute(Qt::WA_TransparentForMouseEvents);
        m_indicator->setAutoFillBackground(true);
        m_indicator->hide();
        // Near an edge while dragging, the list scrolls.
        m_autoScroll = new QTimer(this);
        m_autoScroll->setInterval(30);
        connect(m_autoScroll, &QTimer::timeout, this, [this]() {
            const QPoint at = m_scroll->viewport()->mapFromGlobal(QCursor::pos());
            const int h = m_scroll->viewport()->height();
            QScrollBar* bar = m_scroll->verticalScrollBar();
            if (at.y() < 28)
                bar->setValue(bar->value() - 10);
            else if (at.y() > h - 28)
                bar->setValue(bar->value() + 10);
        });
    }

    QVBoxLayout* rows() const { return m_lay; }

  protected:
    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (event->mimeData()->hasFormat(kRowMime))
        {
            event->acceptProposedAction();
            m_autoScroll->start();
        }
    }
    void dragMoveEvent(QDragMoveEvent* event) override
    {
        if (!event->mimeData()->hasFormat(kRowMime))
            return;
        event->acceptProposedAction();
        const int y = event->position().toPoint().y();
        int at = 0;
        int lineY = 0;
        const QList<Row*>& rows = m_dialog->m_rows;
        for (at = 0; at < rows.size(); at++)
        {
            const QRect g = rows.at(at)->geometry();
            if (y < g.center().y())
            {
                lineY = g.top() - 4;
                break;
            }
            lineY = g.bottom() + 2;
        }
        m_target = at < rows.size() ? rows.at(at)->index() : int(m_dialog->m_entries.size());
        QPalette palette = m_indicator->palette();
        palette.setColor(QPalette::Window, LobbyTheme::tokens().accent);
        m_indicator->setPalette(palette);
        const QRect area = m_lay->contentsRect();
        m_indicator->setGeometry(area.x(), std::max(0, lineY), area.width(), 3);
        m_indicator->show();
        m_indicator->raise();
    }
    void dragLeaveEvent(QDragLeaveEvent*) override
    {
        m_indicator->hide();
        m_autoScroll->stop();
    }
    void dropEvent(QDropEvent* event) override
    {
        m_indicator->hide();
        m_autoScroll->stop();
        if (!event->mimeData()->hasFormat(kRowMime))
            return;
        bool ok = false;
        const int from = event->mimeData()->data(kRowMime).toInt(&ok);
        if (!ok)
            return;
        int to = m_target > from ? m_target - 1 : m_target;
        event->acceptProposedAction();
        // After the drag returns: the dragged row is deleted by the rebuild.
        QTimer::singleShot(0, m_dialog, [dialog = m_dialog, from, to]() {
            dialog->move(from, to);
            dialog->focusRow(to, 0);
        });
    }

  private:
    StageListDialog* m_dialog;
    QScrollArea* m_scroll;
    QVBoxLayout* m_lay;
    QWidget* m_indicator;
    QTimer* m_autoScroll;
    int m_target = 0;
};

// Over the browse panel while a stage is dragged: one held over it shows a
// trash bin, and dropped there it's taken off the list.
class StageListDialog::TrashOverlay : public QWidget
{
  public:
    TrashOverlay(StageListDialog* dialog, QWidget* panel) : QWidget(panel), m_dialog(dialog)
    {
        setObjectName("StageListTrash");
        setAcceptDrops(true);
        hide();
    }

    void setActive(bool active)
    {
        setHeld(false);
        setGeometry(parentWidget()->rect());
        setVisible(active);
        raise();
    }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        if (!m_held)
            return;
        const Tokens& t = LobbyTheme::tokens();
        constexpr int side = 96;
        QPainter painter(this);
        QColor dim = t.bg;
        dim.setAlphaF(0.75f);
        painter.fillRect(rect(), dim);
        painter.drawPixmap((width() - side) / 2, (height() - side) / 2,
                           LobbyTheme::icon(QStringLiteral(":/icons/black/svg/delete-bin-line.svg"), t.bad, side,
                                            devicePixelRatioF()));
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (!event->mimeData()->hasFormat(kRowMime))
            return;
        event->acceptProposedAction();
        setHeld(true);
    }
    void dragLeaveEvent(QDragLeaveEvent*) override
    {
        setHeld(false);
    }
    void dropEvent(QDropEvent* event) override
    {
        setHeld(false);
        bool ok = false;
        const int index = event->mimeData()->data(kRowMime).toInt(&ok);
        if (!ok)
            return;
        event->acceptProposedAction();
        // After the drag returns, as the list's own drops.
        QTimer::singleShot(0, m_dialog, [dialog = m_dialog, index]() { dialog->removeAt(index); });
    }

  private:
    void setHeld(bool held)
    {
        m_held = held;
        update();
    }

    StageListDialog* m_dialog;
    bool m_held = false;
};

class StageListDialog::Preview : public QWidget
{
  public:
    Preview(StageListDialog* dialog, QWidget* parent) : QWidget(parent), m_dialog(dialog)
    {
        setMouseTracking(true);
        QSizePolicy policy(QSizePolicy::Expanding, QSizePolicy::Minimum);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
        setObjectName("StageSelectPreview");
        setAccessibleName(StageListDialog::tr("How the stage select's page looks"));
        setAcceptDrops(dialog->m_editable);
    }

    void setPage(int page)
    {
        m_page = page;
        update();
    }
    void setHighlight(int index)
    {
        m_highlight = index;
        update();
    }

    // The page's icons fill the width, up to a size.
    static constexpr int kPad = 6; // all round, for the drop marker beside the outer icons
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override
    {
        const int rows = (m_dialog->m_info.PageIcons + columns() - 1) / columns();
        return 2 * kPad + rows * iconSize(width).height() + (rows - 1) * kGap;
    }
    QSize sizeHint() const override
    {
        const int width = 2 * kPad + columns() * kIconW + (columns() - 1) * kGap;
        return QSize(width, heightForWidth(width));
    }
    QSize minimumSizeHint() const override { return sizeHint(); }

    // The entry whose icon is there, or -1.
    int stageAt(const QPoint& pos) const
    {
        const int slot = slotAt(pos);
        return slot >= 0 ? entryAt(slot) : -1;
    }

  protected:
    int columns() const { return std::max(1, m_dialog->m_info.PageColumns); }
    QSize iconSize(int width) const
    {
        const int w = std::clamp((width - 2 * kPad - (columns() - 1) * kGap) / columns(), kIconW, 3 * kIconW);
        return QSize(w, qRound(w * qreal(kIconH) / kIconW));
    }

    // Where a dragged entry would go: in front of the entry on an icon (or
    // after it), or onto a Random icon, which a stage takes the place of.
    struct Target
    {
        enum class Kind
        {
            None,
            Before,
            Into,
        };
        Kind Type = Kind::None;
        int Slot = -1;
        bool After = false;
        // Before: the entry's index after the move; Into: the icon's index on
        // the list.
        int To = -1;
        // The entry dragged.
        int From = -1;
    };

    // Only actual stages can be selected or dragged.
    int entryAt(int slot) const
    {
        const CoreStageListInfo& info = m_dialog->m_info;
        const int index = m_page * info.PageStages + slot;
        const auto& entries = m_dialog->m_entries;
        return slot < info.PageStages && index < int(entries.size()) && !info.isRandom(entries[size_t(index)]) ? index : -1;
    }
    QRect cell(int slot) const
    {
        const QSize icon = iconSize(width());
        // What the columns leave over goes between them.
        const int across = std::min(width() - 2 * kPad, columns() * (icon.width() + kGap + 2) - kGap - 2);
        const int x = columns() > 1 ? slot % columns() * (across - icon.width()) / (columns() - 1) : 0;
        return QRect(QPoint((width() - across) / 2 + x, kPad + slot / columns() * (icon.height() + kGap)), icon);
    }
    int slotAt(const QPoint& pos) const
    {
        for (int slot = 0; slot < m_dialog->m_info.PageIcons; slot++)
        {
            if (cell(slot).contains(pos))
                return slot;
        }
        return -1;
    }
    // The icon nearest pos, gaps and margins included.
    int nearestSlot(const QPoint& pos) const
    {
        int nearest = -1;
        int distance = 0;
        for (int slot = 0; slot < m_dialog->m_info.PageIcons; slot++)
        {
            const QPoint away = pos - cell(slot).center();
            const int d = QPoint::dotProduct(away, away);
            if (nearest < 0 || d < distance)
            {
                nearest = slot;
                distance = d;
            }
        }
        return nearest;
    }

    Target targetAt(const QPoint& pos, int from) const
    {
        Target target;
        const CoreStageListInfo& info = m_dialog->m_info;
        const std::vector<CoreStageListEntry>& entries = m_dialog->m_entries;
        const int n = int(entries.size());
        const int slot = nearestSlot(pos);
        // A page's last icon is always Random.
        if (from < 0 || from >= n || slot < 0 || slot >= info.PageStages)
            return target;
        const int at = m_page * info.PageStages + slot;
        const bool stage = !info.isRandom(entries[size_t(from)]);
        const bool onRandom = at >= n || info.isRandom(entries[size_t(at)]);
        if (stage && onRandom)
        {
            if (at != from)
                target = { Target::Kind::Into, slot, false, at, from };
            return target;
        }
        // A Random icon over the icons the list doesn't fill changes nothing.
        if (at >= n)
            return target;
        const bool after = pos.x() > cell(slot).center().x();
        const int insert = at + (after ? 1 : 0);
        const int to = insert > from ? insert - 1 : insert;
        if (to != from)
            target = { Target::Kind::Before, slot, after, to, from };
        return target;
    }

    void setTarget(const Target& target)
    {
        if (target.Type == m_target.Type && target.Slot == m_target.Slot && target.After == m_target.After &&
            target.From == m_target.From)
            return;
        m_target = target;
        update();
    }

    static int draggedIndex(const QMimeData* mime)
    {
        bool ok = false;
        const int index = mime->hasFormat(kRowMime) ? mime->data(kRowMime).toInt(&ok) : -1;
        return ok ? index : -1;
    }

    void paintEntry(QPainter& painter, const QRectF& rect, int index) const
    {
        const CoreStageListInfo& info = m_dialog->m_info;
        const int stage = m_dialog->m_entries[size_t(index)].Stage;
        const CoreStageListStage* s = info.stage(stage);
        paintStageIcon(painter, rect, m_dialog->m_icons.value(stage),
                       s ? QString::fromStdString(s->Name) : QStringLiteral("?"));
    }

    void paintEvent(QPaintEvent*) override
    {
        const CoreStageListInfo& info = m_dialog->m_info;
        const Tokens& t = LobbyTheme::tokens();
        QPainter painter(this);
        const QImage random = m_dialog->m_icons.value(info.RandomStage);
        for (int slot = 0; slot < info.PageIcons; slot++)
        {
            const int index = entryAt(slot);
            const QRect r = cell(slot);
            painter.save();
            if (index >= 0)
            {
                // The one being dragged stays faint where it was.
                if (index == m_dialog->m_dragging)
                    painter.setOpacity(0.3);
                paintEntry(painter, r, index);
            }
            else
            {
                painter.setOpacity(0.55);
                paintStageIcon(painter, r, random, QStringLiteral("?"));
            }
            painter.restore();
            // While something is dragged, only where it goes is marked.
            if (index >= 0 && index == m_highlight && m_dialog->m_dragging < 0)
            {
                painter.save();
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(QPen(t.accent, 2));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(QRectF(r).adjusted(1, 1, -1, -1), 3, 3);
                painter.restore();
            }
        }

        // Where a drop goes: a bar between icons, or a frame on a Random icon.
        if (m_target.Type != Target::Kind::None && m_target.From < int(m_dialog->m_entries.size()))
        {
            const QRectF r = cell(m_target.Slot);
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            if (m_target.Type == Target::Kind::Into)
            {
                // The stage as it would sit there, framed.
                painter.save();
                painter.setOpacity(0.8);
                paintEntry(painter, r, m_target.From);
                painter.restore();
                painter.setPen(QPen(t.accent, 2, Qt::DashLine));
                painter.setBrush(Qt::NoBrush);
                painter.drawRoundedRect(r.adjusted(-2, -2, 2, 2), 4, 4);
            }
            else
            {
                // A bar in the gap, with a dot at each end.
                const qreal x = m_target.After ? r.right() + 1 + kGap / 2.0 : r.left() - kGap / 2.0;
                painter.setBrush(t.accent);
                painter.drawRoundedRect(QRectF(x - 1.5, r.top() - 2, 3, r.height() + 4), 1.5, 1.5);
                painter.drawEllipse(QPointF(x, r.top() - 2), 3, 3);
                painter.drawEllipse(QPointF(x, r.bottom() + 2), 3, 3);
            }
            painter.restore();
        }
    }

    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip)
        {
            auto* help = static_cast<QHelpEvent*>(event);
            const int slot = slotAt(help->pos());
            if (slot < 0)
            {
                QToolTip::hideText();
                return true;
            }
            const CoreStageListInfo& info = m_dialog->m_info;
            const int index = entryAt(slot);
            const CoreStageListStage* s = index >= 0 ? info.stage(m_dialog->m_entries[size_t(index)].Stage) : nullptr;
            if (!s && slot < info.PageStages)
            {
                QToolTip::hideText();
                return true;
            }
            QString text = s ? QStringLiteral("%1. %2").arg(index + 1).arg(QString::fromStdString(s->Name))
                         : StageListDialog::tr("Random, on the last icon of every page");
            if (index >= 0 && m_dialog->m_editable)
                text += QLatin1Char('\n') + StageListDialog::tr("Drag to move");
            QToolTip::showText(help->globalPos(), text, this);
            return true;
        }
        return QWidget::event(event);
    }

    void mousePressEvent(QMouseEvent* event) override
    {
        m_pressIndex = -1;
        if (event->button() != Qt::LeftButton)
            return QWidget::mousePressEvent(event);
        m_pressAt = event->position().toPoint();
        m_pressIndex = stageAt(m_pressAt);
        showHand(m_pressAt, m_pressIndex >= 0);
    }

    // An open hand over an icon that can be dragged, closed while it's held.
    void showHand(const QPoint& pos, bool held)
    {
        const Qt::CursorShape shape = !m_dialog->m_editable || (!held && stageAt(pos) < 0) ? Qt::ArrowCursor
                                    : held ? Qt::ClosedHandCursor : Qt::OpenHandCursor;
        if (cursor().shape() != shape)
            setCursor(shape);
    }

    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (!m_dialog->m_editable || m_pressIndex < 0 || !(event->buttons() & Qt::LeftButton) ||
            (event->position().toPoint() - m_pressAt).manhattanLength() < QApplication::startDragDistance())
        {
            showHand(event->position().toPoint(), m_pressIndex >= 0);
            return QWidget::mouseMoveEvent(event);
        }
        const int index = m_pressIndex;
        m_pressIndex = -1;
        auto* mime = new QMimeData;
        mime->setData(kRowMime, QByteArray::number(index));
        auto* drag = new QDrag(this);
        drag->setMimeData(mime);
        // The icon as it's shown, see-through, held where it was picked up.
        const qreal dpr = devicePixelRatioF();
        const QSize icon = iconSize(width());
        QPixmap picture(icon * dpr);
        picture.setDevicePixelRatio(dpr);
        picture.fill(Qt::transparent);
        {
            QPainter painter(&picture);
            painter.setOpacity(0.7);
            paintEntry(painter, QRectF(QPointF(), icon), index);
        }
        drag->setPixmap(picture);
        const int slot = slotAt(m_pressAt);
        drag->setHotSpot(slot >= 0 ? m_pressAt - cell(slot).topLeft() : QPoint(icon.width() / 2, icon.height() / 2));
        StageListDialog* dialog = m_dialog;
        dialog->setDragging(index);
        drag->exec(Qt::MoveAction);
        dialog->setDragging(-1);
        setTarget({});
        showHand(mapFromGlobal(QCursor::pos()), false);
    }

    void mouseReleaseEvent(QMouseEvent* event) override
    {
        const int index = m_pressIndex;
        m_pressIndex = -1;
        showHand(event->position().toPoint(), false);
        if (index >= 0 && stageAt(event->position().toPoint()) == index)
            m_dialog->focusRow(index, 0);
    }

    void dragEnterEvent(QDragEnterEvent* event) override
    {
        if (m_dialog->m_editable && draggedIndex(event->mimeData()) >= 0)
            event->acceptProposedAction();
    }
    void dragMoveEvent(QDragMoveEvent* event) override
    {
        const Target target = targetAt(event->position().toPoint(), draggedIndex(event->mimeData()));
        setTarget(target);
        if (target.Type == Target::Kind::None)
            event->ignore();
        else
            event->acceptProposedAction();
    }
    void dragLeaveEvent(QDragLeaveEvent*) override
    {
        setTarget({});
    }
    void dropEvent(QDropEvent* event) override
    {
        const int from = draggedIndex(event->mimeData());
        const Target target = targetAt(event->position().toPoint(), from);
        setTarget({});
        if (target.Type == Target::Kind::None)
            return event->ignore();
        event->acceptProposedAction();
        // After the drag returns, as the list's own drops.
        QTimer::singleShot(0, m_dialog, [dialog = m_dialog, from, target]() {
            if (target.Type == Target::Kind::Into)
            {
                dialog->place(from, target.To);
            }
            else
            {
                dialog->move(from, target.To);
                dialog->focusRow(target.To, 0);
            }
        });
    }

  private:
    static constexpr int kGap = 4;
    StageListDialog* m_dialog;
    int m_page = 0;
    int m_highlight = -1;
    int m_pressIndex = -1;
    QPoint m_pressAt;
    Target m_target;
};

//
// StageListDialog
//

StageListDialog::StageListDialog(const QString& gameName, CoreStageListInfo info, const QString& code, bool editable,
                                 const QString& romMd5, const QString& romPath, QWidget* parent)
    : QDialog(parent), m_info(std::move(info)), m_editable(editable), m_romMd5(romMd5)
{
    setWindowTitle(editable ? tr("Stage List Editor") : tr("The Host's Stage List"));
    setWindowIcon(QIcon(":Resource/RMG.png"));
    m_icons = stageListIcons(romMd5, QString::fromStdString(m_info.OptionId), romPath);
    m_entries = stageListEntries(m_info, code);
    m_saved = savedLists(romMd5, m_info);
    if (editable)
    {
        setMinimumSize(900, 600);
        resize(1140, 760);
    }
    else
    {
        setMinimumSize(440, 520);
        resize(500, 660);
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* header = new LobbyBand(this);
    auto* headerLay = new QHBoxLayout(header);
    headerLay->setContentsMargins(18, 12, 18, 12);
    headerLay->setSpacing(12);
    auto* stageIcon = new QLabel(header);
    stageIcon->setPixmap(LobbyTheme::icon(QStringLiteral("stage-triplat"), LobbyTheme::tokens().accent, 48, devicePixelRatioF()));
    headerLay->addWidget(stageIcon);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(1);
    auto* title = new QLabel(windowTitle().toUpper(), header);
    title->setFont(LobbyTheme::pixelFont(15, 0.5));
    titles->addWidget(title);
    auto* gameLabel = new QLabel(gameName.isEmpty() ? QStringLiteral("—") : gameName, header);
    gameLabel->setFont(LobbyTheme::uiFont(11));
    gameLabel->setProperty("role", "muted");
    titles->addWidget(gameLabel);
    headerLay->addLayout(titles, 1);
    root->addWidget(header);
    root->addWidget(rule(this));

    auto* body = new QVBoxLayout;
    body->setContentsMargins(18, 12, 18, 10);
    body->setSpacing(10);
    if (m_icons.isEmpty())
    {
        auto* noIcons = small(tr("The stage icons come from your copy of the game, which couldn't be read here, "
                                 "so the stages show by name only."), "faint", this);
        noIcons->setObjectName("StageListNoIcons");
        body->addWidget(noIcons);
    }
    buildTopBar(body);

    auto* panels = new QHBoxLayout;
    panels->setSpacing(16);
    if (editable)
        panels->addWidget(buildBrowsePanel(), 1);
    QWidget* listPanel = buildListPanel();
    if (editable)
        listPanel->setFixedWidth(436);
    panels->addWidget(listPanel, editable ? 0 : 1);
    body->addLayout(panels, 1);

    // Save as: a name field above the footer, as in the Custom view.
    m_saveBar = new QWidget(this);
    m_saveBar->setObjectName("StageListSaveBar");
    auto* barLay = new QVBoxLayout(m_saveBar);
    barLay->setContentsMargins(0, 2, 0, 0);
    barLay->setSpacing(5);
    auto* fieldRow = new QHBoxLayout;
    fieldRow->setSpacing(8);
    m_saveName = new QLineEdit(m_saveBar);
    m_saveName->setObjectName("StageListSaveName");
    m_saveName->setMaxLength(MaxSavedNameLength);
    m_saveName->setMinimumHeight(30);
    m_saveName->setPlaceholderText(tr("A name, like Weekly bracket"));
    m_saveName->setAccessibleName(tr("Name for this stage list"));
    fieldRow->addWidget(m_saveName, 1);
    m_saveConfirm = button(tr("Save"), LobbyButton::Kind::Primary, LobbyButton::Size::Small, "StageListSaveConfirm", m_saveBar);
    fieldRow->addWidget(m_saveConfirm);
    auto* saveCancel = button(tr("Cancel"), LobbyButton::Kind::Ghost, LobbyButton::Size::Small, "StageListSaveCancel", m_saveBar);
    fieldRow->addWidget(saveCancel);
    barLay->addLayout(fieldRow);
    m_saveMessage = small(QString(), "ink2", m_saveBar);
    m_saveMessage->setObjectName("StageListSaveMessage");
    m_saveMessage->setVisible(false);
    barLay->addWidget(m_saveMessage);
    m_saveBar->setVisible(false);
    body->addWidget(m_saveBar);
    connect(m_saveName, &QLineEdit::textChanged, this, &StageListDialog::checkSaveName);
    connect(m_saveConfirm, &QPushButton::clicked, this, &StageListDialog::saveAs);
    connect(saveCancel, &QPushButton::clicked, this, &StageListDialog::closeSaveBar);

    root->addLayout(body, 1);
    root->addWidget(rule(this));

    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(18, 11, 18, 15);
    footer->setSpacing(10);
    m_saveAsButton = button(tr("Save as..."), LobbyButton::Kind::Secondary, LobbyButton::Size::Large, "StageListSaveAs", this);
    m_saveAsButton->setIconName(QStringLiteral("add-line"));
    footer->addWidget(m_saveAsButton);
    connect(m_saveAsButton, &QPushButton::clicked, this, &StageListDialog::openSaveBar);
    footer->addStretch(1);
    if (editable)
    {
        auto* cancel = button(tr("Cancel"), LobbyButton::Kind::Ghost, LobbyButton::Size::Large, "StageListCancel", this);
        m_doneButton = button(tr("Done"), LobbyButton::Kind::Primary, LobbyButton::Size::Large, "StageListDone", this);
        m_doneButton->setIconName(QStringLiteral("check-line"));
        m_doneButton->setDefault(true);
        footer->addWidget(cancel);
        footer->addWidget(m_doneButton);
        connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
        connect(m_doneButton, &QPushButton::clicked, this, &QDialog::accept);
        m_mainButton = m_doneButton;
    }
    else
    {
        auto* close = button(tr("Close"), LobbyButton::Kind::Primary, LobbyButton::Size::Large, "StageListClose", this);
        close->setDefault(true);
        footer->addWidget(close);
        connect(close, &QPushButton::clicked, this, &QDialog::accept);
        m_mainButton = close;
    }
    root->addLayout(footer);

    changed();
    // Not the code, the first that takes it.
    (m_search ? static_cast<QWidget*>(m_search) : m_mainButton)->setFocus();
}

StageListDialog::~StageListDialog() = default;

void StageListDialog::buildTopBar(QVBoxLayout* body)
{
    auto* bar = new QHBoxLayout;
    bar->setSpacing(8);
    if (m_editable)
    {
        m_startCombo = new LobbyComboBox(this);
        m_startCombo->setObjectName("StageListStartCombo");
        m_startCombo->setMinimumHeight(30);
        m_startCombo->setFixedWidth(240);
        m_startCombo->setPlaceholderText(tr("Start from a list..."));
        m_startCombo->setAccessibleName(tr("Start from a list"));
        m_startCombo->setToolTip(tr("The game's preset lists and your saved lists. Picking one replaces the list (you can undo it)."));
        bar->addWidget(m_startCombo);
        connect(m_startCombo, QOverload<int>::of(&QComboBox::activated), this, &StageListDialog::startFrom);
    }
    else
    {
        m_savedAs = new QLabel(this);
        m_savedAs->setObjectName("StageListSavedAs");
        m_savedAs->setFont(LobbyTheme::uiFont(11));
        m_savedAs->setProperty("role", "muted");
        bar->addWidget(m_savedAs);
    }
    m_codeEdit = new QLineEdit(this);
    m_codeEdit->setObjectName("StageListCode");
    m_codeEdit->setMinimumHeight(30);
    m_codeEdit->setAccessibleName(tr("Stage list code"));
    m_codeEdit->setPlaceholderText(tr("Stage list code"));
    m_codeEdit->setReadOnly(!m_editable);
    m_codeEdit->installEventFilter(this);
    bar->addWidget(m_codeEdit, 1);
    m_copyButton = button(tr("Copied"), LobbyButton::Kind::Secondary, LobbyButton::Size::Small, "StageListCopy", this);
    m_copyButton->setIconName(QStringLiteral("file-copy-line"));
    m_copyButton->setAutoDefault(false);
    const int copiedWidth = m_copyButton->sizeHint().width();
    m_copyButton->setText(tr("Copy"));
    m_copyButton->setFixedWidth(std::max(copiedWidth, m_copyButton->sizeHint().width()));
    bar->addWidget(m_copyButton);
    auto* copyFeedback = new QTimer(m_copyButton);
    copyFeedback->setSingleShot(true);
    connect(m_copyButton, &QPushButton::clicked, this, [this, copyFeedback]() {
        QGuiApplication::clipboard()->setText(m_codeEdit->text());
        m_copyButton->setIconName(QStringLiteral("check-line"));
        m_copyButton->setText(tr("Copied"));
        copyFeedback->start(1500);
    });
    connect(copyFeedback, &QTimer::timeout, this, [this]() {
        m_copyButton->setIconName(QStringLiteral("file-copy-line"));
        m_copyButton->setText(tr("Copy"));
    });
    if (m_editable)
    {
        auto* paste = button(tr("Paste"), LobbyButton::Kind::Secondary, LobbyButton::Size::Small, "StageListPaste", this);
        paste->setIconName(QStringLiteral("clipboard-line"));
        paste->setAutoDefault(false);
        bar->addWidget(paste);
        connect(paste, &QPushButton::clicked, this, [this]() {
            m_codeEdit->setText(QGuiApplication::clipboard()->text().trimmed());
            m_codeEdit->setCursorPosition(0);
        });
        m_applyCode = button(tr("Apply"), LobbyButton::Kind::Primary, LobbyButton::Size::Small, "StageListApplyCode", this);
        m_applyCode->setAutoDefault(false);
        bar->addWidget(m_applyCode);
        connect(m_applyCode, &QPushButton::clicked, this, &StageListDialog::usePastedCode);
        connect(m_codeEdit, &QLineEdit::returnPressed, this, [this]() {
            if (m_applyCode->isEnabled())
                usePastedCode();
        });
    }
    body->addLayout(bar);
    m_codeError = small(QString(), "bad", this);
    m_codeError->setObjectName("StageListCodeError");
    m_codeError->hide();
    body->addWidget(m_codeError);
    connect(m_codeEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
        m_codeError->hide();
        m_copyButton->setEnabled(!text.trimmed().isEmpty());
        if (m_applyCode)
            m_applyCode->setEnabled(!text.trimmed().isEmpty() && text.trimmed() != code());
    });

    // What just happened, with an undo where it can be undone.
    m_noteBar = new QWidget(this);
    m_noteBar->setObjectName("StageListNoteBar");
    auto* noteLay = new QHBoxLayout(m_noteBar);
    noteLay->setContentsMargins(0, 0, 0, 0);
    noteLay->setSpacing(8);
    m_note = small(QString(), "ink2", m_noteBar);
    m_note->setObjectName("StageListNote");
    m_note->setTextInteractionFlags(Qt::TextSelectableByMouse);
    noteLay->addWidget(m_note, 1);
    m_undoButton = button(tr("Undo"), LobbyButton::Kind::Ghost, LobbyButton::Size::Compact, "StageListUndo", m_noteBar);
    m_undoButton->setIconName(QStringLiteral("arrow-go-back-line"));
    noteLay->addWidget(m_undoButton, 0, Qt::AlignTop);
    connect(m_undoButton, &QPushButton::clicked, this, &StageListDialog::undo);
    m_noteBar->setVisible(false);
    body->addWidget(m_noteBar);
}

QWidget* StageListDialog::buildBrowsePanel()
{
    auto* panel = new QWidget(this);
    auto* lay = new QVBoxLayout(panel);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(8);

    auto* tools = new QHBoxLayout;
    tools->setSpacing(10);
    m_search = new QLineEdit(panel);
    m_search->setObjectName("StageListSearch");
    m_search->setMinimumHeight(30);
    m_search->setClearButtonEnabled(true);
    m_search->setPlaceholderText(tr("Search stages"));
    m_search->setAccessibleName(tr("Search stages"));
    m_search->addAction(QIcon(LobbyTheme::icon(QStringLiteral("search-line"), LobbyTheme::tokens().muted, 16, devicePixelRatioF())),
                        QLineEdit::LeadingPosition);
    tools->addWidget(m_search, 1);
    connect(m_search, &QLineEdit::textChanged, this, [this](const QString& text) {
        m_filter = text.trimmed();
        applyFilter();
    });

    auto* seg = new QFrame(panel);
    seg->setObjectName("Seg");
    auto* segLay = new QHBoxLayout(seg);
    segLay->setContentsMargins(2, 2, 2, 2);
    segLay->setSpacing(2);
    const QList<std::pair<QString, QString>> kinds = {
        { tr("All", "filter: every stage"), tr("Every stage") },
        { QString(), tr("Dream Land layouts") },
        { QString(), tr("Omega layouts") },
    };
    for (int i = 0; i < kinds.size(); i++)
    {
        auto* b = new QPushButton(kinds.at(i).first, seg);
        b->setProperty("seg", true);
        b->setCheckable(true);
        b->setChecked(i == 0);
        if (i > 0)
        {
            b->setToolTip(kinds.at(i).second);
            setLayoutIcon(b, i == 1);
        }
        b->setObjectName("StageListFilter");
        b->setAccessibleName(kinds.at(i).second);
        b->setCursor(Qt::PointingHandCursor);
        segLay->addWidget(b);
        m_filterButtons << b;
        connect(b, &QPushButton::clicked, this, [this, i]() {
            m_filterKind = i;
            for (int k = 0; k < m_filterButtons.size(); k++)
                m_filterButtons.at(k)->setChecked(k == i);
            applyFilter();
        });
    }
    tools->addWidget(seg);
    lay->addLayout(tools);

    auto* scroll = new QScrollArea(panel);
    scroll->setObjectName("StageListBrowse");
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->viewport()->setAutoFillBackground(false);
    auto* content = new QWidget(scroll);
    auto* sections = new QVBoxLayout(content);
    sections->setContentsMargins(0, 2, 8, 8);
    sections->setSpacing(14);

    std::vector<const CoreStageListStage*> sorted;
    for (const auto& stage : m_info.Stages)
        sorted.push_back(&stage);
    // A layout that's a chip on its stage's card has a card of its own for
    // the layout filter, which goes where that one is.
    const auto placedAs = [this](const CoreStageListStage& stage) -> const CoreStageListStage& {
        const auto* base = layoutChip(stage) ? m_info.stage(stage.VariantOf) : nullptr;
        return base ? *base : stage;
    };
    const bool remix = m_info.CodeSalt == "smash-remix-2.0.1";
    const auto category = [remix, placedAs](const CoreStageListStage& card) {
        const CoreStageListStage& stage = placedAs(card);
        if (stage.VariantOf >= 0)
            return 2;
        // The original nine VS stages retain the pack's order.
        return remix && stage.Id <= 8 ? 0 : 1;
    };
    std::stable_sort(sorted.begin(), sorted.end(), [&](const auto* a, const auto* b) {
        const int first = category(*a);
        const int second = category(*b);
        if (first != second)
            return first < second;
        return first != 0 && QString::localeAwareCompare(QString::fromStdString(placedAs(*a).Name),
                                                         QString::fromStdString(placedAs(*b).Name)) < 0;
    });
    // All the cards are in one grid. A group starts on a new line, under its
    // heading for Remix; applyFilter() hides those lines to run the groups on.
    const QStringList groupNames = { tr("Vanilla Stages"), tr("Remix Stages"), tr("Remix Variant Stages") };
    auto* gridHolder = new QWidget(content);
    auto* grid = new FlowLayout(gridHolder, 8, 8);
    sections->addWidget(gridHolder);
    int currentCategory = -1;
    for (const auto* stage : sorted)
    {
        if (category(*stage) != currentCategory)
        {
            const bool first = currentCategory < 0;
            currentCategory = category(*stage);
            if (remix || !first)
            {
                QWidget* line = remix ? heading(groupNames.at(currentCategory), gridHolder) : new QWidget(gridHolder);
                if (!first)
                    line->setContentsMargins(0, 14, 0, 0);
                grid->addLine(line);
                m_groupLines << line;
            }
        }
        auto* card = new Card(*stage, m_icons.value(stage->Id), gridHolder);
        for (const auto& variant : m_info.Stages)
        {
            if (variant.VariantOf != stage->Id || !layoutChip(variant))
                continue;
            auto* chip = card->addChip(variant, QString::fromStdString(variant.Name));
            connect(chip, &QPushButton::toggled, this, [this, id = variant.Id]() { toggleStage(id); });
        }
        connect(card, &QAbstractButton::toggled, this, [this, id = stage->Id]() { toggleStage(id); });
        grid->addWidget(card);
        m_cards << card;
    }
    m_noMatch = small(QString(), "muted", content);
    m_noMatch->setObjectName("StageListNoMatch");
    m_noMatch->setAlignment(Qt::AlignCenter);
    m_noMatch->setVisible(false);
    sections->addWidget(m_noMatch);
    applyFilter();
    sections->addStretch(1);
    scroll->setWidget(content);
    content->setAutoFillBackground(false);
    lay->addWidget(scroll, 1);
    m_trash = new TrashOverlay(this, panel);
    return panel;
}

QWidget* StageListDialog::buildListPanel()
{
    auto* panel = new LobbyCard(this);
    panel->setObjectName("StageListPanel");
    auto* lay = new QVBoxLayout(panel);
    lay->setContentsMargins(1, 12, 1, 12);
    lay->setSpacing(9);

    // The stage select as it will look, a page at a time.
    auto* previewBox = new QWidget(panel);
    auto* previewLay = new QVBoxLayout(previewBox);
    // The icons start and end where the rows below do.
    previewLay->setContentsMargins(13 - Preview::kPad, 0, 13 - Preview::kPad, 0);
    previewLay->setSpacing(5);
    // The heading in the middle, the page arrows at the right.
    auto* previewHead = new QGridLayout;
    previewHead->setContentsMargins(Preview::kPad - 4, 0, Preview::kPad - 4, 0);
    previewHead->setRowMinimumHeight(0, 22);
    previewHead->addWidget(heading(tr("Layout"), previewBox), 0, 0, Qt::AlignCenter);
    m_pager = new QWidget(previewBox);
    auto* pagerLay = new QHBoxLayout(m_pager);
    pagerLay->setContentsMargins(0, 0, 0, 0);
    pagerLay->setSpacing(4);
    auto* prev = new IconButton(QStringLiteral("arrow-left-s-line"), 22, m_pager);
    prev->setObjectName("StagePreviewPrev");
    prev->setAccessibleName(tr("Previous page"));
    auto* next = new IconButton(QStringLiteral("arrow-right-s-line"), 22, m_pager);
    next->setObjectName("StagePreviewNext");
    next->setAccessibleName(tr("Next page"));
    m_pageLabel = new QLabel(m_pager);
    m_pageLabel->setObjectName("StagePreviewPage");
    m_pageLabel->setFont(LobbyTheme::uiFont(11));
    m_pageLabel->setProperty("role", "muted");
    pagerLay->addWidget(prev);
    pagerLay->addWidget(m_pageLabel);
    pagerLay->addWidget(next);
    m_prevPage = prev;
    m_nextPage = next;
    connect(prev, &QToolButton::clicked, this, [this]() { showPage(m_page - 1); });
    connect(next, &QToolButton::clicked, this, [this]() { showPage(m_page + 1); });
    previewHead->addWidget(m_pager, 0, 0, Qt::AlignRight | Qt::AlignVCenter);
    previewLay->addLayout(previewHead);
    m_preview = new Preview(this, previewBox);
    previewLay->addWidget(m_preview);
    if (m_editable)
    {
        // An icon dragged onto an arrow turns the page, to drop it on another.
        m_flipTimer = new QTimer(this);
        m_flipTimer->setInterval(450);
        connect(m_flipTimer, &QTimer::timeout, this, [this]() { showPage(m_page + m_flipStep); });
        for (QWidget* arrow : { m_prevPage, m_nextPage })
        {
            arrow->setAcceptDrops(true);
            arrow->installEventFilter(this);
        }
    }
    lay->addWidget(previewBox);
    lay->addWidget(rule(panel));
    auto* listLayout = new QVBoxLayout;
    listLayout->setContentsMargins(11, 0, 9, 0);
    lay->addLayout(listLayout, 1);

    m_listScroll = new QScrollArea(panel);
    m_listScroll->setObjectName("StageListRows");
    m_listScroll->setFrameShape(QFrame::NoFrame);
    m_listScroll->setWidgetResizable(true);
    m_listScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_listScroll->viewport()->setAutoFillBackground(false);
    m_listView = new ListView(this, m_listScroll, m_listScroll);
    m_listScroll->setWidget(m_listView);
    m_listView->setAutoFillBackground(false);
    listLayout->addWidget(m_listScroll, 1);

    m_empty = new QWidget(panel);
    auto* emptyLay = new QVBoxLayout(m_empty);
    emptyLay->setContentsMargins(10, 20, 10, 20);
    emptyLay->setSpacing(6);
    emptyLay->addWidget(new IconLabel(QStringLiteral("add-line"), LobbyTheme::Role::Faint, 22, m_empty), 0, Qt::AlignHCenter);
    auto* emptyText = small(m_editable ? tr("No stages yet. Click a stage on the left to put it on the list, or start "
                                            "from a ready-made list above.")
                                       : tr("The host hasn't picked any stages."), "muted", m_empty);
    emptyText->setAlignment(Qt::AlignCenter);
    emptyLay->addWidget(emptyText);
    emptyLay->addStretch(1);
    listLayout->addWidget(m_empty, 1);

    if (m_editable)
    {
        auto* bulk = new QHBoxLayout;
        bulk->setSpacing(6);
        const auto add = [&](const QString& text, const char* name) {
            auto* b = button(text, LobbyButton::Kind::Ghost, LobbyButton::Size::Compact, name, panel);
            bulk->addWidget(b);
            return b;
        };
        m_hazards = { CoreStageModeHazardsOff, tr("All hazards off"), tr("All hazards on"), nullptr };
        m_movement = { CoreStageModeMovementOff, tr("All movement off"), tr("All movement on"), nullptr };
        for (BulkSwitch* all : { &m_hazards, &m_movement })
        {
            all->Button = add(all->OffText, all == &m_hazards ? "StageListHazards" : "StageListMovement");
            const int width = all->Button->sizeHint().width();
            all->Button->setText(all->OnText);
            // As wide either way, so nothing shifts under the pointer.
            all->Button->setFixedWidth(std::max(width, all->Button->sizeHint().width()));
            connect(all->Button, &QPushButton::clicked, this, [this, all]() {
                setAll(all->Off ? all->Bit : 0, all->Off ? 0 : all->Bit);
            });
        }
        bulk->addStretch(1);
        m_clear = add(tr("Clear"), "StageListClear");
        connect(m_clear, &QPushButton::clicked, this, [this]() { replaceList({}, tr("Cleared the list.")); });
        listLayout->addLayout(bulk);
    }
    return panel;
}

bool StageListDialog::inList(int stage) const
{
    return indexOf(stage) >= 0;
}

int StageListDialog::indexOf(int stage) const
{
    for (size_t i = 0; i < m_entries.size(); i++)
    {
        if (m_entries[i].Stage == stage)
            return int(i);
    }
    return -1;
}

QString StageListDialog::fullText() const
{
    if (m_info.stageCount(m_entries) >= m_info.MaxStages)
        return tr("A list holds at most %1 stages.").arg(m_info.MaxStages);
    if (int(m_entries.size()) >= m_info.MaxEntries)
        return tr("The last slot is occupied. Move a stage into an empty slot to make room at the end.");
    return QString();
}

void StageListDialog::toggleStage(int stage)
{
    const int at = indexOf(stage);
    if (at >= 0)
    {
        takeOut(at);
        m_canUndo = false;
        m_noteBar->setVisible(false);
        changed();
        return;
    }
    if (const QString full = fullText(); !full.isEmpty())
    {
        showNote(full, false, true);
        refreshCards();
        return;
    }
    // A new stage plays as it normally does.
    m_entries.push_back({ uint8_t(stage), 0 });
    m_canUndo = false;
    m_noteBar->setVisible(false);
    changed();
    // Where it went, so a long list's new stage isn't out of sight.
    const int index = int(m_entries.size()) - 1;
    showPage(index / std::max(1, m_info.PageStages));
    QTimer::singleShot(0, this, [this, index]() {
        if (auto* row = rowForEntry(index))
            m_listScroll->ensureWidgetVisible(row, 0, 8);
    });
}

void StageListDialog::setMode(int index, uint8_t mode)
{
    if (index < 0 || index >= int(m_entries.size()))
        return;
    std::vector<CoreStageListEntry> one = { { m_entries[size_t(index)].Stage, mode } };
    CoreNormalizeStageList(m_info, one);
    m_entries[size_t(index)].Mode = one[0].Mode;
    // Only the status changes: the row already shows the switch where it is.
    refreshStatus();
    refreshSavedActions();
}

void StageListDialog::move(int from, int to)
{
    const int n = int(m_entries.size());
    if (from < 0 || from >= n || to < 0 || to >= n || from == to)
        return;
    const CoreStageListEntry entry = m_entries[size_t(from)];
    m_entries.erase(m_entries.begin() + from);
    m_entries.insert(m_entries.begin() + to, entry);
    m_noteBar->setVisible(false);
    changed();
}

void StageListDialog::place(int from, int slot)
{
    const int n = int(m_entries.size());
    if (from < 0 || from >= n || m_info.isRandom(m_entries[size_t(from)]) || slot < 0 || slot == from ||
        slot >= m_info.MaxEntries || (slot < n && !m_info.isRandom(m_entries[size_t(slot)])))
        return;
    if (slot >= n)
        m_entries.resize(size_t(slot) + 1, { m_info.RandomStage, 0 });
    std::swap(m_entries[size_t(from)], m_entries[size_t(slot)]);
    m_noteBar->setVisible(false);
    changed();
    focusRow(slot, 0);
}

void StageListDialog::removeAt(int index)
{
    if (index < 0 || index >= int(m_entries.size()))
        return;
    // The focus goes to the next stage, or from the last to the one before.
    int next = adjacentStage(index, 1);
    if (next < 0)
        next = adjacentStage(index, -1);
    const int stage = next >= 0 ? m_entries[size_t(next)].Stage : -1;
    takeOut(index);
    m_noteBar->setVisible(false);
    changed();
    focusRow(indexOf(stage), 0);
}

void StageListDialog::takeOut(int index)
{
    // Its row on its page, left to right (not included). A page's last icon
    // is always Random and no entry's.
    const int n = int(m_entries.size());
    const int page = index - index % m_info.PageStages;
    const int left = index - (index - page) % m_info.PageColumns;
    const int right = std::min(left + m_info.PageColumns, page + m_info.PageStages);
    const int end = std::min(right, n);
    const auto at = [this](int i) { return m_entries.begin() + i; };
    const bool closeUp = end == n && std::none_of(at(left), at(end), [this](const auto& e) { return m_info.isRandom(e); });
    if (!closeUp && index - left < right - 1 - index)
    {
        std::rotate(at(left), at(index), at(index + 1));
        m_entries[size_t(left)] = { m_info.RandomStage, 0 };
        if (m_current >= left && m_current < index)
            m_current++;
        else if (m_current == index)
            m_current = -1;
        return;
    }
    // At the list's end the Random icon is one after the last stage, which
    // changed() takes off: the list closes up.
    std::rotate(at(index), at(index + 1), at(end));
    m_entries[size_t(end - 1)] = { m_info.RandomStage, 0 };
    if (m_current == index)
        m_current = -1;
    else if (m_current > index && m_current < end)
        m_current--;
}

void StageListDialog::setCurrent(int index)
{
    if (index < 0 || index >= int(m_entries.size()))
        index = -1;
    m_current = index;
    for (Row* row : std::as_const(m_rows))
        row->setCurrent(row->index() == index);
    m_preview->setHighlight(index);
}

void StageListDialog::setDragging(int index)
{
    m_dragging = index;
    for (Row* row : std::as_const(m_rows))
        row->setLifted(row->index() == index);
    m_preview->update();
    if (m_trash)
        m_trash->setActive(index >= 0);
}

void StageListDialog::replaceList(const std::vector<CoreStageListEntry>& entries, const QString& note)
{
    m_undo = m_entries;
    m_entries = entries;
    m_current = -1;
    changed();
    m_listScroll->verticalScrollBar()->setValue(0);
    showPage(0);
    showNote(note, true);
}

void StageListDialog::setAll(uint8_t clear, uint8_t set)
{
    if (m_entries.empty())
        return;
    std::vector<CoreStageListEntry> next = m_entries;
    for (CoreStageListEntry& entry : next)
        entry.Mode = uint8_t((entry.Mode & ~clear) | set);
    CoreNormalizeStageList(m_info, next);
    m_canUndo = false;
    m_noteBar->hide();
    if (next != m_entries)
    {
        m_entries = std::move(next);
        changed();
    }
}

void StageListDialog::undo()
{
    if (!m_canUndo)
        return;
    std::swap(m_entries, m_undo);
    m_canUndo = false;
    m_current = -1;
    m_noteBar->setVisible(false);
    changed();
}

void StageListDialog::showNote(const QString& text, bool undoable, bool bad)
{
    m_canUndo = undoable;
    m_note->setText(text);
    setRole(m_note, bad ? "bad" : "ink2");
    m_undoButton->setVisible(undoable && m_editable);
    m_noteBar->setVisible(!text.isEmpty());
}

void StageListDialog::changed()
{
    // A Random icon after the last stage changes nothing on the stage select.
    while (!m_entries.empty() && m_info.isRandom(m_entries.back()))
        m_entries.pop_back();
    refreshCards();
    rebuildRows();
    refreshStatus();
    refreshSavedActions();
    setCurrent(m_current);
    if (m_saveBar && !m_saveBar->isHidden())
        checkSaveName();
}

void StageListDialog::refreshCards()
{
    QHash<int, int> positions;
    int position = 0;
    for (const auto& entry : m_entries)
        if (!m_info.isRandom(entry))
            positions.insert(entry.Stage, ++position);
    for (Card* card : std::as_const(m_cards))
    {
        card->setPosition(positions.value(card->base().Id));
        const QList<QPushButton*>& chips = card->chips();
        for (int i = 0; i < chips.size(); i++)
        {
            const int number = positions.value(card->chipIds().at(i));
            const QSignalBlocker blocker(chips.at(i));
            chips.at(i)->setChecked(number > 0);
            chips.at(i)->setAccessibleDescription(number > 0 ? tr("Number %1 on your list").arg(number) : QString());
        }
    }
}

void StageListDialog::rebuildRows()
{
    // The rows are made anew, and the list keeps its place: a row with the
    // focus is about to go, and hiding it would pass the focus from row to row
    // as they go, the list scrolling to each (a moved stage sent the list
    // back to its top). The list holds the focus meanwhile.
    QScrollBar* bar = m_listScroll->verticalScrollBar();
    const int scrolled = bar->value();
    if (QWidget* focus = QApplication::focusWidget(); focus && m_listView->isAncestorOf(focus))
        m_listView->setFocus(Qt::OtherFocusReason);

    QVBoxLayout* lay = m_listView->rows();
    while (QLayoutItem* item = lay->takeAt(0))
    {
        if (QWidget* widget = item->widget())
        {
            widget->hide();
            widget->deleteLater();
        }
        delete item;
    }
    m_rows.clear();
    const int count = m_info.stageCount(m_entries);
    for (size_t i = 0; i < m_entries.size(); ++i)
    {
        const auto& entry = m_entries[i];
        const auto* stage = m_info.stage(entry.Stage);
        if (!stage || m_info.isRandom(entry))
            continue;
        const auto* base = stage->VariantOf >= 0 ? m_info.stage(stage->VariantOf) : nullptr;
        auto* row = new Row(this, int(i), int(m_rows.size()), *stage, base, entry.Mode,
                            m_icons.value(entry.Stage), m_editable, count, m_listView);
        row->setCurrent(int(i) == m_current);
        lay->addWidget(row);
        m_rows << row;
    }
    lay->addStretch(1);
    m_empty->setVisible(m_entries.empty());
    m_listScroll->setVisible(!m_entries.empty());

    // Lay the new rows out and size the list to them now, then scroll back.
    // (A layout shows a visible widget's new children only later, so the
    // list would count none of them yet.)
    for (int i = 0; i < lay->count(); i++)
    {
        if (QWidget* widget = lay->itemAt(i)->widget())
            widget->show();
    }
    lay->activate();
    QEvent request(QEvent::LayoutRequest);
    QCoreApplication::sendEvent(m_listScroll, &request);
    bar->setValue(scrolled);
}

void StageListDialog::refreshStatus()
{
    const int n = int(m_entries.size());
    if (m_editable)
    {
        for (BulkSwitch* all : { &m_hazards, &m_movement })
        {
            int have = 0, off = 0;
            for (const auto& entry : m_entries)
            {
                const auto* stage = m_info.stage(entry.Stage);
                if (!stage || !(all == &m_hazards ? stage->Hazards : stage->Movement))
                    continue;
                have++;
                off += (entry.Mode & all->Bit) ? 1 : 0;
            }
            all->Off = have > 0 && off == have;
            all->Button->setText(all->Off ? all->OnText : all->OffText);
            all->Button->setVisible(have > 0);
        }
        m_clear->setEnabled(n > 0);
    }
    const QString currentCode = code();
    m_codeEdit->setText(currentCode);
    m_codeEdit->setCursorPosition(0);
    m_codeError->hide();
    m_copyButton->setEnabled(!currentCode.isEmpty());
    if (m_applyCode)
        m_applyCode->setEnabled(false);
    const int pages = std::max(1, m_info.pagesFor(n));
    if (m_page >= pages)
        m_page = pages - 1;
    showPage(m_page);
}

void StageListDialog::showPage(int page)
{
    const int pages = std::max(1, m_info.pagesFor(int(m_entries.size())));
    m_page = std::clamp(page, 0, pages - 1);
    m_preview->setPage(m_page);
    m_pageLabel->setText(tr("Page %1 of %2").arg(m_page + 1).arg(pages));
    m_prevPage->setEnabled(m_page > 0);
    m_nextPage->setEnabled(m_page < pages - 1);
    m_pager->setVisible(pages > 1);
    if (m_flipTimer && (m_page + m_flipStep < 0 || m_page + m_flipStep >= pages))
        m_flipTimer->stop();
    int highlight = m_editable ? m_current : -1;
    for (Row* row : std::as_const(m_rows))
    {
        if (row->hasFocus())
            highlight = row->index();
    }
    m_preview->setHighlight(highlight);
}

int StageListDialog::adjacentStage(int index, int step) const
{
    for (int i = index + step; i >= 0 && i < int(m_entries.size()); i += step)
    {
        if (!m_info.isRandom(m_entries[size_t(i)]))
            return i;
    }
    return -1;
}

StageListDialog::Row* StageListDialog::rowForEntry(int index) const
{
    for (auto* row : m_rows)
        if (row->index() == index)
            return row;
    return nullptr;
}

StageListDialog::Row* StageListDialog::rowHolding(const QWidget* widget) const
{
    for (auto* row : m_rows)
        if (row == widget || row->isAncestorOf(widget))
            return row;
    return nullptr;
}

void StageListDialog::pressedOn(QWidget* target, const QPoint& pos)
{
    QWidget* focus = focusWidget();
    auto* field = qobject_cast<QLineEdit*>(focus);
    if (field && (field == m_codeEdit || field == m_search) && target != field && !field->isAncestorOf(target))
    {
        field->deselect();
        field->clearFocus();
    }

    // The highlighted stage: kept by a press on one, which moves it there.
    Row* row = rowHolding(target);
    if (row && m_editable)
        setCurrent(row->index());
    if (row || (target == m_preview && m_preview->stageAt(m_preview->mapFrom(this, pos)) >= 0))
        return;
    if (focus && rowHolding(focus))
        focus->clearFocus();
    setCurrent(-1);
}

void StageListDialog::focusRow(int index, int part)
{
    if (index < 0)
        return;
    QTimer::singleShot(0, this, [this, index, part]() {
        Row* row = rowForEntry(index);
        if (!row)
            return;
        row->focusPart(part);
        m_listScroll->ensureWidgetVisible(row, 0, 8);
        if (m_editable)
            setCurrent(index);
        else
            m_preview->setHighlight(index);
    });
}

void StageListDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    windowHandle()->installEventFilter(this);
}

bool StageListDialog::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == windowHandle() && event->type() == QEvent::MouseButtonPress)
    {
        const QPoint pos = static_cast<QMouseEvent*>(event)->position().toPoint();
        pressedOn(childAt(pos), pos);
    }
    if (watched == m_codeEdit && event->type() == QEvent::FocusIn)
        m_selectCode = static_cast<QFocusEvent*>(event)->reason() == Qt::MouseFocusReason;
    if (watched == m_codeEdit && event->type() == QEvent::MouseButtonPress && m_selectCode)
    {
        // From the end, so the code's start stays in view.
        m_selectCode = false;
        const int length = int(m_codeEdit->text().size());
        m_codeEdit->setSelection(length, -length);
        return true;
    }
    if (m_flipTimer && (watched == m_prevPage || watched == m_nextPage))
    {
        switch (event->type())
        {
        case QEvent::DragEnter:
        {
            auto* drag = static_cast<QDragEnterEvent*>(event);
            if (!drag->mimeData()->hasFormat(kRowMime))
                break;
            drag->acceptProposedAction();
            m_flipStep = watched == m_prevPage ? -1 : 1;
            m_flipTimer->start();
            return true;
        }
        case QEvent::DragMove:
            static_cast<QDragMoveEvent*>(event)->acceptProposedAction();
            return true;
        case QEvent::DragLeave:
            m_flipTimer->stop();
            return true;
        case QEvent::Drop:
            // Nothing is dropped on an arrow.
            m_flipTimer->stop();
            static_cast<QDropEvent*>(event)->ignore();
            return true;
        default:
            break;
        }
    }
    return QDialog::eventFilter(watched, event);
}

void StageListDialog::applyFilter()
{
    const QString needle = m_filter.toCaseFolded();
    const auto matches = [&](const CoreStageListStage& s) {
        if (needle.isEmpty())
            return true;
        // A variant's kind by its id ("dl", "omega"), not its description: "dream"
        // shouldn't find every Dream Land layout. Not a base stage's: "dl"
        // would find all of its variants too.
        QString text = QString::fromStdString(s.Name) + QLatin1Char(' ') + QString::fromStdString(s.Short);
        if (s.VariantOf >= 0)
            text += QLatin1Char(' ') + QString::fromStdString(s.Kind);
        // Ω is "omega" too.
        if (text.contains(QChar(0x03A9)))
            text += QStringLiteral(" omega");
        return text.toCaseFolded().contains(needle);
    };
    int shown = 0;
    for (Card* card : std::as_const(m_cards))
    {
        const auto& stage = card->base();
        const bool layoutFilter = m_filterKind != 0;
        const bool eligible = layoutFilter ? stage.Kind == (m_filterKind == 1 ? "dl" : "omega") : !layoutChip(stage);
        const auto* parent = stage.VariantOf >= 0 ? m_info.stage(stage.VariantOf) : nullptr;
        const bool nameMatches = matches(stage) || (parent && matches(*parent));
        bool any = nameMatches;
        const auto& chips = card->chips();
        for (int i = 0; i < chips.size(); ++i)
        {
            const auto* variant = m_info.stage(card->chipIds().at(i));
            const bool show = !layoutFilter && (nameMatches || (variant && matches(*variant)));
            chips.at(i)->setVisible(show);
            any = any || show;
        }
        card->setVisible(eligible && any);
        shown += eligible && any ? 1 : 0;
        card->updateGeometry();
    }
    // Narrowed, the groups run on as one.
    for (QWidget* line : std::as_const(m_groupLines))
        line->setVisible(m_filterKind == 0 && needle.isEmpty());
    m_noMatch->setText(needle.isEmpty() ? tr("No stages of this kind.") : tr("No stages match \"%1\".").arg(m_filter));
    m_noMatch->setVisible(shown == 0);
}

//
// Starting points, codes and saved lists
//

void StageListDialog::fillStartCombo()
{
    if (!m_startCombo)
        return;
    const QSignalBlocker blocker(m_startCombo);
    m_startCombo->clear();
    for (const CoreStageListPreset& preset : m_info.Presets)
    {
        m_startCombo->addItem(stageListNameText(QString::fromStdString(preset.Label), m_info.stageCount(preset.Stages)),
                              QStringLiteral("preset:") + QString::fromStdString(preset.Id));
        m_startCombo->setItemData(m_startCombo->count() - 1, QString::fromStdString(preset.Description), Qt::ToolTipRole);
    }
    if (!m_saved.isEmpty())
    {
        m_startCombo->insertSeparator(m_startCombo->count());
        for (const SavedStageList& list : std::as_const(m_saved))
        {
            const int n = m_info.stageCount(stageListEntries(m_info, list.Code));
            m_startCombo->addItem(stageListNameText(list.Name, n), QStringLiteral("saved:") + list.Id);
        }
    }
    // The one the list is, if any.
    QString current;
    if (const CoreStageListPreset* preset = presetMatching())
        current = QStringLiteral("preset:") + QString::fromStdString(preset->Id);
    else if (const SavedStageList* saved = savedMatching())
        current = QStringLiteral("saved:") + saved->Id;
    m_startCombo->setCurrentIndex(current.isEmpty() ? -1 : m_startCombo->findData(current));
}

void StageListDialog::startFrom(int index)
{
    const QString data = m_startCombo->itemData(index).toString();
    if (data.startsWith(QLatin1String("preset:")))
    {
        if (const CoreStageListPreset* preset = m_info.preset(data.mid(7).toStdString()))
            replaceList(preset->Stages, tr("Started from \"%1\".").arg(QString::fromStdString(preset->Label)));
    }
    else if (data.startsWith(QLatin1String("saved:")))
    {
        for (const SavedStageList& list : std::as_const(m_saved))
        {
            if (list.Id == data.mid(6))
                replaceList(stageListEntries(m_info, list.Code), tr("Loaded \"%1\".").arg(list.Name));
        }
    }
}

QString StageListDialog::code() const
{
    return QString::fromStdString(CoreEncodeStageList(m_info, m_entries));
}

void StageListDialog::showCode(const QString& code)
{
    const std::vector<CoreStageListEntry> entries = stageListEntries(m_info, code);
    if (entries == m_entries)
        return;
    m_entries = entries;
    m_noteBar->setVisible(false);
    changed();
}

QString StageListDialog::problemText(CoreStageListProblem problem) const
{
    switch (problem)
    {
    case CoreStageListProblem::None:
        return QString();
    case CoreStageListProblem::Empty:
    case CoreStageListProblem::BadLength:
        return tr("That code is incomplete or has extra characters. Copy the whole code, from %1- to its end.")
            .arg(QString::fromStdString(m_info.CodePrefix));
    case CoreStageListProblem::NotACode:
        return tr("That isn't a stage list code: codes are letters and digits in groups, like %1-220C-6YA8-2T5V-W0.")
            .arg(QString::fromStdString(m_info.CodePrefix));
    case CoreStageListProblem::BadChecksum:
        return tr("That code doesn't check out: a character may be mistyped, or it's a code for another game or version.");
    case CoreStageListProblem::BadVersion:
        return tr("That code was made by a newer version of RMG-K.");
    case CoreStageListProblem::TooMany:
        return tr("That code has more than %1 stages.").arg(m_info.MaxStages);
    case CoreStageListProblem::UnknownStage:
        return tr("That code names a stage this game doesn't have.");
    case CoreStageListProblem::Repeated:
        return tr("That code has a stage on it twice.");
    }
    return QString();
}

void StageListDialog::usePastedCode()
{
    const QString text = m_codeEdit->text().trimmed();
    std::vector<CoreStageListEntry> entries;
    const CoreStageListProblem problem = text.isEmpty() ? CoreStageListProblem::Empty
                                                        : CoreDecodeStageList(m_info, text.toStdString(), entries);
    if (problem != CoreStageListProblem::None)
    {
        m_codeError->setText(text.isEmpty() ? tr("Paste a code first.") : problemText(problem));
        m_codeError->setVisible(true);
        return;
    }
    replaceList(entries, tr("Applied stage list code."));
}

QList<SavedStageList> StageListDialog::savedLists(const QString& romMd5, const CoreStageListInfo& info)
{
    QList<SavedStageList> lists;
    if (romMd5.isEmpty())
        return lists;
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(romMd5));
    const QJsonArray array = QJsonDocument::fromJson(s.value("SavedStageLists").toString().toUtf8()).array();
    s.endGroup();
    static const QRegularExpression idPattern(QStringLiteral("^[0-9a-f]{8}$"));
    for (const QJsonValue& value : array)
    {
        const QJsonObject o = value.toObject();
        QString error;
        // A room carries the name to the lobby, so it follows the lobby's rules.
        SavedStageList list{ o.value("id").toString(), GameSettingsCatalog::cleanSavedName(o.value("name").toString(), &error),
                             o.value("code").toString() };
        const bool taken = std::any_of(lists.begin(), lists.end(), [&list](const SavedStageList& other) { return other.Id == list.Id; });
        // Hand-edited or unreadable entries are left out.
        if (!idPattern.match(list.Id).hasMatch() || list.Name.isEmpty() || taken || stageListEntries(info, list.Code).empty())
            continue;
        lists << list;
    }
    std::sort(lists.begin(), lists.end(), [](const SavedStageList& a, const SavedStageList& b) {
        const int byName = QString::localeAwareCompare(a.Name.toCaseFolded(), b.Name.toCaseFolded());
        return byName != 0 ? byName < 0 : a.Id < b.Id;
    });
    return lists;
}

void StageListDialog::storeSavedLists(const QString& romMd5, const QList<SavedStageList>& lists)
{
    QJsonArray array;
    for (const SavedStageList& list : lists)
        array.append(QJsonObject{ { "id", list.Id }, { "name", list.Name }, { "code", list.Code } });
    QSettings s("RMG-K", "n02");
    s.beginGroup(CreateRoomDialog::romSettingsGroup(romMd5));
    if (array.isEmpty())
        s.remove("SavedStageLists");
    else
        s.setValue("SavedStageLists", QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
    s.endGroup();
}

const SavedStageList* StageListDialog::savedMatching() const
{
    if (m_entries.empty())
        return nullptr;
    for (const SavedStageList& list : m_saved)
    {
        if (stageListEntries(m_info, list.Code) == m_entries)
            return &list;
    }
    return nullptr;
}

const CoreStageListPreset* StageListDialog::presetMatching() const
{
    if (m_entries.empty())
        return nullptr;
    for (const CoreStageListPreset& preset : m_info.Presets)
    {
        if (preset.Stages == m_entries)
            return &preset;
    }
    return nullptr;
}

void StageListDialog::setRoomListName(const QString& name, bool savedByHost)
{
    if (name == m_roomListName && savedByHost == m_roomSavedByHost)
        return;
    m_roomListName = name;
    m_roomSavedByHost = savedByHost;
    // A name being typed for the old one isn't one for the new.
    if (!m_editable)
        closeSaveBar();
    refreshSavedActions();
}

QString StageListDialog::saveBlocker() const
{
    if (m_entries.empty())
        return tr("Put some stages on the list first.");
    // Like Game settings: a list that's in the list of lists already isn't
    // saved twice.
    if (const CoreStageListPreset* preset = presetMatching())
        return tr("This is the \"%1\" list already.").arg(QString::fromStdString(preset->Label));
    if (const SavedStageList* saved = savedMatching())
        return m_editable ? tr("This list is saved as \"%1\".").arg(saved->Name)
                          : tr("You already have this list saved as \"%1\".").arg(saved->Name);
    return QString();
}

void StageListDialog::refreshSavedActions()
{
    fillStartCombo();
    if (m_savedAs)
    {
        // What the list is: one of the preset lists, a saved one, or the host's.
        QString text;
        if (const CoreStageListPreset* preset = presetMatching())
            text = tr("Same as \"%1\"").arg(QString::fromStdString(preset->Label));
        else if (const SavedStageList* saved = savedMatching())
            text = tr("Saved as \"%1\"").arg(saved->Name);
        else if (!m_roomListName.isEmpty())
            text = m_roomSavedByHost ? tr("The host's own list, saved as \"%1\"").arg(m_roomListName)
                                     : tr("Same as \"%1\"").arg(m_roomListName);
        m_savedAs->setText(text);
        m_savedAs->setVisible(!text.isEmpty());
    }
    const QString why = saveBlocker();
    m_saveAsButton->setEnabled(why.isEmpty());
    m_saveAsButton->setToolTip(!why.isEmpty() ? why
                               : m_editable ? tr("Save this list under a name of your own, to pick it from the stage lists next time.")
                                            : tr("Save the host's list under a name of your own, to pick it when you host."));
}

void StageListDialog::openSaveBar()
{
    if (!saveBlocker().isEmpty())
        return;
    m_saveBar->setVisible(true);
    // A guest gets the host's name for a list the host saved, to keep or type
    // over.
    m_saveName->setText(!m_editable && m_roomSavedByHost ? m_roomListName : QString());
    checkSaveName();
    m_saveConfirm->setDefault(true);
    m_saveName->setFocus();
    m_saveName->selectAll();
}

void StageListDialog::closeSaveBar()
{
    if (!m_saveBar || m_saveBar->isHidden())
        return;
    m_saveBar->setVisible(false);
    m_saveName->clear();
    m_mainButton->setDefault(true);
}

QString StageListDialog::savedNameFor(const CoreStageListInfo& info, const QString& text, QString* error)
{
    if (text.trimmed().isEmpty())
    {
        *error = tr("Give the list a name.");
        return QString();
    }
    const QString name = GameSettingsCatalog::cleanSavedName(text, error);
    // Not one of the stage lists' own entries, which it would pass for.
    QStringList taken = { GameSettingsCatalog::tr("Off", "a stage list option that isn't on"), QStringLiteral("Off"),
                          GameSettingsCatalog::tr("Custom"), QStringLiteral("Custom") };
    for (const CoreStageListPreset& preset : info.Presets)
        taken << QString::fromStdString(preset.Label) << QString::fromStdString(preset.EnglishLabel);
    for (const QString& other : std::as_const(taken))
    {
        if (!name.isEmpty() && name.compare(other, Qt::CaseInsensitive) == 0)
        {
            *error = tr("\"%1\" is already one of the stage lists' entries.").arg(other);
            return QString();
        }
    }
    return name;
}

void StageListDialog::checkSaveName()
{
    QString error;
    const QString name = savedNameFor(m_info, m_saveName->text(), &error);
    const SavedStageList* existing = nullptr;
    for (const SavedStageList& list : std::as_const(m_saved))
    {
        if (list.Name.compare(name, Qt::CaseInsensitive) == 0)
            existing = &list;
    }
    QString message;
    bool bad = false;
    bool ok = false;
    if (const QString blocker = saveBlocker(); !blocker.isEmpty())
        message = blocker;
    else if (m_saveName->text().trimmed().isEmpty())
        ; // nothing typed yet
    else if (name.isEmpty())
    {
        message = error;
        bad = true;
    }
    else if (existing)
    {
        message = tr("You already have a list saved as \"%1\". Replace it with this one?").arg(existing->Name);
        ok = true;
    }
    else if (m_saved.size() >= MaxSavedLists)
    {
        message = tr("You can keep up to %1 stage lists for a game. Delete one to save another.").arg(MaxSavedLists);
        bad = true;
    }
    else
        ok = true;
    const bool replace = ok && existing;
    m_saveConfirm->setText(replace ? tr("Replace") : tr("Save"));
    m_saveConfirm->setKind(replace ? LobbyButton::Kind::Danger : LobbyButton::Kind::Primary);
    m_saveConfirm->setEnabled(ok);
    setRole(m_saveMessage, bad ? "bad" : "ink2");
    m_saveMessage->setText(message);
    m_saveMessage->setVisible(!message.isEmpty());
}

void StageListDialog::saveAs()
{
    checkSaveName();
    if (!m_saveConfirm->isEnabled())
        return;
    QString error;
    const QString name = GameSettingsCatalog::cleanSavedName(m_saveName->text(), &error);
    QString note;
    int existing = -1;
    for (int i = 0; i < m_saved.size(); i++)
    {
        if (m_saved.at(i).Name.compare(name, Qt::CaseInsensitive) == 0)
            existing = i;
    }
    if (existing >= 0)
    {
        // Same id, so a room using it follows.
        m_saved[existing].Name = name;
        m_saved[existing].Code = code();
        note = tr("Replaced \"%1\" with this list.").arg(name);
    }
    else
    {
        // A new id of this client's own, also for a copy of the host's list.
        QString id;
        do
            id = QStringLiteral("%1").arg(QRandomGenerator::global()->generate(), 8, 16, QLatin1Char('0'));
        while (std::any_of(m_saved.begin(), m_saved.end(), [&id](const SavedStageList& l) { return l.Id == id; }));
        m_saved.append({ id, name, code() });
        note = m_editable ? tr("Saved as \"%1\". You can pick it from the Stage list now.").arg(name)
                          : tr("Saved as \"%1\". It's in your stage lists when you host.").arg(name);
    }
    storeSavedLists(m_romMd5, m_saved);
    m_saved = savedLists(m_romMd5, m_info);
    closeSaveBar();
    refreshSavedActions();
    showNote(note, false);
    emit savedListsChanged();
}

void StageListDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->key() == Qt::Key_Escape && m_saveBar && !m_saveBar->isHidden())
    {
        closeSaveBar();
        event->accept();
        return;
    }
    if (m_editable && event->matches(QKeySequence::Find) && m_search)
    {
        m_search->setFocus();
        m_search->selectAll();
        event->accept();
        return;
    }
    // Enter in the search or paste field shouldn't close the editor.
    if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
        (focusWidget() == m_search || focusWidget() == m_codeEdit))
    {
        event->accept();
        return;
    }
    QDialog::keyPressEvent(event);
}

#endif // NETPLAY
