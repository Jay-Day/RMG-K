#include "LobbyTheme.hpp"
#include "UserInterface/AppTheme.hpp"

#include <QApplication>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHash>
#include <QImage>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmapCache>
#include <QRegularExpression>
#include <QSettings>
#include <QSvgRenderer>
#include <QWidget>

#include <QTransform>

#include <algorithm>
#include <cmath>
#include <utility>

namespace UserInterface
{
namespace Dialog
{
namespace LobbyTheme
{

namespace
{
    QColor rgba(int r, int g, int b, qreal a)
    {
        QColor c(r, g, b);
        c.setAlphaF(a);
        return c;
    }

    // The color scheme's part of the tokens: the primary button, the accent
    // for focus and selection, and the text on it. Live, bad, ports, ok and
    // warn are the same in every scheme.
    void applyScheme(Tokens& t, ColorScheme scheme)
    {
        if (scheme == ColorScheme::Cream)
        {
            if (t.dark)
            {
                t.accentHi = QColor("#f4efe3");
                t.primaryFill = QColor("#ddd6c6");
                t.accent = QColor("#ddd6c6");
                t.accentLo = QColor("#a9a294");
                t.accentLip = QColor("#6f6a5e");
                t.accentTint = rgba(255, 240, 210, 0.09);
                t.accentInk = QColor("#f4efe3");
                t.onAccent = QColor("#1d1c1f");
                // A little lighter than the button's cream, with a knob in
                // the button's ink: a white one would vanish on it.
                t.switchOn = QColor("#ebe5d7");
                t.switchKnob = t.onAccent;
            }
            else
            {
                t.accentHi = QColor("#3a352c");
                t.primaryFill = QColor("#231f18");
                t.accent = QColor("#231f18");
                t.accentLo = QColor("#15120d");
                t.accentLip = QColor("#0c0a07");
                t.accentTint = rgba(35, 31, 24, 0.07);
                t.accentInk = QColor("#231f18");
                t.onAccent = QColor("#fbf8f0");
                // A little lighter than the button's ink. The pale knob gets an
                // ink edge, and the track a deeper beige when off, so the knob
                // doesn't fade into it.
                t.switchOn = QColor("#4b453a");
                t.switchOff = QColor("#b8ae98");
                t.switchKnobEdge = rgba(35, 31, 24, 0.45);
            }
            return;
        }

        t.switchOn = t.ok;

        if (t.dark)
        {
            // Deep green with a white label.
            t.accentHi = QColor("#1f8a45");
            t.primaryFill = QColor("#1a7a3c");
            t.accent = QColor("#1a7a3c");
            t.accentLo = QColor("#125c2b");
            t.accentLip = QColor("#0c411e");
            t.accentTint = rgba(62, 196, 90, 0.13);
            t.accentInk = QColor("#5fd47c");
            t.onAccent = QColor("#ffffff");
        }
        else
        {
            // As light a green as a pure white label still reads on: 5.0:1 on
            // the fill, about 4.6:1 at the face's middle, 4.2:1 at its top.
            // One green for the buttons, focus, selection, checks and
            // switches; text in it on cream takes a step deeper.
            t.accentHi = QColor("#1c8e41");
            t.primaryFill = QColor("#178039");
            t.accent = QColor("#178039");
            t.accentLo = QColor("#12692f");
            t.accentLip = QColor("#0d5224");
            t.accentTint = rgba(23, 128, 57, 0.11);
            t.accentInk = QColor("#14763a");
            t.onAccent = QColor("#ffffff");
            t.switchOn = t.accent;
        }
    }

    Tokens makeDark(ColorScheme scheme)
    {
        Tokens t;
        t.dark = true;
        t.bg = QColor("#131214");
        t.panel = QColor("#1d1c1f");
        t.panelB = QColor("#19181b");
        t.panel2 = QColor("#252428");
        t.raise = QColor("#302e33");
        t.well = QColor("#100f11");
        t.tint = rgba(255, 240, 210, 0.05);
        t.line = QColor("#2c2a2f");
        t.line2 = QColor("#423f46");
        t.ink = QColor("#f4efe3");
        t.ink2 = QColor("#c9c2b4");
        t.muted = QColor("#958e80");
        t.faint = QColor("#6f6a5e");
        t.port1 = QColor("#f0544a");
        t.port2 = QColor("#4f7ff0");
        t.port3 = QColor("#f2c81e");
        t.port4 = QColor("#3ec45a");
        t.live = QColor("#ff4136");
        t.liveBg = QColor("#d6281f");
        t.liveTint = rgba(255, 65, 54, 0.15);
        t.ok = QColor("#4ccf74");
        t.okTint = rgba(76, 207, 116, 0.13);
        t.warn = QColor("#f0a63a");
        t.warnTint = rgba(240, 166, 58, 0.13);
        t.bad = QColor("#ef5a4f");
        t.stateRoom = QColor("#3ec6c8");
        t.stateWatch = QColor("#c08bff");
        t.watchTint = rgba(192, 139, 255, 0.14);
        t.stateWaiting = QColor("#8eaed8");
        t.portDim = QColor("#a9a294");
        t.secondaryA = QColor("#5c5861");
        t.secondaryB = QColor("#4e4a53");
        t.secondaryBorder = QColor("#706b76");
        t.secondaryLip = QColor("#0e0d0f");
        t.chromeA = QColor("#322f35");
        t.chromeB = QColor("#28262b");
        t.chromeBorder = QColor("#423f46");
        t.alertInk = QColor("#f4705f");
        t.switchOff = t.line2;
        t.switchKnob = QColor("#ffffff");
        t.switchKnobEdge = rgba(0, 0, 0, 0);
        t.bandA = QColor("#211f23");
        t.bandB = QColor("#171619");
        t.cartA = QColor("#57545b");
        t.cartB = QColor("#38363b");
        t.stat = rgba(0, 0, 0, 0.24);
        t.scan = rgba(255, 255, 255, 0.03);
        applyScheme(t, scheme);
        return t;
    }

    Tokens makeLight(ColorScheme scheme)
    {
        Tokens t;
        t.dark = false;
        t.bg = QColor("#ebe6d9");
        t.panel = QColor("#fbf8f0");
        t.panelB = QColor("#f6f2e7");
        t.panel2 = QColor("#f1ece0");
        t.raise = QColor("#e7e1d2");
        t.well = QColor("#fffdf7");
        t.tint = rgba(90, 60, 20, 0.05);
        t.line = QColor("#dcd5c4");
        t.line2 = QColor("#c7beaa");
        t.ink = QColor("#231f18");
        t.ink2 = QColor("#4b453a");
        t.muted = QColor("#6f6858");
        t.faint = QColor("#8f8674");
        t.port1 = QColor("#d63a2f");
        t.port2 = QColor("#2e62d4");
        t.port3 = QColor("#b98c00");
        t.port4 = QColor("#1e9444");
        t.live = QColor("#d81f2d");
        t.liveBg = QColor("#d81f2d");
        t.liveTint = rgba(216, 31, 45, 0.1);
        t.ok = QColor("#14763a");
        t.okTint = rgba(27, 143, 69, 0.11);
        t.warn = QColor("#8f5a00");
        t.warnTint = rgba(178, 111, 0, 0.11);
        t.bad = QColor("#c5362c");
        t.stateRoom = QColor("#0b8f94");
        t.stateWatch = QColor("#7f4fc4");
        t.watchTint = rgba(127, 79, 196, 0.1);
        t.stateWaiting = QColor("#3e6a9c");
        t.portDim = QColor("#7b7364");
        t.secondaryA = QColor("#e4ddcb");
        t.secondaryB = QColor("#d3cbb6");
        t.secondaryBorder = QColor("#a79d86");
        t.secondaryLip = QColor("#c7beaa");
        t.chromeA = QColor("#fffdf7");
        t.chromeB = QColor("#efeadc");
        t.chromeBorder = QColor("#c7beaa");
        t.alertInk = QColor("#c8281e");
        t.switchOff = t.line2;
        t.switchKnob = QColor("#ffffff");
        t.switchKnobEdge = rgba(0, 0, 0, 0);
        t.bandA = QColor("#f9f5eb");
        t.bandB = QColor("#eee9dc");
        t.cartA = QColor("#cfcabe");
        t.cartB = QColor("#aaa597");
        t.stat = rgba(90, 60, 20, 0.06);
        t.scan = rgba(70, 50, 20, 0.035);
        applyScheme(t, scheme);
        return t;
    }

    QString pixelFamily()
    {
        static const QString family = []() {
            const int id = QFontDatabase::addApplicationFont(
                QStringLiteral(":/lobby/fonts/JosefinSans-Bold.ttf"));
            const QStringList families = QFontDatabase::applicationFontFamilies(id);
            return families.isEmpty() ? QString() : families.first();
        }();
        return family;
    }

    QString brandFamily()
    {
        static const QString family = []() {
            const int id = QFontDatabase::addApplicationFont(
                QStringLiteral(":/lobby/fonts/Audiowide-Regular.ttf"));
            const QStringList families = QFontDatabase::applicationFontFamilies(id);
            return families.isEmpty() ? QString() : families.first();
        }();
        return family;
    }

    // Renders an SVG into a square or rectangular transparent image at the
    // given pixel ratio. Going through QSvgRenderer rather than QIcon keeps
    // this independent of which icon engine plugins got deployed.
    QImage renderSvg(const QString& path, const QSize& logicalSize, qreal devicePixelRatio)
    {
        QImage image(logicalSize * devicePixelRatio, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QSvgRenderer renderer(path);
        QPainter painter(&image);
        renderer.render(&painter, QRectF(QPointF(0, 0), QSizeF(image.size())));
        painter.end();
        image.setDevicePixelRatio(devicePixelRatio);
        return image;
    }
} // namespace

namespace
{
    // Stored where the lobby kept it when the scheme was the lobby's.
    const char* const kColorSchemeSetting = "RollbackLobby/ColorScheme";

    ColorScheme& currentScheme()
    {
        static ColorScheme scheme = []() {
            const QString stored = QSettings("RMG-K", "n02").value(kColorSchemeSetting).toString();
            return stored == QLatin1String("cream") ? ColorScheme::Cream : ColorScheme::Green;
        }();
        return scheme;
    }
} // namespace

void setColorScheme(ColorScheme scheme, bool store)
{
    if (store)
        QSettings("RMG-K", "n02").setValue(kColorSchemeSetting,
            scheme == ColorScheme::Cream ? QStringLiteral("cream") : QStringLiteral("green"));
    if (currentScheme() == scheme)
        return;
    currentScheme() = scheme;

    // The application's palette and style sheet follow, and every window is
    // told (a PaletteChange, which the ones that remember what they styled
    // compare against styleKey).
    AppTheme::refresh();
}

ColorScheme colorScheme()
{
    return currentScheme();
}

int styleKey(bool dark)
{
    return (dark ? 1 : 0) | (static_cast<int>(colorScheme()) << 1);
}

bool isDark()
{
    return AppTheme::isDark();
}

bool appIsDark()
{
    return AppTheme::isDark();
}

const Tokens& tokensFor(bool dark, ColorScheme scheme)
{
    static const Tokens greenDark = makeDark(ColorScheme::Green);
    static const Tokens greenLight = makeLight(ColorScheme::Green);
    static const Tokens creamDark = makeDark(ColorScheme::Cream);
    static const Tokens creamLight = makeLight(ColorScheme::Cream);
    if (scheme == ColorScheme::Cream)
        return dark ? creamDark : creamLight;
    return dark ? greenDark : greenLight;
}

const Tokens& tokensFor(bool dark)
{
    return tokensFor(dark, colorScheme());
}

const Tokens& tokens()
{
    return tokensFor(isDark());
}

const Tokens& appTokens()
{
    return tokensFor(appIsDark());
}

QColor roleColor(Role role)
{
    const Tokens& t = tokens();
    switch (role)
    {
        case Role::Ink:    return t.ink;
        case Role::Ink2:   return t.ink2;
        case Role::Muted:  return t.muted;
        case Role::Faint:  return t.faint;
        case Role::Accent: return t.accentInk;
        case Role::Ok:     return t.ok;
        case Role::Warn:   return t.warn;
        case Role::Bad:    return t.bad;
        case Role::Live:   return t.live;
        case Role::Watch:  return t.stateWatch;
    }
    return t.ink;
}

QColor portColor(int slot)
{
    const Tokens& t = tokens();
    switch (slot)
    {
        case 1: return t.port1;
        case 2: return t.port2;
        case 3: return t.port3;
        case 4: return t.port4;
    }
    return t.muted;
}

QColor mix(const QColor& a, const QColor& b, qreal amountOfA)
{
    const qreal x = amountOfA;
    const qreal y = 1.0 - amountOfA;
    QColor c;
    c.setRgbF(a.redF() * x + b.redF() * y, a.greenF() * x + b.greenF() * y,
              a.blueF() * x + b.blueF() * y, a.alphaF() * x + b.alphaF() * y);
    return c;
}

QString css(const QColor& color)
{
    return QString("rgba(%1,%2,%3,%4)")
        .arg(color.red()).arg(color.green()).arg(color.blue())
        .arg(color.alphaF(), 0, 'f', 3);
}

QFont pixelFont(int px, qreal letterSpacing)
{
    QFont font = QApplication::font();
    QStringList families;
    const QString family = pixelFamily();
    if (!family.isEmpty())
        families << family;
    families << QStringLiteral("Yu Gothic UI") << font.family();
    font.setFamilies(families);
    font.setPixelSize(px);
    // The only face there is; asking for it keeps Qt from emboldening it, and
    // Japanese, which falls back to the UI font, comes out as heavy.
    font.setWeight(QFont::Bold);
    if (letterSpacing != 0.0)
        font.setLetterSpacing(QFont::AbsoluteSpacing, letterSpacing);
    return font;
}

qreal pixelTextDrop(const QFont& font)
{
    // How far the middle of the capitals sits above the middle of the line
    // box, which is what AlignVCenter centers. Other fonts are left alone.
    if (pixelFamily().isEmpty() || font.families().value(0) != pixelFamily())
        return 0.0;
    const QFontMetricsF fm(font);
    return std::max<qreal>(0.0, fm.capHeight() / 2.0 - (fm.ascent() - fm.descent()) / 2.0);
}

QPointF snapToDevice(const QPainter& painter, const QPointF& point)
{
    const QTransform transform = painter.deviceTransform();
    if (transform.type() > QTransform::TxScale)
        return point;
    // + 1e-6: a half rounds down the page whatever float noise the mapping adds
    const QPointF device = transform.map(point);
    return transform.inverted().map(QPointF(std::floor(device.x() + 0.5 + 1e-6), std::floor(device.y() + 0.5 + 1e-6)));
}

qreal capBaseline(const QFont& font, qreal centerY)
{
    const QRectF cap = QFontMetricsF(font).tightBoundingRect(QStringLiteral("H"));
    return centerY - (cap.top() + cap.bottom()) / 2.0;
}

QFont brandFont(int px, qreal letterSpacing)
{
    QFont font = QApplication::font();
    QStringList families;
    const QString family = brandFamily();
    if (!family.isEmpty())
        families << family;
    families << font.family();
    font.setFamilies(families);
    font.setPixelSize(px);
    font.setWeight(QFont::Normal);
    if (letterSpacing != 0.0)
        font.setLetterSpacing(QFont::AbsoluteSpacing, letterSpacing);
    return font;
}

QString nameInitial(const QString& name)
{
    if (name.isEmpty())
        return QString();
    return name.left(name.front().isHighSurrogate() ? 2 : 1).toUpper();
}

QFont uiFont(int px, QFont::Weight weight)
{
    QFont font = QApplication::font();
    font.setPixelSize(px);
    font.setWeight(weight);
    return font;
}

QPixmap icon(const QString& name, const QColor& color, int px, qreal devicePixelRatio)
{
    const QString key = QString("lobby-icon:%1:%2:%3:%4")
        .arg(name).arg(color.rgba(), 8, 16).arg(px).arg(devicePixelRatio);
    QPixmap cached;
    if (QPixmapCache::find(key, &cached))
        return cached;

    const QString path = name.startsWith(QLatin1String(":/")) ? name : QString(":/lobby/icons/%1.svg").arg(name);
    QImage image = renderSvg(path, QSize(px, px), devicePixelRatio);
    QPainter painter(&image);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(QRect(0, 0, px, px), color);
    painter.end();

    cached = QPixmap::fromImage(image);
    QPixmapCache::insert(key, cached);
    return cached;
}

QRectF paintButton(QPainter& painter, const QRectF& outer, const Tokens& t, ButtonKind kind,
                   bool enabled, bool hover, bool down, qreal radius, int lip, bool dashed,
                   QColor* ink)
{
    QRectF face = outer;
    face.setBottom(outer.bottom() - lip);
    if (down && lip > 0)
        face.translate(0, lip - 1);

    QColor top, bottom, border, lipColor, text;
    bool highlight = false;
    // A disabled button's lip, for callers that keep it so the button
    // doesn't change size (the main window's header); the lobby's buttons
    // pass no lip when disabled.
    if (!enabled && dashed)
    {
        top = bottom = QColor(Qt::transparent);
        border = t.line2;
        lipColor = t.secondaryLip;
        text = t.muted;
    }
    else if (!enabled)
    {
        top = bottom = t.panel2;
        border = t.line;
        lipColor = t.secondaryLip;
        text = t.faint;
    }
    else
    {
        switch (kind)
        {
            case ButtonKind::Primary:
                top = hover ? t.accentHi.lighter(108) : t.accentHi;
                bottom = hover ? t.primaryFill.lighter(108) : t.primaryFill;
                border = t.accentLo;
                lipColor = t.accentLip;
                text = t.onAccent;
                highlight = true;
                break;
            case ButtonKind::Secondary:
                top = hover ? t.secondaryA.lighter(t.dark ? 118 : 102) : t.secondaryA;
                bottom = hover ? t.secondaryB.lighter(t.dark ? 118 : 102) : t.secondaryB;
                border = t.secondaryBorder;
                lipColor = t.secondaryLip;
                text = t.ink;
                highlight = true;
                break;
            case ButtonKind::Chrome:
                top = hover ? t.chromeA.lighter(t.dark ? 118 : 102) : t.chromeA;
                bottom = hover ? t.chromeB.lighter(t.dark ? 118 : 102) : t.chromeB;
                border = t.chromeBorder;
                lipColor = t.secondaryLip;
                text = t.ink;
                highlight = true;
                break;
            case ButtonKind::Alert:
                // a primary button's build in red, whatever the color scheme
                top = QColor("#d43d32");
                bottom = QColor("#bb3027");
                if (hover)
                {
                    top = top.lighter(108);
                    bottom = bottom.lighter(108);
                }
                border = QColor("#8f211a");
                lipColor = QColor("#641510");
                text = QColor("#ffffff");
                highlight = true;
                break;
            case ButtonKind::Ghost:
                top = bottom = hover ? t.tint : QColor(Qt::transparent);
                border = t.line2;
                text = t.ink2;
                break;
            case ButtonKind::Danger:
                top = bottom = hover ? mix(t.bad, QColor(Qt::transparent), 0.12) : QColor(Qt::transparent);
                border = mix(t.bad, QColor(Qt::transparent), 0.55);
                text = t.bad;
                break;
        }
    }

    painter.save();
    if (lip > 0)
    {
        painter.setPen(Qt::NoPen);
        painter.setBrush(lipColor);
        painter.drawRoundedRect(outer, radius, radius);
    }

    QLinearGradient fill(face.topLeft(), face.bottomLeft());
    fill.setColorAt(0, top);
    fill.setColorAt(1, bottom);
    painter.setBrush(fill);
    painter.setPen(QPen(border, 1.0, !enabled && dashed ? Qt::DashLine : Qt::SolidLine));
    painter.drawRoundedRect(face, radius, radius);

    if (highlight)
    {
        QColor shine(255, 255, 255, kind == ButtonKind::Primary || kind == ButtonKind::Alert ? 66 : 14);
        painter.setPen(QPen(shine, 1.0));
        painter.drawLine(QPointF(face.left() + radius, face.top() + 1.0),
                         QPointF(face.right() - radius, face.top() + 1.0));
    }
    painter.restore();

    if (ink != nullptr)
        *ink = text;
    return face;
}

QPixmap flag(const QString& country, qreal devicePixelRatio)
{
    if (country.isEmpty())
        return QPixmap();
    const QString path = QString(":/flags/%1.svg").arg(country.toLower());
    if (!QFile::exists(path))
        return QPixmap();

    const QString key = QString("lobby-flag:%1:%2").arg(country.toLower()).arg(devicePixelRatio);
    QPixmap cached;
    if (QPixmapCache::find(key, &cached))
        return cached;

    const QSize size(15, 10);
    const QImage art = renderSvg(path, size, devicePixelRatio);
    QImage image(size * devicePixelRatio, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(devicePixelRatio);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath clip;
    clip.addRoundedRect(QRectF(0, 0, size.width(), size.height()), 1.5, 1.5);
    painter.setClipPath(clip);
    painter.drawImage(QPointF(0, 0), art);
    painter.end();

    cached = QPixmap::fromImage(image);
    QPixmapCache::insert(key, cached);
    return cached;
}

QColor pingColor(int ms)
{
    const Tokens& t = tokens();
    if (ms < 0)    return t.muted;
    if (ms <= 60)  return t.ok;
    if (ms <= 120) return t.warn;
    return t.bad;
}

void paintPingBars(QPainter& painter, const QPointF& origin, int ms, bool estimate)
{
    const int level = ms < 0 ? 0 : ms <= 60 ? 3 : ms <= 120 ? 2 : 1;
    QColor lit = pingColor(ms);
    QColor unlit = tokens().line2;
    if (estimate)
    {
        lit.setAlphaF(0.6);
        unlit.setAlphaF(0.6);
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setPen(Qt::NoPen);
    for (int i = 0; i < 3; ++i)
    {
        const qreal height = 4.0 * (i + 1);
        painter.setBrush(i < level ? lit : unlit);
        painter.drawRoundedRect(QRectF(origin.x() + i * 5.0, origin.y() - height, 3.0, height), 1.0, 1.0);
    }
    painter.restore();
}

QPixmap pingLimitIcon(int maxPingMs, const QColor& ink, qreal devicePixelRatio)
{
    QImage image(QSize(16, 14) * devicePixelRatio, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(devicePixelRatio);
    QPainter painter(&image);
    if (maxPingMs > 0)
    {
        paintPingBars(painter, QPointF(2, 13), maxPingMs, false);
    }
    else
    {
        painter.setRenderHint(QPainter::TextAntialiasing);
        painter.setFont(uiFont(15, QFont::DemiBold));
        painter.setPen(ink);
        painter.drawText(QRectF(0, -2, 16, 16), Qt::AlignCenter, QStringLiteral("∞"));
    }
    painter.end();
    return QPixmap::fromImage(image);
}

void paintScanlines(QPainter& painter, const QRectF& rect, const QColor& color)
{
    painter.save();
    painter.setPen(Qt::NoPen);
    painter.setBrush(color);
    painter.setRenderHint(QPainter::Antialiasing, false);
    for (qreal y = rect.top(); y < rect.bottom(); y += 3.0)
        painter.drawRect(QRectF(rect.left(), y, rect.width(), 1.0));
    painter.restore();
}

QBrush verticalGradientBrush(const QColor& top, const QColor& bottom, qreal y, qreal height,
                             qreal devicePixelRatio)
{
    // An 8 pixel wide strip, one row per device pixel, that the brush repeats
    // across; each pixel rounds its row's color up or down by its place in an
    // 8x8 ordered (Bayer) dither, so the rows between two color steps mix
    // the two instead of switching at a hard edge.
    constexpr int kSide = 8;
    static const int kBayer[kSide][kSide] = {
        { 0, 32, 8, 40, 2, 34, 10, 42 },    { 48, 16, 56, 24, 50, 18, 58, 26 },
        { 12, 44, 4, 36, 14, 46, 6, 38 },   { 60, 28, 52, 20, 62, 30, 54, 22 },
        { 3, 35, 11, 43, 1, 33, 9, 41 },    { 51, 19, 59, 27, 49, 17, 57, 25 },
        { 15, 47, 7, 39, 13, 45, 5, 37 },   { 63, 31, 55, 23, 61, 29, 53, 21 },
    };
    const qreal ratio = devicePixelRatio > 0 ? devicePixelRatio : 1.0;
    const int rows = std::max(1, static_cast<int>(std::ceil(height * ratio)));

    // Panels repaint on every hover; the strips for the sizes on screen are kept.
    static QHash<QString, QImage> strips;
    const QString key = QStringLiteral("%1/%2/%3").arg(top.rgba()).arg(bottom.rgba()).arg(rows);
    auto found = strips.constFind(key);
    if (found == strips.constEnd())
    {
        QImage strip(kSide, rows, QImage::Format_ARGB32);
        const float from[4] = { float(top.red()), float(top.green()), float(top.blue()), float(top.alpha()) };
        const float to[4] = { float(bottom.red()), float(bottom.green()), float(bottom.blue()), float(bottom.alpha()) };
        for (int row = 0; row < rows; ++row)
        {
            const float t = rows > 1 ? float(row) / float(rows - 1) : 0.0f;
            auto* line = reinterpret_cast<QRgb*>(strip.scanLine(row));
            for (int x = 0; x < kSide; ++x)
            {
                const float threshold = (kBayer[row % kSide][x] + 0.5f) / 64.0f;
                int channel[4];
                for (int c = 0; c < 4; ++c)
                {
                    const float value = from[c] + (to[c] - from[c]) * t;
                    channel[c] = std::clamp(static_cast<int>(std::floor(value + threshold)), 0, 255);
                }
                line[x] = qRgba(channel[0], channel[1], channel[2], channel[3]);
            }
        }
        if (strips.size() >= 48)
            strips.clear();
        found = strips.insert(key, strip);
    }

    // one texel per device pixel, its first row at y
    QBrush brush(*found);
    brush.setTransform(QTransform(1.0 / ratio, 0, 0, 1.0 / ratio, 0, y));
    return brush;
}

QString gameInitials(const QString& gameName)
{
    // Tags and version numbers aren't part of the name: "Mario Kart 64 (U) [!]"
    // is MK. Words split on case changes too, so GoldenEye gives GE.
    QString name = gameName;
    name.remove(QRegularExpression(QStringLiteral("[\\(\\[].*$")));
    QString initials;
    static const QRegularExpression word(QStringLiteral("[A-Z]?[a-z0-9']+|[A-Z]+"));
    auto it = word.globalMatch(name);
    QString first;
    while (it.hasNext() && initials.size() < 3)
    {
        const QString w = it.next().captured();
        if (w.front().isDigit() || w.compare(QLatin1String("the"), Qt::CaseInsensitive) == 0 ||
            w.compare(QLatin1String("of"), Qt::CaseInsensitive) == 0)
            continue;
        if (first.isEmpty())
            first = w;
        initials += w.front().toUpper();
    }
    if (initials.size() == 1 && first.size() > 1)
        initials += first.at(1).toUpper();
    if (initials.isEmpty())
        initials = name.trimmed().left(2).toUpper();
    return initials;
}

QColor gameHue(const QString& gameName)
{
    static const QColor hues[] = {
        QColor("#d9482f"), QColor("#e0862a"), QColor("#2f9e53"), QColor("#6f7480"), QColor("#8a5bd1"),
        QColor("#d9559a"), QColor("#2a9d8f"), QColor("#c4a020"), QColor("#a8443a"),
    };
    // Spelled out rather than qHash so a game keeps its colour across runs.
    quint32 hash = 2166136261u;
    for (const QChar c : gameName)
    {
        hash ^= c.unicode();
        hash *= 16777619u;
    }
    return hues[hash % (sizeof(hues) / sizeof(hues[0]))];
}

QString styleSheet()
{
    const Tokens& t = tokens();
    const QString chevron = t.dark ? QStringLiteral(":/icons/white/svg/arrow-down-s-line.svg")
                                   : QStringLiteral(":/icons/black/svg/arrow-down-s-line.svg");

    // QString::arg tops out at 9 arguments per call, so the sheet is assembled
    // from named replacements instead.
    QString qss = QStringLiteral(R"(
        QWidget { color: @ink; }
        QDialog { background-color: @bg; }
        QToolTip { background-color: @panel2; color: @ink; border: 1px solid @line2; padding: 3px 6px; }

        QMenu { background-color: @panel2; border: 1px solid @line2; padding: 4px 0; }
        QMenu::item { padding: 6px 22px 6px 22px; color: @ink2; background: transparent; }
        QMenu::item:selected { background-color: @raise; color: @ink; }
        QMenu::item:disabled { color: @faint; }
        QMenu::separator { height: 1px; background: @line; margin: 3px 0; }
        QMenu::indicator { width: 12px; height: 12px; left: 6px; }

        QMenu#LobbyMenu { background: transparent; border: none; padding: 4px 0 5px 0; }
        QMenu#LobbyMenu::item { padding: 6px 30px 6px 36px; background: transparent; }
        QMenu#LobbyMenu::separator { height: 9px; background: transparent; margin: 0; }

        QLabel[role="ink2"] { color: @ink2; }
        QLabel[role="heading"] { color: @heading; }
        QLabel[role="muted"] { color: @muted; }
        QLabel[role="faint"] { color: @faint; }
        QLabel[role="warn"] { color: @warn; }
        QLabel[role="bad"] { color: @bad; }

        QSplitter::handle { background: transparent; }
        QSplitter::handle:hover { background: @tint; border-radius: 3px; }

        QScrollArea { background: transparent; border: none; }
        QScrollBar:vertical { background: transparent; width: 8px; margin: 2px 1px; }
        QScrollBar::handle:vertical { background: @line2; border-radius: 3px; min-height: 24px; }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0; }
        QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background: transparent; }
        QScrollBar:horizontal { height: 0; }

        QLineEdit {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 8px;
            padding: 5px 9px; selection-background-color: @accent; selection-color: @onAccent;
        }
        QLineEdit:focus { border-color: @accent; }
        QLineEdit:disabled { color: @faint; }

        QLineEdit#ComposeInput { background: transparent; border: none; padding: 0; }
        QFrame#Compose { background-color: @well; border: 1px solid @line2; border-radius: 8px; }

        QTextEdit { background: transparent; border: none; color: @ink2;
            selection-background-color: @accent; selection-color: @onAccent; }

        QFrame#SelfPlayerRow { background: @tint; border: 1px solid @line; border-radius: 7px; }
        QTreeWidget#PlayersTree { background: transparent; border: none; outline: 0; }
        QTreeWidget#PlayersTree::item, QTreeWidget#PlayersTree::branch,
        QTreeWidget#PlayersTree::item:selected, QTreeWidget#PlayersTree::item:hover {
            background: transparent; border: none;
        }

        QLabel#NoRomLabel { color: @muted; border: 1px dashed @line2; border-radius: 6px; padding: 3px 8px; }

        QFrame#ChatTabRow { background: transparent; border: none; border-bottom: 1px solid @line; }
        /* The split chat's lower pane: its tab row is ruled off from the pane above too. */
        QFrame#ChatSplitRow { background: transparent; border: none; border-top: 1px solid @line; border-bottom: 1px solid @line; }
        QTabBar#ChatTabs, QTabBar#ChatSplitTabs { background: transparent; qproperty-drawBase: 0; }
        /* 2px of the height on top: the display font's capitals sit high in their line. */
        QTabBar#ChatTabs::tab, QTabBar#ChatSplitTabs::tab {
            height: 24px; padding: 2px 10px 0 10px; margin-right: 2px; color: @muted; background: transparent;
            border: 1px solid transparent; border-top-left-radius: 7px; border-top-right-radius: 7px;
        }
        QTabBar#ChatTabs::tab:hover { color: @ink2; }
        QTabBar#ChatTabs::tab:selected, QTabBar#ChatSplitTabs::tab:selected {
            color: @ink; background: @panel; border-color: @line; border-bottom-color: @panel;
            border-top: 2px solid @accent;
        }
        QTabBar#ChatTabs::scroller { width: 44px; }
        QTabBar#ChatTabs::tear { background: transparent; border: none; }
        QLabel#ChatBadge {
            color: #ffffff; background-color: @liveBg; border-radius: 7px; padding: 0 4px;
            min-width: 6px; min-height: 14px; max-height: 14px;
        }
        QLabel#ChatBadge[mention="true"] { color: @onWarn; background-color: @warn; }

        QPushButton#MentionJump {
            min-height: 22px; max-height: 22px; padding: 0 10px; border-radius: 12px;
            background-color: @raise; color: @ink; border: 1px solid @line2;
        }
        QPushButton#MentionJump:hover { border-color: @warn; }

        QFrame#PmThreadHeader { background: transparent; border: none; border-bottom: 1px solid @line; }
        QFrame#ChallengeVersus { background-color: @tint; border: 1px solid @line; border-radius: 10px; }
        QFrame#SanctionNote { background-color: @warnTint; border: 1px solid @warnEdge; border-radius: 8px; }
        QFrame#ModerationRow { background: transparent; border: none; border-bottom: 1px solid @line; }

        /* Every other combo box in the lobby: the lobby's own metrics (the
           application's sheet has a generic combo box too). */
        QComboBox {
            background-color: @well; color: @ink; border: 1px solid @line2; border-radius: 6px;
            padding: 2px 6px 2px 8px;
        }
        QComboBox:focus { border-color: @accent; }
        QComboBox:disabled { color: @faint; }
        QComboBox::drop-down { border: none; width: 16px; }
        QComboBox::down-arrow { image: url(@chevron); width: 12px; height: 12px; }

        /* Guests (and the host mid-match) read the room's game settings here:
           a choice only the host can change, not a faded control. */
        QComboBox#GameSettingsCombo:disabled { color: @ink2; background-color: @tint; }
        QComboBox#GameSettingsCombo::drop-down:disabled { width: 0; }
        QComboBox#GameSettingsCombo::down-arrow:disabled { image: none; width: 0; height: 0; }

        QComboBox#ChallengeRomCombo { background: transparent; border: none; padding: 0; color: @ink; }
        QComboBox#ChallengeRomCombo::drop-down { width: 0; border: none; }
        QComboBox#ChallengeRomCombo::down-arrow { image: none; width: 0; height: 0; }

        QFrame#RomPicker { background-color: @well; border: 1px solid @line2; border-radius: 9px; }
        QFrame#RomPicker:focus { border-color: @accent; }
        QComboBox#BrowseRomCombo { border-radius: 9px; padding: 0; }
        QComboBox#BrowseRomCombo:hover:enabled { background-color: @panel; border-color: @accent; }
        QComboBox#BrowseRomCombo::drop-down { width: 32px; }
        QComboBox#BrowseRomCombo::down-arrow { width: 20px; height: 20px; }
        QFrame#BrowseGamePopup QListView {
            background: transparent; border: none; outline: 0;
        }
        QFrame#BrowseGamePopup QListView::item { padding: 2px 9px; border-radius: 6px; color: @ink2; }
        QFrame#BrowseGamePopup QListView::item:hover { background-color: @raise; color: @ink; }
        QFrame#BrowseGamePopup QListView::item:selected { background-color: @accentTint; color: @ink; }

        QComboBox QAbstractItemView, QListView#qt_completer_popup, QCompleter QAbstractItemView {
            background-color: @panel2; color: @ink; border: 1px solid @line2; outline: 0;
            selection-background-color: @accentTint; selection-color: @ink;
        }

        QListWidget#StartingSaveList {
            background-color: @well; border: 1px solid @line2; border-radius: 8px; padding: 4px; outline: 0;
        }
        QListWidget#StartingSaveList::item { padding: 6px 8px; border-radius: 6px; color: @ink2; }
        QListWidget#StartingSaveList::item:hover { background-color: @tint; }
        QListWidget#StartingSaveList::item:selected { background-color: @accentTint; color: @ink; }

        QComboBox#LiveSort {
            background: transparent; border: 1px solid @line2; border-radius: 6px;
            padding: 0 6px 0 9px; min-height: 22px; max-height: 22px; color: @muted;
        }
        QComboBox#LiveSort:hover { color: @ink; }
        QComboBox#LiveSort::drop-down { border: none; width: 15px; }
        QComboBox#LiveSort::down-arrow { image: url(@chevron); width: 12px; height: 12px; }

        QPushButton[chip="true"] {
            min-height: 22px; max-height: 22px; padding: 0 9px; border-radius: 6px;
            border: 1px solid @line2; background: transparent; color: @muted;
        }
        QPushButton[chip="true"]:hover { color: @ink; }
        QPushButton[chip="true"]:checked { background-color: @raise; color: @ink; }
        QPushButton[chip="true"]:disabled { color: @faint; }
        /* A stage list's variant on the list: as marked as its card. */
        QPushButton#StageVariantChip:checked { background-color: @accentTint; color: @ink; border-color: @accent; }
        QFrame#ChipSeg { background-color: @well; border: 1px solid @line2; border-radius: 8px; }
        QFrame#ChipSeg QPushButton[chip="true"] {
            min-height: 20px; max-height: 20px; padding: 0 9px; border: none; border-radius: 6px;
        }

        QFrame#Seg { background-color: @well; border: 1px solid @line2; border-radius: 9px; }
        QPushButton[seg="true"] {
            min-height: 28px; padding: 0 12px; border: none; border-radius: 6px;
            background: transparent; color: @muted;
        }
        QPushButton[seg="true"]:hover { color: @ink; }
        QPushButton[seg="true"]:checked { background-color: @raise; color: @ink; }
        QPushButton[seg="true"]:disabled { color: @faint; }

        QFrame#FieldSeparator { background-color: @line; max-width: 1px; min-width: 1px; border: none; }
        QFrame#FieldRule { background-color: @line; max-height: 1px; min-height: 1px; border: none; }
        QFrame#BrandSeparator { background-color: @line2; max-width: 1px; min-width: 1px; border: none; }

        QPushButton#UserChip {
            background-color: @tint; border: 1px solid @line2; border-radius: 9px;
        }
        QPushButton#UserChip:hover { background-color: @raise; }
        QPushButton#UserChip::menu-indicator { image: none; width: 0; }

        QMessageBox QPushButton, QInputDialog QPushButton {
            min-height: 24px; min-width: 64px; padding: 2px 12px; border-radius: 7px;
            border: 1px solid @secondaryBorder; background-color: @secondaryB; color: @ink;
        }
        QMessageBox QPushButton:hover, QInputDialog QPushButton:hover { background-color: @raise; }
        QMessageBox QPushButton:default, QInputDialog QPushButton:default { border-color: @accent; }
    )");

    const std::pair<const char*, QColor> colors[] = {
        // Longest names first, so @panel2 isn't half-replaced by @panel.
        {"@secondaryBorder", t.secondaryBorder}, {"@onAccent", t.onAccent},
        {"@secondaryB", t.secondaryB}, {"@accentTint", t.accentTint}, {"@liveBg", t.liveBg},
        {"@panel2", t.panel2}, {"@accent", t.accent}, {"@panel", t.panel}, {"@raise", t.raise},
        {"@line2", t.line2}, {"@line", t.line}, {"@well", t.well}, {"@tint", t.tint},
        {"@ink2", t.ink2}, {"@ink", t.ink}, {"@muted", t.muted}, {"@faint", t.faint},
        // Small display-font labels. Dark-on-light makes thin strokes look
        // lighter than the same contrast does on dark, so light uses full ink.
        {"@heading", t.dark ? t.ink2 : t.ink},
        {"@warnEdge", mix(t.warn, t.line, 0.35)}, {"@warnTint", t.warnTint},
        {"@onWarn", t.dark ? QColor("#1f1400") : QColor("#ffffff")},
        {"@warn", t.warn}, {"@bad", t.bad}, {"@bg", t.bg},
    };
    qss.replace(QStringLiteral("@chevron"), chevron);
    for (const auto& [name, color] : colors)
        qss.replace(QLatin1String(name), css(color));
    return qss;
}

} // namespace LobbyTheme
} // namespace Dialog
} // namespace UserInterface
