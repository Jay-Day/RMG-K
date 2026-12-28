/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifdef NETPLAY

#include "CustomContentDialog.hpp"

#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <QFontMetrics>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QPainter>
#include <QPainterPath>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
constexpr int kWidth = 470;
constexpr int kHeadHeight = 35;
constexpr int kRowHeight = 37;
constexpr int kBoxGap = 14;
// The lists scroll past this, so the buttons stay on a small screen.
constexpr int kMaxListsHeight = 320;
constexpr int kMaxNameLength = 48;
constexpr int kYesDelayMs = 700;

// Keeps a right-to-left name from reordering the words around it.
QString isolated(const QString& name)
{
    return QChar(0x2068) + name + QChar(0x2069);
}

// A rounded box: a heading and a row for each code or patch.
class ContentBox : public QWidget
{
  public:
    ContentBox(const QString& iconName, const QString& title, QWidget* parent)
        : QWidget(parent), m_layout(new QVBoxLayout(this))
    {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        m_layout->setContentsMargins(0, 0, 0, 0);
        m_layout->setSpacing(0);

        auto* head = new QWidget(this);
        head->setFixedHeight(kHeadHeight);
        auto* line = new QHBoxLayout(head);
        line->setContentsMargins(14, 0, 14, 0);
        line->setSpacing(9);
        line->addWidget(new IconLabel(iconName, LobbyTheme::Role::Muted, 16, head));
        auto* label = new ElidedLabel(LobbyTheme::Role::Muted, head);
        label->setFont(LobbyTheme::pixelFont(12, 1.1));
        label->setText(title.toUpper());
        line->addWidget(label, 1);
        m_layout->addWidget(head);
    }

    void addRow(const QString& name, const QString& size)
    {
        auto* row = new QWidget(this);
        row->setFixedHeight(kRowHeight);
        auto* line = new QHBoxLayout(row);
        line->setContentsMargins(14, 1, 14, 0);
        line->setSpacing(12);
        auto* nameLabel = new ElidedLabel(LobbyTheme::Role::Ink, row);
        nameLabel->setFont(LobbyTheme::uiFont(14));
        nameLabel->setText(name);
        // Tooltips read markup, and the name isn't ours.
        nameLabel->setToolTip(QStringLiteral("<span>%1</span>").arg(name.toHtmlEscaped()));
        line->addWidget(nameLabel, 1);
        if (!size.isEmpty())
        {
            auto* sizeLabel = new QLabel(size, row);
            sizeLabel->setTextFormat(Qt::PlainText);
            sizeLabel->setFont(LobbyTheme::uiFont(13));
            sizeLabel->setProperty("role", "muted");
            line->addWidget(sizeLabel);
        }
        m_layout->addWidget(row);
        m_rows++;
    }

    int fullHeight() const { return kHeadHeight + m_rows * kRowHeight; }

  protected:
    void paintEvent(QPaintEvent*) override
    {
        const LobbyTheme::Tokens& t = LobbyTheme::tokens();
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath shape;
        shape.addRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 9, 9);
        painter.fillPath(shape, t.panel);
        painter.save();
        painter.setClipPath(shape);
        painter.fillRect(0, 0, width(), kHeadHeight, t.panelB);
        for (int i = 0; i < m_rows; i++)
            painter.fillRect(0, kHeadHeight + i * kRowHeight, width(), 1, t.line);
        painter.restore();
        painter.setPen(t.line);
        painter.drawPath(shape);
    }

  private:
    QVBoxLayout* m_layout;
    int m_rows = 0;
};
} // namespace

CustomContentDialog::CustomContentDialog(QWidget* parent) : QDialog(parent)
{
    setObjectName("CustomContentDialog");
    setWindowIcon(QIcon(":Resource/RMG.png"));
    // A key press meant for something else doesn't land on a button.
    setFocusPolicy(Qt::StrongFocus);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    root->setSizeConstraint(QLayout::SetFixedSize);

    auto* band = new LobbyBand(this);
    band->setFixedWidth(kWidth);
    auto* bandLayout = new QHBoxLayout(band);
    bandLayout->setContentsMargins(20, 15, 20, 14);
    bandLayout->setSpacing(15);
    bandLayout->addWidget(new IconLabel(QStringLiteral("error-warning-line"), LobbyTheme::Role::Warn, 34, band));
    auto* words = new QVBoxLayout;
    words->setSpacing(4);
    m_title = new ElidedLabel(LobbyTheme::Role::Ink, band);
    m_title->setFont(LobbyTheme::pixelFont(17, 0.9));
    words->addWidget(m_title);
    m_where = new ElidedLabel(LobbyTheme::Role::Muted, band);
    m_where->setFont(LobbyTheme::uiFont(13));
    words->addWidget(m_where);
    bandLayout->addLayout(words, 1);
    root->addWidget(band);
    auto* rule = new QFrame(this);
    rule->setObjectName("FieldRule");
    root->addWidget(rule);

    auto* body = new QVBoxLayout;
    body->setContentsMargins(20, 17, 20, 18);
    body->setSpacing(kBoxGap);
    m_what = new QLabel(this);
    m_what->setTextFormat(Qt::RichText);
    m_what->setTextInteractionFlags(Qt::NoTextInteraction);
    m_what->setFont(LobbyTheme::uiFont(14));
    m_what->setProperty("role", "ink2");
    m_what->setWordWrap(true);
    m_what->setFixedWidth(kWidth - 40);
    body->addWidget(m_what);

    m_lists = new QScrollArea(this);
    m_lists->setObjectName("CustomContentLists");
    m_lists->setFrameShape(QFrame::NoFrame);
    m_lists->setWidgetResizable(true);
    m_lists->setFixedWidth(kWidth - 40);
    m_lists->setFocusPolicy(Qt::NoFocus);
    m_lists->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_lists->viewport()->setAutoFillBackground(false);
    body->addWidget(m_lists);

    auto* note = new QLabel(tr("Only accept if you trust the host."), this);
    note->setFont(LobbyTheme::uiFont(13));
    note->setProperty("role", "muted");
    body->addWidget(note);

    auto* buttons = new QHBoxLayout;
    buttons->setContentsMargins(0, 3, 0, 0);
    buttons->setSpacing(11);
    buttons->addStretch(1);
    auto* noButton = new LobbyButton(tr("No, leave"), LobbyButton::Kind::Secondary, this);
    noButton->setObjectName("CustomContentNo");
    noButton->setButtonSize(LobbyButton::Size::Large);
    noButton->setSidePadding(19);
    // Enter shouldn't answer by accident.
    noButton->setAutoDefault(false);
    buttons->addWidget(noButton);
    m_yesButton = new LobbyButton(tr("Yes, accept"), LobbyButton::Kind::Primary, this);
    m_yesButton->setObjectName("CustomContentYes");
    m_yesButton->setButtonSize(LobbyButton::Size::Large);
    m_yesButton->setSidePadding(19);
    m_yesButton->setAutoDefault(false);
    buttons->addWidget(m_yesButton);
    body->addLayout(buttons);
    root->addLayout(body);

    m_yesDelay = new QTimer(this);
    m_yesDelay->setSingleShot(true);
    m_yesDelay->setInterval(kYesDelayMs);
    connect(m_yesDelay, &QTimer::timeout, this, [this]() { m_yesButton->setEnabled(true); });
    connect(noButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_yesButton, &QPushButton::clicked, this, &QDialog::accept);
    setFocus();
}

void CustomContentDialog::setContent(const QString& roomName, const QString& gameName, const QString& hostName,
                                     const QList<CustomContent::Item>& items)
{
    // A press that's still held was for the old list.
    m_yesButton->setDown(false);
    m_yesButton->setEnabled(false);
    m_yesDelay->start();

    int codes = 0;
    int patches = 0;
    for (const CustomContent::Item& item : items)
        (item.Patch ? patches : codes) += std::max(1, item.More);

    const QString title = codes > 0 && patches > 0
        ? (patches == 1 ? tr("Custom codes and patch") : tr("Custom codes and patches"))
        : codes > 0 ? (codes == 1 ? tr("Custom GameShark code") : tr("Custom GameShark codes"))
                    : (patches == 1 ? tr("Custom patch file") : tr("Custom patch files"));
    setWindowTitle(title);
    m_title->setText(title.toUpper());

    const QString room = CustomContent::cleanName(roomName, kMaxNameLength);
    const QString game = CustomContent::cleanName(gameName, kMaxNameLength);
    const QString where = room.isEmpty() || room == game ? isolated(game)
        : game.isEmpty() ? isolated(room) : isolated(room) + QStringLiteral("  ·  ") + isolated(game);
    m_where->setText(where);
    m_where->setToolTip(QStringLiteral("<span>%1</span>").arg(where.toHtmlEscaped()));

    const QString codeWords = codes == 1 ? tr("a GameShark code") : tr("GameShark codes");
    const QString patchWords = patches == 1 ? tr("a patch file") : tr("patch files");
    const QString what = codes > 0 && patches > 0 ? tr("%1 and %2").arg(codeWords, patchWords)
                       : codes > 0 ? codeWords : patchWords;
    // Short enough for one line, with the comma after it.
    const QString hostShown = QFontMetrics(LobbyTheme::uiFont(14, QFont::DemiBold))
        .elidedText(CustomContent::cleanName(hostName, 32), Qt::ElideRight, m_what->width() - 20);
    const QString host = QStringLiteral("<span style=\"color:%1; font-weight:600;\">%2</span>")
        .arg(LobbyTheme::tokens().ink.name(), isolated(hostShown).toHtmlEscaped());
    QString sentence = codes + patches == 1
        ? tr("The host, %1, is using %2 that doesn't come with RMG-K. It changes the game for everyone in the room.")
        : tr("The host, %1, is using %2 that don't come with RMG-K. They change the game for everyone in the room.");
    // A hyphen the line doesn't break at.
    sentence.replace(QLatin1String("RMG-K"), QStringLiteral("RMG\u2011K"));
    // Both at once: a name can have a "%2" in it.
    m_what->setText(QStringLiteral("<p style=\"line-height:112%;\">") + sentence.arg(host, what) + QStringLiteral("</p>"));
    m_what->setFixedHeight(m_what->heightForWidth(m_what->width()));

    auto* lists = new QWidget;
    lists->setObjectName("CustomContentListsPage");
    auto* layout = new QVBoxLayout(lists);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(kBoxGap);
    int height = 0;
    const auto addBox = [&](bool patch, const QString& iconName, const QString& heading) {
        auto* box = new ContentBox(iconName, heading, lists);
        for (const CustomContent::Item& item : items)
        {
            if (item.Patch != patch)
                continue;
            box->addRow(item.Name, item.Lines > 0 ? (item.Lines == 1 ? tr("1 line") : tr("%1 lines").arg(item.Lines))
                                 : item.Bytes > 0 ? tr("%1 KB").arg((item.Bytes + 1023) / 1024) : QString());
        }
        box->setFixedHeight(box->fullHeight());
        layout->addWidget(box);
        height += box->fullHeight() + (height > 0 ? kBoxGap : 0);
    };
    if (codes > 0)
        addBox(false, QStringLiteral("magic-line"), codes == 1 ? tr("GameShark code") : tr("GameShark codes"));
    if (patches > 0)
        addBox(true, QStringLiteral("file-copy-line"), patches == 1 ? tr("Patch file") : tr("Patch files"));
    lists->setAutoFillBackground(false);
    layout->setContentsMargins(0, 0, height > kMaxListsHeight ? 8 : 0, 0);
    m_lists->setWidget(lists);
    m_lists->setFixedHeight(std::min(height, kMaxListsHeight));
}

#endif // NETPLAY
