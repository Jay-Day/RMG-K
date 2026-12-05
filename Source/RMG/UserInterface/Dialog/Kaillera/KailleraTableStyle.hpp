/*
 * Shared table styling helpers for Kaillera dialogs.
 * Suppresses native Windows accent rendering on selected/focused items.
 */
#pragma once

#include "UserInterface/Dialog/Lobby/LobbyTheme.hpp"

#include <QItemDelegate>
#include <QHeaderView>
#include <QApplication>
#include <QHash>
#include <QPainter>
#include <QProxyStyle>
#include <QRegularExpression>
#include <QStyledItemDelegate>
#include <QTableWidget>

class NoAccentTableStyle final : public QProxyStyle
{
public:
    NoAccentTableStyle(QStyle* style) : QProxyStyle(style) {}

    void drawPrimitive(PrimitiveElement element, const QStyleOption* option,
        QPainter* painter, const QWidget* widget) const override
    {
        if (element == PE_PanelItemViewItem || element == PE_FrameFocusRect
            || element == PE_PanelItemViewRow)
        {
            return;
        }
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    void drawControl(ControlElement element, const QStyleOption* option,
        QPainter* painter, const QWidget* widget) const override
    {
        if (element == CE_ItemViewItem)
        {
            QStyleOptionViewItem opt(*qstyleoption_cast<const QStyleOptionViewItem*>(option));
            opt.state &= ~(State_HasFocus | State_Selected | State_MouseOver);
            QProxyStyle::drawControl(element, &opt, painter, widget);
            return;
        }
        QProxyStyle::drawControl(element, option, painter, widget);
    }

};

class CompactHeaderStyle final : public QProxyStyle
{
public:
    CompactHeaderStyle(QStyle* style) : QProxyStyle(style) {}

    int pixelMetric(PixelMetric metric, const QStyleOption* option,
        const QWidget* widget) const override
    {
        switch (metric)
        {
        case PM_HeaderMargin:
            return 3;
        case PM_HeaderMarkSize:
            return 10;
        default:
            break;
        }

        return QProxyStyle::pixelMetric(metric, option, widget);
    }
};

class NoAccentDelegate final : public QItemDelegate
{
public:
    using QItemDelegate::QItemDelegate;

    void paint(QPainter* painter, const QStyleOptionViewItem& option,
        const QModelIndex& index) const override
    {
        QStyleOptionViewItem opt(option);
        opt.state &= ~(QStyle::State_HasFocus | QStyle::State_Selected | QStyle::State_MouseOver);

        // the application's row tints (selected: the accent's, hovered: the
        // faint one), read on every paint so a theme change shows at once
        const UserInterface::Dialog::LobbyTheme::Tokens& t = UserInterface::Dialog::LobbyTheme::tokens();
        if (option.state & QStyle::State_Selected)
        {
            painter->fillRect(option.rect, t.accentTint);
        }
        else if (option.state & QStyle::State_MouseOver)
        {
            painter->fillRect(option.rect, t.tint);
        }

        QItemDelegate::paint(painter, opt, index);
    }
};

inline void applyNoAccentStyle(QTableWidget* table)
{
    table->setStyle(new NoAccentTableStyle(table->style()));
    table->viewport()->setStyle(table->style());

    if (table->horizontalHeader() != nullptr)
    {
        table->horizontalHeader()->setStyle(new CompactHeaderStyle(QApplication::style()));
    }
    table->setItemDelegate(new NoAccentDelegate(table));
    table->setFocusPolicy(Qt::NoFocus);
}

inline void installHeaderDoubleClickSortToggle(QTableWidget* table)
{
    if (table == nullptr || table->horizontalHeader() == nullptr)
    {
        return;
    }

    QObject::connect(table->horizontalHeader(), &QHeaderView::sectionDoubleClicked, table,
        [table](int logicalIndex)
    {
        if (table == nullptr || table->horizontalHeader() == nullptr
            || logicalIndex < 0 || logicalIndex >= table->columnCount())
        {
            return;
        }

        const int currentSection = table->horizontalHeader()->sortIndicatorSection();
        const Qt::SortOrder currentOrder = table->horizontalHeader()->sortIndicatorOrder();
        const Qt::SortOrder nextOrder =
            (currentSection == logicalIndex && currentOrder == Qt::AscendingOrder)
                ? Qt::DescendingOrder
                : Qt::AscendingOrder;

        table->sortByColumn(logicalIndex, nextOrder);
    });
}

// A Kaillera window's own style sheet with the application theme's colors
// filled in: @name is a LobbyTheme token (@bg, @panel, @panel2, @raise, @well,
// @tint, @line, @line2, @ink, @ink2, @muted, @faint, @heading, @accent,
// @accentInk, @accentTint, @accentLo, @accentHi, @primaryFill, @onAccent,
// @chromeA, @chromeB, @chromeBorder, @chromeHover, @secondaryLip, @ok, @warn,
// @bad, @badEdge, @badTint), @display the lobby's heading font family and
// @chevron the drop-down arrow that reads on the background. Build it again
// when the theme changes (a PaletteChange reaches every window).
inline QString kailleraThemedSheet(const QString& qss)
{
    namespace LobbyTheme = UserInterface::Dialog::LobbyTheme;
    const LobbyTheme::Tokens& t = LobbyTheme::tokens();
    const QHash<QString, QString> values = {
        { QStringLiteral("bg"), LobbyTheme::css(t.bg) },
        { QStringLiteral("panel"), LobbyTheme::css(t.panel) },
        { QStringLiteral("panelB"), LobbyTheme::css(t.panelB) },
        { QStringLiteral("panel2"), LobbyTheme::css(t.panel2) },
        { QStringLiteral("raise"), LobbyTheme::css(t.raise) },
        { QStringLiteral("well"), LobbyTheme::css(t.well) },
        { QStringLiteral("tint"), LobbyTheme::css(t.tint) },
        { QStringLiteral("line"), LobbyTheme::css(t.line) },
        { QStringLiteral("line2"), LobbyTheme::css(t.line2) },
        { QStringLiteral("ink"), LobbyTheme::css(t.ink) },
        { QStringLiteral("ink2"), LobbyTheme::css(t.ink2) },
        { QStringLiteral("muted"), LobbyTheme::css(t.muted) },
        { QStringLiteral("faint"), LobbyTheme::css(t.faint) },
        // as the application's sheet: full ink for small headings on light
        { QStringLiteral("heading"), LobbyTheme::css(t.dark ? t.ink2 : t.ink) },
        { QStringLiteral("accent"), LobbyTheme::css(t.accent) },
        { QStringLiteral("accentInk"), LobbyTheme::css(t.accentInk) },
        { QStringLiteral("accentTint"), LobbyTheme::css(t.accentTint) },
        { QStringLiteral("accentLo"), LobbyTheme::css(t.accentLo) },
        { QStringLiteral("accentHi"), LobbyTheme::css(t.accentHi) },
        { QStringLiteral("primaryFill"), LobbyTheme::css(t.primaryFill) },
        { QStringLiteral("onAccent"), LobbyTheme::css(t.onAccent) },
        { QStringLiteral("chromeA"), LobbyTheme::css(t.chromeA) },
        { QStringLiteral("chromeB"), LobbyTheme::css(t.chromeB) },
        { QStringLiteral("chromeBorder"), LobbyTheme::css(t.chromeBorder) },
        // the application sheet's hover on a raised button
        { QStringLiteral("chromeHover"), LobbyTheme::css(t.chromeA.lighter(t.dark ? 118 : 102)) },
        { QStringLiteral("secondaryLip"), LobbyTheme::css(t.secondaryLip) },
        // the lobby's heading face (Josefin Sans), for panel titles
        { QStringLiteral("display"), QStringLiteral("\"%1\", sans-serif").arg(LobbyTheme::pixelFont(14).families().value(0)) },
        { QStringLiteral("ok"), LobbyTheme::css(t.ok) },
        { QStringLiteral("warn"), LobbyTheme::css(t.warn) },
        { QStringLiteral("bad"), LobbyTheme::css(t.bad) },
        { QStringLiteral("badEdge"), LobbyTheme::css(LobbyTheme::mix(t.bad, QColor(Qt::transparent), 0.55)) },
        { QStringLiteral("badTint"), LobbyTheme::css(LobbyTheme::mix(t.bad, QColor(Qt::transparent), 0.12)) },
        { QStringLiteral("chevron"), t.dark ? QStringLiteral(":/icons/white/svg/arrow-down-s-line.svg")
                                            : QStringLiteral(":/icons/black/svg/arrow-down-s-line.svg") },
    };

    // @name, replaced as a whole word
    static const QRegularExpression placeholder(QStringLiteral("@([A-Za-z][A-Za-z0-9]*)"));
    QString sheet;
    qsizetype last = 0;
    QRegularExpressionMatchIterator it = placeholder.globalMatch(qss);
    while (it.hasNext())
    {
        const QRegularExpressionMatch match = it.next();
        sheet += QStringView(qss).mid(last, match.capturedStart() - last);
        const auto value = values.constFind(match.captured(1));
        sheet += value != values.constEnd() ? *value : match.captured(0);
        last = match.capturedEnd();
    }
    sheet += QStringView(qss).mid(last);
    return sheet;
}

// Rich-text colors for a Kaillera chat or status line, from the theme: the
// names the old code passed ("green", "red", ...) mapped onto its state colors.
inline QString kailleraTextColor(const QString& name)
{
    namespace LobbyTheme = UserInterface::Dialog::LobbyTheme;
    const LobbyTheme::Tokens& t = LobbyTheme::tokens();
    const QString lower = name.toLower();
    if (lower == QLatin1String("green") || lower == QLatin1String("darkgreen") || lower == QLatin1String("lime"))
        return t.ok.name();
    if (lower == QLatin1String("red") || lower == QLatin1String("darkred"))
        return t.bad.name();
    if (lower == QLatin1String("orange") || lower == QLatin1String("darkorange"))
        return t.warn.name();
    if (lower == QLatin1String("gray") || lower == QLatin1String("grey"))
        return t.muted.name();
    if (lower == QLatin1String("blue") || lower == QLatin1String("darkblue") ||
        lower == QLatin1String("cornflowerblue"))
        return t.accentInk.name();
    return name;
}
