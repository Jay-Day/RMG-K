#include "LobbyTheme.hpp"
#include "UserInterface/AppTheme.hpp"

#include <QApplication>
#include <QFile>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QHash>
#include <QImage>
#include <QLinearGradient>
#include <QMutex>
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
#include <map>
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

    // WCAG 2's relative luminance and contrast ratio.
    qreal linearChannel(qreal c)
    {
        return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
    }

    qreal luminance(const QColor& color)
    {
        return 0.2126 * linearChannel(color.redF()) + 0.7152 * linearChannel(color.greenF()) +
               0.0722 * linearChannel(color.blueF());
    }

    qreal contrast(const QColor& a, const QColor& b)
    {
        const qreal x = luminance(a);
        const qreal y = luminance(b);
        return (std::max(x, y) + 0.05) / (std::min(x, y) + 0.05);
    }

    // The color of the same hue and saturation (HSL) at the lightness that
    // gives it this luminance (luminance rises with lightness).
    QColor atLuminance(const QColor& color, qreal target)
    {
        float hue = 0.0f, saturation = 0.0f, lightness = 0.0f;
        color.getHslF(&hue, &saturation, &lightness);
        hue = std::max(hue, 0.0f); // -1 for a grey
        float low = 0.0f, high = 1.0f;
        for (int i = 0; i < 24; ++i)
        {
            const float middle = (low + high) / 2.0f;
            if (luminance(QColor::fromHslF(hue, saturation, middle)) < target)
                low = middle;
            else
                high = middle;
        }
        return QColor::fromHslF(hue, saturation, (low + high) / 2.0f).toRgb();
    }

    // As much darker as it takes to stand ratio:1 off a lighter color, or
    // lighter off a darker one. (A little past it: the 8-bit result rounds.)
    QColor darkenTo(const QColor& color, const QColor& lighter, qreal ratio)
    {
        const qreal target = (luminance(lighter) + 0.05) / ratio - 0.05 - 0.002;
        return luminance(color) <= target ? color : atLuminance(color, std::max<qreal>(target, 0.0));
    }

    QColor lightenTo(const QColor& color, const QColor& darker, qreal ratio)
    {
        const qreal target = ratio * (luminance(darker) + 0.05) - 0.05 + 0.002;
        return luminance(color) >= target ? color : atLuminance(color, std::min<qreal>(target, 1.0));
    }

    // The color each derived preset starts from, the same for light and dark.
    QColor presetColor(ColorScheme scheme)
    {
        switch (scheme)
        {
            case ColorScheme::Blue:   return QColor("#2f6fe4");
            case ColorScheme::Teal:   return QColor("#0e857c");
            case ColorScheme::Purple: return QColor("#8250e6");
            case ColorScheme::Pink:   return QColor("#d63384");
            case ColorScheme::Red:    return QColor("#d93a30");
            case ColorScheme::Orange: return QColor("#f07b1d");
            case ColorScheme::Gold:   return QColor("#f2c21b");
            default:                  break;
        }
        return QColor();
    }

    // A preset's or a custom color's part of the tokens (see ColorScheme).
    void deriveAccent(Tokens& t, const QColor& base)
    {
        const QColor white(Qt::white);
        // Near-black for a label on a pale fill: dark's panel, as Cream's
        // label is; on light a step under the ink, which leaves the fill room
        // to be both dark enough for the window and light enough for it.
        const QColor dark = t.dark ? t.panel : QColor("#16140f");

        // A fill that stands 3:1 off the window: on light, off its darkest
        // surface (bg); on dark, off its lightest panel.
        const auto standsOut = [&t](const QColor& color) {
            return contrast(color, t.dark ? t.panel2 : t.bg) >= 3.0;
        };
        QColor fill = t.dark ? lightenTo(base, t.panel2, 3.0) : darkenTo(base, t.bg, 3.0);
        // Its label, white or near-black, whichever reads better, at 4.5:1:
        // the fill moves until it does. Where lighter for a dark label would
        // fade it into the window (only on light), white it is, a step darker.
        bool whiteLabel = contrast(white, fill) >= contrast(dark, fill);
        if (!whiteLabel)
        {
            const QColor lighter = lightenTo(fill, dark, 4.5);
            if (standsOut(lighter))
                fill = lighter;
            else
                whiteLabel = true;
        }
        // A white label gets Green's margins: the fill a little past 4.5:1,
        // the face's lighter top no lower than Green's 4.2:1, so the label's
        // middle stays about 4.5:1.
        if (whiteLabel)
            fill = darkenTo(fill, white, 4.8);

        t.accent = fill;
        t.primaryFill = fill;
        t.onAccent = whiteLabel ? white : dark;
        // the face's top, border and lip, as Green's are to its fill
        t.accentHi = fill.lighter(t.dark ? 113 : 111);
        if (whiteLabel)
            t.accentHi = darkenTo(t.accentHi, white, 4.2);
        t.accentLo = fill.darker(t.dark ? 133 : 122);
        t.accentLip = fill.darker(t.dark ? 187 : 156);
        // The tint is the fill at this strength. Text in the accent reads at
        // 4.5:1: on light, on bg, the darkest surface it's drawn on; on dark,
        // on the tint over panel2, the lightest.
        const qreal strength = t.dark ? 0.15 : 0.11;
        t.accentTint = fill;
        t.accentTint.setAlphaF(strength);
        t.accentInk = t.dark ? lightenTo(fill, mix(fill, t.panel2, strength), 4.5) : darkenTo(fill, t.bg, 4.6);
        // A switch that's on is the fill; its knob stays white unless the
        // track is pale, where it takes the label's ink.
        t.switchOn = fill;
        t.switchKnob = luminance(fill) > 0.5 ? t.onAccent : white;
    }

    // The accent's part of the tokens: the primary button, the accent for
    // focus and selection, and the text on it. Live, bad, ports, ok and warn
    // are the same whatever the accent. custom is Custom's color.
    void applyScheme(Tokens& t, ColorScheme scheme, const QColor& custom)
    {
        if (scheme != ColorScheme::Green && scheme != ColorScheme::Cream)
        {
            deriveAccent(t, scheme == ColorScheme::Custom ? custom : presetColor(scheme));
            return;
        }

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

    Tokens makeDark(ColorScheme scheme, const QColor& custom)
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
        applyScheme(t, scheme, custom);
        return t;
    }

    Tokens makeLight(ColorScheme scheme, const QColor& custom)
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
        applyScheme(t, scheme, custom);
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
    // Stored where the lobby kept it when the scheme was the lobby's: a name
    // from kSchemeNames ("green" and "cream" are all a build before the
    // presets wrote, and it reads any other name as Green), and Custom's
    // color as #rrggbb beside it.
    const char* const kColorSchemeSetting = "RollbackLobby/ColorScheme";
    const char* const kCustomAccentSetting = "RollbackLobby/CustomAccent";
    // In ColorScheme's order.
    const char* const kSchemeNames[] = { "green", "cream", "blue", "teal", "purple", "pink", "red", "orange", "gold", "custom" };
    constexpr int kSchemeCount = int(sizeof(kSchemeNames) / sizeof(kSchemeNames[0]));

    struct Accent
    {
        ColorScheme scheme = ColorScheme::Green;
        QColor custom; // invalid until one is picked
    };

    QColor colorFromHex(const QString& text)
    {
        static const QRegularExpression hex(QStringLiteral("^#[0-9A-Fa-f]{6}$"));
        return hex.match(text).hasMatch() ? QColor::fromRgb(QRgb(text.mid(1).toUInt(nullptr, 16))) : QColor();
    }

    Accent& currentAccent()
    {
        static Accent accent = []() {
            QSettings settings("RMG-K", "n02");
            const QString stored = settings.value(kColorSchemeSetting).toString();
            Accent a;
            a.custom = colorFromHex(settings.value(kCustomAccentSetting).toString());
            for (int i = 0; i < kSchemeCount; ++i)
            {
                if (stored == QLatin1String(kSchemeNames[i]))
                    a.scheme = static_cast<ColorScheme>(i);
            }
            if (a.scheme == ColorScheme::Custom && !a.custom.isValid())
                a.scheme = ColorScheme::Green;
            return a;
        }();
        return accent;
    }

    void storeAccent(const Accent& accent)
    {
        QSettings settings("RMG-K", "n02");
        settings.setValue(kColorSchemeSetting, QString::fromLatin1(kSchemeNames[static_cast<int>(accent.scheme)]));
        if (accent.scheme == ColorScheme::Custom && accent.custom.isValid())
            settings.setValue(kCustomAccentSetting, accent.custom.name());
    }

    void applyAccent(const Accent& accent, bool store)
    {
        if (store)
            storeAccent(accent);
        Accent& current = currentAccent();
        if (current.scheme == accent.scheme && current.custom == accent.custom)
            return;
        current = accent;

        // The application's palette and style sheet follow, and every window
        // is told (a PaletteChange, which the ones that remember what they
        // styled compare against styleKey).
        AppTheme::refresh();
    }
} // namespace

void setColorScheme(ColorScheme scheme, bool store)
{
    Accent accent = currentAccent();
    // Custom with nothing picked yet: Green
    accent.scheme = scheme == ColorScheme::Custom && !accent.custom.isValid() ? ColorScheme::Green : scheme;
    applyAccent(accent, store);
}

ColorScheme colorScheme()
{
    return currentAccent().scheme;
}

void setCustomAccent(const QColor& color, bool store)
{
    if (!color.isValid())
        return;
    applyAccent({ ColorScheme::Custom, QColor::fromRgb(color.rgb()) }, store);
}

QColor customAccent()
{
    return currentAccent().custom;
}

int accentCode()
{
    const Accent& accent = currentAccent();
    if (accent.scheme == ColorScheme::Custom)
        return kCustomAccentFlag | static_cast<int>(accent.custom.rgb() & 0xffffff);
    return static_cast<int>(accent.scheme);
}

void setAccentCode(int code, bool store)
{
    if (code & kCustomAccentFlag)
    {
        setCustomAccent(QColor::fromRgb(QRgb(code & 0xffffff)), store);
        return;
    }
    const bool known = code >= 0 && code < kSchemeCount;
    setColorScheme(known ? static_cast<ColorScheme>(code) : ColorScheme::Green, store);
}

int styleKey(bool dark)
{
    // the accent code is at most 25 bits
    return (dark ? 1 : 0) | (accentCode() << 1);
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
    QColor custom;
    if (scheme == ColorScheme::Custom)
    {
        custom = currentAccent().custom;
        if (!custom.isValid())
            scheme = ColorScheme::Green;
    }
    // One set per light or dark and accent, built when first asked for and
    // never dropped (a std::map's entries stay put), so a reference handed
    // out stays good. Custom colors add one set each as they're picked.
    static std::map<qint64, Tokens> built;
    static QMutex mutex;
    const qint64 code = scheme == ColorScheme::Custom ? (kCustomAccentFlag | qint64(custom.rgb() & 0xffffff))
                                                      : static_cast<qint64>(scheme);
    const qint64 key = (code << 1) | (dark ? 1 : 0);
    QMutexLocker locker(&mutex);
    auto it = built.find(key);
    if (it == built.end())
        it = built.emplace(key, dark ? makeDark(scheme, custom) : makeLight(scheme, custom)).first;
    return it->second;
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

QIcon segmentIcon(const QPixmap& plain, const QPixmap& checked)
{
    QIcon icon(plain);
    icon.addPixmap(checked, QIcon::Normal, QIcon::On);
    return icon;
}

QIcon segmentIcon(const QString& name, int px, qreal devicePixelRatio)
{
    return segmentIcon(icon(name, tokens().ink2, px, devicePixelRatio), icon(name, tokens().ink, px, devicePixelRatio));
}

int buttonLip(qreal height)
{
    return height >= 30.0 ? 3 : 2;
}

QRectF inkBounds(const QPixmap& pixmap)
{
    if (pixmap.isNull())
        return QRectF();
    static QHash<qint64, QRectF> cache;
    const auto cached = cache.constFind(pixmap.cacheKey());
    if (cached != cache.constEnd())
        return cached.value();

    const QImage image = pixmap.toImage().convertToFormat(QImage::Format_ARGB32);
    // the visible edge: a pixel at least half as covered as the icon's
    // strongest (fainter antialiasing doesn't count; a faded, disabled
    // icon's ink is measured against its own strength)
    int strongest = 0;
    for (int y = 0; y < image.height(); y++)
    {
        const QRgb* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x++)
            strongest = std::max(strongest, qAlpha(row[x]));
    }
    const int threshold = std::max(1, (strongest + 1) / 2);
    int left = image.width(), right = -1, top = image.height(), bottom = -1;
    for (int y = 0; y < image.height(); y++)
    {
        const QRgb* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x++)
        {
            if (qAlpha(row[x]) >= threshold)
            {
                left = std::min(left, x);
                right = std::max(right, x);
                top = std::min(top, y);
                bottom = std::max(bottom, y);
            }
        }
    }
    const qreal dpr = pixmap.devicePixelRatio();
    const QRectF bounds = right < 0 ? QRectF()
                                    : QRectF(left / dpr, top / dpr, (right - left + 1) / dpr, (bottom - top + 1) / dpr);
    if (cache.size() > 512)
        cache.clear();
    cache.insert(pixmap.cacheKey(), bounds);
    return bounds;
}

// The middle of the capitals' ink ("H" as drawn at that scale), from the
// baseline, in logical pixels. A font's tight bounding box isn't quite its
// ink everywhere (with Windows' rasterizer it reaches half a pixel below the
// baseline), and an icon centered on it then sits a pixel below the letters.
static qreal capInkMiddle(const QFont& font, qreal scale)
{
    static QHash<QString, qreal> cache;
    const QString key = font.key() + QLatin1Char('@') + QString::number(scale);
    const auto cached = cache.constFind(key);
    if (cached != cache.constEnd())
        return cached.value();

    const QFontMetricsF metrics(font);
    // a baseline that lands on a whole device pixel at the usual scales
    const qreal baseline = 4.0 * std::ceil((metrics.ascent() + 4.0) / 4.0);
    const QSize size(static_cast<int>(std::ceil((metrics.horizontalAdvance(QStringLiteral("H")) + 8.0) * scale)),
                     static_cast<int>(std::ceil((baseline + metrics.descent() + 4.0) * scale)));
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    {
        QPainter p(&image);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(scale, scale);
        p.setFont(font);
        p.setPen(Qt::black);
        p.drawText(QPointF(4.0, baseline), QStringLiteral("H"));
    }
    // the visible edge: a pixel at least half as covered as the strongest
    int strongest = 0;
    for (int y = 0; y < image.height(); y++)
    {
        const QRgb* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x++)
            strongest = std::max(strongest, qAlpha(row[x]));
    }
    int top = -1, bottom = -1;
    for (int y = 0; y < image.height() && strongest > 0; y++)
    {
        const QRgb* row = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); x++)
        {
            if (qAlpha(row[x]) * 2 >= strongest)
            {
                top = top < 0 ? y : top;
                bottom = y;
                break;
            }
        }
    }
    qreal middle = 0.0;
    if (top < 0)
    {
        const QRectF cap = metrics.tightBoundingRect(QStringLiteral("H"));
        middle = (cap.top() + cap.bottom()) / 2.0;
    }
    else
    {
        middle = (top + bottom + 1) / 2.0 / scale - baseline;
    }
    if (cache.size() > 256)
        cache.clear();
    cache.insert(key, middle);
    return middle;
}

void paintButtonContent(QPainter& painter, const QRectF& face, const QPixmap& icon, const QString& text,
                        const QFont& font, const QColor& ink, qreal gap, qreal minPadding)
{
    const QRectF iconInk = inkBounds(icon);
    const bool hasIcon = !iconInk.isEmpty();
    const QFontMetricsF metrics(font);
    const qreal room = std::max<qreal>(0.0, face.width() - 2 * minPadding - (hasIcon ? iconInk.width() + gap : 0.0));
    const QString label = text.isEmpty() ? QString() : metrics.elidedText(text, Qt::ElideRight, room);
    const QRectF textInk = label.isEmpty() ? QRectF() : metrics.tightBoundingRect(label);
    const bool hasText = !textInk.isEmpty();

    const qreal width = (hasIcon ? iconInk.width() : 0.0) + (hasIcon && hasText ? gap : 0.0) + (hasText ? textInk.width() : 0.0);
    const qreal centerY = face.center().y();
    // The baseline that puts the middle of the capitals' ink (as drawn, at
    // the device's scale) on the face's middle, on the pixel grid (where they
    // can't sit exactly on it, half a pixel high rather than low); the icon's
    // ink centers on where the capitals' middle then is, so they stay together
    // (half a pixel apart at most, where their heights' parity differs).
    qreal baseline = 0.0;
    qreal inkMiddle = centerY;
    if (hasText)
    {
        const QTransform transform = painter.deviceTransform();
        const qreal scale = transform.type() <= QTransform::TxScale && transform.m22() > 0.0 ? transform.m22() : 1.0;
        const qreal capMiddle = capInkMiddle(font, scale);
        baseline = snapToDevice(painter, QPointF(0, centerY - capMiddle - 0.01)).y();
        inkMiddle = baseline + capMiddle;
    }
    qreal x = face.center().x() - width / 2.0;
    if (hasIcon)
    {
        const QPointF at(x - iconInk.left(), inkMiddle - iconInk.center().y());
        painter.drawPixmap(snapToDevice(painter, at), icon);
        x += iconInk.width() + (hasText ? gap : 0.0);
    }
    if (hasText)
    {
        painter.setFont(font);
        painter.setPen(ink);
        painter.drawText(QPointF(snapToDevice(painter, QPointF(x - textInk.left(), 0)).x(), baseline), label);
    }
}

QRectF paintButton(QPainter& painter, const QRectF& outer, const Tokens& t, ButtonKind kind,
                   bool enabled, bool hover, bool down, qreal radius, int lip, bool dashed,
                   QColor* ink, bool keepDisabledLip)
{
    // one radius for every button (a smaller one only where asked: a compact
    // chip), one secondary look, and a raised kind's lip kept when disabled
    // (unless the caller draws its buttons without one: the main window's
    // header)
    radius = std::min(radius, kButtonRadius);
    if (kind == ButtonKind::Chrome)
        kind = ButtonKind::Secondary;
    const bool raisedKind = kind == ButtonKind::Primary || kind == ButtonKind::Secondary || kind == ButtonKind::Alert;
    if (keepDisabledLip && !enabled && !dashed && lip == 0 && raisedKind)
        lip = buttonLip(outer.height());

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

        QMenu#LobbyMenu { menu-scrollable: 1; background: transparent; border: none; padding: 4px 0 5px 0; }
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
        QLineEdit[state="error"] { border-color: @bad; }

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

        QFrame#ChatTabRow, QFrame#ChatSplitRow { background: transparent; border: none; border-bottom: 1px solid @line; }
        QTabBar#ChatTabs, QTabBar#ChatSplitTabs { background: transparent; qproperty-drawBase: 0; }
        /* 2px of the height on top: the display font's capitals sit high in their line. */
        QTabBar#ChatTabs::tab, QTabBar#ChatSplitTabs::tab {
            height: 24px; padding: 2px 10px 0 10px; margin-right: 2px; color: @muted; background: transparent;
            border: 1px solid transparent; border-top-left-radius: 7px; border-top-right-radius: 7px;
        }
        /* The app's one way of marking where you are (tabs, the Settings list):
           a faint tint and ink on hover; selected, the surface of what it shows,
           ink, and a 2px accent bar on its outer edge (AppTheme paints the bar,
           clipped to the rounded corners: no accent border here). */
        QTabBar#ChatTabs::tab:hover, QTabBar#ChatSplitTabs::tab:hover { color: @ink; background: @tint; }
        QTabBar#ChatTabs::tab:selected, QTabBar#ChatSplitTabs::tab:selected {
            color: @ink; background: @panel; border-color: @line; border-bottom-color: @panel;
        }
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
        QComboBox#GameSettingsStageListCombo[roomList="true"]:disabled { color: @ink2; }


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
        QFrame#EditableComboPopup { border: none; padding: 0; }
        QFrame#EditableComboPopup QLineEdit { padding: 1px 6px; border-radius: 6px; }
        QLabel#EditableComboError {
            background-color: @panel2; color: @bad; border: 1px solid @line2; border-top: none; padding: 5px 8px;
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
        /* A stage list's variant on the list: as marked as its card, which
           doesn't show through it. */
        QPushButton#StageVariantChip { background-color: @panel; }
        QPushButton#StageVariantChip:checked { background-color: @accentPanel; color: @ink; border-color: @accent; }
        QFrame#ChipSeg { background-color: @well; border: 1px solid @line2; border-radius: 8px; }
        QFrame#ChipSeg QPushButton[chip="true"] {
            min-height: 18px; max-height: 18px; padding: 0 8px; border: 1px solid transparent; border-radius: 6px;
        }
        /* chips that are a choice of one, marked as a segmented control's */
        QFrame#ChipSeg QPushButton[chip="true"]:checked, QPushButton[chip="true"][choice="true"]:checked {
            background-color: @accentTint; color: @ink; border-color: @accent;
        }

        QFrame#Seg { background-color: @well; border: 1px solid @line2; border-radius: 9px; }
        QPushButton[seg="true"] {
            min-height: 26px; padding: 0 11px; border: 1px solid transparent; border-radius: 6px;
            background: transparent; color: @muted;
        }
        QPushButton[seg="true"]:hover { color: @ink; }
        QPushButton[seg="true"]:disabled { color: @faint; }
        /* last: one that can't be changed still shows which is picked */
        QPushButton[seg="true"]:checked { background-color: @accentTint; color: @ink; border-color: @accent; }
        QPushButton[seg="true"]:checked:disabled { color: @muted; border-color: @line2; }
        QScrollArea#GameSettingsScroll QPushButton[seg="true"] { padding: 0 5px; }

        QFrame#FieldSeparator { background-color: @line; max-width: 1px; min-width: 1px; border: none; }
        QFrame#FieldRule { background-color: @line; max-height: 1px; min-height: 1px; border: none; }
        QFrame#BrandSeparator { background-color: @line2; max-width: 1px; min-width: 1px; border: none; }

        QPushButton#UserChip {
            background-color: @tint; border: 1px solid @line2; border-radius: 9px;
        }
        QPushButton#UserChip:hover { background-color: @raise; }
        QPushButton#UserChip::menu-indicator { image: none; width: 0; }
        QPushButton#SpectatorListToggle { background: transparent; border: none; border-radius: 6px; }
        QPushButton#SpectatorListToggle:hover { background-color: @tint; }

        /* a message box's or input dialog's buttons: no rule here; every
           plain push button is drawn as the lobby's (AppTheme's style) */
    )");

    const std::pair<const char*, QColor> colors[] = {
        // Longest names first, so @panel2 isn't half-replaced by @panel.
        {"@secondaryBorder", t.secondaryBorder}, {"@onAccent", t.onAccent},
        {"@secondaryB", t.secondaryB}, {"@accentTint", t.accentTint}, {"@liveBg", t.liveBg},
        {"@accentPanel", mix(QColor(t.accentTint.rgb()), t.panel, t.accentTint.alphaF())},
        {"@accentInk", t.accentInk}, {"@panel2", t.panel2}, {"@accent", t.accent}, {"@panel", t.panel}, {"@raise", t.raise},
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
