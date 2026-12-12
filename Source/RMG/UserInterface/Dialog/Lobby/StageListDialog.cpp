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
#include <functional>
#include <map>

using namespace UserInterface::Dialog;
using LobbyTheme::Tokens;

//
// Shared helpers
//

CoreStageList UserInterface::Dialog::stageListFor(const CoreStageListInfo& info, const QString& code)
{
    CoreStageList list;
    if (code.isEmpty() || CoreDecodeStageList(info, code.toStdString(), list) != CoreStageListProblem::None)
        list = {};
    return list;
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

QString UserInterface::Dialog::stageListCountText(const CoreStageListInfo& info, const CoreStageList& list)
{
    return countText(info.stageCount(list), int(list.Pages.size()));
}

namespace
{
constexpr int kIconW = 40;
constexpr int kIconH = 30;
constexpr int kCardWidth = 118;
constexpr int kCardIconScale = 2;
const char* const kRowMime = "application/x-rmgk-stage-row";
// A stage dragged from a card: its id.
const char* const kCardMime = "application/x-rmgk-stage-card";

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
    button->setIcon(LobbyTheme::icon(name, LobbyTheme::tokens().ink, 22, button->devicePixelRatioF()));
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
        chip->installEventFilter(this);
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

    // Dragging the card's picture drags its stage, and a chip its variant:
    // drag(source, stage) runs the drag. A drag isn't a click.
    void setDrag(std::function<void(QWidget*, int)> drag) { m_drag = std::move(drag); }

    QSize sizeHint() const override { return QSize(kCardWidth, layout()->heightForWidth(kCardWidth)); }
    QSize minimumSizeHint() const override { return sizeHint(); }

  protected:
    void mousePressEvent(QMouseEvent* event) override
    {
        m_pressAt = event->button() == Qt::LeftButton ? event->position().toPoint() : QPoint(-1, -1);
        QAbstractButton::mousePressEvent(event);
    }
    void mouseMoveEvent(QMouseEvent* event) override
    {
        if (startsDrag(this, m_pressAt, event))
            return dragStage(this, int(m_base.Id));
        QAbstractButton::mouseMoveEvent(event);
    }
    bool eventFilter(QObject* watched, QEvent* event) override
    {
        auto* chip = qobject_cast<QPushButton*>(watched);
        const int at = chip ? int(m_chipList.indexOf(chip)) : -1;
        if (at < 0)
            return QAbstractButton::eventFilter(watched, event);
        if (event->type() == QEvent::MouseButtonPress)
        {
            auto* press = static_cast<QMouseEvent*>(event);
            m_chipPressAt = press->button() == Qt::LeftButton ? press->position().toPoint() : QPoint(-1, -1);
        }
        else if (event->type() == QEvent::MouseMove && startsDrag(chip, m_chipPressAt, static_cast<QMouseEvent*>(event)))
        {
            m_chipPressAt = QPoint(-1, -1);
            dragStage(chip, m_chipIds.at(at));
            return true;
        }
        return QAbstractButton::eventFilter(watched, event);
    }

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
    // Pressed at from (x -1: not pressed), the button held and far enough.
    bool startsDrag(QWidget* widget, const QPoint& from, QMouseEvent* event) const
    {
        return m_drag && from.x() >= 0 && (event->buttons() & Qt::LeftButton) && widget->rect().contains(from) &&
               (event->position().toPoint() - from).manhattanLength() >= QApplication::startDragDistance();
    }
    void dragStage(QAbstractButton* source, int stage)
    {
        // Let go of the press first, so the release after isn't a click.
        m_pressAt = QPoint(-1, -1);
        source->setDown(false);
        m_drag(source, stage);
        source->setDown(false);
    }

    CoreStageListStage m_base;
    QImage m_image;
    int m_nameHeight = 0;
    int m_position = 0;
    FlowLayout* m_chips = nullptr;
    QList<int> m_chipIds;
    QList<QPushButton*> m_chipList;
    std::function<void(QWidget*, int)> m_drag;
    QPoint m_pressAt{ -1, -1 };
    QPoint m_chipPressAt{ -1, -1 };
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
        m_dialog->showPage(m_dialog->pageOf(m_index));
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
        m_target = at < rows.size() ? rows.at(at)->index() : int(m_dialog->m_list.Stages.size());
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

// A page of the stage select's grid as it will look, its cells side by side
// at one size. While a stage is dragged, from the grid, the list or a card,
// it shows where it can go: outlined cells at the ends of the rows that have
// room and on the row under the page's bottom row, a bar on a line of a row,
// a frame on an icon it would swap with, and a red outline where a drop would
// break the layout (released there, nothing happens). Arrows at its sides
// turn the pages, clicked or with a stage held on them, which also goes past
// the last page to a new one.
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
        m_flipTimer = new QTimer(this);
        m_flipTimer->setInterval(kFlipMs);
        connect(m_flipTimer, &QTimer::timeout, this, [this]() { flip(); });
    }

    void setPage(int page)
    {
        m_page = page;
        // A list change can change the height pages moved down need.
        updateGeometry();
        update();
    }
    void setHighlight(int index)
    {
        m_highlight = index;
        update();
    }
    // The drag is over: no arrow is held.
    void endDrag()
    {
        m_flipTimer->stop();
        m_flipStep = 0;
        setTarget({});
    }

    // The grid's widest, a column more for a cell beside it, fills the width
    // up to a size, with room at the sides for the page arrows.
    static constexpr int kPad = 6;
    static constexpr int kSide = 30;
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override
    {
        // Room for the most rows, in half rows: a page moved down (see
        // pageShift) needs half a row more where a row under its bottom one
        // can take a dragged stage.
        const int rows = std::max(1, m_dialog->m_info.Rows);
        const CoreStageList& list = m_dialog->m_list;
        int halfRows = 2 * rows;
        for (size_t p = 0; p < list.Pages.size(); p++)
        {
            int shiftColumns = 0, shiftRows = 0;
            CoreStageListPageShift(m_dialog->m_info, list, p, shiftColumns, shiftRows);
            const int used = int(list.Pages[p].size());
            halfRows = std::max(halfRows, shiftRows + 2 * (used < rows ? used + 1 : used));
        }
        return 2 * kPad + halfRows * (iconSize(width).height() + kGap) / 2 - kGap;
    }
    QSize sizeHint() const override
    {
        const int width = 2 * (kPad + kSide) + slotCount() * (kIconW + kGap);
        return QSize(width, heightForWidth(width));
    }
    QSize minimumSizeHint() const override { return sizeHint(); }
    QSize iconSizeNow() const { return iconSize(width()); }

    // The stage whose icon is there, or -1.
    int stageAt(const QPoint& pos) const
    {
        const Cell cell = cellAt(pos);
        return cell.Row >= 0 && contentAt(cell.Row, cell.Column) == Content::Stage ? stageIndex(cell.Row, cell.Column) : -1;
    }

    // A stage on the list at Index, or one from a card that isn't on it.
    struct Source
    {
        int Index = -1;
        int Stage = -1;
        bool valid() const { return Index >= 0 || Stage >= 0; }
        bool operator==(const Source& other) const { return Index == other.Index && Stage == other.Stage; }
    };

  protected:
    // A cell of the page: its row and its column on the grid (-1 is left of
    // the grid, columns() right of it).
    struct Cell
    {
        int Row = -1;
        int Column = 0;
    };
    enum class Content
    {
        Blank,
        Stage,
        Random,
    };

    // Where a dragged stage would go: Insert puts it in front of the stage in
    // Column, or after a row's last (a bar on the left edge of the cell
    // Shown), Place onto an outlined cell (Column is the cell it's dropped
    // on, Shown the one it lands in, which the outline is on: another one
    // only where its row keeps its cells, or moves left to fit it), Swap
    // trades places with the stage With (a stage from a card takes its
    // place), Reject is where it can't.
    struct Target
    {
        enum class Kind
        {
            None,
            Insert,
            Place,
            Swap,
            Reject,
        };
        Kind Type = Kind::None;
        Source From;
        int Row = -1;
        int Column = 0;
        int Shown = 0;
        int With = -1;
        // An Insert that can't go there (drawn red, dropped nowhere).
        bool Refused = false;
        // A Place that goes in front of Random instead of in its cell.
        bool Between = false;
        bool operator==(const Target& other) const
        {
            return Type == other.Type && From == other.From && Row == other.Row && Column == other.Column &&
                   Shown == other.Shown && With == other.With && Refused == other.Refused &&
                   Between == other.Between;
        }
    };

    int slotCount() const { return std::max(1, m_dialog->m_info.Columns) + 1; }
    int columns() const
    {
        int c = 0, r = 0;
        CoreStageListGridSize(m_dialog->m_info, m_dialog->m_list, c, r);
        return std::max(1, c);
    }
    QSize iconSize(int width) const
    {
        const int w = std::clamp((width - 2 * (kPad + kSide)) / slotCount() - kGap, kIconW / 2, 2 * kIconW);
        return QSize(w, qRound(w * qreal(kIconH) / kIconW));
    }
    // How far the page shown is moved, as the stage select moves it so that
    // its stages sit centred in the grid (CoreStageListPageShift): half a
    // cell for each one it leaves free on one side more than on the other.
    QPoint pageShift() const
    {
        int halfColumns = 0, halfRows = 0;
        if (m_page >= 0)
            CoreStageListPageShift(m_dialog->m_info, m_dialog->m_list, size_t(m_page), halfColumns, halfRows);
        const QSize icon = iconSize(width());
        return QPoint(halfColumns * (icon.width() + kGap) / 2, halfRows * (icon.height() + kGap) / 2);
    }
    // The grid in the middle, as the stage select centres it, and the page
    // moved in it.
    QRect rectOf(int row, int column) const
    {
        const QSize icon = iconSize(width());
        const int pitch = icon.width() + kGap;
        const int left = (width() - columns() * pitch + kGap) / 2;
        return QRect(QPoint(left + column * pitch, kPad + row * (icon.height() + kGap)) + pageShift(), icon);
    }
    Cell cellAt(const QPoint& at) const
    {
        const QSize icon = iconSize(width());
        const int pitch = icon.width() + kGap;
        const int left = (width() - columns() * pitch + kGap) / 2;
        const int rows = std::max(1, m_dialog->m_info.Rows);
        const QPoint pos = at - pageShift();
        Cell cell;
        cell.Column = int(std::floor((pos.x() - left + kGap / 2.0) / pitch));
        cell.Row = std::clamp(int(std::floor((pos.y() - kPad + kGap / 2.0) / (icon.height() + kGap))), 0, rows - 1);
        if (cell.Column < -1 || cell.Column > columns())
            cell.Row = -1;
        return cell;
    }
    // The arrow that turns the page back (-1) or on (1).
    QRect arrowRect(int step) const
    {
        const int height = std::min(this->height() - 2 * kPad, 64);
        const int top = (this->height() - height) / 2;
        return step < 0 ? QRect(2, top, kSide - 4, height) : QRect(width() - kSide + 2, top, kSide - 4, height);
    }

    // A page of the list, an empty one for a new page after the last (or the
    // first of an empty list), or null.
    const CoreStageListPage* pageAt(int page) const
    {
        static const CoreStageListPage none;
        const CoreStageList& list = m_dialog->m_list;
        if (page >= 0 && page < int(list.Pages.size()))
            return &list.Pages[size_t(page)];
        return page == int(list.Pages.size()) ? &none : nullptr;
    }
    const CoreStageListPage* page() const { return pageAt(m_page); }
    Content contentAt(int row, int column) const
    {
        const CoreStageListPage* rows = page();
        if (!rows || row < 0 || row >= int(rows->size()))
            return Content::Blank;
        const CoreStageListRow& r = (*rows)[size_t(row)];
        if (column >= r.Start && column < r.Start + r.Length)
            return Content::Stage;
        const bool random = m_dialog->m_list.Random && row + 1 == int(rows->size());
        return random && column == r.Start + r.Length ? Content::Random : Content::Blank;
    }
    // The list's index of the stage in a cell that has one.
    int stageIndex(int row, int column) const
    {
        const CoreStageList& list = m_dialog->m_list;
        int index = 0;
        for (int p = 0; p < m_page; p++)
        {
            for (const CoreStageListRow& r : list.Pages[size_t(p)])
                index += r.Length;
        }
        const CoreStageListPage& rows = list.Pages[size_t(m_page)];
        for (int r = 0; r < row; r++)
            index += rows[size_t(r)].Length;
        return index + column - rows[size_t(row)].Start;
    }

    // What dropping from there would make, or false where it can't go.
    bool tryDrop(const Source& from, int page, int row, int column, CoreStageList* result = nullptr,
                 bool between = false) const
    {
        CoreStageList list = m_dialog->m_list;
        const bool ok = from.Index >= 0
            ? CoreStageListMove(m_dialog->m_info, list, size_t(from.Index), page, row, column, between)
            : CoreStageListInsert(m_dialog->m_info, list, { uint8_t(from.Stage), 0 }, page, row, column, between);
        if (ok && result)
            *result = list;
        return ok;
    }

    // As tryDrop, on a cell. A stage on Random's takes it and Random moves
    // right; where it can't (Random is in the last column, or the row would
    // leave the one above it), the stage goes in front of Random.
    bool tryCell(const Source& from, int page, int row, int column, CoreStageList* result, bool* between) const
    {
        const bool random = page == m_page && contentAt(row, column) == Content::Random;
        *between = random && (column + 1 >= m_dialog->m_info.Columns || !tryDrop(from, page, row, column));
        return tryDrop(from, page, row, column, result, *between);
    }

    // Each stage's row and column on the grid.
    struct Placed
    {
        CoreStageListRow Row;
        int Column = 0;
    };
    static QHash<int, Placed> placedStages(const CoreStageList& list)
    {
        QHash<int, Placed> out;
        size_t index = 0;
        for (const CoreStageListPage& rows : list.Pages)
        {
            for (const CoreStageListRow& r : rows)
            {
                for (int c = 0; c < r.Length; c++)
                    out.insert(list.Stages[index++].Stage, { r, r.Start + c });
            }
        }
        return out;
    }

    // The cells a dragged stage can be dropped on: each row's ends where it
    // has room (on the bottom row with Random, Random's cell), and the cells
    // of the row under the page's bottom row; on a new page, the cells of its
    // first row within the grid.
    std::vector<Target> places(const Source& from, int pageIndex) const
    {
        std::vector<Target> out;
        const CoreStageListPage* rows = pageAt(pageIndex);
        if (!rows || !from.valid())
            return out;
        const CoreStageList& list = m_dialog->m_list;
        const int stage = from.Index >= 0 ? list.Stages[size_t(from.Index)].Stage : from.Stage;
        const QHash<int, Placed> before = placedStages(list);
        const auto add = [&](int row, int column) {
            Target target{ Target::Kind::Place, from, row, column, column };
            CoreStageList made;
            if (!tryCell(from, pageIndex, row, column, &made, &target.Between) || made == list)
                return;
            // Outlined where it lands: that's another cell when its row moves
            // left to fit it, keeps its cells (only the order changes), or is
            // moved to share a column with the one above it. When the grid
            // moves over with it, it's still in that cell among the others.
            const QHash<int, Placed> now = placedStages(made);
            const Placed landed = now.value(stage);
            const bool sameRow = row < int(rows->size()) && landed.Row == (*rows)[size_t(row)];
            bool follows = false;
            for (auto it = before.begin(); it != before.end() && !target.Between && !sameRow && !follows; ++it)
                follows = it.key() != stage && now.value(it.key()).Column - it->Column == landed.Column - column;
            if (!follows)
                target.Shown = landed.Column;
            out.push_back(target);
        };
        if (rows->empty())
        {
            // A new page follows the grid as it is; an empty list's first
            // stage goes in its first cell.
            const int width = list.empty() ? 1 : columns();
            for (int column = 0; column < width; column++)
            {
                CoreStageList made;
                int c = 0, r = 0;
                if (tryDrop(from, pageIndex, 0, column, &made))
                    CoreStageListGridSize(m_dialog->m_info, made, c, r);
                if (c > 0 && (list.empty() || c <= columns()))
                    out.push_back({ Target::Kind::Place, from, 0, column, column });
            }
            return out;
        }
        for (int row = 0; row < int(rows->size()); row++)
        {
            const CoreStageListRow& r = (*rows)[size_t(row)];
            if (r.Length == 1 && pageIndex == m_page && stageIndex(row, r.Start) == from.Index)
            {
                // A row of only this stage goes wherever it's dropped.
                for (int column = -1; column <= columns(); column++)
                    add(row, column);
                continue;
            }
            add(row, r.Start - 1);
            add(row, r.Start + r.Length);
        }
        if (int(rows->size()) < m_dialog->m_info.Rows)
        {
            for (int column = -1; column <= columns(); column++)
                add(int(rows->size()), column);
        }
        return out;
    }
    std::vector<Target> places(const Source& from) const { return places(from, m_page); }

    // Whether the arrow that turns the page by step is offered: back from any
    // page but the first, on to the next page, or while a stage is dragged,
    // past the last to a new one it can go on.
    bool canFlip(int step, const Source& from) const
    {
        const int pages = int(m_dialog->m_list.Pages.size());
        if (pages == 0)
            return false;
        if (step < 0)
            return m_page > 0;
        if (m_page + 1 < pages)
            return true;
        return from.valid() && m_page + 1 == pages && !places(from, pages).empty();
    }
    int arrowAt(const QPoint& pos, const Source& from) const
    {
        for (int step : { -1, 1 })
        {
            if (arrowRect(step).contains(pos) && canFlip(step, from))
                return step;
        }
        return 0;
    }
    void flip()
    {
        const Source from = dragged();
        if (m_flipStep == 0 || !canFlip(m_flipStep, from))
            return m_flipTimer->stop();
        setTarget({});
        m_dialog->showPage(m_page + m_flipStep);
        if (!canFlip(m_flipStep, from))
            m_flipTimer->stop();
        update();
    }

    // How much of a cell at each side drops on the line beside it: between
    // two icons, or at a row's end between its outer icon and the cell past
    // it (Random's on the bottom row).
    static constexpr qreal kEdge = 0.25;

    Target targetAt(const QPoint& pos, const Source& from) const
    {
        Target target;
        const CoreStageListPage* rows = page();
        const Cell cell = cellAt(pos);
        if (!rows || !from.valid() || cell.Row < 0)
            return target;
        target.From = from;
        target.Row = cell.Row;
        target.Column = cell.Column;
        target.Shown = cell.Column;
        const Content content = contentAt(cell.Row, cell.Column);
        const QRect rect = rectOf(cell.Row, cell.Column);
        const qreal x = (pos.x() - rect.left()) / qreal(std::max(1, rect.width()));
        if (cell.Row < int(rows->size()))
        {
            // The lines of a row from its first stage's left edge to its last
            // one's right edge.
            const CoreStageListRow& r = (*rows)[size_t(cell.Row)];
            const int line = x < kEdge ? cell.Column : x > 1 - kEdge ? cell.Column + 1 : -100;
            if (line >= r.Start && line <= r.Start + r.Length)
            {
                // A bar on the line: in front of the stage right of it, or
                // after the row's last stage.
                target.Type = Target::Kind::Insert;
                target.Column = line;
                target.Shown = line;
                CoreStageList made;
                if (!tryDrop(from, m_page, target.Row, target.Column, &made, true))
                    target.Refused = true;
                else if (made == m_dialog->m_list)
                    return {};
                return target;
            }
        }
        if (content == Content::Stage)
        {
            // On the icon: the two swap.
            const int at = stageIndex(cell.Row, cell.Column);
            if (at == from.Index)
                return {};
            target.Type = Target::Kind::Swap;
            target.With = at;
            return target;
        }
        for (const Target& place : places(from))
        {
            if (place.Row == cell.Row && place.Column == cell.Column)
                return place;
        }
        // Where it is already (its row's end) changes nothing: not red.
        CoreStageList made;
        bool between = false;
        if (tryCell(from, m_page, cell.Row, cell.Column, &made, &between) && made == m_dialog->m_list)
            return {};
        target.Type = Target::Kind::Reject;
        return target;
    }

    void setTarget(const Target& target)
    {
        if (target == m_target)
            return;
        m_target = target;
        update();
    }

    // What's being dragged, as the dialog has it.
    Source dragged() const
    {
        if (m_dialog->m_dragging >= 0)
            return { m_dialog->m_dragging, -1 };
        return { -1, m_dialog->m_draggingStage };
    }
    Source sourceOf(const QMimeData* mime) const
    {
        bool ok = false;
        if (mime->hasFormat(kRowMime))
        {
            const int index = mime->data(kRowMime).toInt(&ok);
            return ok && index >= 0 && index < int(m_dialog->m_list.Stages.size()) ? Source{ index, -1 } : Source{};
        }
        if (mime->hasFormat(kCardMime))
        {
            const int stage = mime->data(kCardMime).toInt(&ok);
            if (!ok || !m_dialog->m_info.stage(stage))
                return {};
            const int index = m_dialog->indexOf(stage);
            return index >= 0 ? Source{ index, -1 } : Source{ -1, stage };
        }
        return {};
    }

    void paintStage(QPainter& painter, const QRectF& rect, int stage) const
    {
        const CoreStageListStage* s = m_dialog->m_info.stage(stage);
        paintStageIcon(painter, rect, m_dialog->m_icons.value(stage),
                       s ? QString::fromStdString(s->Name) : QStringLiteral("?"));
    }
    void paintSource(QPainter& painter, const QRectF& rect, const Source& from) const
    {
        paintStage(painter, rect, from.Index >= 0 ? m_dialog->m_list.Stages[size_t(from.Index)].Stage : from.Stage);
    }
    void outline(QPainter& painter, const QRectF& rect, const QColor& color, Qt::PenStyle style, qreal width) const
    {
        painter.save();
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(QPen(color, width, style));
        painter.setBrush(Qt::NoBrush);
        painter.drawRoundedRect(rect, 4, 4);
        painter.restore();
    }

    void paintEvent(QPaintEvent*) override
    {
        const CoreStageListInfo& info = m_dialog->m_info;
        const Tokens& t = LobbyTheme::tokens();
        QPainter painter(this);
        const CoreStageListPage* rows = page();
        if (!rows)
            return;
        int gridColumns = 0, gridRows = 0;
        CoreStageListGridSize(info, m_dialog->m_list, gridColumns, gridRows);
        const QImage random = m_dialog->m_icons.value(info.RandomStage);
        const Source from = dragged();
        // Random moves right a cell for a stage that takes its own.
        const bool randomMoves = m_target.Type == Target::Kind::Place && m_target.Shown == m_target.Column &&
                                 contentAt(m_target.Row, m_target.Column) == Content::Random;
        // The cells the page's rows span; the grid's other cells are the
        // room the page was moved in, so they aren't drawn (all of them are
        // on a new page).
        int spanLeft = 0, spanRight = gridColumns;
        if (!rows->empty())
        {
            spanLeft = gridColumns;
            spanRight = 0;
            for (size_t r = 0; r < rows->size(); r++)
            {
                spanLeft = std::min(spanLeft, int((*rows)[r].Start));
                spanRight = std::max(spanRight, (*rows)[r].Start + CoreStageListInfo::rowCells(m_dialog->m_list, size_t(m_page), r));
            }
        }
        const int spanRows = rows->empty() ? gridRows : int(rows->size());
        for (int row = 0; row < gridRows; row++)
        {
            for (int column = 0; column < gridColumns; column++)
            {
                const QRect r = rectOf(row, column);
                const Content content = contentAt(row, column);
                if (content == Content::Blank && (row >= spanRows || column < spanLeft || column >= spanRight))
                    continue;
                painter.save();
                if (content == Content::Stage)
                {
                    const int index = stageIndex(row, column);
                    // The one being dragged stays faint where it was.
                    if (index == from.Index)
                        painter.setOpacity(0.3);
                    paintStage(painter, r, m_dialog->m_list.Stages[size_t(index)].Stage);
                    painter.restore();
                    // While something is dragged, only where it goes is marked.
                    if (index == m_highlight && !from.valid())
                        outline(painter, QRectF(r).adjusted(1, 1, -1, -1), t.accent, Qt::SolidLine, 2);
                    continue;
                }
                if (content == Content::Random && !(randomMoves && row == m_target.Row))
                {
                    painter.setOpacity(0.55);
                    paintStageIcon(painter, r, random, QStringLiteral("?"));
                }
                else
                {
                    // A cell of the grid without a stage: the stage select
                    // leaves it empty.
                    painter.setRenderHint(QPainter::Antialiasing);
                    painter.setPen(Qt::NoPen);
                    QColor well = t.well;
                    well.setAlphaF(0.45f);
                    painter.setBrush(well);
                    painter.drawRoundedRect(QRectF(r).adjusted(0.5, 0.5, -0.5, -0.5), 3, 3);
                }
                painter.restore();
            }
        }

        // The page arrows, the one held lit.
        for (int step : { -1, 1 })
        {
            if (!canFlip(step, from))
                continue;
            const QRectF box = QRectF(arrowRect(step)).adjusted(0.5, 0.5, -0.5, -0.5);
            const bool held = m_flipStep == step;
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(QPen(held ? t.accent : t.line2, held ? 2 : 1));
            painter.setBrush(held ? LobbyTheme::mix(t.accentTint, t.panel, 0.6) : t.panel);
            painter.drawRoundedRect(box, 6, 6);
            const int side = kSide - 6;
            const QPixmap arrow = LobbyTheme::icon(step < 0 ? QStringLiteral("arrow-left-s-line")
                                                            : QStringLiteral("arrow-right-s-line"),
                                                   held ? t.accent : t.ink, side, devicePixelRatioF());
            painter.drawPixmap(QPointF(box.center().x() - side / 2.0, box.center().y() - side / 2.0), arrow);
            painter.restore();
        }
        if (!from.valid())
            return;
        // Where the dragged stage can go.
        QColor ghost = t.accent;
        ghost.setAlphaF(0.55f);
        for (const Target& place : places(from))
        {
            // One that lands in another cell is only outlined there, once
            // the stage is held over it; Random's cell always shows it can
            // be dropped on.
            if (place.Shown != place.Column && contentAt(place.Row, place.Column) != Content::Random)
                continue;
            if (!(m_target.Type == Target::Kind::Place && m_target.Row == place.Row && m_target.Column == place.Column))
                outline(painter, QRectF(rectOf(place.Row, place.Column)).adjusted(1, 1, -1, -1), ghost, Qt::DashLine, 1.5);
        }
        const QRectF r = rectOf(m_target.Row, m_target.Shown);
        switch (m_target.Type)
        {
        case Target::Kind::Place:
        {
            // The stage as it would sit there, framed; on Random's cell,
            // Random moves right a cell.
            painter.save();
            painter.setOpacity(0.8);
            paintSource(painter, r, m_target.From);
            if (randomMoves)
            {
                painter.setOpacity(0.55);
                paintStageIcon(painter, rectOf(m_target.Row, m_target.Column + 1), random, QStringLiteral("?"));
            }
            painter.restore();
            outline(painter, r.adjusted(-2, -2, 2, 2), t.accent, Qt::DashLine, 2);
            break;
        }
        case Target::Kind::Insert:
        {
            // A bar on the line, with a dot at each end; red where it can't go.
            const QRectF cell = rectOf(m_target.Row, m_target.Shown);
            const qreal x = cell.left() - kGap / 2.0;
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(m_target.Refused ? t.bad : t.accent);
            painter.drawRoundedRect(QRectF(x - 1.5, cell.top() - 2, 3, cell.height() + 4), 1.5, 1.5);
            painter.drawEllipse(QPointF(x, cell.top() - 2), 3, 3);
            painter.drawEllipse(QPointF(x, cell.bottom() + 2), 3, 3);
            painter.restore();
            break;
        }
        case Target::Kind::Swap:
        {
            // A stage from a card shows over the one it replaces; either way
            // the icon is framed, with the swap mark on its corner.
            if (m_target.From.Index < 0)
            {
                painter.save();
                painter.setOpacity(0.8);
                paintSource(painter, r, m_target.From);
                painter.restore();
            }
            outline(painter, r.adjusted(-2, -2, 2, 2), t.accent, Qt::SolidLine, 3);
            const qreal d = std::clamp(r.height() * 0.55, 14.0, 22.0);
            const QRectF badge(r.right() - d * 0.7, r.top() - d * 0.3, d, d);
            painter.save();
            painter.setRenderHint(QPainter::Antialiasing);
            painter.setPen(Qt::NoPen);
            painter.setBrush(t.accent);
            painter.drawEllipse(badge);
            const int side = int(d * 0.7);
            painter.drawPixmap(QPointF(badge.center().x() - side / 2.0, badge.center().y() - side / 2.0),
                               LobbyTheme::icon(QStringLiteral(":/icons/black/svg/swap-line.svg"), t.onAccent, side,
                                                devicePixelRatioF()));
            painter.restore();
            break;
        }
        case Target::Kind::Reject:
            outline(painter, r.adjusted(-1, -1, 1, 1), t.bad, Qt::SolidLine, 2);
            break;
        case Target::Kind::None:
            break;
        }
    }

    bool event(QEvent* event) override
    {
        if (event->type() == QEvent::ToolTip)
        {
            auto* help = static_cast<QHelpEvent*>(event);
            if (const int step = arrowAt(help->pos(), dragged()))
            {
                QToolTip::showText(help->globalPos(), step < 0 ? StageListDialog::tr("Previous page")
                                                              : StageListDialog::tr("Next page"), this);
                return true;
            }
            const Cell cell = cellAt(help->pos());
            const Content content = cell.Row >= 0 ? contentAt(cell.Row, cell.Column) : Content::Blank;
            if (content == Content::Blank)
            {
                QToolTip::hideText();
                return true;
            }
            const CoreStageListInfo& info = m_dialog->m_info;
            const int index = content == Content::Stage ? stageIndex(cell.Row, cell.Column) : -1;
            const CoreStageListStage* s = index >= 0 ? info.stage(m_dialog->m_list.Stages[size_t(index)].Stage) : nullptr;
            QString text = s ? QStringLiteral("%1. %2").arg(index + 1).arg(QString::fromStdString(s->Name))
                             : StageListDialog::tr("Random, after the last stage of every page");
            if (index >= 0 && m_dialog->m_editable)
                text += QLatin1Char('\n') + StageListDialog::tr("Drag to move, or onto another stage to swap");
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
        if (const int step = arrowAt(m_pressAt, dragged()))
            return m_dialog->showPage(m_page + step);
        m_pressIndex = stageAt(m_pressAt);
        showHand(m_pressAt, m_pressIndex >= 0);
    }

    // An open hand over an icon that can be dragged, closed while it's held;
    // a pointing hand over a page arrow.
    void showHand(const QPoint& pos, bool held)
    {
        const Qt::CursorShape shape = !held && arrowAt(pos, dragged()) ? Qt::PointingHandCursor
                                    : !m_dialog->m_editable || (!held && stageAt(pos) < 0) ? Qt::ArrowCursor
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
            paintStage(painter, QRectF(QPointF(), icon), m_dialog->m_list.Stages[size_t(index)].Stage);
        }
        drag->setPixmap(picture);
        const Cell cell = cellAt(m_pressAt);
        drag->setHotSpot(cell.Row >= 0 ? m_pressAt - rectOf(cell.Row, cell.Column).topLeft()
                                       : QPoint(icon.width() / 2, icon.height() / 2));
        StageListDialog* dialog = m_dialog;
        dialog->setDragging(index);
        drag->exec(Qt::MoveAction);
        dialog->setDragging(-1);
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
        if (m_dialog->m_editable && sourceOf(event->mimeData()).valid())
            event->acceptProposedAction();
    }
    void dragMoveEvent(QDragMoveEvent* event) override
    {
        const QPoint pos = event->position().toPoint();
        const Source from = sourceOf(event->mimeData());
        // Held on an arrow, the page turns after a moment, and again while
        // it stays there.
        const int step = arrowAt(pos, from);
        if (step != m_flipStep)
        {
            m_flipStep = step;
            if (step != 0)
                m_flipTimer->start();
            else
                m_flipTimer->stop();
            update();
        }
        const Target target = step != 0 ? Target{} : targetAt(pos, from);
        setTarget(target);
        // A red mark takes no drop: let go there and nothing happens.
        if (target.Type == Target::Kind::None || target.Type == Target::Kind::Reject || target.Refused)
            event->ignore();
        else
            event->acceptProposedAction();
    }
    void dragLeaveEvent(QDragLeaveEvent*) override
    {
        endDrag();
    }
    void dropEvent(QDropEvent* event) override
    {
        const Source from = sourceOf(event->mimeData());
        const Target target = arrowAt(event->position().toPoint(), from) != 0 ? Target{}
                                                                               : targetAt(event->position().toPoint(), from);
        endDrag();
        if (target.Type == Target::Kind::None || target.Type == Target::Kind::Reject || target.Refused)
            return event->ignore();
        event->acceptProposedAction();
        // After the drag returns, as the list's own drops.
        QTimer::singleShot(0, m_dialog, [dialog = m_dialog, from, page = m_page, target]() {
            if (target.Type == Target::Kind::Swap)
                dialog->swapWith(from.Index, from.Stage, target.With);
            else
                dialog->dropAt(from.Index, from.Stage, page, target.Row, target.Column,
                               target.Type == Target::Kind::Insert || target.Between);
        });
    }

  private:
    static constexpr int kGap = 4;
    static constexpr int kFlipMs = 500;
    StageListDialog* m_dialog;
    int m_page = 0;
    int m_highlight = -1;
    int m_pressIndex = -1;
    QPoint m_pressAt;
    Target m_target;
    QTimer* m_flipTimer = nullptr;
    int m_flipStep = 0;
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
    m_list = stageListFor(m_info, code);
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
            m_applyCode->setEnabled(!text.trimmed().isEmpty() && text.trimmed() != shownCode());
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
        if (m_editable)
            card->setDrag([this](QWidget* source, int id) { dragFromCard(source, id); });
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
    // The preview's sides start and end where the rows below do.
    previewLay->setContentsMargins(13 - Preview::kPad, 0, 13 - Preview::kPad, 0);
    previewLay->setSpacing(5);
    // The heading in the middle, the page arrows at the right.
    auto* previewHead = new QGridLayout;
    previewHead->setContentsMargins(Preview::kPad - 4, 0, Preview::kPad - 4, 0);
    previewHead->setRowMinimumHeight(0, 22);
    m_layoutHeading = heading(tr("Layout"), previewBox);
    m_layoutHeading->setObjectName("StagePreviewHeading");
    previewHead->addWidget(m_layoutHeading, 0, 0, Qt::AlignCenter);
    // Random on every page, after the last stage of its bottom row.
    auto* randomSwitch = new ToggleSwitch(tr("Random"), previewBox);
    randomSwitch->setObjectName("StageListRandom");
    randomSwitch->setAccessibleName(tr("Random on every page"));
    randomSwitch->setToolTip(tr("Random on every page, right after the last stage of its bottom row. It takes a cell of "
                                "the grid, and A on it picks one of the list's stages."));
    randomSwitch->setFixedWidth(randomSwitch->sizeHint().width());
    if (m_editable)
    {
        connect(randomSwitch, &QCheckBox::toggled, this, [this](bool on) { setRandom(on); });
    }
    else
    {
        randomSwitch->setAttribute(Qt::WA_TransparentForMouseEvents);
        randomSwitch->setFocusPolicy(Qt::NoFocus);
    }
    m_randomSwitch = randomSwitch;
    previewHead->addWidget(randomSwitch, 0, 0, Qt::AlignLeft | Qt::AlignVCenter);
    // Where the preview is; its side arrows turn the pages.
    m_pageLabel = new QLabel(previewBox);
    m_pageLabel->setObjectName("StagePreviewPage");
    m_pageLabel->setFont(LobbyTheme::uiFont(11));
    m_pageLabel->setProperty("role", "muted");
    previewHead->addWidget(m_pageLabel, 0, 0, Qt::AlignRight | Qt::AlignVCenter);
    previewLay->addLayout(previewHead);
    m_preview = new Preview(this, previewBox);
    previewLay->addWidget(m_preview);
    if (m_editable)
    {
        // Every row in the middle of the grid, under it.
        m_center = button(tr("Center"), LobbyButton::Kind::Ghost, LobbyButton::Size::Compact, "StageListCenter",
                          previewBox);
        m_center->setToolTip(tr("Centers every row of every page in the grid"));
        connect(m_center, &QPushButton::clicked, this, &StageListDialog::center);
        previewLay->addWidget(m_center, 0, Qt::AlignHCenter);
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
    for (size_t i = 0; i < m_list.Stages.size(); i++)
    {
        if (m_list.Stages[i].Stage == stage)
            return int(i);
    }
    return -1;
}

int StageListDialog::pageOf(int index) const
{
    int first = 0;
    for (size_t p = 0; p < m_list.Pages.size(); p++)
    {
        for (const CoreStageListRow& row : m_list.Pages[p])
            first += row.Length;
        if (index < first)
            return int(p);
    }
    return std::max(0, int(m_list.Pages.size()) - 1);
}

QString StageListDialog::fullText() const
{
    if (m_info.stageCount(m_list) >= m_info.MaxStages)
        return tr("A list holds at most %1 stages.").arg(m_info.MaxStages);
    return tr("The pages are full: a list has at most %1 pages of %2 rows.").arg(m_info.MaxPages).arg(m_info.Rows);
}

void StageListDialog::toggleStage(int stage)
{
    const int at = indexOf(stage);
    if (at >= 0)
    {
        const int current = m_current >= 0 && m_current < int(m_list.Stages.size()) && m_current != at
            ? m_list.Stages[size_t(m_current)].Stage : -1;
        CoreStageListRemove(m_info, m_list, size_t(at));
        m_current = indexOf(current);
        m_canUndo = false;
        m_noteBar->setVisible(false);
        changed();
        return;
    }
    // A new stage plays as it normally does, in the next free cell.
    if (!CoreStageListAppend(m_info, m_list, { uint8_t(stage), 0 }))
    {
        showNote(fullText(), false, true);
        refreshCards();
        return;
    }
    m_canUndo = false;
    m_noteBar->setVisible(false);
    changed();
    // Where it went, so a long list's new stage isn't out of sight.
    const int index = indexOf(stage);
    showPage(pageOf(index));
    QTimer::singleShot(0, this, [this, index]() {
        if (auto* row = rowForEntry(index))
            m_listScroll->ensureWidgetVisible(row, 0, 8);
    });
}

void StageListDialog::setMode(int index, uint8_t mode)
{
    if (index < 0 || index >= int(m_list.Stages.size()))
        return;
    CoreStageList next = m_list;
    next.Stages[size_t(index)].Mode = mode;
    if (CoreNormalizeStageList(m_info, next) != CoreStageListProblem::None)
        return;
    m_list = std::move(next);
    // Only the status changes: the row already shows the switch where it is.
    refreshStatus();
    refreshSavedActions();
}

void StageListDialog::move(int from, int to)
{
    const int n = int(m_list.Stages.size());
    if (from < 0 || from >= n || to < 0 || to >= n || from == to)
        return;
    const CoreStageListEntry entry = m_list.Stages[size_t(from)];
    m_list.Stages.erase(m_list.Stages.begin() + from);
    m_list.Stages.insert(m_list.Stages.begin() + to, entry);
    m_noteBar->setVisible(false);
    changed();
}

void StageListDialog::moveTo(int from, int page, int row, int column, bool between)
{
    if (from < 0 || from >= int(m_list.Stages.size()))
        return;
    const int stage = m_list.Stages[size_t(from)].Stage;
    const int current = m_current >= 0 && m_current < int(m_list.Stages.size()) ? m_list.Stages[size_t(m_current)].Stage : -1;
    if (!CoreStageListMove(m_info, m_list, size_t(from), page, row, column, between))
        return;
    m_current = indexOf(current);
    m_noteBar->setVisible(false);
    changed();
    showPage(pageOf(indexOf(stage)));
    focusRow(indexOf(stage), 0);
}

void StageListDialog::dropAt(int from, int stage, int page, int row, int column, bool between)
{
    if (from >= 0)
        return moveTo(from, page, row, column, between);
    const int current = m_current >= 0 && m_current < int(m_list.Stages.size()) ? m_list.Stages[size_t(m_current)].Stage : -1;
    // A new stage plays as it normally does.
    if (!CoreStageListInsert(m_info, m_list, { uint8_t(stage), 0 }, page, row, column, between))
        return;
    m_current = indexOf(current);
    m_canUndo = false;
    m_noteBar->setVisible(false);
    changed();
    showPage(pageOf(indexOf(stage)));
    focusRow(indexOf(stage), 0);
}

void StageListDialog::swapWith(int from, int stage, int with)
{
    if (with < 0 || with >= int(m_list.Stages.size()))
        return;
    const int current = m_current >= 0 && m_current < int(m_list.Stages.size()) ? m_list.Stages[size_t(m_current)].Stage : -1;
    if (from >= 0)
    {
        stage = m_list.Stages[size_t(from)].Stage;
        if (!CoreStageListSwap(m_list, size_t(from), size_t(with)))
            return;
    }
    else if (!CoreStageListReplace(m_info, m_list, size_t(with), { uint8_t(stage), 0 }))
    {
        return;
    }
    m_current = indexOf(current);
    m_canUndo = false;
    m_noteBar->setVisible(false);
    changed();
    showPage(pageOf(indexOf(stage)));
    focusRow(indexOf(stage), 0);
}

void StageListDialog::center()
{
    if (!CoreStageListCenter(m_info, m_list))
        return;
    m_canUndo = false;
    m_noteBar->setVisible(false);
    changed();
}

void StageListDialog::dragFromCard(QWidget* source, int stage)
{
    if (!m_info.stage(stage))
        return;
    auto* mime = new QMimeData;
    mime->setData(kCardMime, QByteArray::number(stage));
    auto* drag = new QDrag(source);
    drag->setMimeData(mime);
    // The stage's icon at the preview's size, see-through, held by its middle.
    const qreal dpr = devicePixelRatioF();
    const QSize icon = m_preview->iconSizeNow();
    QPixmap picture(icon * dpr);
    picture.setDevicePixelRatio(dpr);
    picture.fill(Qt::transparent);
    {
        QPainter painter(&picture);
        painter.setOpacity(0.7);
        const CoreStageListStage* s = m_info.stage(stage);
        paintStageIcon(painter, QRectF(QPointF(), icon), m_icons.value(stage), QString::fromStdString(s->Name));
    }
    drag->setPixmap(picture);
    drag->setHotSpot(QPoint(icon.width() / 2, icon.height() / 2));
    // One on the list already moves as it would from the grid.
    const int index = indexOf(stage);
    setDragged(index, index >= 0 ? -1 : stage, false);
    drag->exec(Qt::CopyAction | Qt::MoveAction);
    setDragged(-1, -1, false);
}

void StageListDialog::removeAt(int index)
{
    if (index < 0 || index >= int(m_list.Stages.size()))
        return;
    // The focus goes to the next stage, or from the last to the one before.
    int next = adjacentStage(index, 1);
    if (next < 0)
        next = adjacentStage(index, -1);
    const int stage = next >= 0 ? m_list.Stages[size_t(next)].Stage : -1;
    const int current = m_current >= 0 && m_current < int(m_list.Stages.size()) && m_current != index
        ? m_list.Stages[size_t(m_current)].Stage : -1;
    CoreStageListRemove(m_info, m_list, size_t(index));
    m_current = indexOf(current);
    m_noteBar->setVisible(false);
    changed();
    focusRow(indexOf(stage), 0);
}

void StageListDialog::setRandom(bool on)
{
    if (on == m_list.Random)
        return;
    if (!CoreStageListSetRandom(m_info, m_list, on))
    {
        showNote(tr("There's no room for Random: every page's bottom row needs a free cell after its last stage, "
                    "and the pages are full."), false, true);
        changed();
        return;
    }
    m_canUndo = false;
    m_noteBar->setVisible(false);
    changed();
}

void StageListDialog::setCurrent(int index)
{
    if (index < 0 || index >= int(m_list.Stages.size()))
        index = -1;
    m_current = index;
    for (Row* row : std::as_const(m_rows))
        row->setCurrent(row->index() == index);
    m_preview->setHighlight(index);
}

void StageListDialog::setDragging(int index)
{
    setDragged(index, -1, index >= 0);
}

void StageListDialog::setDragged(int index, int stage, bool trash)
{
    m_dragging = index;
    m_draggingStage = index >= 0 ? -1 : stage;
    for (Row* row : std::as_const(m_rows))
        row->setLifted(row->index() == index);
    if (m_trash)
        m_trash->setActive(trash);
    if (index < 0 && stage < 0)
    {
        // A new page shown for the drag goes with it.
        m_preview->endDrag();
        if (m_page >= int(m_list.Pages.size()))
            showPage(m_page);
    }
    m_preview->update();
}

void StageListDialog::replaceList(const CoreStageList& list, const QString& note)
{
    m_undo = m_list;
    m_list = list;
    m_current = -1;
    changed();
    m_listScroll->verticalScrollBar()->setValue(0);
    showPage(0);
    showNote(note, true);
}

void StageListDialog::setAll(uint8_t clear, uint8_t set)
{
    if (m_list.empty())
        return;
    CoreStageList next = m_list;
    for (CoreStageListEntry& entry : next.Stages)
        entry.Mode = uint8_t((entry.Mode & ~clear) | set);
    CoreNormalizeStageList(m_info, next);
    m_canUndo = false;
    m_noteBar->hide();
    if (next != m_list)
    {
        m_list = std::move(next);
        changed();
    }
}

void StageListDialog::undo()
{
    if (!m_canUndo)
        return;
    std::swap(m_list, m_undo);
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
    if (m_randomSwitch)
    {
        const QSignalBlocker blocker(m_randomSwitch);
        m_randomSwitch->setChecked(m_list.Random);
    }
    if (m_layoutHeading)
    {
        int columns = 0, rows = 0;
        CoreStageListGridSize(m_info, m_list, columns, rows);
        m_layoutHeading->setText((columns > 0 ? tr("Layout %1 × %2").arg(columns).arg(rows) : tr("Layout")).toUpper());
    }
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
    for (const auto& entry : m_list.Stages)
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
    const int count = m_info.stageCount(m_list);
    for (size_t i = 0; i < m_list.Stages.size(); ++i)
    {
        const auto& entry = m_list.Stages[i];
        const auto* stage = m_info.stage(entry.Stage);
        if (!stage)
            continue;
        const auto* base = stage->VariantOf >= 0 ? m_info.stage(stage->VariantOf) : nullptr;
        auto* row = new Row(this, int(i), int(m_rows.size()), *stage, base, entry.Mode,
                            m_icons.value(entry.Stage), m_editable, count, m_listView);
        row->setCurrent(int(i) == m_current);
        lay->addWidget(row);
        m_rows << row;
    }
    lay->addStretch(1);
    m_empty->setVisible(m_list.empty());
    m_listScroll->setVisible(!m_list.empty());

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
    const int n = int(m_list.Stages.size());
    if (m_editable)
    {
        for (BulkSwitch* all : { &m_hazards, &m_movement })
        {
            int have = 0, off = 0;
            for (const auto& entry : m_list.Stages)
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
        CoreStageList centred = m_list;
        m_center->setEnabled(CoreStageListCenter(m_info, centred));
    }
    const QString currentCode = shownCode();
    m_codeEdit->setText(currentCode);
    m_codeEdit->setCursorPosition(0);
    m_codeError->hide();
    m_copyButton->setEnabled(!currentCode.isEmpty());
    if (m_applyCode)
        m_applyCode->setEnabled(false);
    const int pages = std::max(1, int(m_list.Pages.size()));
    if (m_page >= pages)
        m_page = pages - 1;
    showPage(m_page);
}

void StageListDialog::showPage(int page)
{
    const int pages = std::max(1, int(m_list.Pages.size()));
    // While a stage is dragged, a new page after the last can be shown.
    const bool dragging = m_dragging >= 0 || m_draggingStage >= 0;
    m_page = std::clamp(page, 0, dragging && !m_list.Pages.empty() ? pages : pages - 1);
    m_preview->setPage(m_page);
    m_pageLabel->setText(m_page >= pages ? tr("New page") : tr("Page %1 of %2").arg(m_page + 1).arg(pages));
    m_pageLabel->setVisible(pages > 1 || m_page >= pages);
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
    const int i = index + step;
    return i >= 0 && i < int(m_list.Stages.size()) ? i : -1;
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
        m_startCombo->addItem(stageListNameText(QString::fromStdString(preset.Label), m_info.stageCount(preset.List)),
                              QStringLiteral("preset:") + QString::fromStdString(preset.Id));
        m_startCombo->setItemData(m_startCombo->count() - 1, QString::fromStdString(preset.Description), Qt::ToolTipRole);
    }
    if (!m_saved.isEmpty())
    {
        m_startCombo->insertSeparator(m_startCombo->count());
        for (const SavedStageList& list : std::as_const(m_saved))
        {
            const int n = m_info.stageCount(stageListFor(m_info, list.Code));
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
            replaceList(preset->List, tr("Started from \"%1\".").arg(QString::fromStdString(preset->Label)));
    }
    else if (data.startsWith(QLatin1String("saved:")))
    {
        for (const SavedStageList& list : std::as_const(m_saved))
        {
            if (list.Id == data.mid(6))
                replaceList(stageListFor(m_info, list.Code), tr("Loaded \"%1\".").arg(list.Name));
        }
    }
}

QString StageListDialog::code() const
{
    return QString::fromStdString(CoreEncodeStageList(m_info, m_list));
}

QString StageListDialog::shownCode() const
{
    return QString::fromStdString(CoreFormatStageListCode(m_info, code().toStdString()));
}

void StageListDialog::showCode(const QString& code)
{
    const CoreStageList list = stageListFor(m_info, code);
    if (list == m_list)
        return;
    m_list = list;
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
        return tr("That isn't a stage list code: codes are letters and digits in groups, like %1-40C3-3FMG-PTR3-0.")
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
    case CoreStageListProblem::BadLayout:
        return tr("That code's rows don't fit this game's stage select.");
    }
    return QString();
}

void StageListDialog::usePastedCode()
{
    const QString text = m_codeEdit->text().trimmed();
    CoreStageList entries;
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
        if (!idPattern.match(list.Id).hasMatch() || list.Name.isEmpty() || taken || stageListFor(info, list.Code).empty())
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
    if (m_list.empty())
        return nullptr;
    for (const SavedStageList& list : m_saved)
    {
        if (stageListFor(m_info, list.Code) == m_list)
            return &list;
    }
    return nullptr;
}

const CoreStageListPreset* StageListDialog::presetMatching() const
{
    if (m_list.empty())
        return nullptr;
    for (const CoreStageListPreset& preset : m_info.Presets)
    {
        if (preset.List == m_list)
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
    if (m_list.empty())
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
    // Ctrl+Page Up/Down turn the preview's pages, as its arrows do.
    if ((event->key() == Qt::Key_PageUp || event->key() == Qt::Key_PageDown) &&
        (event->modifiers() & Qt::ControlModifier))
    {
        showPage(m_page + (event->key() == Qt::Key_PageUp ? -1 : 1));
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
