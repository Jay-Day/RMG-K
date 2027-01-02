#include "UnifiedInputDialog.hpp"
#include <Qt/ClippedFieldToolTip.hpp>

#include <UserInterface/AppTheme.hpp>
#include <UserInterface/Widget/ControllerImageWidget.hpp>
#include <UserInterface/Widget/EditableComboBox.hpp>
#include <RMG-Input/UserInterface/UICommon.hpp>
#include <Utilities/QtKeyToSdl3Key.hpp>

#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Core/RomSettings.hpp>
#include <RMG-Core/NetplayControllers.hpp>
#include <RMG-Input-GCA/ControllerPorts.hpp>
#include <RMG-Input-GCA/GCInput.hpp>
#include <RMG-Input-GCA/PlayerSettings.hpp>
#include <RMG-Input/DeviceIdentity.hpp>
#include <RMG-Input/UsbStickRange.hpp>
#include <3rdParty/mupen64plus-input-raphnetraw/src/polling_mode.h>

#include <SDL3/SDL.h>
#include <hidapi.h>
#include <libusb.h>

#include <QCheckBox>
#include <QAbstractItemView>
#include <QApplication>
#include <QColor>
#include <QCoreApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QMessageBox>
#include <QInputDialog>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QResizeEvent>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QStyle>
#include <QStyleOption>
#include <QStyleOptionSlider>
#include <QStylePainter>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariant>
#include <QWindow>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace
{
// hid_exit(), except on macOS: there hidapi sets itself up again on the
// thread of the next call, which can be one that ends (see main.cpp)
void hidapi_done(void)
{
#ifndef __APPLE__
    hid_exit();
#endif // __APPLE__
}

using InputPluginType = UserInterface::Dialog::UnifiedInputDialog::InputPluginType;
using BindingValue = UserInterface::Dialog::UnifiedInputDialog::BindingValue;
using ControllerPage = UserInterface::Dialog::UnifiedInputDialog::ControllerPage;
using UsbDeviceChoice = UserInterface::Dialog::UnifiedInputDialog::UsbDeviceChoice;

class ControllerMessageArea : public QWidget
{
  public:
    ControllerMessageArea(QWidget* parent, int playerIndex) : QWidget(parent)
    {
        this->setObjectName(QStringLiteral("controllerMessageArea%1").arg(playerIndex));
        QSizePolicy policy(QSizePolicy::Ignored, QSizePolicy::Minimum);
        policy.setHeightForWidth(true);
        this->setSizePolicy(policy);
        this->box = new QFrame(this);
        this->box->setObjectName(QStringLiteral("controllerMessageBox%1").arg(playerIndex));
        // the app's warning note
        this->box->setProperty("card", "warn");
        auto* layout = new QHBoxLayout(this->box);
        layout->setContentsMargins(10, 4, 10, 4);
        layout->setSpacing(8);
        this->icon = new QLabel(this->box);
        this->icon->setObjectName(QStringLiteral("controllerWarningIcon%1").arg(playerIndex));
        this->icon->setAccessibleName(tr("Warning"));
        this->icon->setFixedSize(20, 20);
        this->icon->setAlignment(Qt::AlignCenter);
        this->RefreshIcon();
        layout->addWidget(this->icon, 0, Qt::AlignVCenter);
        this->messages = new QLabel(this->box);
        this->messages->setObjectName(QStringLiteral("controllerMessages%1").arg(playerIndex));
        this->messages->setAccessibleName(tr("Controller messages"));
        this->messages->setTextFormat(Qt::PlainText);
        this->messages->setWordWrap(true);
        this->messages->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
        this->messages->setTextInteractionFlags(Qt::TextSelectableByMouse);
        this->messages->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(this->messages, 1);
        this->box->hide();
    }

    QLabel* Messages() const { return this->messages; }

    // The icon theme's pixmap is drawn for the theme it was taken in.
    void RefreshIcon()
    {
        if (this->icon == nullptr) return;
        QIcon warning = QIcon::fromTheme(QStringLiteral("error-warning-line"));
        if (warning.isNull()) warning = this->style()->standardIcon(QStyle::SP_MessageBoxWarning);
        this->icon->setPixmap(warning.pixmap(18, 18));
    }

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override
    {
        if (this->messages == nullptr || this->messages->text().isEmpty()) return 0;
        const int textWidth = std::max(1, std::min(width, this->naturalWidth()) - 48);
        return std::max(20, this->messages->heightForWidth(textWidth)) + 8;
    }
    QSize sizeHint() const override { return {this->naturalWidth(), this->heightForWidth(this->naturalWidth())}; }
    QSize minimumSizeHint() const override { return {0, 0}; }

    void SetMessages(const QString& message)
    {
        if (this->messages->text() == message) return;
        this->messages->setText(message);
        this->box->setVisible(!message.isEmpty());
        this->updateGeometry();
        this->positionBox();
    }

  protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        this->positionBox();
    }

    void changeEvent(QEvent* event) override
    {
        QWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange)
        {
            this->updateGeometry();
            this->positionBox();
        }
        else if (event->type() == QEvent::PaletteChange)
        {
            this->RefreshIcon();
        }
    }

  private:
    int naturalWidth() const
    {
        if (this->messages == nullptr) return 0;
        int textWidth = 0;
        const QFontMetrics metrics(this->messages->font());
        for (const auto& line : this->messages->text().split('\n'))
            textWidth = std::max(textWidth, metrics.boundingRect(line).width());
        // Include icon, spacing and comfortable padding around the actual text.
        return textWidth + 20 + 8 + 20 + 12;
    }

    void positionBox()
    {
        if (this->box == nullptr) return;
        this->box->setGeometry(0, 0, std::min(this->width(), this->naturalWidth()), this->height());
    }

    QFrame* box = nullptr;
    QLabel* icon = nullptr;
    QLabel* messages = nullptr;
};

class ControllerPreviewPanel : public QWidget
{
  public:
    explicit ControllerPreviewPanel(QWidget* parent)
        : QWidget(parent)
    {
        this->setMinimumSize(180, 180);
        this->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

        this->controllerImageWidget = new UserInterface::Widget::ControllerImageWidget(this);
        this->controllerImageWidget->setMinimumSize(180, 180);
        this->controllerImageWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    }

    UserInterface::Widget::ControllerImageWidget* ControllerImage(void) const
    {
        return this->controllerImageWidget;
    }

    void SetOutputWidget(QWidget* widget)
    {
        this->outputWidget = widget;
        if (this->outputWidget != nullptr)
        {
            this->outputWidget->setParent(this);
            this->outputWidget->raise();
            this->positionOutputWidget();
        }
    }

  protected:
    void resizeEvent(QResizeEvent* event) override
    {
        QWidget::resizeEvent(event);
        this->controllerImageWidget->setGeometry(this->rect());
        this->positionOutputWidget();
    }

  private:
    void positionOutputWidget(void)
    {
        if (this->outputWidget == nullptr)
        {
            return;
        }

        constexpr double viewBoxWidth = 475.0;
        constexpr double viewBoxHeight = 450.0;
        constexpr double outputCenterX = 130.5;
        constexpr double outputCenterY = 291.1;

        if (this->width() <= 0 || this->height() <= 0)
        {
            return;
        }

        this->outputWidget->adjustSize();
        this->outputWidget->resize(this->outputWidget->sizeHint());
        const QSize outputSize = this->outputWidget->size();

        const double scale = std::min(
            static_cast<double>(this->width()) / viewBoxWidth,
            static_cast<double>(this->height()) / viewBoxHeight);
        const double imageWidth = viewBoxWidth * scale;
        const double imageHeight = viewBoxHeight * scale;
        const double imageLeft = (static_cast<double>(this->width()) - imageWidth) / 2.0;
        const double imageTop = (static_cast<double>(this->height()) - imageHeight) / 2.0;

        const int x = std::clamp(
            static_cast<int>(std::round(imageLeft + outputCenterX * scale - outputSize.width() / 2.0)),
            0,
            std::max(0, this->width() - outputSize.width()));
        const int y = std::clamp(
            static_cast<int>(std::round(imageTop + outputCenterY * scale - outputSize.height() / 2.0)),
            0,
            std::max(0, this->height() - outputSize.height()));
        this->outputWidget->move(x, y);
        this->outputWidget->raise();
    }

    UserInterface::Widget::ControllerImageWidget* controllerImageWidget = nullptr;
    QWidget* outputWidget = nullptr;
};

constexpr uint16_t kGameCubeAdapterVendorId = 0x057e;
constexpr uint16_t kGameCubeAdapterProductId = 0x0337;
constexpr uint8_t kGameCubeCommandPoll = 0x13;
constexpr double kGameCubeN64AxisPeak = 85.0;
constexpr double kGameCubeSensitivityOffset = 0.90;
constexpr double kGameCubeSensitivityPerPercent = 0.0045;
constexpr int kAxisMotionThreshold = SDL_AXIS_PEAK / 2;

constexpr uint16_t kRaphnetVendorId = 0x289b;
constexpr uint8_t kRaphnetRawSiCommand = 0x80;
constexpr uint8_t kRaphnetSuspendPolling = 0x03;
constexpr uint8_t kN64GetStatus = 0x01;

constexpr uint16_t kN64ButtonA = 0x8000;
constexpr uint16_t kN64ButtonB = 0x4000;
constexpr uint16_t kN64ButtonZ = 0x2000;
constexpr uint16_t kN64ButtonStart = 0x1000;
constexpr uint16_t kN64ButtonDUp = 0x0800;
constexpr uint16_t kN64ButtonDDown = 0x0400;
constexpr uint16_t kN64ButtonDLeft = 0x0200;
constexpr uint16_t kN64ButtonDRight = 0x0100;
constexpr uint16_t kN64ButtonL = 0x0020;
constexpr uint16_t kN64ButtonR = 0x0010;
constexpr uint16_t kN64ButtonCUp = 0x0008;
constexpr uint16_t kN64ButtonCDown = 0x0004;
constexpr uint16_t kN64ButtonCLeft = 0x0002;
constexpr uint16_t kN64ButtonCRight = 0x0001;

struct RaphnetAdapterDef
{
    uint16_t productId;
    int interfaceNumber;
    int rawChannels;
    int reportSize;
};

const RaphnetAdapterDef kRaphnetAdapters[] = {
    { 0x0017, 1, 1, 40 },
    { 0x001D, 1, 1, 40 },
    { 0x0020, 1, 1, 40 },
    { 0x0021, 1, 1, 40 },
    { 0x0022, 1, 2, 40 },
    { 0x0030, 1, 2, 40 },
    { 0x0031, 1, 2, 40 },
    { 0x0032, 1, 1, 63 },
    { 0x0033, 1, 1, 63 },
    { 0x0034, 1, 1, 63 },
    { 0x0035, 1, 2, 63 },
    { 0x0036, 1, 2, 63 },
    { 0x0037, 1, 2, 63 },
    { 0x0038, 1, 1, 63 },
    { 0x0039, 1, 1, 63 },
    { 0x003A, 1, 1, 63 },
    { 0x003B, 2, 2, 63 },
    { 0x003C, 2, 2, 63 },
    { 0x003D, 2, 2, 63 },
    { 0x0060, 1, 1, 63 },
    { 0x0061, 1, 1, 63 },
    { 0x0063, 2, 2, 63 },
    { 0x0064, 2, 2, 63 },
    { 0x0067, 1, 1, 63 },
};

struct BindingTarget
{
    const char* label;
    N64ControllerButton imageButton;
    int axisXDirection;
    int axisYDirection;
    SettingsID usbInputType;
    SettingsID usbName;
    SettingsID usbData;
    SettingsID usbExtraData;
    bool hasGamecubeMapping;
    SettingsID gamecubeMapping;
};

const std::array<BindingTarget, 19> kBindingTargets = {{
    { "A", N64ControllerButton::A, 0, 0, SettingsID::Input_A_InputType, SettingsID::Input_A_Name, SettingsID::Input_A_Data, SettingsID::Input_A_ExtraData, true, SettingsID::GCAInput_Map_A },
    { "B", N64ControllerButton::B, 0, 0, SettingsID::Input_B_InputType, SettingsID::Input_B_Name, SettingsID::Input_B_Data, SettingsID::Input_B_ExtraData, true, SettingsID::GCAInput_Map_B },
    { "Start", N64ControllerButton::Start, 0, 0, SettingsID::Input_Start_InputType, SettingsID::Input_Start_Name, SettingsID::Input_Start_Data, SettingsID::Input_Start_ExtraData, true, SettingsID::GCAInput_Map_Start },
    { "Z", N64ControllerButton::ZTrigger, 0, 0, SettingsID::Input_ZTrigger_InputType, SettingsID::Input_ZTrigger_Name, SettingsID::Input_ZTrigger_Data, SettingsID::Input_ZTrigger_ExtraData, true, SettingsID::GCAInput_Map_Z },
    { "Z 2", N64ControllerButton::ZTrigger2, 0, 0, SettingsID::Input_ZTrigger2_InputType, SettingsID::Input_ZTrigger2_Name, SettingsID::Input_ZTrigger2_Data, SettingsID::Input_ZTrigger2_ExtraData, true, SettingsID::GCAInput_Map_Z2 },
    { "L", N64ControllerButton::LeftShoulder, 0, 0, SettingsID::Input_LeftShoulder_InputType, SettingsID::Input_LeftShoulder_Name, SettingsID::Input_LeftShoulder_Data, SettingsID::Input_LeftShoulder_ExtraData, true, SettingsID::GCAInput_Map_L },
    { "R", N64ControllerButton::RightShoulder, 0, 0, SettingsID::Input_RightShoulder_InputType, SettingsID::Input_RightShoulder_Name, SettingsID::Input_RightShoulder_Data, SettingsID::Input_RightShoulder_ExtraData, true, SettingsID::GCAInput_Map_R },
    { "D-Up", N64ControllerButton::DpadUp, 0, 0, SettingsID::Input_DpadUp_InputType, SettingsID::Input_DpadUp_Name, SettingsID::Input_DpadUp_Data, SettingsID::Input_DpadUp_ExtraData, true, SettingsID::GCAInput_Map_DpadUp },
    { "D-Down", N64ControllerButton::DpadDown, 0, 0, SettingsID::Input_DpadDown_InputType, SettingsID::Input_DpadDown_Name, SettingsID::Input_DpadDown_Data, SettingsID::Input_DpadDown_ExtraData, true, SettingsID::GCAInput_Map_DpadDown },
    { "D-Left", N64ControllerButton::DpadLeft, 0, 0, SettingsID::Input_DpadLeft_InputType, SettingsID::Input_DpadLeft_Name, SettingsID::Input_DpadLeft_Data, SettingsID::Input_DpadLeft_ExtraData, true, SettingsID::GCAInput_Map_DpadLeft },
    { "D-Right", N64ControllerButton::DpadRight, 0, 0, SettingsID::Input_DpadRight_InputType, SettingsID::Input_DpadRight_Name, SettingsID::Input_DpadRight_Data, SettingsID::Input_DpadRight_ExtraData, true, SettingsID::GCAInput_Map_DpadRight },
    { "C-Up", N64ControllerButton::CButtonUp, 0, 0, SettingsID::Input_CButtonUp_InputType, SettingsID::Input_CButtonUp_Name, SettingsID::Input_CButtonUp_Data, SettingsID::Input_CButtonUp_ExtraData, true, SettingsID::GCAInput_Map_CUp },
    { "C-Down", N64ControllerButton::CButtonDown, 0, 0, SettingsID::Input_CButtonDown_InputType, SettingsID::Input_CButtonDown_Name, SettingsID::Input_CButtonDown_Data, SettingsID::Input_CButtonDown_ExtraData, true, SettingsID::GCAInput_Map_CDown },
    { "C-Left", N64ControllerButton::CButtonLeft, 0, 0, SettingsID::Input_CButtonLeft_InputType, SettingsID::Input_CButtonLeft_Name, SettingsID::Input_CButtonLeft_Data, SettingsID::Input_CButtonLeft_ExtraData, true, SettingsID::GCAInput_Map_CLeft },
    { "C-Right", N64ControllerButton::CButtonRight, 0, 0, SettingsID::Input_CButtonRight_InputType, SettingsID::Input_CButtonRight_Name, SettingsID::Input_CButtonRight_Data, SettingsID::Input_CButtonRight_ExtraData, true, SettingsID::GCAInput_Map_CRight },
    { "Stick Up", N64ControllerButton::Invalid, 0, 1, SettingsID::Input_AnalogStickUp_InputType, SettingsID::Input_AnalogStickUp_Name, SettingsID::Input_AnalogStickUp_Data, SettingsID::Input_AnalogStickUp_ExtraData, false, SettingsID::GCAInput_Map_A },
    { "Stick Down", N64ControllerButton::Invalid, 0, -1, SettingsID::Input_AnalogStickDown_InputType, SettingsID::Input_AnalogStickDown_Name, SettingsID::Input_AnalogStickDown_Data, SettingsID::Input_AnalogStickDown_ExtraData, false, SettingsID::GCAInput_Map_A },
    { "Stick Left", N64ControllerButton::Invalid, -1, 0, SettingsID::Input_AnalogStickLeft_InputType, SettingsID::Input_AnalogStickLeft_Name, SettingsID::Input_AnalogStickLeft_Data, SettingsID::Input_AnalogStickLeft_ExtraData, false, SettingsID::GCAInput_Map_A },
    { "Stick Right", N64ControllerButton::Invalid, 1, 0, SettingsID::Input_AnalogStickRight_InputType, SettingsID::Input_AnalogStickRight_Name, SettingsID::Input_AnalogStickRight_Data, SettingsID::Input_AnalogStickRight_ExtraData, false, SettingsID::GCAInput_Map_A },
}};

const std::array<int, 4> kDpadBindingIndexes = {{ 7, 9, 10, 8 }};
const std::array<int, 4> kAnalogBindingIndexes = {{ 15, 17, 18, 16 }};
const std::array<int, 7> kButtonBindingIndexes = {{ 0, 1, 2, 3, 4, 5, 6 }};
const std::array<int, 4> kCButtonBindingIndexes = {{ 11, 13, 14, 12 }};

double gamecube_sensitivity_percent_to_scale(int sensitivityPercent)
{
    return kGameCubeSensitivityOffset + (static_cast<double>(sensitivityPercent) * kGameCubeSensitivityPerPercent);
}

const RaphnetAdapterDef* find_raphnet_adapter(uint16_t productId, int interfaceNumber)
{
    for (const RaphnetAdapterDef& adapter : kRaphnetAdapters)
    {
        if (adapter.productId == productId && adapter.interfaceNumber == interfaceNumber)
        {
            return &adapter;
        }
    }

    return nullptr;
}

// Each player's adapter port as the plugin maps them (plugin_front.c,
// load_port_map_config): player 1 defaults to port 1, and whoever had that
// port gets player 1's, as in configs from before the others could be set. 0,
// the others' default, leaves them there; a port set is theirs, even if
// another player reads it too.
std::array<int, 4> raphnet_player_ports(const std::array<int, 4>& settings)
{
    std::array<int, 4> ports = {{ 0, 1, 2, 3 }};
    for (int player = 0; player < 4; ++player)
    {
        int port = settings[static_cast<size_t>(player)];
        if (port < 1 || port > 4)
        {
            if (player > 0) continue;
            port = 1;
        }
        if (player == 0)
        {
            const auto holder = std::find(ports.begin() + 1, ports.end(), port - 1);
            if (holder != ports.end()) *holder = ports[0];
        }
        ports[static_cast<size_t>(player)] = port - 1;
    }
    return ports;
}

std::array<int, 4> raphnet_player_ports(void)
{
    return raphnet_player_ports({{
        CoreSettingsGetIntValue(SettingsID::RaphnetRaw_Player1AdapterPort),
        CoreSettingsGetIntValue(SettingsID::RaphnetRaw_Player2AdapterPort),
        CoreSettingsGetIntValue(SettingsID::RaphnetRaw_Player3AdapterPort),
        CoreSettingsGetIntValue(SettingsID::RaphnetRaw_Player4AdapterPort) }});
}

// "2", "2 and 3", "1, 2 and 4": the other players' numbers in a sentence.
QString player_numbers(const QList<int>& players)
{
    QStringList numbers;
    for (const int player : players) numbers.append(QString::number(player + 1));
    if (numbers.size() < 2) return numbers.join(QString());
    const QString last = numbers.takeLast();
    return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "%1 and %2")
        .arg(numbers.join(QStringLiteral(", ")), last);
}

QString string_from_const_char(const char* text)
{
    return QString::fromUtf8(text == nullptr ? "" : text);
}

QString format_usb_id(uint16_t vendorId, uint16_t productId)
{
    return QStringLiteral("%1:%2")
        .arg(vendorId, 4, 16, QChar('0'))
        .arg(productId, 4, 16, QChar('0'));
}

InputDeviceIdentity usb_identity(const UsbDeviceChoice& device)
{
    return {device.name.toStdString(), device.path.toStdString(), device.serial.toStdString(), device.guid.toStdString()};
}

int find_usb_device(const UsbDeviceChoice& saved, const QVector<UsbDeviceChoice>& devices)
{
    std::vector<InputDeviceIdentity> identities;
    std::vector<int> indices;
    for (int i = 0; i < devices.size(); ++i)
    {
        if (devices[i].type != saved.type) continue;
        if (saved.type != InputDeviceType::Joystick) return i;
        if (!devices[i].connected) continue;
        identities.push_back(usb_identity(devices[i]));
        indices.push_back(i);
    }
    const int found = FindInputDevice(usb_identity(saved), identities);
    if (found >= 0) return indices[found];
    for (int i = 0; i < devices.size(); ++i)
        if (!devices[i].connected && devices[i].type == saved.type &&
            devices[i].name == saved.name && devices[i].path == saved.path && devices[i].guid == saved.guid)
            return i;
    return -1;
}

QString usb_device_label(const UsbDeviceChoice& device, QString hardwareName = {}, int slot = -1)
{
    QString name = hardwareName.isEmpty() ? device.name : hardwareName;
    const bool xinput = device.path.startsWith("XInput#", Qt::CaseInsensitive) ||
        name.startsWith("XInput", Qt::CaseInsensitive) || device.name.startsWith("XInput", Qt::CaseInsensitive);
    const auto generic = [](const QString& value) {
        const QString base = value.section('#', 0, 0).trimmed();
        return base.isEmpty() || base.compare("XInput Controller", Qt::CaseInsensitive) == 0 ||
            base.compare("XInput", Qt::CaseInsensitive) == 0;
    };
    if (generic(name) && !generic(device.name)) name = device.name;
    if (xinput)
    {
        bool valid = false;
        const int pathSlot = device.path.mid(7).toInt(&valid);
        if (device.path.startsWith("XInput#", Qt::CaseInsensitive) && valid) slot = pathSlot;
        name = name.section('#', 0, 0).trimmed();
        if (name.compare("XInput Controller", Qt::CaseInsensitive) == 0 || name.isEmpty()) name = "XInput";
        if (slot >= 0) name += name.startsWith("XInput", Qt::CaseInsensitive) ?
            QStringLiteral(" (%1)").arg(slot + 1) : QStringLiteral(" — XInput (%1)").arg(slot + 1);
    }
    return name.isEmpty() ? QObject::tr("Unnamed controller") : name;
}

std::string usb_profile_section(int pageIndex)
{
    return "Rosalie's Mupen GUI - Input Plugin Profile " + std::to_string(pageIndex);
}

std::string usb_named_profile_section(const std::string& name)
{
    return "Rosalie's Mupen GUI - Input Plugin User Profile \"" + name + "\"";
}

std::string named_profile_section(bool usb, const QString& name)
{
    return usb ? usb_named_profile_section(name.toStdString()) : GameCubeNamedProfileSection(name.toStdString());
}

std::string usb_effective_section(int pageIndex)
{
    const std::string section = usb_profile_section(pageIndex);
    if (!CoreSettingsSectionExists(section))
        return section;
    const std::string profile = CoreSettingsGetStringValue(SettingsID::Input_UseProfile, section);
    const auto profiles = CoreSettingsGetStringListValue(SettingsID::Input_Profiles);
    const std::string userSection = usb_named_profile_section(profile);
    if (!profile.empty() && std::find(profiles.begin(), profiles.end(), profile) != profiles.end() &&
        CoreSettingsSectionExists(userSection))
        return userSection;
    return section;
}

bool usb_device_supports_raphnet_raw(const UsbDeviceChoice& device)
{
    return device.vendorId == kRaphnetVendorId &&
        std::any_of(std::begin(kRaphnetAdapters), std::end(kRaphnetAdapters),
            [&device](const RaphnetAdapterDef& adapter) { return adapter.productId == device.productId; });
}

void show_status(QLabel* label, const QString& text)
{
    if (label == nullptr)
    {
        return;
    }

    label->setText(text);
    label->setVisible(!text.isEmpty());
}

void clear_status(QLabel* label)
{
    if (label == nullptr)
    {
        return;
    }

    label->clear();
    label->setVisible(false);
}

bool binding_is_empty(const BindingValue& binding)
{
    if (binding.types.isEmpty())
    {
        return true;
    }

    for (int type : binding.types)
    {
        if (static_cast<InputType>(type) != InputType::Invalid)
        {
            return false;
        }
    }

    return true;
}

QString binding_text(const BindingValue& binding)
{
    if (binding_is_empty(binding))
    {
        return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Not set");
    }

    QStringList parts;
    const int count = std::min(static_cast<int>(binding.types.size()),
        std::min(static_cast<int>(binding.text.size()),
            std::min(static_cast<int>(binding.data.size()), static_cast<int>(binding.extraData.size()))));
    for (int i = 0; i < count; i++)
    {
        if (static_cast<InputType>(binding.types[i]) == InputType::Invalid)
        {
            continue;
        }

        QString displayText = binding.text[i];
        const InputType type = static_cast<InputType>(binding.types[i]);
        if (displayText.isEmpty())
            displayText = QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Input %1").arg(binding.data[i]);
        else if (type == InputType::JoystickButton && displayText == QStringLiteral("button %1").arg(binding.data[i]))
            displayText = QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "button %1").arg(binding.data[i]);
        else if (type == InputType::JoystickAxis &&
            displayText == QStringLiteral("axis %1%2").arg(binding.data[i]).arg(binding.extraData[i] ? QStringLiteral("+") : QStringLiteral("-")))
            displayText = QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "axis %1%2")
                .arg(binding.data[i]).arg(binding.extraData[i] ? QStringLiteral("+") : QStringLiteral("-"));
        else if (type == InputType::JoystickHat && displayText == QStringLiteral("hat %1:%2").arg(binding.data[i]).arg(binding.extraData[i]))
            displayText = QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "hat %1:%2")
                .arg(binding.data[i]).arg(binding.extraData[i]);
        parts.append(displayText);
    }

    return parts.isEmpty() ? QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Not set") : parts.join(QStringLiteral(", "));
}

void set_single_binding(BindingValue& binding, InputType type, int data, int extraData, const QString& text)
{
    binding.types = { static_cast<int>(type) };
    binding.data = { data };
    binding.extraData = { extraData };
    binding.text = { text };
}

void clear_binding(BindingValue& binding)
{
    set_single_binding(binding, InputType::Invalid, 0, 0, QString());
}

std::vector<int> to_std_vector(const QVector<int>& values)
{
    std::vector<int> result;
    result.reserve(static_cast<size_t>(values.size()));
    for (int value : values)
    {
        result.push_back(value);
    }
    return result;
}

std::vector<std::string> to_std_string_vector(const QVector<QString>& values)
{
    std::vector<std::string> result;
    result.reserve(static_cast<size_t>(values.size()));
    for (const QString& value : values)
    {
        result.push_back(value.toStdString());
    }
    return result;
}

QVector<int> to_qvector(const std::vector<int>& values)
{
    QVector<int> result;
    result.reserve(static_cast<int>(values.size()));
    for (int value : values)
    {
        result.append(value);
    }
    return result;
}

QVector<QString> to_qstring_vector(const std::vector<std::string>& values)
{
    QVector<QString> result;
    result.reserve(static_cast<int>(values.size()));
    for (const std::string& value : values)
    {
        result.append(QString::fromStdString(value));
    }
    return result;
}

BindingValue load_usb_binding(const BindingTarget& target, const std::string& section)
{
    BindingValue binding;
    binding.types = to_qvector(CoreSettingsGetIntListValue(target.usbInputType, section));
    binding.text = to_qstring_vector(CoreSettingsGetStringListValue(target.usbName, section));
    binding.data = to_qvector(CoreSettingsGetIntListValue(target.usbData, section));
    binding.extraData = to_qvector(CoreSettingsGetIntListValue(target.usbExtraData, section));

    const int count = std::min(static_cast<int>(binding.types.size()),
        std::min(static_cast<int>(binding.text.size()),
            std::min(static_cast<int>(binding.data.size()), static_cast<int>(binding.extraData.size()))));
    if (count > 0)
    {
        binding.types.resize(count);
        binding.text.resize(count);
        binding.data.resize(count);
        binding.extraData.resize(count);
        return binding;
    }

    const int type = CoreSettingsGetIntValue(target.usbInputType, section);
    const std::string name = CoreSettingsGetStringValue(target.usbName, section);
    if (name.empty())
    {
        clear_binding(binding);
        return binding;
    }
    const int data = CoreSettingsGetIntValue(target.usbData, section);
    const int extraData = CoreSettingsGetIntValue(target.usbExtraData, section);
    set_single_binding(binding, static_cast<InputType>(type), data, extraData, QString::fromStdString(name));
    return binding;
}

QString gc_input_to_string(GCInput input)
{
    switch (input)
    {
    case GCInput::A: return QStringLiteral("A");
    case GCInput::B: return QStringLiteral("B");
    case GCInput::X: return QStringLiteral("X");
    case GCInput::Y: return QStringLiteral("Y");
    case GCInput::Z: return QStringLiteral("Z");
    case GCInput::Start: return QStringLiteral("Start");
    case GCInput::L: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "L (digital)");
    case GCInput::R: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "R (digital)");
    case GCInput::DpadUp: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Up");
    case GCInput::DpadDown: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Down");
    case GCInput::DpadLeft: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Left");
    case GCInput::DpadRight: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Right");
    case GCInput::LeftTrigger: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "L (analog)");
    case GCInput::RightTrigger: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "R (analog)");
    case GCInput::CStickUp: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Up");
    case GCInput::CStickDown: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Down");
    case GCInput::CStickLeft: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Left");
    case GCInput::CStickRight: return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Right");
    case GCInput::None:
    default:
        return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Not set");
    }
}

GCInput gc_input_with_trigger_mode(GCInput input, bool analog)
{
    switch (input)
    {
    case GCInput::L:
    case GCInput::LeftTrigger:
        return analog ? GCInput::LeftTrigger : GCInput::L;
    case GCInput::R:
    case GCInput::RightTrigger:
        return analog ? GCInput::RightTrigger : GCInput::R;
    default:
        return input;
    }
}

void apply_gamecube_trigger_mode(QVector<int>& bindings, bool leftTrigger, bool analog)
{
    const GCInput digitalInput = leftTrigger ? GCInput::L : GCInput::R;
    const GCInput analogInput = leftTrigger ? GCInput::LeftTrigger : GCInput::RightTrigger;

    for (int& binding : bindings)
    {
        const GCInput input = static_cast<GCInput>(binding);
        if (input == digitalInput || input == analogInput)
        {
            binding = static_cast<int>(gc_input_with_trigger_mode(input, analog));
        }
    }
}

GCInput detect_gamecube_input(const GameCubeAdapterControllerState& state,
    double triggerThreshold, double cStickThreshold, bool leftTriggerAnalog, bool rightTriggerAnalog)
{
    const std::array<GCInput, 6> leadingInputs = {{
        GCInput::A, GCInput::B, GCInput::X, GCInput::Y, GCInput::Z, GCInput::Start
    }};

    for (GCInput input : leadingInputs)
    {
        if (isGCInputActive(state, input, triggerThreshold, cStickThreshold, leftTriggerAnalog, rightTriggerAnalog))
        {
            return input;
        }
    }

    if (state.L)
    {
        return leftTriggerAnalog ? GCInput::LeftTrigger : GCInput::L;
    }
    if (state.R)
    {
        return rightTriggerAnalog ? GCInput::RightTrigger : GCInput::R;
    }

    const std::array<GCInput, 10> remainingInputs = {{
        GCInput::DpadUp, GCInput::DpadDown, GCInput::DpadLeft, GCInput::DpadRight,
        GCInput::LeftTrigger, GCInput::RightTrigger,
        GCInput::CStickUp, GCInput::CStickDown, GCInput::CStickLeft, GCInput::CStickRight
    }};

    for (GCInput input : remainingInputs)
    {
        if (isGCInputActive(state, input, triggerThreshold, cStickThreshold, leftTriggerAnalog, rightTriggerAnalog))
        {
            return input;
        }
    }

    return GCInput::None;
}

int scale_axis(double input, double deadzone, double n64Max)
{
    const double inputAbs = std::abs(input);
    if (inputAbs <= deadzone)
    {
        return 0;
    }

    const double deadzoneRelation = 1.0 / (1.0 - deadzone);
    const double scaled = (inputAbs - deadzone) * deadzoneRelation * n64Max;
    const int result = static_cast<int>(std::min(scaled, n64Max));
    return input >= 0 ? result : -result;
}

int normalize_axis_to_percent(int value, int maxValue)
{
    if (maxValue <= 0)
    {
        return 0;
    }

    const int clamped = std::clamp(value, -maxValue, maxValue);
    return std::clamp((clamped * 100) / maxValue, -100, 100);
}

void set_button(UserInterface::Widget::ControllerImageWidget* widget, N64ControllerButton button, bool pressed)
{
    if (widget != nullptr && button != N64ControllerButton::Invalid)
    {
        widget->SetButtonState(button, pressed);
    }
}

void apply_n64_buttons(UserInterface::Widget::ControllerImageWidget* widget, uint16_t buttons)
{
    set_button(widget, N64ControllerButton::A, (buttons & kN64ButtonA) != 0);
    set_button(widget, N64ControllerButton::B, (buttons & kN64ButtonB) != 0);
    set_button(widget, N64ControllerButton::ZTrigger, (buttons & kN64ButtonZ) != 0);
    set_button(widget, N64ControllerButton::Start, (buttons & kN64ButtonStart) != 0);
    set_button(widget, N64ControllerButton::DpadUp, (buttons & kN64ButtonDUp) != 0);
    set_button(widget, N64ControllerButton::DpadDown, (buttons & kN64ButtonDDown) != 0);
    set_button(widget, N64ControllerButton::DpadLeft, (buttons & kN64ButtonDLeft) != 0);
    set_button(widget, N64ControllerButton::DpadRight, (buttons & kN64ButtonDRight) != 0);
    set_button(widget, N64ControllerButton::LeftShoulder, (buttons & kN64ButtonL) != 0);
    set_button(widget, N64ControllerButton::RightShoulder, (buttons & kN64ButtonR) != 0);
    set_button(widget, N64ControllerButton::CButtonUp, (buttons & kN64ButtonCUp) != 0);
    set_button(widget, N64ControllerButton::CButtonDown, (buttons & kN64ButtonCDown) != 0);
    set_button(widget, N64ControllerButton::CButtonLeft, (buttons & kN64ButtonCLeft) != 0);
    set_button(widget, N64ControllerButton::CButtonRight, (buttons & kN64ButtonCRight) != 0);
}

QString binding_target_display_label(const char* label)
{
    const QString raw = QString::fromLatin1(label);
    if (raw == QStringLiteral("D-Up")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Up");
    if (raw == QStringLiteral("D-Down")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Down");
    if (raw == QStringLiteral("D-Left")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Left");
    if (raw == QStringLiteral("D-Right")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "D-Right");
    if (raw == QStringLiteral("C-Up")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Up");
    if (raw == QStringLiteral("C-Down")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Down");
    if (raw == QStringLiteral("C-Left")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Left");
    if (raw == QStringLiteral("C-Right")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Right");
    if (raw == QStringLiteral("Stick Up")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Stick Up");
    if (raw == QStringLiteral("Stick Down")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Stick Down");
    if (raw == QStringLiteral("Stick Left")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Stick Left");
    if (raw == QStringLiteral("Stick Right")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "Stick Right");
    if (raw == QStringLiteral("L (digital)")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "L (digital)");
    if (raw == QStringLiteral("R (digital)")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "R (digital)");
    if (raw == QStringLiteral("L (analog)")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "L (analog)");
    if (raw == QStringLiteral("R (analog)")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "R (analog)");
    if (raw == QStringLiteral("C-Stick Up")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Up");
    if (raw == QStringLiteral("C-Stick Down")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Down");
    if (raw == QStringLiteral("C-Stick Left")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Left");
    if (raw == QStringLiteral("C-Stick Right")) return QCoreApplication::translate("UserInterface::Dialog::UnifiedInputDialog", "C-Stick Right");
    return raw;
}

QPushButton* add_mapping_row(QGridLayout* layout, ControllerPage* page, int row, int bindingIndex, QWidget* parent)
{
    const BindingTarget& target = kBindingTargets[static_cast<size_t>(bindingIndex)];
    const QString displayLabel = binding_target_display_label(target.label);
    auto* label = new QLabel(displayLabel, parent);
    auto* button = new QPushButton(parent);
    auto* clearButton = new QPushButton(parent);

    button->setMinimumWidth(96);
    button->setObjectName(QStringLiteral("binding%1").arg(bindingIndex));
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    // a binding is a value in a well, as Settings shows shortcuts; Enter
    // shouldn't press whichever one has focus
    button->setProperty("kind", "field");
    button->setAutoDefault(false);
    // the RMG-Input plugin's clear glyph, quiet until hovered
    const QIcon clearIcon = QIcon::fromTheme(QStringLiteral("delete-back-line"));
    if (clearIcon.isNull())
    {
        clearButton->setText(QStringLiteral("×"));
    }
    else
    {
        clearButton->setIcon(clearIcon);
        clearButton->setIconSize(QSize(16, 16));
    }
    clearButton->setProperty("kind", "ghost");
    clearButton->setAutoDefault(false);
    clearButton->setStyleSheet(QStringLiteral("padding: 0px;"));
    clearButton->setFixedSize(28, 28);
    clearButton->setToolTip(QCoreApplication::translate("UnifiedInputDialog", "Clear binding"));
    clearButton->setAccessibleName(QCoreApplication::translate("UnifiedInputDialog", "Clear %1 binding")
        .arg(displayLabel));
    clearButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

    layout->addWidget(label, row, 0);
    layout->addWidget(button, row, 1);
    layout->addWidget(clearButton, row, 2);

    page->bindingButtons[bindingIndex] = button;
    page->clearButtons[bindingIndex] = clearButton;
    return button;
}

class UsbRangeSlider : public QSlider
{
  public:
    using QSlider::QSlider;

  protected:
    void initStyleOption(QStyleOptionSlider* option) const override
    {
        QSlider::initStyleOption(option);
        // Give the style ten equal tick intervals even though 127 isn't divisible by ten.
        // Scaling the handle position with the endpoints preserves each selectable axis unit.
        constexpr int divisions = 10;
        option->tickInterval = option->maximum - option->minimum;
        option->minimum *= divisions;
        option->maximum *= divisions;
        option->sliderPosition *= divisions;
        option->sliderValue *= divisions;
        option->singleStep *= divisions;
        option->pageStep *= divisions;
    }
};

QWidget* create_slider_value_row(QWidget* parent, QSlider* slider, QLabel* valueLabel)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);

    valueLabel->setMinimumWidth(44);
    valueLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    layout->addWidget(slider, 1);
    layout->addWidget(valueLabel);

    return row;
}

// How much narrower a combo box's label is than its edit field (Qt's styles
// inset it 2px on either side).
constexpr int kComboTextInset = 4;

// How wide a combo box's current entry can be and still show whole: its edit
// field as the style lays it out, less the label's inset.
int combo_text_room(const QComboBox* combo)
{
    QStyleOptionComboBox option;
    option.initFrom(combo);
    const QRect field = combo->style()->subControlRect(QStyle::CC_ComboBox, &option, QStyle::SC_ComboBoxEditField, combo);
    return std::max(0, field.width() - kComboTextInset);
}

// A width for combo boxes that shows each of these texts whole (the style's
// padding, frame and arrow around it), at most maxWidth.
int combo_width_for(QComboBox* combo, const QStringList& texts, int maxWidth)
{
    combo->ensurePolished();
    const QFontMetrics metrics = combo->fontMetrics();
    int textWidth = 0;
    for (const QString& text : texts)
    {
        textWidth = std::max(textWidth, metrics.horizontalAdvance(text));
    }
    QStyleOptionComboBox option;
    option.initFrom(combo);
    const QSize contents(textWidth + kComboTextInset, metrics.height());
    return std::min(maxWidth, combo->style()->sizeFromContents(QStyle::CT_ComboBox, &option, contents, combo).width());
}

// A combo box whose current entry, when it's too long for the box, ends in
// "…" (Qt's own cuts it off at the edge). Its list shows the entries whole,
// widening past the box for them.
class ElidingComboBox final : public QComboBox
{
  public:
    using QComboBox::QComboBox;

  protected:
    void paintEvent(QPaintEvent*) override
    {
        // QComboBox::paintEvent, with the label elided
        QStylePainter painter(this);
        painter.setPen(palette().color(QPalette::Text));
        QStyleOptionComboBox option;
        initStyleOption(&option);
        painter.drawComplexControl(QStyle::CC_ComboBox, option);
        if (currentIndex() < 0 && !placeholderText().isEmpty())
        {
            option.palette.setBrush(QPalette::ButtonText, option.palette.placeholderText());
            option.currentText = placeholderText();
        }
        option.currentText = fontMetrics().elidedText(option.currentText, Qt::ElideRight, combo_text_room(this));
        painter.drawControl(QStyle::CE_ComboBoxLabel, option);
    }
};

} // namespace

using namespace UserInterface::Dialog;

// A player's profiles. The named ones are renamed and deleted in the list.
class UserInterface::Dialog::ProfileComboBox final : public UserInterface::Widget::EditableComboBox
{
  public:
    struct Profile
    {
        QString label;
        QString section;
        QString name; // empty when it isn't a named one
        bool operator==(const Profile& other) const
        {
            return this->label == other.label && this->section == other.section && this->name == other.name;
        }
    };

    using EditableComboBox::EditableComboBox;

    void setProfiles(const QList<Profile>& newProfiles)
    {
        this->refill([&]
        {
            // (an open list keeps its rows when devices come and go)
            if (newProfiles == this->profiles) return false;
            this->profiles = newProfiles;
            this->clear();
            for (const auto& profile : newProfiles)
            {
                this->addItem(profile.label, profile.section);
                this->setItemData(this->count() - 1, profile.name, Qt::UserRole + 1);
            }
            return true;
        });
    }

    std::function<QString(const QString& name, const QString& newName)> nameError;
    std::function<void(const QString& name, const QString& newName)> rename;
    std::function<void(const QString& name)> remove;

  protected:
    QString editableId(int index) const override
    {
        return this->itemData(index, Qt::UserRole + 1).toString();
    }

    // Both fill the lists again: once the row's click or key is done with.
    QString renameEntry(const QString& name, const QString& newText) override
    {
        const QString newName = newText.trimmed();
        const QString error = this->nameError(name, newName);
        if (error.isEmpty() && newName != name)
            QMetaObject::invokeMethod(this, [this, name, newName] { this->rename(name, newName); }, Qt::QueuedConnection);
        return error;
    }

    void deleteEntry(const QString& name) override
    {
        QMetaObject::invokeMethod(this, [this, name] { this->remove(name); }, Qt::QueuedConnection);
    }

  private:
    QList<Profile> profiles;
};

UnifiedInputDialog::UnifiedInputDialog(QWidget* parent, InputPluginType currentPlugin, bool inGame,
    ReadGameCubeControllerState readGameCubeState)
    : QDialog(parent),
      inGame(inGame),
      readGameCubeState(readGameCubeState)
{
    // Each player's type as saved while they differ; otherwise the one given.
    // In a game that goes by the running plugin: the game can override the
    // configured one.
    std::string pluginFile = CoreSettingsGetStringValue(SettingsID::Core_INPUT_Plugin);
    if (CorePlugin running; this->inGame && CorePluginsGetCurrent(CorePluginType::Input, running))
        pluginFile = running.File;
    const bool mixed = CoreIsMixedInputPlugin(pluginFile);
    const auto savedTypes = CoreGetInputPlayerTypes(pluginFile);
    for (size_t i = 0; i < this->playerTypes.size(); ++i)
        this->playerTypes[i] = mixed ? static_cast<InputPluginType>(savedTypes[i]) : currentPlugin;
    this->raphnetPollingHealth.connection.cached = CoreRaphnetAutoUsesCache();
    this->raphnetPollingHealth.initialLatencyWarning = CoreHasRaphnetLatencyWarning();
    this->raphnetMeasurementTimer.start();
    if (!this->inGame) CorePauseRaphnetMonitoring(true);
    this->raphnetPorts = raphnet_player_ports();
    {
        const std::vector<int> gamecubePaks = CoreSettingsGetIntListValue(SettingsID::GCAInput_Paks);
        constexpr int rumble = static_cast<int>(CoreNetplayPak::Rumble);
        constexpr int none = static_cast<int>(CoreNetplayPak::None);
        for (size_t i = 0; i < this->gamecubePaks.size(); ++i)
            this->gamecubePaks[i] = i < gamecubePaks.size() && gamecubePaks[i] == rumble ? rumble : none;
    }
    this->raphnetPollingMode = raphnet_polling_mode_from_int(CoreSettingsGetIntValue(SettingsID::RaphnetInput_PollingMode));
    this->initialRaphnetPollingMode = this->raphnetPollingMode;
    this->gamecubeTriggerPromptShown = CoreSettingsGetBoolValue(SettingsID::GCAInput_TriggerModePromptShown);
    this->usbControllerMode = CoreSettingsGetIntValue(SettingsID::Input_ControllerMode);
    for (const auto& name : CoreSettingsGetStringListValue(SettingsID::Input_Profiles)) this->usbProfileNames.append(QString::fromStdString(name));
    for (const auto& name : CoreSettingsGetStringListValue(SettingsID::GCAInput_Profiles)) this->gamecubeProfileNames.append(QString::fromStdString(name));
    this->usbProfileNames.removeAll(QString());
    this->gamecubeProfileNames.removeAll(QString());
    this->setupUi();
    this->ensurePolished();
    for (auto* widget : this->findChildren<QWidget*>()) widget->ensurePolished();
    this->settingsLoaded = true;
    this->refreshDetection();
    this->sizeToContent(SizeFit::Initial);
    this->lastDeviceTopology = this->deviceTopology();
    this->deviceTimer->start();
    qApp->installEventFilter(this);
}

UnifiedInputDialog::~UnifiedInputDialog(void)
{
    qApp->removeEventFilter(this);
    this->closePreviewSource();
    if (!this->inGame) CorePauseRaphnetMonitoring(false);
    for (ControllerPage* page : this->controllerPages)
    {
        delete page;
    }
}

void UnifiedInputDialog::ShowPlayer(int player)
{
    this->tabWidget->setCurrentIndex(player);
}

UnifiedInputDialog::InputPluginType UnifiedInputDialog::GetSelectedPlugin(void) const
{
    return this->playerTypes[0];
}

bool UnifiedInputDialog::anyPlayerUses(InputPluginType type) const
{
    return std::find(this->playerTypes.begin(), this->playerTypes.end(), type) != this->playerTypes.end();
}

// The frame around a window: its title bar and borders. Known once the
// window is made; before that, about what Windows draws.
static QMargins window_frame(const QWidget* window)
{
    if (const QWindow* handle = window->windowHandle(); handle != nullptr && handle->handle() != nullptr)
    {
        const QMargins frame = handle->frameMargins();
        if (frame.top() > 0) return frame;
    }
    const int title = std::max(window->style()->pixelMetric(QStyle::PM_TitleBarHeight, nullptr, window), 32);
    return QMargins(8, title, 8, 8);
}

// The screen a window is on, or, not shown yet, the one it opens on: its parent's.
static QScreen* window_screen(const QWidget* window)
{
    if (window->isVisible() && window->windowHandle() != nullptr) return window->windowHandle()->screen();
    if (window->parentWidget() != nullptr) return window->parentWidget()->screen();
    return window->screen();
}

void UnifiedInputDialog::updateContentMinimumWidth(int maxWidth)
{
    // No sideways scrolling while the screen has room: as wide as the
    // content's least width beside the scroll bar.
    QWidget* content = this->settingsScrollArea->widget();
    const QMargins margins = this->layout()->contentsMargins();
    const int wanted = content->minimumSizeHint().width() + this->settingsScrollArea->verticalScrollBar()->sizeHint().width();
    this->settingsScrollArea->setMinimumWidth(std::min(wanted, std::max(maxWidth - margins.left() - margins.right(), 0)));
}

int UnifiedInputDialog::fittingHeight(int width) const
{
    // the window's height with all of its content in view at that width
    QWidget* content = this->settingsScrollArea->widget();
    const QMargins margins = this->layout()->contentsMargins();
    const int contentWidth = std::max(width - margins.left() - margins.right(), content->minimumSizeHint().width());
    const int contentHeight = content->hasHeightForWidth() ? content->heightForWidth(contentWidth) : content->sizeHint().height();
    return margins.top() + margins.bottom() + this->layout()->spacing() + this->buttonBox->sizeHint().height() +
        std::max(contentHeight, content->minimumSizeHint().height());
}

void UnifiedInputDialog::sizeToContent(SizeFit fit)
{
    const QRect area = window_screen(this)->availableGeometry();
    const QMargins frame = window_frame(this);
    const int maxWidth = std::max(area.width() - frame.left() - frame.right(), 0);
    const int maxHeight = std::max(area.height() - frame.top() - frame.bottom(), 0);
    this->updateContentMinimumWidth(maxWidth);
    this->layout()->activate();

    int width = this->width();
    int height = this->height();
    switch (fit)
    {
    case SizeFit::Initial:
        width = std::clamp(std::min(1100, area.width() - 40), std::min(this->minimumWidth(), maxWidth), maxWidth);
        height = std::min(this->fittingHeight(width), maxHeight);
        this->grownFromHeight = -1;
        break;
    case SizeFit::Grow:
    {
        const int wanted = std::min(this->fittingHeight(width), maxHeight);
        if (wanted > height)
        {
            this->grownFromHeight = height;
            this->grownToHeight = height = wanted;
        }
        break;
    }
    case SizeFit::Restore:
        // back to the height it had, unless the window was resized since
        if (this->grownFromHeight >= 0 && height == this->grownToHeight) height = this->grownFromHeight;
        this->grownFromHeight = -1;
        break;
    case SizeFit::Screen:
        break;
    }
    width = std::max(std::min(width, maxWidth), this->minimumWidth());
    height = std::max(std::min(height, maxHeight), this->minimumHeight());
    if (QSize(width, height) != this->size()) this->resize(width, height);
    if (!this->isVisible()) return; // placed when shown

    // all of it on its screen, frame and all
    const QSize outer(width + frame.left() + frame.right(), height + frame.top() + frame.bottom());
    const int x = std::max(area.left(), std::min(this->pos().x(), area.right() + 1 - outer.width()));
    const int y = std::max(area.top(), std::min(this->pos().y(), area.bottom() + 1 - outer.height()));
    if (QPoint(x, y) != this->pos()) this->move(x, y);
}

void UnifiedInputDialog::showEvent(QShowEvent* event)
{
    QDialog::showEvent(event);
    // the screen it opens on can be smaller than the one it was sized for
    if (!event->spontaneous()) this->sizeToContent(SizeFit::Screen);
}

void UnifiedInputDialog::setupUi(void)
{
    this->setWindowTitle(tr("Input Settings"));

    // Settings' margins and rhythm. The window can be smaller than its content
    // (a small screen, Advanced settings shown): the content scrolls, and the
    // buttons below it stay in view. On the right the window keeps 8px and the
    // content 8px of its own (16px, as on the left); a scroll bar, when there
    // is one, goes between the two.
    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(16, 16, 8, 12);
    mainLayout->setSpacing(10);

    this->settingsScrollArea = new QScrollArea(this);
    this->settingsScrollArea->setObjectName("inputSettingsScroll");
    this->settingsScrollArea->setFrameShape(QFrame::NoFrame);
    this->settingsScrollArea->setWidgetResizable(true);
    this->settingsScrollArea->viewport()->setAutoFillBackground(false);
    auto* content = new QWidget(this->settingsScrollArea);
    content->setObjectName("inputSettingsContent");
    content->setAutoFillBackground(false);
    auto* contentLayout = new QVBoxLayout(content);
    contentLayout->setContentsMargins(0, 0, 8, 0);
    contentLayout->setSpacing(10);

    this->tabWidget = new QTabWidget(content);
    this->tabWidget->setObjectName("players");
    for (int i = 0; i < 4; i++)
    {
        QWidget* pageWidget = this->createControllerPage(i);
        // The page layout sets the content's minimum size: the scroll area
        // keeps the content at least that big and scrolls the rest.
        pageWidget->setAutoFillBackground(false);
        this->tabWidget->addTab(pageWidget, tr("Player %1").arg(i + 1));
    }
    contentLayout->addWidget(this->tabWidget, 1);

    this->raphnetSummaryLabel = new QLabel(content);
    this->raphnetSummaryLabel->setObjectName("raphnetSummary");
    this->raphnetSummaryLabel->setWordWrap(true);
    this->raphnetSummaryLabel->setProperty("role", "muted");
    contentLayout->addWidget(this->raphnetSummaryLabel);

    this->debugDevicesCheckBox = new QCheckBox(tr("Device details and troubleshooting"), content);
    this->debugDevicesCheckBox->setObjectName("advancedInputSettings");
    contentLayout->addWidget(this->debugDevicesCheckBox);

    this->detectedDevicesGroupBox = new QGroupBox(tr("Device details"), content);
    auto* detectedLayout = new QVBoxLayout(this->detectedDevicesGroupBox);
    detectedLayout->setContentsMargins(8, 8, 8, 8);
    this->detectedDevicesPlainTextEdit = new QPlainTextEdit(this->detectedDevicesGroupBox);
    this->detectedDevicesPlainTextEdit->setReadOnly(true);
    this->detectedDevicesPlainTextEdit->setLineWrapMode(QPlainTextEdit::NoWrap);
    this->detectedDevicesPlainTextEdit->setMaximumHeight(88);
    detectedLayout->addWidget(this->detectedDevicesPlainTextEdit);
    this->raphnetTimingLabel = new QLabel(this->detectedDevicesGroupBox);
    this->raphnetTimingLabel->setObjectName("raphnetTiming");
    this->raphnetTimingLabel->setWordWrap(true);
    this->raphnetTimingLabel->setProperty("role", "muted");
    detectedLayout->addWidget(this->raphnetTimingLabel);
    this->raphnetPollingControls = new QWidget(this->detectedDevicesGroupBox);
    this->raphnetPollingControls->setObjectName("raphnetPollingControls");
    auto* pollingLayout = new QFormLayout(this->raphnetPollingControls);
    pollingLayout->setContentsMargins(0, 0, 0, 0);
    this->raphnetPollingModeComboBox = new QComboBox(this->raphnetPollingControls);
    this->raphnetPollingModeComboBox->setObjectName("raphnetPollingMode");
    this->raphnetPollingModeComboBox->addItem(tr("Automatic (Recommended)"), RAPHNET_POLLING_AUTOMATIC);
    this->raphnetPollingModeComboBox->addItem(tr("Cached"), RAPHNET_POLLING_CACHED);
    this->raphnetPollingModeComboBox->addItem(tr("Default"), RAPHNET_POLLING_DIRECT);
    this->raphnetPollingModeComboBox->setCurrentIndex(this->raphnetPollingModeComboBox->findData(this->raphnetPollingMode));
    pollingLayout->addRow(tr("Polling mode:"), this->raphnetPollingModeComboBox);
    detectedLayout->addWidget(this->raphnetPollingControls);
    connect(this->raphnetPollingModeComboBox, &QComboBox::currentIndexChanged,
        this, &UnifiedInputDialog::selectRaphnetPollingMode);
    this->detectedDevicesGroupBox->setVisible(false);
    contentLayout->addWidget(this->detectedDevicesGroupBox);
    this->settingsScrollArea->setWidget(content);
    mainLayout->addWidget(this->settingsScrollArea, 1);

    this->buttonBox = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::RestoreDefaults, this);
    // in line with the content, not under the scroll bar
    this->buttonBox->setContentsMargins(0, 0, 8, 0);
    if (QPushButton* okButton = this->buttonBox->button(QDialogButtonBox::Ok))
    {
        okButton->setText(tr("Save and Close"));
        okButton->setDefault(true);
    }
    // a plain button beside the primary one, as Settings' Reset page
    this->buttonBox->button(QDialogButtonBox::RestoreDefaults)->setAutoDefault(false);
    // as tall as every other button in this dialog (Options and Hotkeys, the
    // profile's +), not the app's 34, so the dialog stays as short
    for (QAbstractButton* button : this->buttonBox->buttons())
        button->setFixedHeight(30);
    mainLayout->addWidget(this->buttonBox);

    this->pollTimer = new QTimer(this);
    this->pollTimer->setInterval(16);
    this->deviceTimer = new QTimer(this);
    this->deviceTimer->setObjectName("deviceDetectionTimer");
    this->deviceTimer->setInterval(2000);
    connect(this->deviceTimer, &QTimer::timeout, this, [this]()
    {
        const QStringList topology = this->deviceTopology();
        if (topology != this->lastDeviceTopology)
        {
            this->lastDeviceTopology = topology;
            if (!this->raphnetMeasurementDevice.isEmpty() &&
                !topology.contains(QStringLiteral("hid:%1").arg(this->raphnetMeasurementDevice)))
            {
                this->raphnetPollingHealth.reset();
                this->raphnetMeasurementDevice.clear();
            }
            this->refreshDetection();
        }
        else if (this->previewBackend == PreviewBackend::None && this->listeningPageIndex < 0)
        {
            this->openPreviewSource();
        }
    });

    connect(this->debugDevicesCheckBox, &QCheckBox::toggled, this, [this](bool checked)
    {
        this->detectedDevicesGroupBox->setVisible(checked);
        // taller for it, as far as the screen has room; then it scrolls
        this->sizeToContent(checked ? SizeFit::Grow : SizeFit::Restore);
        // where it is, once laid out, when there was no room for all of it
        if (checked)
            QTimer::singleShot(0, this, [this]()
                { this->settingsScrollArea->ensureWidgetVisible(this->detectedDevicesGroupBox, 0, 0); });
    });
    connect(this->pollTimer, &QTimer::timeout, this, &UnifiedInputDialog::pollPreview);
    connect(this->tabWidget, &QTabWidget::currentChanged, this, [this](int pageIndex)
    {
        this->stopListeningForBinding(true);
        this->rememberProfile(this->previousPageIndex);
        this->previousPageIndex = pageIndex;
        this->updatePagePortControls(pageIndex);
        this->updatePageBindingButtons(pageIndex);
        this->openPreviewSource();
    });
    connect(this->buttonBox, &QDialogButtonBox::accepted, this, [this]()
    {
        // Recheck if measurements arrived after the user selected direct mode.
        if (this->anyPlayerUses(InputPluginType::Raphnet) &&
            this->raphnetPollingMode == RAPHNET_POLLING_DIRECT &&
            this->raphnetPollingMode != this->initialRaphnetPollingMode &&
            !this->confirmRaphnetDirectPolling()) return;
        this->saveAllSettings();
        this->accept();
    });
    connect(this->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(this->buttonBox->button(QDialogButtonBox::RestoreDefaults), &QPushButton::clicked, this,
        &UnifiedInputDialog::restoreCurrentPageDefaults);

    // Colors come from the app theme (the warning notes are card="warn"), and
    // so does where a group's title sits (on its frame's top line, in line
    // with rows laid out 8px in, as the groups here are); this gives the
    // titles a heading's weight, lays the two outer group boxes flat, without
    // their titles, and draws the profile's Options and Hotkeys column (a
    // group box only for its title space, see createControllerPage) without
    // a frame. A group box's own font draws only its title: its rows keep
    // theirs.
    this->setStyleSheet(
        "QGroupBox { font-weight: 600; }"
        "QGroupBox[frameless=\"true\"] { border: 0; padding: 0; }"
        "QGroupBox[plainSurface=\"true\"] {"
        "  border: 0;"
        "  margin-top: 0;"
        "  padding: 0;"
        "}"
        "QGroupBox[plainSurface=\"true\"]::title {"
        "  height: 0;"
        "  color: transparent;"
        "}"
    );
}

QWidget* UnifiedInputDialog::createControllerPage(int playerIndex)
{
    auto* page = new ControllerPage();
    page->bindingButtons.resize(static_cast<int>(kBindingTargets.size()));
    page->clearButtons.resize(static_cast<int>(kBindingTargets.size()));
    page->usbBindings.resize(static_cast<int>(kBindingTargets.size()));
    page->gamecubeBindings.resize(static_cast<int>(kBindingTargets.size()));
    this->controllerPages.append(page);

    auto* root = new QWidget(this);
    auto* rootLayout = new QVBoxLayout(root);
    // Hidden tabs must not retain minimum sizes measured before backend-specific
    // controls were hidden. The dialog uses their current minimumSizeHint instead.
    rootLayout->setSizeConstraint(QLayout::SetNoConstraint);
    rootLayout->setContentsMargins(14, 14, 14, 12);
    rootLayout->setSpacing(10);

    auto* topLayout = new QHBoxLayout();
    page->portGroupBox = new QGroupBox(playerIndex == 0 ? tr("Controller") : tr("Player Port"), root);
    page->portGroupBox->setObjectName(QStringLiteral("controllerControls%1").arg(playerIndex));
    page->portGroupBox->setProperty("plainSurface", true);
    auto* portLayout = new QFormLayout(page->portGroupBox);
    portLayout->setContentsMargins(0, 0, 0, 0);
    // The rows above the bindings: semibold labels, and both fields one width
    // so the type and the device line up, on every tab alike: room for the
    // longest type, up to headerFieldMaxWidth. A longer device name ends in
    // "…" (its tip and the list show it whole).
    constexpr int headerFieldMaxWidth = 240;
    const auto headerLabel = [page](const QString& text)
    {
        auto* label = new QLabel(text, page->portGroupBox);
        QFont font = label->font();
        font.setWeight(QFont::DemiBold);
        label->setFont(font);
        return label;
    };

    // Each player has a type of their own. Player 1's takes along the players
    // who had the same one, as when there was one type for all four.
    page->backendComboBox = new ElidingComboBox(page->portGroupBox);
    page->backendComboBox->setObjectName(playerIndex == 0 ? QStringLiteral("controllerType") :
        QStringLiteral("controllerType%1").arg(playerIndex));
    const int headerFieldWidth = combo_width_for(page->backendComboBox,
        { backendName(InputPluginType::Raphnet), backendName(InputPluginType::Gamecube),
          backendName(InputPluginType::USB) },
        headerFieldMaxWidth);
    page->backendComboBox->setFixedWidth(headerFieldWidth);
    portLayout->addRow(headerLabel(tr("Controller type:")), page->backendComboBox);
    connect(page->backendComboBox, &QComboBox::activated, this, [this](int)
    {
        this->manualInputChoice = true;
    });
    connect(page->backendComboBox, &QComboBox::currentIndexChanged, this, [this, page, playerIndex](int)
    {
        if (page->backendComboBox->currentIndex() >= 0)
        {
            this->setPlayerType(playerIndex, static_cast<InputPluginType>(page->backendComboBox->currentData().toInt()));
        }
    });

    page->deviceComboBox = new ElidingComboBox(page->portGroupBox);
    new ClippedFieldToolTip(page->deviceComboBox);
    page->deviceComboBox->setObjectName(QStringLiteral("device%1").arg(playerIndex));
    page->deviceComboBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    page->deviceComboBox->setMinimumContentsLength(24);
    page->deviceComboBox->setFixedWidth(headerFieldWidth);
    page->pluggedInCheckBox = new QCheckBox(tr("Enable Port"), page->portGroupBox);
    page->pluggedInCheckBox->setObjectName(QStringLiteral("enablePort%1").arg(playerIndex));
    auto* deviceRowWidget = new QWidget(page->portGroupBox);
    auto* deviceRowLayout = new QHBoxLayout(deviceRowWidget);
    deviceRowLayout->setContentsMargins(0, 0, 0, 0);
    deviceRowLayout->setSpacing(12);
    deviceRowLayout->addWidget(page->deviceComboBox);
    deviceRowLayout->addWidget(page->pluggedInCheckBox);
    deviceRowLayout->addStretch(1);
    portLayout->addRow(headerLabel(playerIndex == 0 ? tr("Device / port:") : tr("Device:")), deviceRowWidget);
    // A GameCube controller has no pak of its own: the game sees the one
    // chosen here, offline and online.
    page->gamecubePakLabel = headerLabel(tr("Pak:"));
    page->gamecubePakComboBox = new QComboBox(page->portGroupBox);
    page->gamecubePakComboBox->setObjectName(QStringLiteral("gamecubePak%1").arg(playerIndex));
    page->gamecubePakComboBox->addItem(tr("None"), static_cast<int>(CoreNetplayPak::None));
    page->gamecubePakComboBox->addItem(tr("Rumble Pak"), static_cast<int>(CoreNetplayPak::Rumble));
    page->gamecubePakComboBox->setFixedWidth(headerFieldWidth);
    page->gamecubePakComboBox->setToolTip(tr("The game sees this pak in the controller, also in online matches. "
        "A Rumble Pak shakes the GameCube controller (the adapter's second USB plug powers it)."));
    page->gamecubePakComboBox->setCurrentIndex(std::max(0, page->gamecubePakComboBox->findData(
        this->gamecubePaks[static_cast<size_t>(playerIndex)])));
    portLayout->addRow(page->gamecubePakLabel, page->gamecubePakComboBox);
    connect(page->gamecubePakComboBox, &QComboBox::currentIndexChanged, this, [this, page, playerIndex](int)
    {
        this->gamecubePaks[static_cast<size_t>(playerIndex)] = page->gamecubePakComboBox->currentData().toInt();
    });
    page->mappingsGroupBox = new QGroupBox(tr("Controller bindings"), root);
    page->mappingsGroupBox->setProperty("plainSurface", true);
    // The profile in its frame (the list and new), and beside it what
    // a profile keeps besides the bindings: Options and Hotkeys stacked, as
    // tall as the frame, Options' top on its top line and Hotkeys' bottom on
    // its bottom line. The column is a group box drawn without a frame, so it
    // leaves the same title space above it as the profile's, whatever the
    // theme makes that; both are stretched to the taller one's height, and
    // the profile's row sits in the middle of its frame.
    page->profileControls = new QGroupBox(tr("Profile"), page->mappingsGroupBox);
    page->profileControls->setObjectName(QStringLiteral("profileBox%1").arg(playerIndex));
    auto* profileLayout = new QHBoxLayout(page->profileControls);
    profileLayout->setContentsMargins(8, 6, 8, 8);
    profileLayout->setSpacing(6);
    page->profileComboBox = new ProfileComboBox(page->profileControls);
    new ClippedFieldToolTip(page->profileComboBox);
    page->profileComboBox->setObjectName(QStringLiteral("profile%1").arg(playerIndex));
    page->profileComboBox->setMinimumContentsLength(16);
    page->profileComboBox->view()->setMinimumWidth(240); // a name beside its buttons
    page->profileComboBox->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    profileLayout->addWidget(page->profileComboBox, 1);
    auto* addProfile = new QPushButton(QIcon::fromTheme("add-line"), QString(), page->profileControls);
    addProfile->setObjectName(QStringLiteral("addProfile%1").arg(playerIndex));
    addProfile->setToolTip(tr("New profile from these settings"));
    addProfile->setAccessibleName(tr("New profile"));
    addProfile->setIconSize(QSize(20, 16));
    addProfile->setFixedSize(30, 30);
    addProfile->setAutoDefault(false);
    addProfile->setStyleSheet(QStringLiteral("padding: 0px;"));
    profileLayout->addWidget(addProfile);
    auto* profileActionsBox = new QGroupBox(page->mappingsGroupBox);
    profileActionsBox->setObjectName(QStringLiteral("profileActions%1").arg(playerIndex));
    profileActionsBox->setProperty("frameless", true);
    page->profileActions = profileActionsBox;
    auto* profileActionsLayout = new QVBoxLayout(profileActionsBox);
    profileActionsLayout->setContentsMargins(0, 0, 0, 0);
    profileActionsLayout->setSpacing(6);
    page->usbOptionsButton = new QPushButton(QIcon::fromTheme("settings-3-line"), tr("Options"), profileActionsBox);
    page->usbOptionsButton->setObjectName(QStringLiteral("usbOptions%1").arg(playerIndex));
    page->usbHotkeysButton = new QPushButton(QIcon::fromTheme("gamepad-line"), tr("Hotkeys"), profileActionsBox);
    page->usbHotkeysButton->setObjectName(QStringLiteral("usbHotkeys%1").arg(playerIndex));
    for (auto* button : {page->usbOptionsButton, page->usbHotkeysButton})
    {
        button->setIconSize(QSize(20, 16));
        button->setAutoDefault(false);
        button->setFixedHeight(30);
        button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    // one at the top and one at the bottom, should the frame be the taller
    profileActionsLayout->addWidget(page->usbOptionsButton);
    profileActionsLayout->addStretch(1);
    profileActionsLayout->addWidget(page->usbHotkeysButton);
    connect(page->profileComboBox, &QComboBox::activated, this, [this, playerIndex] { this->selectProfile(playerIndex); });
    connect(addProfile, &QPushButton::clicked, this, [this, playerIndex] { this->addProfile(playerIndex); });
    page->profileComboBox->nameError = [this, playerIndex](const QString& name, const QString& newName)
    {
        return this->profileNameError(this->typeOf(playerIndex) == InputPluginType::USB, newName, name);
    };
    page->profileComboBox->rename = [this, playerIndex](const QString& name, const QString& newName)
    {
        this->renameProfile(this->typeOf(playerIndex) == InputPluginType::USB, name, newName);
    };
    page->profileComboBox->remove = [this, playerIndex](const QString& name)
    {
        this->removeProfile(this->typeOf(playerIndex) == InputPluginType::USB, name);
    };
    connect(page->usbOptionsButton, &QPushButton::clicked, this, [this, playerIndex] { this->openUsbOptions(playerIndex); });
    connect(page->usbHotkeysButton, &QPushButton::clicked, this, [this, playerIndex] { this->openUsbHotkeys(playerIndex); });
    connect(page->deviceComboBox, &QComboBox::activated, this, [this, playerIndex](int)
    {
        this->manualInputChoice = true;
        this->offerRaphnetInputType(playerIndex);
    });
    connect(page->deviceComboBox, &QComboBox::currentIndexChanged, this, [this, playerIndex](int)
    {
        ControllerPage* page = this->controllerPages[playerIndex];
        const InputPluginType type = this->typeOf(playerIndex);
        if (this->settingsLoaded && type == InputPluginType::USB) page->usbDirty = true;
        const int value = page->deviceComboBox->currentData().toInt();
        if (type == InputPluginType::USB && value >= 0 && value < this->usbDevices.size())
            page->usbDevice = this->usbDevices[value];
        else if (type == InputPluginType::Gamecube)
            page->gamecubePort = std::clamp(value, 0, 3);
        else if (type == InputPluginType::Raphnet)
        {
            // Only this player's port changes: players may share one.
            this->raphnetPorts[static_cast<size_t>(playerIndex)] = std::clamp(value, 0, 3);
            this->updatePageDeviceChoices(playerIndex);
        }
        this->stopListeningForBinding(true);
        if (playerIndex == this->currentPageIndex())
        {
            this->openPreviewSource();
        }
        this->updateWarningLabel();
    });
    connect(page->pluggedInCheckBox, &QCheckBox::toggled, this, [this, page, playerIndex](bool checked)
    {
        if (this->typeOf(playerIndex) == InputPluginType::USB)
        {
            page->usbEnabled = checked;
            if (this->settingsLoaded) page->usbDirty = true;
        }
        if (this->typeOf(playerIndex) == InputPluginType::Gamecube) page->gamecubeEnabled = checked;
        this->updateWarningLabel();
        this->stopListeningForBinding(true);
        this->updatePagePortControls(playerIndex);
        this->openPreviewSource();
    });

    page->portGroupBox->setMaximumWidth(560);
    page->portGroupBox->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    topLayout->addWidget(page->portGroupBox, 0);
    // Match the controls when possible; allow wrapped/multiple warnings to fit.
    auto* messageArea = new ControllerMessageArea(root, playerIndex);
    page->messageArea = messageArea;
    page->messages = messageArea->Messages();
    topLayout->addWidget(messageArea, 1);
    rootLayout->addLayout(topLayout);
    // set the rows above apart from the bindings
    rootLayout->addSpacing(8);

    auto* mappingsLayout = new QGridLayout(page->mappingsGroupBox);
    mappingsLayout->setContentsMargins(0, 0, 0, 0);
    mappingsLayout->setVerticalSpacing(10);
    auto* leftColumn = new QVBoxLayout();
    leftColumn->setSpacing(10);
    auto* centerColumn = new QVBoxLayout();
    auto* rightColumn = new QVBoxLayout();
    rightColumn->setSpacing(10);

    auto* dpadGroup = new QGroupBox(tr("Digital Pad"), page->mappingsGroupBox);
    auto* dpadLayout = new QGridLayout(dpadGroup);
    for (int row = 0; row < static_cast<int>(kDpadBindingIndexes.size()); row++)
    {
        add_mapping_row(dpadLayout, page, row, kDpadBindingIndexes[static_cast<size_t>(row)], dpadGroup);
    }
    leftColumn->addWidget(dpadGroup);

    auto* analogGroup = new QGroupBox(tr("Analog Stick"), page->mappingsGroupBox);
    page->analogMappingsGroupBox = analogGroup;
    auto* analogLayout = new QGridLayout(analogGroup);
    for (int row = 0; row < static_cast<int>(kAnalogBindingIndexes.size()); row++)
    {
        add_mapping_row(analogLayout, page, row, kAnalogBindingIndexes[static_cast<size_t>(row)], analogGroup);
    }
    leftColumn->addWidget(analogGroup);
    leftColumn->addStretch();

    auto* controllerPanel = new ControllerPreviewPanel(page->mappingsGroupBox);
    controllerPanel->setObjectName(QStringLiteral("controllerPreview%1").arg(playerIndex));
    page->controllerImageWidget = controllerPanel->ControllerImage();

    auto* axisGroup = new QGroupBox(tr("Stick"), controllerPanel);
    axisGroup->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    axisGroup->setMaximumWidth(120);
    auto* axisLayout = new QGridLayout(axisGroup);
    axisLayout->setContentsMargins(8, 8, 8, 8);
    axisLayout->setHorizontalSpacing(8);
    axisLayout->setVerticalSpacing(4);
    page->axisXLabel = new QLabel(QStringLiteral("0"), axisGroup);
    page->axisYLabel = new QLabel(QStringLiteral("0"), axisGroup);
    page->axisXLabel->setMinimumWidth(24);
    page->axisYLabel->setMinimumWidth(24);
    axisLayout->addWidget(new QLabel(tr("X:"), axisGroup), 0, 0);
    axisLayout->addWidget(page->axisXLabel, 0, 1);
    axisLayout->addWidget(new QLabel(tr("Y:"), axisGroup), 1, 0);
    axisLayout->addWidget(page->axisYLabel, 1, 1);
    controllerPanel->SetOutputWidget(axisGroup);
    centerColumn->addWidget(controllerPanel, 1);

    auto* buttonGroup = new QGroupBox(tr("Buttons"), page->mappingsGroupBox);
    auto* buttonLayout = new QGridLayout(buttonGroup);
    for (int row = 0; row < static_cast<int>(kButtonBindingIndexes.size()); row++)
    {
        add_mapping_row(buttonLayout, page, row, kButtonBindingIndexes[static_cast<size_t>(row)], buttonGroup);
    }
    rightColumn->addWidget(buttonGroup);

    auto* cButtonGroup = new QGroupBox(tr("C Buttons"), page->mappingsGroupBox);
    auto* cButtonLayout = new QGridLayout(cButtonGroup);
    for (auto* layout : {dpadLayout, analogLayout, buttonLayout, cButtonLayout})
    {
        layout->setContentsMargins(8, 8, 8, 8);
        layout->setVerticalSpacing(4);
    }
    for (int row = 0; row < static_cast<int>(kCButtonBindingIndexes.size()); row++)
    {
        add_mapping_row(cButtonLayout, page, row, kCButtonBindingIndexes[static_cast<size_t>(row)], cButtonGroup);
    }
    rightColumn->addWidget(cButtonGroup);
    rightColumn->addStretch();
    // (no alignment: the frame and the column both take the row's height)
    auto* profileActions = new QHBoxLayout();
    profileActions->setSpacing(8);
    profileActions->addStretch();
    profileActions->addWidget(page->profileControls);
    profileActions->addWidget(page->profileActions);
    page->profileControls->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);
    page->profileActions->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Preferred);

    mappingsLayout->addLayout(leftColumn, 0, 0, 2, 1);
    // Let the preview use the full height. The compact footer occupies the
    // lower-right corner, where the controller artwork leaves empty space.
    mappingsLayout->addLayout(centerColumn, 0, 1, 2, 1);
    mappingsLayout->addLayout(rightColumn, 0, 2);
    mappingsLayout->addLayout(profileActions, 1, 1, 1, 2);
    mappingsLayout->setColumnStretch(0, 1);
    mappingsLayout->setColumnStretch(1, 2);
    mappingsLayout->setColumnStretch(2, 1);
    mappingsLayout->setRowStretch(0, 1);
    page->profileControls->raise();
    page->profileActions->raise();
    rootLayout->addWidget(page->mappingsGroupBox, 1);

    page->usbStickGroupBox = new QGroupBox(tr("Stick Settings"), page->mappingsGroupBox);
    page->usbStickGroupBox->setMaximumWidth(560);
    auto* usbStickLayout = new QGridLayout(page->usbStickGroupBox);
    usbStickLayout->setContentsMargins(8, 8, 8, 8);
    usbStickLayout->setHorizontalSpacing(8);
    usbStickLayout->setVerticalSpacing(4);
    usbStickLayout->setColumnStretch(1, 1);
    page->usbDeadzoneSlider = new QSlider(Qt::Horizontal, page->usbStickGroupBox);
    page->usbDeadzoneSlider->setObjectName(QStringLiteral("deadzone%1").arg(playerIndex));
    page->usbDeadzoneSlider->setRange(0, 100);
    page->usbDeadzoneSlider->setTickInterval(10);
    page->usbDeadzoneSlider->setTickPosition(QSlider::TicksBelow);
    page->usbRangeSlider = new UsbRangeSlider(Qt::Horizontal, page->usbStickGroupBox);
    page->usbRangeSlider->setObjectName(QStringLiteral("range%1").arg(playerIndex));
    page->usbRangeSlider->setRange(0, USB_STICK_RANGE_MAX);
    page->usbRangeSlider->setTickPosition(QSlider::TicksBelow);
    page->realN64RangeCheckBox = new QCheckBox(tr("Use real N64 stick range"), page->usbStickGroupBox);
    page->realN64RangeCheckBox->setObjectName(QStringLiteral("n64Range%1").arg(playerIndex));
    page->usbDeadzoneValueLabel = new QLabel(page->usbStickGroupBox);
    page->usbRangeValueLabel = new QLabel(page->usbStickGroupBox);
    // Leave enough travel for every axis unit and reserve the full readout width on both rows.
    const int handleWidth = page->usbRangeSlider->style()->pixelMetric(QStyle::PM_SliderLength, nullptr, page->usbRangeSlider);
    usbStickLayout->setColumnMinimumWidth(1, USB_STICK_RANGE_MAX + handleWidth);
    // The range reads as its share of the N64's maximum, with the axis value
    // the stick sends at full tilt after it in parentheses; right-aligned in a
    // column as wide as the widest ("100% (127)"), so it doesn't shift while
    // dragging.
    const auto maxReadout = tr("%1% %2").arg(100).arg(tr("(%1)").arg(USB_STICK_RANGE_MAX));
    usbStickLayout->setColumnMinimumWidth(2, page->usbRangeValueLabel->fontMetrics().horizontalAdvance(maxReadout) + 4);
    for (auto* label : {page->usbDeadzoneValueLabel, page->usbRangeValueLabel})
    {
        label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    }
    auto* deadzoneLabel = new QLabel(tr("Deadzone:"), page->usbStickGroupBox);
    auto* rangeLabel = new QLabel(tr("Range:"), page->usbStickGroupBox);
    const QString deadzoneTip = tr("How far from the center the stick must move before it counts,\n"
                                   "as a share of its full travel.");
    const QString rangeTip = tr("How far the stick reaches at full tilt.\n"
                                "A real N64 controller reaches about %1% (%2).")
                                 .arg(GetUsbStickRangePercent(USB_STICK_REAL_N64_RANGE)).arg(USB_STICK_REAL_N64_RANGE);
    for (QWidget* widget : std::initializer_list<QWidget*>{deadzoneLabel, page->usbDeadzoneSlider, page->usbDeadzoneValueLabel})
        widget->setToolTip(deadzoneTip);
    for (QWidget* widget : std::initializer_list<QWidget*>{rangeLabel, page->usbRangeSlider, page->usbRangeValueLabel})
        widget->setToolTip(rangeTip);
    usbStickLayout->addWidget(deadzoneLabel, 0, 0);
    usbStickLayout->addWidget(page->usbDeadzoneSlider, 0, 1);
    usbStickLayout->addWidget(page->usbDeadzoneValueLabel, 0, 2);
    usbStickLayout->addWidget(rangeLabel, 1, 0);
    usbStickLayout->addWidget(page->usbRangeSlider, 1, 1);
    usbStickLayout->addWidget(page->usbRangeValueLabel, 1, 2);
    usbStickLayout->addWidget(page->realN64RangeCheckBox, 2, 1, 1, 2);
    leftColumn->insertWidget(2, page->usbStickGroupBox, 0, Qt::AlignLeft);

    page->gamecubeStickGroupBox = new QGroupBox(tr("Stick Settings"), page->mappingsGroupBox);
    page->gamecubeStickGroupBox->setMaximumWidth(560);
    auto* gamecubeStickLayout = new QFormLayout(page->gamecubeStickGroupBox);
    gamecubeStickLayout->setContentsMargins(8, 8, 8, 8);
    page->gamecubeDeadzoneSlider = new QSlider(Qt::Horizontal, page->gamecubeStickGroupBox);
    page->gamecubeDeadzoneSlider->setObjectName(QStringLiteral("gamecubeDeadzone%1").arg(playerIndex));
    page->gamecubeDeadzoneSlider->setRange(0, 100);
    page->gamecubeSensitivitySlider = new QSlider(Qt::Horizontal, page->gamecubeStickGroupBox);
    page->gamecubeSensitivitySlider->setObjectName(QStringLiteral("gamecubeSensitivity%1").arg(playerIndex));
    page->gamecubeSensitivitySlider->setRange(0, 200);
    page->gamecubeDeadzoneValueLabel = new QLabel(page->gamecubeStickGroupBox);
    page->gamecubeSensitivityValueLabel = new QLabel(page->gamecubeStickGroupBox);
    gamecubeStickLayout->addRow(tr("Deadzone:"), create_slider_value_row(page->gamecubeStickGroupBox,
        page->gamecubeDeadzoneSlider, page->gamecubeDeadzoneValueLabel));
    gamecubeStickLayout->addRow(tr("Stick sensitivity:"), create_slider_value_row(page->gamecubeStickGroupBox,
        page->gamecubeSensitivitySlider, page->gamecubeSensitivityValueLabel));
    leftColumn->insertWidget(3, page->gamecubeStickGroupBox, 0, Qt::AlignLeft);

    page->gamecubeTriggerGroupBox = new QGroupBox(tr("Trigger Settings"), page->mappingsGroupBox);
    page->gamecubeTriggerGroupBox->setMaximumWidth(560);
    auto* gamecubeTriggerLayout = new QFormLayout(page->gamecubeTriggerGroupBox);
    gamecubeTriggerLayout->setContentsMargins(8, 8, 8, 8);
    auto* leftTriggerModeWidget = new QWidget(page->gamecubeTriggerGroupBox);
    auto* leftTriggerModeLayout = new QHBoxLayout(leftTriggerModeWidget);
    leftTriggerModeLayout->setContentsMargins(0, 0, 0, 0);
    leftTriggerModeLayout->setSpacing(12);
    page->gamecubeLeftTriggerDigitalRadioButton = new QRadioButton(tr("Digital"), leftTriggerModeWidget);
    page->gamecubeLeftTriggerAnalogRadioButton = new QRadioButton(tr("Analog"), leftTriggerModeWidget);
    page->gamecubeLeftTriggerDigitalRadioButton->setObjectName(QStringLiteral("leftTriggerDigital%1").arg(playerIndex));
    page->gamecubeLeftTriggerAnalogRadioButton->setObjectName(QStringLiteral("leftTriggerAnalog%1").arg(playerIndex));
    leftTriggerModeLayout->addWidget(page->gamecubeLeftTriggerDigitalRadioButton);
    leftTriggerModeLayout->addWidget(page->gamecubeLeftTriggerAnalogRadioButton);
    leftTriggerModeLayout->addStretch(1);

    auto* rightTriggerModeWidget = new QWidget(page->gamecubeTriggerGroupBox);
    auto* rightTriggerModeLayout = new QHBoxLayout(rightTriggerModeWidget);
    rightTriggerModeLayout->setContentsMargins(0, 0, 0, 0);
    rightTriggerModeLayout->setSpacing(12);
    page->gamecubeRightTriggerDigitalRadioButton = new QRadioButton(tr("Digital"), rightTriggerModeWidget);
    page->gamecubeRightTriggerAnalogRadioButton = new QRadioButton(tr("Analog"), rightTriggerModeWidget);
    page->gamecubeRightTriggerDigitalRadioButton->setObjectName(QStringLiteral("rightTriggerDigital%1").arg(playerIndex));
    page->gamecubeRightTriggerAnalogRadioButton->setObjectName(QStringLiteral("rightTriggerAnalog%1").arg(playerIndex));
    rightTriggerModeLayout->addWidget(page->gamecubeRightTriggerDigitalRadioButton);
    rightTriggerModeLayout->addWidget(page->gamecubeRightTriggerAnalogRadioButton);
    rightTriggerModeLayout->addStretch(1);

    page->gamecubeTriggerThresholdSlider = new QSlider(Qt::Horizontal, page->gamecubeTriggerGroupBox);
    page->gamecubeTriggerThresholdSlider->setObjectName(QStringLiteral("gamecubeTriggerThreshold%1").arg(playerIndex));
    page->gamecubeTriggerThresholdSlider->setRange(0, 100);
    page->gamecubeTriggerThresholdValueLabel = new QLabel(page->gamecubeTriggerGroupBox);
    gamecubeTriggerLayout->addRow(tr("L trigger:"), leftTriggerModeWidget);
    gamecubeTriggerLayout->addRow(tr("R trigger:"), rightTriggerModeWidget);
    gamecubeTriggerLayout->addRow(tr("Trigger threshold:"), create_slider_value_row(page->gamecubeTriggerGroupBox,
        page->gamecubeTriggerThresholdSlider, page->gamecubeTriggerThresholdValueLabel));
    leftColumn->insertWidget(4, page->gamecubeTriggerGroupBox, 0, Qt::AlignLeft);

    // Connection problems show as the app's warning note.
    auto* statusArea = new QWidget(root);
    auto* statusLayout = new QVBoxLayout(statusArea);
    statusLayout->setContentsMargins(0, 0, 0, 0);
    page->statusLabel = new QLabel(statusArea);
    page->statusLabel->setObjectName(QStringLiteral("controllerStatus%1").arg(playerIndex));
    page->statusLabel->setWordWrap(true);
    page->statusLabel->setProperty("card", "warn");
    page->statusLabel->setMargin(8);
    page->statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    page->statusLabel->setVisible(false);
    statusLayout->addWidget(page->statusLabel);
    statusLayout->addStretch(1);
    // Reserve room for connection messages before the asynchronous preview responds.
    // Keep the same space when the message clears or another player tab opens.
    statusArea->setMinimumHeight(page->statusLabel->fontMetrics().lineSpacing() * 3);
    leftColumn->insertWidget(5, statusArea);

    for (int i = 0; i < static_cast<int>(page->bindingButtons.size()); i++)
    {
        connect(page->bindingButtons[i], &QPushButton::clicked, this, [this, playerIndex, i]()
        {
            this->startListeningForBinding(playerIndex, i);
        });
        connect(page->clearButtons[i], &QPushButton::clicked, this, [this, playerIndex, i]()
        {
            this->clearBinding(playerIndex, i);
        });
    }

    auto updateSliders = [this, playerIndex](int)
    {
        if (this->settingsLoaded && this->typeOf(playerIndex) == InputPluginType::USB)
            this->controllerPages[playerIndex]->usbDirty = true;
        this->updateSliderLabels(playerIndex);
    };
    connect(page->usbDeadzoneSlider, &QSlider::valueChanged, this, updateSliders);
    connect(page->usbRangeSlider, &QSlider::valueChanged, this, updateSliders);
    connect(page->realN64RangeCheckBox, &QCheckBox::toggled, this, [this, playerIndex](bool checked)
    {
        ControllerPage* page = this->controllerPages[playerIndex];
        page->usbRangeSlider->setEnabled(!checked);
        if (this->settingsLoaded) page->usbDirty = true;
        if (checked) page->usbRangeSlider->setValue(USB_STICK_REAL_N64_RANGE);
        this->updateSliderLabels(playerIndex);
    });
    connect(page->gamecubeDeadzoneSlider, &QSlider::valueChanged, this, updateSliders);
    connect(page->gamecubeSensitivitySlider, &QSlider::valueChanged, this, updateSliders);
    connect(page->gamecubeTriggerThresholdSlider, &QSlider::valueChanged, this, updateSliders);
    connect(page->gamecubeLeftTriggerAnalogRadioButton, &QRadioButton::toggled, this, [this, playerIndex](bool checked)
    {
        this->setGamecubeTriggerAnalog(playerIndex, true, checked);
    });
    connect(page->gamecubeRightTriggerAnalogRadioButton, &QRadioButton::toggled, this, [this, playerIndex](bool checked)
    {
        this->setGamecubeTriggerAnalog(playerIndex, false, checked);
    });

    this->loadPageSettings(playerIndex);
    return root;
}

void UnifiedInputDialog::refreshDetection(void)
{
    this->stopListeningForBinding(true);
    this->closePreviewSource();
    this->keyboardState.clear();
    this->detectionReport = this->inGame ? InputDetectionReport{} : UnifiedInputDialog::ScanInputDevices();
    if (!this->inGame) this->raphnetChannels = FindRaphnetChannels();
    if (!this->inGame || this->anyPlayerUses(InputPluginType::USB)) this->refreshUsbDevices();

    if (this->detectedDevicesPlainTextEdit != nullptr)
    {
        this->detectedDevicesPlainTextEdit->setPlainText(this->detectionReport.lines.join(QStringLiteral("\n")));
    }

    this->updateAllPages();
    this->openPreviewSource();
}

QStringList UnifiedInputDialog::deviceTopology(void)
{
    if (this->inGame && !this->anyPlayerUses(InputPluginType::USB)) return {};

    // Enumerate identities without reopening the active preview or interrupting
    // its measurements. Only an actual device change requires a full refresh.
    QStringList devices;
    SDL_UpdateJoysticks();
    int count = 0;
    SDL_JoystickID* joysticks = SDL_GetJoysticks(&count);
    for (int i = 0; i < count; ++i)
        devices.append(QStringLiteral("sdl:%1").arg(joysticks[i]));
    SDL_free(joysticks);

    if (this->inGame)
    {
        devices.sort();
        return devices;
    }

    if (hid_init() == 0)
    {
        hid_device_info* adapters = hid_enumerate(kRaphnetVendorId, 0);
        for (auto* adapter = adapters; adapter != nullptr; adapter = adapter->next)
            if (find_raphnet_adapter(adapter->product_id, adapter->interface_number))
                devices.append(QStringLiteral("hid:%1").arg(QString::fromUtf8(adapter->path)));
        hid_free_enumeration(adapters);
        if (this->hidDevice == nullptr) hidapi_done();
    }

    libusb_context* context = nullptr;
    if (libusb_init(&context) == LIBUSB_SUCCESS)
    {
        libusb_device** adapters = nullptr;
        const ssize_t adapterCount = libusb_get_device_list(context, &adapters);
        for (ssize_t i = 0; i < adapterCount; ++i)
        {
            libusb_device_descriptor descriptor = {};
            if (libusb_get_device_descriptor(adapters[i], &descriptor) == LIBUSB_SUCCESS &&
                descriptor.idVendor == kGameCubeAdapterVendorId && descriptor.idProduct == kGameCubeAdapterProductId)
                devices.append(QStringLiteral("gca:%1:%2")
                    .arg(libusb_get_bus_number(adapters[i])).arg(libusb_get_device_address(adapters[i])));
        }
        if (adapters != nullptr) libusb_free_device_list(adapters, 1);
        libusb_exit(context);
    }
    devices.sort();
    return devices;
}

void UnifiedInputDialog::updateWarningLabel(void)
{
    for (int pageIndex = 0; pageIndex < this->controllerPages.size(); ++pageIndex)
    {
        auto* page = this->controllerPages[pageIndex];
        if (page->messages == nullptr) continue;
        QStringList warnings;
        const InputPluginType type = this->typeOf(pageIndex);

        if (type == InputPluginType::Raphnet && this->raphnetPollingHealth.shouldWarn())
            warnings.append(tr("Slow controller USB polling detected.\nTry another USB port directly on your computer, without a hub."));

        // This warning describes the adapter's physical mode, not the input type.
        if (this->detectionReport.foundUsbModeMayflash)
            warnings.append(tr("GameCube adapter is in USB mode.\nSet its switch to Wii U/NS (native) mode."));

        if (type == InputPluginType::Gamecube)
        {
            if (this->detectionReport.foundBlockedNativeGamecube)
                warnings.append(tr("Cannot access the native GameCube adapter.\nCheck its driver and close other apps using it."));
            if (pageIndex == this->currentPageIndex() && this->gamecubeSelectedPortMissingController)
                warnings.append(tr("No GameCube controller answered on the selected adapter port."));
        }

        if (type == InputPluginType::USB && page->deviceComboBox != nullptr)
        {
            const int deviceIndex = page->deviceComboBox->currentData().toInt();
            if (deviceIndex >= 0 && deviceIndex < this->usbDevices.size())
            {
                const auto& device = this->usbDevices[deviceIndex];
                if (device.connected && device.type == InputDeviceType::Joystick)
                {
                    if (usb_device_supports_raphnet_raw(device))
                        warnings.prepend(tr("Raphnet adapter selected as USB input.\nChoose N64 Controller (Raphnet) for better support."));
                }

                // A player who is on but has nothing bound can't play: say what to do.
                const bool on = pageIndex == 0 || page->usbEnabled;
                if (on && std::all_of(page->usbBindings.begin(), page->usbBindings.end(), binding_is_empty))
                    warnings.append(device.type == InputDeviceType::Keyboard ?
                        tr("No keys are set yet. Click a box, then press a key.") :
                        tr("No buttons are set yet. Click a box, then press a button."));
            }
        }

        // Players may share a port or controller; it's only pointed out.
        const QList<int> sharing = this->playersSharingSource(pageIndex);
        if (!sharing.isEmpty())
        {
            const QString players = player_numbers(sharing);
            const bool one = sharing.size() == 1;
            if (type == InputPluginType::Raphnet)
                warnings.append(one ? tr("Player %1 reads this adapter port too.").arg(players) :
                    tr("Players %1 read this adapter port too.").arg(players));
            else if (type == InputPluginType::Gamecube)
                warnings.append(one ? tr("Player %1 reads this GameCube port too.").arg(players) :
                    tr("Players %1 read this GameCube port too.").arg(players));
            else
                warnings.append(one ? tr("Player %1 uses this controller too.").arg(players) :
                    tr("Players %1 use this controller too.").arg(players));
        }

        const QString message = warnings.join(QStringLiteral("\n\n"));
        static_cast<ControllerMessageArea*>(page->messageArea)->SetMessages(message);
    }
}

void UnifiedInputDialog::offerRaphnetInputType(int pageIndex)
{
    if (this->inGame) return;
    if (this->typeOf(pageIndex) != InputPluginType::USB) return;
    const auto* page = this->controllerPages[pageIndex];
    const int index = page->deviceComboBox->currentData().toInt();
    if (index < 0 || index >= this->usbDevices.size()) return;
    const UsbDeviceChoice device = this->usbDevices[index];
    const bool supported = usb_device_supports_raphnet_raw(device);
    if (!device.connected || device.type != InputDeviceType::Joystick || !supported) return;

    const QString key = device.path.isEmpty() ?
        QStringLiteral("%1:%2:%3").arg(device.vendorId).arg(device.productId).arg(device.name) : device.path;
    if (this->raphnetUsbPrompts.contains(key)) return;
    this->raphnetUsbPrompts.insert(key);

    QMessageBox prompt(QMessageBox::Information, tr("Raphnet adapter detected"),
        tr("For this adapter, N64 Controller (Raphnet) is the recommended controller type. Switch to it now?"),
        QMessageBox::Yes | QMessageBox::No, this);
    prompt.setObjectName("raphnetUsbRecommendation");
    prompt.button(QMessageBox::Yes)->setText(tr("Use Raphnet"));
    prompt.button(QMessageBox::No)->setText(tr("Keep USB"));
    prompt.setDefaultButton(QMessageBox::Yes);
    if (prompt.exec() == QMessageBox::Yes) this->setPlayerType(pageIndex, InputPluginType::Raphnet);
}

void UnifiedInputDialog::refreshUsbDevices(void)
{
    this->usbDevices.clear();
    this->usbDevices.append(UsbDeviceChoice{});

    if (!SDL_WasInit(SDL_INIT_GAMEPAD) && !SDL_InitSubSystem(SDL_INIT_GAMEPAD))
    {
        return;
    }

    SDL_UpdateJoysticks();

    int joystickCount = 0;
    SDL_JoystickID* joysticks = SDL_GetJoysticks(&joystickCount);
    for (int i = 0; i < joystickCount; i++)
    {
        const SDL_JoystickID joystickId = joysticks[i];
        const bool isGamepad = SDL_IsGamepad(joystickId);
        const auto identity = ReadInputDeviceIdentity(joystickId);
        // Not offered, as the input plugin leaves it out: a joystick without
        // inputs, like a raphnet adapter's config interface beside its pad.
        if (!identity.hasInputs)
        {
            continue;
        }
        const uint16_t vendorId = isGamepad ? SDL_GetGamepadVendorForID(joystickId) : SDL_GetJoystickVendorForID(joystickId);
        const uint16_t productId = isGamepad ? SDL_GetGamepadProductForID(joystickId) : SDL_GetJoystickProductForID(joystickId);

        this->usbDevices.append({
            InputDeviceType::Joystick,
            joystickId,
            isGamepad,
            QString::fromStdString(identity.name),
            QString::fromStdString(identity.path),
            QString::fromStdString(identity.serial),
            vendorId,
            productId,
            true,
            QString::fromStdString(identity.guid)
        });
        auto& device = this->usbDevices.last();
        const int playerIndex = SDL_GetGamepadPlayerIndexForID(joystickId);
        device.displayName = usb_device_label(device, string_from_const_char(SDL_GetJoystickNameForID(joystickId)),
            playerIndex >= 0 ? playerIndex : i);
    }

    // Hardware names are not guaranteed to be unique (two identical pads, or the
    // two ports of a dual adapter). Number any remaining duplicates without
    // changing saved names, in path order rather than SDL's list order, so a dual
    // adapter's port 1 (interface 0) is "(1)" and the numbers stay put between runs.
    QHash<QString, QVector<int>> sameName;
    for (int i = 0; i < this->usbDevices.size(); ++i)
        if (this->usbDevices[i].type == InputDeviceType::Joystick) sameName[this->usbDevices[i].displayName].append(i);
    for (const QVector<int>& places : sameName)
    {
        if (places.size() < 2) continue;
        QVector<UsbDeviceChoice> devices;
        for (const int place : places) devices.append(this->usbDevices[place]);
        std::stable_sort(devices.begin(), devices.end(),
            [](const UsbDeviceChoice& a, const UsbDeviceChoice& b) { return a.path < b.path; });
        for (int k = 0; k < places.size(); ++k)
        {
            this->usbDevices[places[k]] = devices[k];
            this->usbDevices[places[k]].displayName += QStringLiteral(" (%1)").arg(k + 1);
        }
    }

    if (joysticks != nullptr)
    {
        SDL_free(joysticks);
    }

    // Keep disconnected selections visible instead of assigning a different controller.
    for (ControllerPage* page : this->controllerPages)
    {
        const UsbDeviceChoice& saved = page->usbDevice;
        if (saved.type == InputDeviceType::Automatic)
        {
            if (std::none_of(this->usbDevices.begin(), this->usbDevices.end(), [](const UsbDeviceChoice& device)
                { return device.type == InputDeviceType::Automatic; })) this->usbDevices.append(saved);
            continue;
        }
        if (saved.type != InputDeviceType::Joystick) continue;
        if (find_usb_device(saved, this->usbDevices) < 0)
        {
            UsbDeviceChoice missing = saved;
            missing.connected = false;
            missing.id = 0;
            this->usbDevices.append(missing);
        }
    }
}

void UnifiedInputDialog::updateAllPages(void)
{
    for (int i = 0; i < static_cast<int>(this->controllerPages.size()); i++)
    {
        this->updatePageMode(i);
    }
    this->updateWarningLabel();
    this->updateRaphnetDiagnostics();
    for (auto* layout : this->tabWidget->findChildren<QLayout*>()) layout->invalidate();
    this->tabWidget->updateGeometry();
    const QMargins frame = window_frame(this);
    this->updateContentMinimumWidth(window_screen(this)->availableGeometry().width() - frame.left() - frame.right());
    this->layout()->invalidate();
    this->layout()->activate();
}



QString UnifiedInputDialog::backendName(InputPluginType type)
{
    switch (type)
    {
    case InputPluginType::Raphnet:
        return tr("N64 Controller (Raphnet)");
    case InputPluginType::Gamecube:
        return tr("GameCube Controller (Native)");
    case InputPluginType::USB:
        break;
    }
    return tr("USB Controller / Keyboard");
}

void UnifiedInputDialog::updateBackendChoices(int pageIndex)
{
    QComboBox* comboBox = this->controllerPages[pageIndex]->backendComboBox;
    if (comboBox == nullptr)
    {
        return;
    }

    const InputPluginType type = this->typeOf(pageIndex);
    QSignalBlocker blocker(comboBox);
    comboBox->clear();

    // the adapters found, and the type the player has even if its adapter isn't
    if (this->detectionReport.foundRaphnet || type == InputPluginType::Raphnet)
    {
        comboBox->addItem(backendName(InputPluginType::Raphnet), static_cast<int>(InputPluginType::Raphnet));
    }
    if (this->detectionReport.foundNativeGamecube || type == InputPluginType::Gamecube)
    {
        comboBox->addItem(backendName(InputPluginType::Gamecube), static_cast<int>(InputPluginType::Gamecube));
    }
    if (!this->inGame || type == InputPluginType::USB)
    {
        comboBox->addItem(backendName(InputPluginType::USB), static_cast<int>(InputPluginType::USB));
    }

    const int targetIndex = comboBox->findData(static_cast<int>(type));
    comboBox->setCurrentIndex(targetIndex >= 0 ? targetIndex : 0);
    if (this->inGame)
    {
        comboBox->setEnabled(false);
        comboBox->setToolTip(tr("Controller type can be changed after the game ends."));
    }
    else if (pageIndex == 0)
    {
        comboBox->setToolTip(tr("Changing this also changes Players 2–4 who use the same type."));
    }
}

void UnifiedInputDialog::updatePageMode(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];

    this->updateBackendChoices(pageIndex);
    this->updatePageDeviceChoices(pageIndex);

    const bool usbMode = this->typeOf(pageIndex) == InputPluginType::USB;
    const bool gamecubeMode = this->typeOf(pageIndex) == InputPluginType::Gamecube;

    page->mappingsGroupBox->setVisible(true);
    page->profileControls->setVisible(usbMode || gamecubeMode);
    page->usbOptionsButton->setVisible(usbMode);
    page->usbHotkeysButton->setVisible(usbMode);
    page->profileActions->setVisible(usbMode);
    this->updateProfileChoices(pageIndex);
    page->usbStickGroupBox->setVisible(usbMode);
    page->gamecubeStickGroupBox->setVisible(gamecubeMode);
    page->gamecubeTriggerGroupBox->setVisible(gamecubeMode);
    // Native adapters have fixed stick axes; four disabled mapping rows add no controls.
    page->analogMappingsGroupBox->setVisible(!gamecubeMode);
    page->pluggedInCheckBox->setVisible(pageIndex > 0 && (usbMode || gamecubeMode));
    page->gamecubePakLabel->setVisible(gamecubeMode);
    page->gamecubePakComboBox->setVisible(gamecubeMode);
    QSignalBlocker enabledBlocker(page->pluggedInCheckBox);
    page->pluggedInCheckBox->setChecked(usbMode ? page->usbEnabled : page->gamecubeEnabled);

    if (usbMode)
    {
        page->portGroupBox->setTitle(pageIndex == 0 ? tr("Controller") : tr("Input Device"));
    }
    else if (gamecubeMode)
    {
        page->portGroupBox->setTitle(pageIndex == 0 ? tr("Controller") : tr("Adapter Port"));
    }
    else
    {
        page->portGroupBox->setTitle(pageIndex == 0 ? tr("Controller") : tr("Adapter Port"));
    }

    for (int i = 0; i < static_cast<int>(page->bindingButtons.size()); i++)
    {
        const bool analogBinding = kBindingTargets[static_cast<size_t>(i)].axisXDirection != 0 ||
            kBindingTargets[static_cast<size_t>(i)].axisYDirection != 0;
        const bool enabled = usbMode || (gamecubeMode && !analogBinding);
        page->bindingButtons[i]->setEnabled(enabled);
        page->clearButtons[i]->setEnabled(enabled);
    }

    this->updatePagePortControls(pageIndex);
    this->updatePageBindingButtons(pageIndex);
}

void UnifiedInputDialog::updatePagePortControls(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    const bool raphnetMode = this->typeOf(pageIndex) == InputPluginType::Raphnet;
    const bool enabled = pageIndex == 0 || raphnetMode || page->pluggedInCheckBox->isChecked();
    page->mappingsGroupBox->setEnabled(enabled);
    page->deviceComboBox->setEnabled(enabled);
    if (this->buttonBox && pageIndex == this->currentPageIndex())
        this->buttonBox->button(QDialogButtonBox::RestoreDefaults)->setEnabled(enabled);
    this->updateSliderLabels(pageIndex);
}

void UnifiedInputDialog::updatePageDeviceChoices(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    QSignalBlocker blocker(page->deviceComboBox);
    page->deviceComboBox->clear();
    if (this->typeOf(pageIndex) == InputPluginType::USB)
    {
        const int matchedDevice = find_usb_device(page->usbDevice, this->usbDevices);
        int selectedIndex = -1;
        for (int i = 0; i < this->usbDevices.size(); ++i)
        {
            const UsbDeviceChoice& device = this->usbDevices[i];
            const QString name = device.type == InputDeviceType::Keyboard ? tr("Keyboard") :
                (device.displayName.isEmpty() ? usb_device_label(device) : device.displayName);
            const QString text = device.connected ? name : tr("%1 (disconnected)").arg(name);
            page->deviceComboBox->addItem(text, i);
            if (device.type == InputDeviceType::Joystick && (device.vendorId != 0 || device.productId != 0))
            {
                const QString tip = tr("%1\nUSB %2").arg(text, format_usb_id(device.vendorId, device.productId));
                page->deviceComboBox->setItemData(page->deviceComboBox->count() - 1, tip, Qt::ToolTipRole);
            }
            if (i == matchedDevice)
                selectedIndex = page->deviceComboBox->count() - 1;
        }
        if (selectedIndex < 0) selectedIndex = 0;
        page->deviceComboBox->setCurrentIndex(selectedIndex);
        const int index = page->deviceComboBox->currentData().toInt();
        if (index >= 0 && index < this->usbDevices.size())
        {
            const QString serial = page->usbDevice.serial;
            page->usbDevice = this->usbDevices[index];
            if (page->usbDevice.serial.isEmpty()) page->usbDevice.serial = serial;
        }
        return;
    }

    if (this->typeOf(pageIndex) == InputPluginType::Gamecube)
    {
        for (int port = 0; port < 4; ++port)
            page->deviceComboBox->addItem(tr("Adapter port %1").arg(port + 1), port);
        page->deviceComboBox->setCurrentIndex(page->gamecubePort);
        return;
    }

    // Every port of every adapter; with none found, one adapter's single port.
    // A player whose port no adapter has keeps it, shown as disconnected.
    const int portCount = std::max(static_cast<int>(this->raphnetChannels.size()), 1);
    const int port = this->raphnetPorts[static_cast<size_t>(pageIndex)];
    for (int i = 0; i < portCount; ++i)
        page->deviceComboBox->addItem(RaphnetPortName(this->raphnetChannels, i), i);
    if (port >= portCount)
        page->deviceComboBox->addItem(tr("%1 (disconnected)").arg(RaphnetPortName(this->raphnetChannels, port)), port);
    page->deviceComboBox->setCurrentIndex(page->deviceComboBox->findData(port));
}

QString UnifiedInputDialog::RaphnetPortName(const QVector<RaphnetChannel>& channels, int port)
{
    if (port >= channels.size() || channels.last().adapter == 0)
        return tr("Adapter port %1").arg(port + 1);
    return tr("Adapter %1, port %2").arg(channels[port].adapter + 1).arg(channels[port].channel + 1);
}

// The other players of the same controller type reading the same adapter port,
// GameCube port or USB controller as this one, among those turned on. A shared
// keyboard or automatic choice isn't counted: players split those by keys or
// by order.
QList<int> UnifiedInputDialog::playersSharingSource(int pageIndex) const
{
    const InputPluginType type = this->typeOf(pageIndex);
    const auto on = [this, type](int i) {
        const ControllerPage* page = this->controllerPages[i];
        if (this->typeOf(i) != type) return false;
        if (type == InputPluginType::Raphnet) return true;
        return i == 0 || (type == InputPluginType::Gamecube ? page->gamecubeEnabled : page->usbEnabled);
    };
    const auto source = [this, type](int i) -> int {
        const ControllerPage* page = this->controllerPages[i];
        if (type == InputPluginType::Raphnet)
        {
            const int port = this->raphnetPorts[static_cast<size_t>(i)];
            return port < this->raphnetChannels.size() ? port : -1;
        }
        if (type == InputPluginType::Gamecube) return page->gamecubePort;
        return page->usbDevice.type == InputDeviceType::Joystick ? find_usb_device(page->usbDevice, this->usbDevices) : -1;
    };
    QList<int> players;
    if (!on(pageIndex) || source(pageIndex) < 0) return players;
    for (int i = 0; i < this->controllerPages.size(); ++i)
        if (i != pageIndex && on(i) && source(i) == source(pageIndex)) players.append(i);
    return players;
}

void UnifiedInputDialog::updatePageBindingButtons(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    const bool usbMode = this->typeOf(pageIndex) == InputPluginType::USB;
    const bool gamecubeMode = this->typeOf(pageIndex) == InputPluginType::Gamecube;

    for (int i = 0; i < static_cast<int>(page->bindingButtons.size()); i++)
    {
        if (this->listeningPageIndex == pageIndex && this->listeningBindingIndex == i)
        {
            page->bindingButtons[i]->setText(tr("Press input..."));
            continue;
        }

        if (usbMode)
        {
            page->bindingButtons[i]->setText(binding_text(page->usbBindings[i]));
        }
        else if (gamecubeMode && kBindingTargets[static_cast<size_t>(i)].hasGamecubeMapping)
        {
            page->bindingButtons[i]->setText(gc_input_to_string(static_cast<GCInput>(page->gamecubeBindings[i])));
        }
        else
        {
            page->bindingButtons[i]->setText(tr("Fixed"));
        }
    }

    // (the "no keys set" note follows the bindings)
    if (this->settingsLoaded) this->updateWarningLabel();
}

void UnifiedInputDialog::updateSliderLabels(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    if (page->usbDeadzoneValueLabel != nullptr && page->usbRangeValueLabel != nullptr)
    {
        page->usbDeadzoneValueLabel->setText(tr("%1%").arg(page->usbDeadzoneSlider->value()));
        const int range = page->usbRangeSlider->value();
        const int percent = GetUsbStickRangePercent(range);
        // the percentage, then the value sent in the app's muted text
        // (changeEvent redoes it for a new theme)
        QString value = tr("(%1)").arg(range);
        QString format = tr("%1% %2");
        auto* rangeLabel = page->usbRangeValueLabel;
        const bool enabled = rangeLabel->isEnabled();
        rangeLabel->setTextFormat(enabled ? Qt::RichText : Qt::PlainText);
        if (enabled)
        {
            const QColor muted = UserInterface::AppTheme::tokens().muted;
            value = QStringLiteral("<span style=\"color:%1\">%2</span>").arg(muted.name(), value.toHtmlEscaped());
            format = format.toHtmlEscaped();
        }
        rangeLabel->setText(format.arg(percent).arg(value));
    }

    if (page->gamecubeDeadzoneValueLabel != nullptr &&
        page->gamecubeSensitivityValueLabel != nullptr &&
        page->gamecubeTriggerThresholdValueLabel != nullptr)
    {
        page->gamecubeDeadzoneValueLabel->setText(tr("%1%").arg(page->gamecubeDeadzoneSlider->value()));
        page->gamecubeSensitivityValueLabel->setText(tr("%1%").arg(page->gamecubeSensitivitySlider->value()));
        page->gamecubeTriggerThresholdValueLabel->setText(tr("%1%").arg(page->gamecubeTriggerThresholdSlider->value()));
    }
}

void UnifiedInputDialog::setPlayerType(int pageIndex, InputPluginType type)
{
    if (this->inGame || this->typeOf(pageIndex) == type) return;
    this->stopListeningForBinding(true);
    this->rememberProfile(this->currentPageIndex());
    const InputPluginType previous = this->typeOf(pageIndex);
    for (int i = 0; i < this->controllerPages.size(); ++i)
    {
        if (i != pageIndex && !(pageIndex == 0 && this->typeOf(i) == previous)) continue;
        this->playerTypes[static_cast<size_t>(i)] = type;
    }
    if (pageIndex > 0) this->readyPlayerForType(pageIndex);
    this->updateAllPages();
    this->openPreviewSource();
}

// Player 2, 3 or 4 given a type of their own is to play with it: their port
// turns on, on an adapter port or GameCube port no other player of the type
// reads when theirs is taken or missing.
void UnifiedInputDialog::readyPlayerForType(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    const InputPluginType type = this->typeOf(pageIndex);
    const auto takenByOthers = [this, pageIndex, type](int port) {
        for (int i = 0; i < this->controllerPages.size(); ++i)
        {
            if (i == pageIndex || this->typeOf(i) != type) continue;
            const ControllerPage* other = this->controllerPages[i];
            if (type == InputPluginType::Raphnet && this->raphnetPorts[static_cast<size_t>(i)] == port) return true;
            if (type == InputPluginType::Gamecube && (i == 0 || other->gamecubeEnabled) && other->gamecubePort == port) return true;
        }
        return false;
    };
    const auto firstFree = [&takenByOthers](int count, int fallback) {
        for (int port = 0; port < count; ++port)
            if (!takenByOthers(port)) return port;
        return fallback;
    };

    if (type == InputPluginType::USB && !page->usbEnabled)
    {
        page->usbEnabled = true;
        page->usbDirty = true;
    }
    else if (type == InputPluginType::Gamecube && !page->gamecubeEnabled)
    {
        page->gamecubeEnabled = true;
        page->gamecubePort = firstFree(4, page->gamecubePort);
    }
    else if (type == InputPluginType::Raphnet && !this->raphnetChannels.isEmpty())
    {
        int& port = this->raphnetPorts[static_cast<size_t>(pageIndex)];
        if (port >= this->raphnetChannels.size() || takenByOthers(port))
            port = firstFree(static_cast<int>(this->raphnetChannels.size()), port);
    }
}

int UnifiedInputDialog::currentPageIndex(void) const
{
    if (this->tabWidget == nullptr || this->controllerPages.isEmpty())
    {
        return 0;
    }

    return std::clamp(this->tabWidget->currentIndex(), 0, static_cast<int>(this->controllerPages.size()) - 1);
}

UnifiedInputDialog::ProfileState UnifiedInputDialog::readProfile(bool usb, const std::string& section, int player)
{
    ProfileState state;
    const bool exists = CoreSettingsSectionExists(section);
    if (usb)
    {
        state.enabled = player == 0 || (exists && CoreSettingsGetBoolValue(SettingsID::Input_PluggedIn, section));
        state.deadzone = exists ? CoreSettingsGetIntValue(SettingsID::Input_Deadzone, section) :
            CoreSettingsGetDefaultIntValue(SettingsID::Input_Deadzone);
        state.range = exists ? LoadUsbStickRange(section) : USB_STICK_REAL_N64_RANGE;
        state.n64Range = !exists || CoreSettingsGetBoolValue(SettingsID::Input_RealN64Range, section);
        state.options.ControllerPak = exists ? CoreSettingsGetIntValue(SettingsID::Input_Pak, section) : int(N64ControllerPak::MemoryPak);
        state.options.GameboyRom = exists ? CoreSettingsGetStringValue(SettingsID::Input_GameboyRom, section) : "";
        state.options.GameboySave = exists ? CoreSettingsGetStringValue(SettingsID::Input_GameboySave, section) : "";
        state.options.FilterEventsForButtons = !exists || CoreSettingsGetBoolValue(SettingsID::Input_FilterEventsForButtons, section);
        state.options.FilterEventsForAxis = !exists || CoreSettingsGetBoolValue(SettingsID::Input_FilterEventsForAxis, section);
        for (const auto& target : kBindingTargets)
            state.bindings.append(exists ? load_usb_binding(target, section) : BindingValue{});
        // The settings enum stores every hotkey as a contiguous type/name/data/extra quartet.
        for (int id = int(SettingsID::Input_Hotkey_Shutdown_InputType); id <= int(SettingsID::Input_Hotkey_Fullscreen_InputType); id += 4)
        {
            UserInterface::HotkeySettingMapping hotkey{};
            hotkey.inputTypeSettingsId = SettingsID(id);
            hotkey.nameSettingsId = SettingsID(id + 1);
            hotkey.dataSettingsId = SettingsID(id + 2);
            hotkey.extraDataSettingsId = SettingsID(id + 3);
            if (exists)
            {
                hotkey.inputTypes = CoreSettingsGetIntListValue(hotkey.inputTypeSettingsId, section);
                hotkey.inputText = CoreSettingsGetStringListValue(hotkey.nameSettingsId, section);
                hotkey.inputData = CoreSettingsGetIntListValue(hotkey.dataSettingsId, section);
                hotkey.extraInputData = CoreSettingsGetIntListValue(hotkey.extraDataSettingsId, section);
            }
            state.hotkeys.append(hotkey);
        }
        if (exists)
        {
            const auto type = InputDeviceType(CoreSettingsGetIntValue(SettingsID::Input_DeviceType, section));
            if (type == InputDeviceType::Automatic || type == InputDeviceType::Joystick)
            {
                state.device.type = type;
                state.device.name = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Input_DeviceName, section));
                state.device.path = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Input_DevicePath, section));
                state.device.serial = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Input_DeviceSerial, section));
                state.device.guid = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Input_DeviceGUID, section));
            }
        }
    }
    else
    {
        const auto integer = [&](SettingsID id) { return exists ? CoreSettingsGetIntValue(id, section) : CoreSettingsGetIntValue(id); };
        const auto boolean = [&](SettingsID id) { return exists ? CoreSettingsGetBoolValue(id, section) : CoreSettingsGetBoolValue(id); };
        state.deadzone = integer(SettingsID::GCAInput_Deadzone);
        state.range = integer(SettingsID::GCAInput_Sensitivity);
        state.triggerThreshold = integer(SettingsID::GCAInput_TriggerTreshold);
        state.cButtonThreshold = integer(SettingsID::GCAInput_CButtonTreshold);
        state.leftAnalog = boolean(SettingsID::GCAInput_LeftTriggerAnalog);
        state.rightAnalog = boolean(SettingsID::GCAInput_RightTriggerAnalog);
        for (const auto& target : kBindingTargets)
            state.gamecubeBindings.append(target.hasGamecubeMapping ? integer(target.gamecubeMapping) : int(GCInput::None));
        apply_gamecube_trigger_mode(state.gamecubeBindings, true, state.leftAnalog);
        apply_gamecube_trigger_mode(state.gamecubeBindings, false, state.rightAnalog);
    }
    return state;
}

UnifiedInputDialog::ProfileState UnifiedInputDialog::captureProfile(int player, bool usb) const
{
    const auto* page = this->controllerPages[player];
    ProfileState state;
    if (usb)
    {
        state.bindings = page->usbBindings;
        state.device = page->usbDevice;
        state.enabled = player == 0 || page->usbEnabled;
        state.deadzone = page->usbDeadzoneSlider->value();
        state.range = page->usbRangeSlider->value();
        state.n64Range = page->realN64RangeCheckBox->isChecked();
        state.options = page->usbOptions;
        state.options.FilterEventsForButtons = page->usbFilterButtons;
        state.options.FilterEventsForAxis = page->usbFilterAxis;
        state.hotkeys = page->usbHotkeys;
    }
    else
    {
        state.gamecubeBindings = page->gamecubeBindings;
        state.deadzone = page->gamecubeDeadzoneSlider->value();
        state.range = page->gamecubeSensitivitySlider->value();
        state.triggerThreshold = page->gamecubeTriggerThresholdSlider->value();
        state.cButtonThreshold = page->gamecubeCButtonThreshold;
        state.leftAnalog = page->gamecubeLeftTriggerAnalogRadioButton->isChecked();
        state.rightAnalog = page->gamecubeRightTriggerAnalogRadioButton->isChecked();
    }
    return state;
}

void UnifiedInputDialog::applyProfile(int player, bool usb, const ProfileState& state)
{
    auto* page = this->controllerPages[player];
    if (usb)
    {
        QSignalBlocker deadzone(page->usbDeadzoneSlider), range(page->usbRangeSlider), n64(page->realN64RangeCheckBox);
        page->usbBindings = state.bindings;
        page->usbDevice = state.device;
        page->usbEnabled = player == 0 || state.enabled;
        page->usbDeadzoneSlider->setValue(state.deadzone);
        page->usbRangeSlider->setValue(state.n64Range ? USB_STICK_REAL_N64_RANGE : state.range);
        page->realN64RangeCheckBox->setChecked(state.n64Range);
        page->usbRangeSlider->setEnabled(!state.n64Range);
        page->usbOptions = state.options;
        page->usbFilterButtons = state.options.FilterEventsForButtons;
        page->usbFilterAxis = state.options.FilterEventsForAxis;
        page->usbHotkeys = state.hotkeys;
    }
    else
    {
        QSignalBlocker leftA(page->gamecubeLeftTriggerAnalogRadioButton), leftD(page->gamecubeLeftTriggerDigitalRadioButton);
        QSignalBlocker rightA(page->gamecubeRightTriggerAnalogRadioButton), rightD(page->gamecubeRightTriggerDigitalRadioButton);
        page->gamecubeBindings = state.gamecubeBindings;
        page->gamecubeDeadzoneSlider->setValue(state.deadzone);
        page->gamecubeSensitivitySlider->setValue(state.range);
        page->gamecubeTriggerThresholdSlider->setValue(state.triggerThreshold);
        page->gamecubeCButtonThreshold = state.cButtonThreshold;
        page->gamecubeLeftTriggerAnalogRadioButton->setChecked(state.leftAnalog);
        page->gamecubeLeftTriggerDigitalRadioButton->setChecked(!state.leftAnalog);
        page->gamecubeRightTriggerAnalogRadioButton->setChecked(state.rightAnalog);
        page->gamecubeRightTriggerDigitalRadioButton->setChecked(!state.rightAnalog);
    }
}

void UnifiedInputDialog::writeProfile(bool usb, const std::string& section, const ProfileState& state)
{
    if (usb)
    {
        CoreSettingsSetValue(SettingsID::Input_PluggedIn, section, state.enabled);
        CoreSettingsSetValue(SettingsID::Input_DeviceType, section, int(state.device.type));
        CoreSettingsSetValue(SettingsID::Input_DeviceName, section, state.device.name.toStdString());
        CoreSettingsSetValue(SettingsID::Input_DevicePath, section, state.device.path.toStdString());
        CoreSettingsSetValue(SettingsID::Input_DeviceSerial, section, state.device.serial.toStdString());
        CoreSettingsSetValue(SettingsID::Input_DeviceGUID, section, state.device.guid.toStdString());
        CoreSettingsSetValue(SettingsID::Input_Deadzone, section, state.deadzone);
        CoreSettingsSetValue(SettingsID::Input_AxisRange, section, state.n64Range ? USB_STICK_REAL_N64_RANGE : state.range);
        CoreSettingsSetValue(SettingsID::Input_RealN64Range, section, state.n64Range);
        CoreSettingsSetValue(SettingsID::Input_Pak, section, state.options.ControllerPak);
        CoreSettingsSetValue(SettingsID::Input_GameboyRom, section, state.options.GameboyRom);
        CoreSettingsSetValue(SettingsID::Input_GameboySave, section, state.options.GameboySave);
        CoreSettingsSetValue(SettingsID::Input_FilterEventsForButtons, section, state.options.FilterEventsForButtons);
        CoreSettingsSetValue(SettingsID::Input_FilterEventsForAxis, section, state.options.FilterEventsForAxis);
        for (int i = 0; i < state.bindings.size(); ++i)
        {
            const auto& target = kBindingTargets[size_t(i)];
            const auto& binding = state.bindings[i];
            CoreSettingsSetValue(target.usbInputType, section, to_std_vector(binding.types));
            CoreSettingsSetValue(target.usbName, section, to_std_string_vector(binding.text));
            CoreSettingsSetValue(target.usbData, section, to_std_vector(binding.data));
            CoreSettingsSetValue(target.usbExtraData, section, to_std_vector(binding.extraData));
        }
        for (const auto& hotkey : state.hotkeys)
        {
            CoreSettingsSetValue(hotkey.inputTypeSettingsId, section, hotkey.inputTypes);
            CoreSettingsSetValue(hotkey.nameSettingsId, section, hotkey.inputText);
            CoreSettingsSetValue(hotkey.dataSettingsId, section, hotkey.inputData);
            CoreSettingsSetValue(hotkey.extraDataSettingsId, section, hotkey.extraInputData);
        }
    }
    else
    {
        CoreSettingsSetValue(SettingsID::GCAInput_Deadzone, section, state.deadzone);
        CoreSettingsSetValue(SettingsID::GCAInput_Sensitivity, section, state.range);
        CoreSettingsSetValue(SettingsID::GCAInput_TriggerTreshold, section, state.triggerThreshold);
        CoreSettingsSetValue(SettingsID::GCAInput_CButtonTreshold, section, state.cButtonThreshold);
        CoreSettingsSetValue(SettingsID::GCAInput_LeftTriggerAnalog, section, state.leftAnalog);
        CoreSettingsSetValue(SettingsID::GCAInput_RightTriggerAnalog, section, state.rightAnalog);
        for (int i = 0; i < state.gamecubeBindings.size(); ++i)
            if (kBindingTargets[size_t(i)].hasGamecubeMapping)
                CoreSettingsSetValue(kBindingTargets[size_t(i)].gamecubeMapping, section, state.gamecubeBindings[i]);
    }
}

void UnifiedInputDialog::rememberProfile(int player)
{
    if (this->typeOf(player) == InputPluginType::Raphnet) return;
    const bool usb = this->typeOf(player) == InputPluginType::USB;
    const auto* source = this->controllerPages[player];
    const auto section = usb ? source->usbSection : source->gamecubeSection;
    const auto state = this->captureProfile(player, usb);
    (usb ? this->usbProfileEdits : this->gamecubeProfileEdits)[section] = state;
    for (int i = 0; i < this->controllerPages.size(); ++i)
    {
        auto* page = this->controllerPages[i];
        if (i == player || (usb ? page->usbSection : page->gamecubeSection) != section) continue;
        this->applyProfile(i, usb, state);
        this->updatePageMode(i);
    }
}

void UnifiedInputDialog::updateProfileChoices(int player)
{
    auto* page = this->controllerPages[player];
    const bool usb = this->typeOf(player) == InputPluginType::USB;
    QList<ProfileComboBox::Profile> profiles;
    profiles.append({tr("Player %1 settings").arg(player + 1), QString::fromStdString(usb ? usb_profile_section(player) : GameCubePlayerSection(player)), QString()});
    if (usb && !page->usbGameSection.empty()) profiles.append({tr("Current game"), QString::fromStdString(page->usbGameSection), QString()});
    for (const auto& name : usb ? this->usbProfileNames : this->gamecubeProfileNames)
        profiles.append({name, QString::fromStdString(named_profile_section(usb, name)), name});
    QSignalBlocker blocker(page->profileComboBox);
    page->profileComboBox->setProfiles(profiles);
    page->profileComboBox->setCurrentIndex(page->profileComboBox->findData(QString::fromStdString(usb ? page->usbSection : page->gamecubeSection)));
}

void UnifiedInputDialog::selectProfile(int player)
{
    auto* page = this->controllerPages[player];
    const auto section = page->profileComboBox->currentData().toString().toStdString();
    const auto name = page->profileComboBox->currentData(Qt::UserRole + 1).toString();
    if (section.empty()) return;
    this->stopListeningForBinding(true);
    this->rememberProfile(player);
    const bool usb = this->typeOf(player) == InputPluginType::USB;
    auto& edits = usb ? this->usbProfileEdits : this->gamecubeProfileEdits;
    const auto previous = this->captureProfile(player, usb);
    (usb ? page->usbSection : page->gamecubeSection) = section;
    (usb ? page->usbProfileName : page->gamecubeProfileName) = name;
    if (usb && section != page->usbGameSection) page->usbFallbackProfileName = name;
    this->applyProfile(player, usb, edits.find(section) != edits.end() ? edits.at(section) :
        usb && section == page->usbGameSection && !CoreSettingsSectionExists(section) ? previous : this->readProfile(usb, section, player));
    this->manualInputChoice = true;
    this->refreshUsbDevices();
    this->updatePageMode(player);
    this->openPreviewSource();
}

void UnifiedInputDialog::addProfile(int player)
{
    this->stopListeningForBinding(true);
    const QString name = QInputDialog::getText(this, tr("New Profile"), tr("Profile name:")).trimmed();
    if (name.isEmpty()) return;
    const bool usb = this->typeOf(player) == InputPluginType::USB;
    auto& names = usb ? this->usbProfileNames : this->gamecubeProfileNames;
    if (const QString error = this->profileNameError(usb, name); !error.isEmpty())
    {
        QMessageBox::warning(this, tr("Profile name"), error);
        return;
    }
    this->rememberProfile(player);
    auto* page = this->controllerPages[player];
    const auto section = named_profile_section(usb, name);
    (usb ? this->usbProfileEdits : this->gamecubeProfileEdits)[section] = this->captureProfile(player, usb);
    (usb ? this->removedUsbProfiles : this->removedGamecubeProfiles).remove(name);
    names.append(name);
    (usb ? page->usbSection : page->gamecubeSection) = section;
    (usb ? page->usbProfileName : page->gamecubeProfileName) = name;
    if (usb) page->usbFallbackProfileName = name;
    this->manualInputChoice = true;
    for (int i = 0; i < this->controllerPages.size(); ++i) this->updateProfileChoices(i);
}

QString UnifiedInputDialog::profileNameError(bool usb, const QString& newName, const QString& name) const
{
    if (newName.isEmpty()) return tr("Give the profile a name.");
    // Not told apart by case: the settings file's sections, with these in their names, aren't.
    bool valid = !newName.contains(QRegularExpression(QStringLiteral("[;\\[\\]\"\\n\\r]")));
    for (const auto& other : usb ? this->usbProfileNames : this->gamecubeProfileNames)
        valid = valid && (other == name || other.compare(newName, Qt::CaseInsensitive) != 0);
    return valid ? QString() : tr("Use a unique name without quotes, semicolons, brackets, or line breaks.");
}

void UnifiedInputDialog::renameProfile(bool usb, const QString& name, const QString& newName)
{
    auto& names = usb ? this->usbProfileNames : this->gamecubeProfileNames;
    const auto index = names.indexOf(name);
    if (index < 0) return;
    this->stopListeningForBinding(true);
    this->rememberProfile(this->currentPageIndex());
    // The profile's section has its name in it, so it moves to another one.
    const auto oldSection = named_profile_section(usb, name);
    const auto section = named_profile_section(usb, newName);
    auto& edits = usb ? this->usbProfileEdits : this->gamecubeProfileEdits;
    auto edit = edits.extract(oldSection);
    // (read as no player's: player 1's are always enabled)
    edits[section] = edit.empty() ? this->readProfile(usb, oldSection, -1) : edit.mapped();
    auto& removed = usb ? this->removedUsbProfiles : this->removedGamecubeProfiles;
    removed.insert(name);
    removed.remove(newName);
    names[index] = newName;
    for (int i = 0; i < this->controllerPages.size(); ++i)
    {
        auto* page = this->controllerPages[i];
        if (usb && page->usbFallbackProfileName == name) page->usbFallbackProfileName = newName;
        auto& profileName = usb ? page->usbProfileName : page->gamecubeProfileName;
        if (profileName == name)
        {
            profileName = newName;
            (usb ? page->usbSection : page->gamecubeSection) = section;
        }
        this->updateProfileChoices(i);
    }
    this->manualInputChoice = true;
}

void UnifiedInputDialog::removeProfile(bool usb, const QString& name)
{
    this->stopListeningForBinding(true);
    (usb ? this->usbProfileEdits : this->gamecubeProfileEdits).erase(named_profile_section(usb, name));
    (usb ? this->usbProfileNames : this->gamecubeProfileNames).removeAll(name);
    (usb ? this->removedUsbProfiles : this->removedGamecubeProfiles).insert(name);
    auto& edits = usb ? this->usbProfileEdits : this->gamecubeProfileEdits;
    for (int i = 0; i < this->controllerPages.size(); ++i)
    {
        auto* other = this->controllerPages[i];
        if (usb && other->usbFallbackProfileName == name) other->usbFallbackProfileName.clear();
        if ((usb ? other->usbProfileName : other->gamecubeProfileName) == name)
        {
            const auto base = usb ? usb_profile_section(i) : GameCubePlayerSection(i);
            (usb ? other->usbSection : other->gamecubeSection) = base;
            (usb ? other->usbProfileName : other->gamecubeProfileName).clear();
            this->applyProfile(i, usb, edits.find(base) != edits.end() ? edits.at(base) : this->readProfile(usb, base, i));
        }
        this->updatePageMode(i);
    }
    this->manualInputChoice = true;
    this->openPreviewSource();
}

void UnifiedInputDialog::openUsbOptions(int player)
{
    this->stopListeningForBinding(true);
    auto* page = this->controllerPages[player];
    auto options = page->usbOptions;
    options.ControllerMode = this->usbControllerMode;
    this->deviceTimer->stop();
    UserInterface::OptionsDialog dialog(this, options, this->sdlJoystick, this->sdlGamepad, false);
    dialog.setObjectName("usbOptionsDialog");
    if (dialog.exec() == QDialog::Accepted)
    {
        page->usbOptions = dialog.GetSettings();
        page->usbFilterButtons = page->usbOptions.FilterEventsForButtons;
        page->usbFilterAxis = page->usbOptions.FilterEventsForAxis;
        this->usbControllerMode = page->usbOptions.ControllerMode;
        page->usbDirty = true;
        this->openPreviewSource();
    }
    this->deviceTimer->start();
}

void UnifiedInputDialog::openUsbHotkeys(int player)
{
    this->stopListeningForBinding(true);
    auto* page = this->controllerPages[player];
    this->deviceTimer->stop();
    UserInterface::HotkeysDialog dialog(this, page->usbHotkeys, this->sdlJoystick ? SDL_GetJoystickID(this->sdlJoystick) : 0,
        this->sdlGamepad, page->usbFilterButtons);
    dialog.setObjectName("usbHotkeysDialog");
    this->currentHotkeysDialog = &dialog;
    if (dialog.exec() == QDialog::Accepted)
    {
        page->usbHotkeys = dialog.GetSettingMappings();
        page->usbDirty = true;
    }
    this->currentHotkeysDialog = nullptr;
    this->deviceTimer->start();
}

void UnifiedInputDialog::assignUsbBinding(int player, int bindingIndex, const BindingValue& value)
{
    auto* page = this->controllerPages[player];
    for (int i = 0; i < page->usbBindings.size(); ++i)
    {
        if (i == bindingIndex)
        {
            continue;
        }
        auto& binding = page->usbBindings[i];
        for (int j = binding.types.size() - 1; j >= 0; --j)
        {
            for (int k = 0; k < value.types.size(); ++k)
            {
                if (binding.types[j] == value.types[k] && binding.data[j] == value.data[k] && binding.extraData[j] == value.extraData[k])
                {
                    binding.types.removeAt(j);
                    binding.data.removeAt(j);
                    binding.extraData.removeAt(j);
                    binding.text.removeAt(j);
                    break;
                }
            }
        }
    }
    page->usbBindings[bindingIndex] = value;
    page->usbDirty = true;
}

void UnifiedInputDialog::assignGamecubeBinding(int player, int bindingIndex, int input)
{
    auto* page = this->controllerPages[player];
    for (int i = 0; i < page->gamecubeBindings.size(); ++i)
    {
        if (i != bindingIndex && page->gamecubeBindings[i] == input)
        {
            page->gamecubeBindings[i] = static_cast<int>(GCInput::None);
        }
    }
    page->gamecubeBindings[bindingIndex] = input;
}

void UnifiedInputDialog::loadPageSettings(int pageIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    page->usbSection = usb_effective_section(pageIndex);
    if (this->inGame)
    {
        CoreRomSettings romSettings;
        if (CoreGetCurrentRomSettings(romSettings) && !romSettings.MD5.empty())
        {
            const std::string gameSection = usb_profile_section(pageIndex) + " Game " + romSettings.MD5;
            page->usbGameSection = gameSection;
            if (CoreSettingsSectionExists(gameSection) &&
                (!CoreSettingsKeyExists(gameSection, "UseGameProfile") ||
                 CoreSettingsGetBoolValue(SettingsID::Input_UseGameProfile, gameSection)))
                page->usbSection = gameSection;
        }
    }
    const auto usbBase = usb_profile_section(pageIndex);
    page->usbFallbackProfileName = CoreSettingsSectionExists(usbBase) ?
        QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Input_UseProfile, usbBase)) : QString();
    page->usbProfileName = page->usbSection == usbBase || page->usbSection == page->usbGameSection ? QString() :
        QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Input_UseProfile, usbBase));
    page->gamecubeSection = GameCubeEffectiveSection(pageIndex);
    page->gamecubeProfileName = page->gamecubeSection == GameCubePlayerSection(pageIndex) ? QString() :
        QString::fromStdString(CoreSettingsGetStringValue(SettingsID::GCAInput_UseProfile, GameCubePlayerSection(pageIndex)));
    this->applyProfile(pageIndex, true, this->readProfile(true, page->usbSection, pageIndex));
    this->applyProfile(pageIndex, false, this->readProfile(false, page->gamecubeSection, pageIndex));
    const std::array<SettingsID, 4> portSettings = {{
        SettingsID::GCAInput_Port1Enabled, SettingsID::GCAInput_Port2Enabled,
        SettingsID::GCAInput_Port3Enabled, SettingsID::GCAInput_Port4Enabled
    }};
    std::array<bool, 4> enabledPorts{};
    for (size_t port = 0; port < enabledPorts.size(); ++port)
        enabledPorts[port] = CoreSettingsGetBoolValue(portSettings[port]);
    const auto ports = ResolveGameCubeControllerPorts(
        CoreSettingsGetIntListValue(SettingsID::GCAInput_ControllerPorts), enabledPorts);
    page->gamecubeEnabled = ports[static_cast<size_t>(pageIndex)] >= 0;
    page->gamecubePort = page->gamecubeEnabled ? std::clamp(ports[static_cast<size_t>(pageIndex)], 0, 3) : pageIndex;
    if (pageIndex == 0) page->gamecubeEnabled = true;

    this->updatePageBindingButtons(pageIndex);
    this->updateSliderLabels(pageIndex);
}

void UnifiedInputDialog::saveAllSettings(void)
{
    this->rememberProfile(this->currentPageIndex());
    // Each player's settings for their own controller type.
    for (int i = 0; i < this->controllerPages.size(); ++i)
    {
        if (this->typeOf(i) == InputPluginType::Raphnet) continue;
        const bool usb = this->typeOf(i) == InputPluginType::USB;
        const auto* page = this->controllerPages[i];
        (usb ? this->usbProfileEdits : this->gamecubeProfileEdits)[usb ? page->usbSection : page->gamecubeSection] = this->captureProfile(i, usb);
    }
    // First: a renamed profile's section may differ from its old one only in
    // case, which is the same one to the settings file.
    for (const auto& name : this->removedUsbProfiles) CoreSettingsDeleteSection(named_profile_section(true, name));
    for (const auto& name : this->removedGamecubeProfiles) CoreSettingsDeleteSection(named_profile_section(false, name));
    for (const auto& [section, state] : this->usbProfileEdits) this->writeProfile(true, section, state);
    for (const auto& [section, state] : this->gamecubeProfileEdits) this->writeProfile(false, section, state);
    if (!this->usbProfileEdits.empty() || !this->removedUsbProfiles.isEmpty())
    {
        CoreSettingsSetValue(SettingsID::Input_Profiles, to_std_string_vector(this->usbProfileNames));
        CoreSettingsSetValue(SettingsID::Input_ControllerMode, this->usbControllerMode);
        for (int i = 0; i < this->controllerPages.size(); ++i)
        {
            const auto* page = this->controllerPages[i];
            const auto base = usb_profile_section(i);
            if (!page->usbFallbackProfileName.isEmpty() || CoreSettingsSectionExists(base))
                CoreSettingsSetValue(SettingsID::Input_UseProfile, base, page->usbFallbackProfileName.toStdString());
            if (!page->usbGameSection.empty() && CoreSettingsSectionExists(page->usbGameSection))
                CoreSettingsSetValue(SettingsID::Input_UseGameProfile, page->usbGameSection, page->usbSection == page->usbGameSection);
        }
    }
    if (!this->gamecubeProfileEdits.empty() || !this->removedGamecubeProfiles.isEmpty())
    {
        CoreSettingsSetValue(SettingsID::GCAInput_Profiles, to_std_string_vector(this->gamecubeProfileNames));
        for (int i = 0; i < this->controllerPages.size(); ++i)
        {
            const auto base = GameCubePlayerSection(i);
            const auto& name = this->controllerPages[i]->gamecubeProfileName;
            // Untouched players must keep inheriting legacy shared settings.
            if (!name.isEmpty() || CoreSettingsSectionExists(base))
                CoreSettingsSetValue(SettingsID::GCAInput_UseProfile, base, name.toStdString());
        }
    }
    if (this->anyPlayerUses(InputPluginType::Gamecube)) this->saveGamecubeSettings();
    if (this->anyPlayerUses(InputPluginType::Raphnet)) this->saveRaphnetSettings();
    CoreSettingsSave();
}

void UnifiedInputDialog::saveGamecubeSettings(void)
{
    const std::array<SettingsID, 4> portSettings = {{
        SettingsID::GCAInput_Port1Enabled,
        SettingsID::GCAInput_Port2Enabled,
        SettingsID::GCAInput_Port3Enabled,
        SettingsID::GCAInput_Port4Enabled
    }};
    std::array<bool, 4> enabledPorts = {{ false, false, false, false }};
    std::vector<int> controllerPorts(4, -1);
    // Every player's GameCube choice is kept, also of those with another
    // controller type now: the plugin only reads the GameCube players.
    for (int i = 0; i < static_cast<int>(this->controllerPages.size()); i++)
    {
        const ControllerPage* playerPage = this->controllerPages[i];
        if (i > 0 && !playerPage->gamecubeEnabled)
        {
            continue;
        }

        const int port = std::clamp(playerPage->gamecubePort, 0, 3);
        enabledPorts[static_cast<size_t>(port)] = true;
        controllerPorts[static_cast<size_t>(i)] = port;
    }

    CoreSettingsSetValue(SettingsID::GCAInput_ControllerPorts, controllerPorts);
    for (int i = 0; i < 4; i++)
    {
        CoreSettingsSetValue(portSettings[static_cast<size_t>(i)], enabledPorts[static_cast<size_t>(i)]);
    }
    CoreSettingsSetValue(SettingsID::GCAInput_Paks,
        std::vector<int>(this->gamecubePaks.begin(), this->gamecubePaks.end()));
}

void UnifiedInputDialog::saveRaphnetSettings(void)
{
    const std::array<SettingsID, 4> portSettings = {{
        SettingsID::RaphnetRaw_Player1AdapterPort, SettingsID::RaphnetRaw_Player2AdapterPort,
        SettingsID::RaphnetRaw_Player3AdapterPort, SettingsID::RaphnetRaw_Player4AdapterPort
    }};
    for (size_t player = 0; player < portSettings.size(); ++player)
        CoreSettingsSetValue(portSettings[player], this->raphnetPorts[player] + 1);
    CoreSettingsSetValue(SettingsID::RaphnetInput_PollingMode, this->raphnetPollingMode);
}

void UnifiedInputDialog::restoreCurrentPageDefaults(void)
{
    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];

    this->stopListeningForBinding(true);

    const InputPluginType type = this->typeOf(pageIndex);
    if (type == InputPluginType::Raphnet)
    {
        this->raphnetPollingModeComboBox->setCurrentIndex(
            this->raphnetPollingModeComboBox->findData(RAPHNET_POLLING_AUTOMATIC));
    }

    if (type == InputPluginType::USB)
    {
        page->usbDirty = true;
        page->pluggedInCheckBox->setChecked(pageIndex == 0);
        page->usbDeadzoneSlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::Input_Deadzone));
        page->usbRangeSlider->setValue(USB_STICK_REAL_N64_RANGE);
        page->realN64RangeCheckBox->setChecked(true);
        for (BindingValue& binding : page->usbBindings)
        {
            clear_binding(binding);
        }
    }
    else if (type == InputPluginType::Gamecube)
    {
        page->gamecubePakComboBox->setCurrentIndex(
            page->gamecubePakComboBox->findData(static_cast<int>(CoreNetplayPak::None)));
        page->gamecubeDeadzoneSlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::GCAInput_Deadzone));
        page->gamecubeSensitivitySlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::GCAInput_Sensitivity));
        page->gamecubeTriggerThresholdSlider->setValue(CoreSettingsGetDefaultIntValue(SettingsID::GCAInput_TriggerTreshold));
        const bool leftTriggerAnalog = CoreSettingsGetDefaultBoolValue(SettingsID::GCAInput_LeftTriggerAnalog);
        const bool rightTriggerAnalog = CoreSettingsGetDefaultBoolValue(SettingsID::GCAInput_RightTriggerAnalog);
        {
            QSignalBlocker leftDigitalBlocker(page->gamecubeLeftTriggerDigitalRadioButton);
            QSignalBlocker leftAnalogBlocker(page->gamecubeLeftTriggerAnalogRadioButton);
            QSignalBlocker rightDigitalBlocker(page->gamecubeRightTriggerDigitalRadioButton);
            QSignalBlocker rightAnalogBlocker(page->gamecubeRightTriggerAnalogRadioButton);
            page->gamecubeLeftTriggerDigitalRadioButton->setChecked(!leftTriggerAnalog);
            page->gamecubeLeftTriggerAnalogRadioButton->setChecked(leftTriggerAnalog);
            page->gamecubeRightTriggerDigitalRadioButton->setChecked(!rightTriggerAnalog);
            page->gamecubeRightTriggerAnalogRadioButton->setChecked(rightTriggerAnalog);
        }
        for (int i = 0; i < static_cast<int>(kBindingTargets.size()); i++)
        {
            const BindingTarget& target = kBindingTargets[static_cast<size_t>(i)];
            page->gamecubeBindings[i] = target.hasGamecubeMapping ?
                CoreSettingsGetDefaultIntValue(target.gamecubeMapping) :
                static_cast<int>(GCInput::None);
        }
        apply_gamecube_trigger_mode(page->gamecubeBindings, true, leftTriggerAnalog);
        apply_gamecube_trigger_mode(page->gamecubeBindings, false, rightTriggerAnalog);
    }

    this->updatePageBindingButtons(pageIndex);
    this->updateSliderLabels(pageIndex);
}

void UnifiedInputDialog::startListeningForBinding(int pageIndex, int bindingIndex)
{
    if (this->typeOf(pageIndex) == InputPluginType::Raphnet)
    {
        return;
    }

    if (this->typeOf(pageIndex) == InputPluginType::Gamecube &&
        !kBindingTargets[static_cast<size_t>(bindingIndex)].hasGamecubeMapping)
    {
        return;
    }

    this->stopListeningForBinding(true);
    this->listeningPageIndex = pageIndex;
    this->listeningBindingIndex = bindingIndex;
    this->listeningArmed = false;
    this->listeningTimer.start();
    this->updatePageBindingButtons(pageIndex);
    this->pollTimer->start();
}

void UnifiedInputDialog::stopListeningForBinding(bool restoreText)
{
    const int oldPageIndex = this->listeningPageIndex;
    this->listeningPageIndex = -1;
    this->listeningBindingIndex = -1;

    if (restoreText && oldPageIndex >= 0 && oldPageIndex < static_cast<int>(this->controllerPages.size()))
    {
        this->updatePageBindingButtons(oldPageIndex);
    }
}

void UnifiedInputDialog::clearBinding(int pageIndex, int bindingIndex)
{
    ControllerPage* page = this->controllerPages[pageIndex];
    this->stopListeningForBinding(true);
    if (this->typeOf(pageIndex) == InputPluginType::USB)
    {
        page->usbDirty = true;
        clear_binding(page->usbBindings[bindingIndex]);
        this->manualInputChoice = true;
    }
    else if (this->typeOf(pageIndex) == InputPluginType::Gamecube &&
             kBindingTargets[static_cast<size_t>(bindingIndex)].hasGamecubeMapping)
    {
        page->gamecubeBindings[bindingIndex] = static_cast<int>(GCInput::None);
        this->manualInputChoice = true;
    }

    this->updatePageBindingButtons(pageIndex);
}

void UnifiedInputDialog::setGamecubeTriggerAnalog(int pageIndex, bool leftTrigger, bool analog)
{
    if (this->controllerPages.isEmpty() ||
        this->typeOf(pageIndex) != InputPluginType::Gamecube)
    {
        return;
    }

    if (this->settingsLoaded) this->manualInputChoice = true;
    apply_gamecube_trigger_mode(this->controllerPages[pageIndex]->gamecubeBindings, leftTrigger, analog);
    this->updatePageBindingButtons(pageIndex);
}

void UnifiedInputDialog::keyPressEvent(QKeyEvent* event)
{
    if (event->isAutoRepeat())
    {
        QDialog::keyPressEvent(event);
        return;
    }

    const int key = Utilities::QtKeyToSdl3Key(event->key());
    this->keyboardState[key] = true;
    if (event->key() == Qt::Key_Escape && this->listeningPageIndex >= 0)
    {
        this->stopListeningForBinding(true);
        return;
    }

    if (this->listeningPageIndex >= 0 &&
        this->listeningBindingIndex >= 0 &&
        this->typeOf(this->listeningPageIndex) == InputPluginType::USB)
    {
        if (key == SDL_SCANCODE_UNKNOWN) return;
        ControllerPage* page = this->controllerPages[this->listeningPageIndex];
        page->usbDirty = true;
        BindingValue binding;
        set_single_binding(binding, InputType::Keyboard, key, 0,
            QString::fromUtf8(SDL_GetScancodeName(static_cast<SDL_Scancode>(key))));
        this->assignUsbBinding(this->listeningPageIndex, this->listeningBindingIndex, binding);
        this->manualInputChoice = true;
        const int pageIndex = this->listeningPageIndex;
        this->stopListeningForBinding(false);
        this->updatePageBindingButtons(pageIndex);
        return;
    }

    QDialog::keyPressEvent(event);
}

void UnifiedInputDialog::keyReleaseEvent(QKeyEvent* event)
{
    if (event->isAutoRepeat())
    {
        QDialog::keyReleaseEvent(event);
        return;
    }

    const int key = Utilities::QtKeyToSdl3Key(event->key());
    this->keyboardState[key] = false;
    QDialog::keyReleaseEvent(event);
}

void UnifiedInputDialog::changeEvent(QEvent* event)
{
    QDialog::changeEvent(event);
    // The theme changed while open: redo what was drawn in the old colors.
    if (event->type() == QEvent::PaletteChange && this->settingsLoaded)
    {
        for (int i = 0; i < this->controllerPages.size(); ++i)
        {
            this->updateSliderLabels(i);
            if (auto* area = static_cast<ControllerMessageArea*>(this->controllerPages[i]->messageArea))
                area->RefreshIcon();
        }
    }
}

void UnifiedInputDialog::done(int result)
{
    this->deviceTimer->stop();
    this->stopListeningForBinding(true);
    this->closePreviewSource();
    QDialog::done(result);
}

bool UnifiedInputDialog::eventFilter(QObject* object, QEvent* event)
{
    auto* widget = qobject_cast<QWidget*>(object);
    if (widget == nullptr || widget->window() != this) return false;
    if (event->type() == QEvent::WindowDeactivate)
    {
        this->keyboardState.clear();
        this->stopListeningForBinding(true);
    }
    if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease)
    {
        auto* keyEvent = static_cast<QKeyEvent*>(event);
        if (!keyEvent->isAutoRepeat())
        {
            const int key = Utilities::QtKeyToSdl3Key(keyEvent->key());
            this->keyboardState[key] = event->type() == QEvent::KeyPress;
        }
        if (event->type() == QEvent::KeyPress && this->listeningPageIndex >= 0)
        {
            this->keyPressEvent(keyEvent);
            return true;
        }
    }
    return QDialog::eventFilter(object, event);
}

void UnifiedInputDialog::clearPreview(void)
{
    const int pageIndex = this->currentPageIndex();
    if (pageIndex < 0 || pageIndex >= static_cast<int>(this->controllerPages.size()))
    {
        return;
    }

    ControllerPage* page = this->controllerPages[pageIndex];
    if (page->controllerImageWidget != nullptr)
    {
        page->controllerImageWidget->ClearControllerState();
    }

    if (page->axisXLabel != nullptr && page->axisYLabel != nullptr)
    {
        page->axisXLabel->setText(QStringLiteral("0"));
        page->axisYLabel->setText(QStringLiteral("0"));
    }
}

void UnifiedInputDialog::openPreviewSource(void)
{
    // An adapter's ports share one raw HID interface, so between players on the
    // same adapter only the next read's channel changes. A device refresh
    // closes it first.
    const size_t player = static_cast<size_t>(this->currentPageIndex());
    const int raphnetPort = this->raphnetPorts[player];
    if (this->previewBackend == PreviewBackend::Raphnet &&
        this->typeOf(this->currentPageIndex()) == InputPluginType::Raphnet &&
        raphnetPort < this->raphnetChannels.size() &&
        this->raphnetChannels[raphnetPort].path == this->raphnetMeasurementDevice)
    {
        this->raphnetPreviewChannel = this->raphnetChannels[raphnetPort].channel;
        this->clearPreview();
        this->updateRaphnetDiagnostics();
        this->updateWarningLabel();
        this->pollPreview();
        return;
    }
    this->closePreviewSource();
    this->clearPreview();
    this->gamecubeSelectedPortMissingController = false;
    this->keyboardState.clear();
    this->updateRaphnetDiagnostics();
    this->updateWarningLabel();
    ControllerPage* page = this->controllerPages[this->currentPageIndex()];
    const InputPluginType type = this->typeOf(this->currentPageIndex());
    const bool disabledGamecubePort = type == InputPluginType::Gamecube && !page->gamecubeEnabled;
    if ((type == InputPluginType::USB && !page->usbEnabled) ||
        (disabledGamecubePort && this->gamecubeTriggerPromptShown))
    {
        clear_status(page->statusLabel);
        return;
    }

    bool opened = false;
    switch (type)
    {
    case InputPluginType::Raphnet:
        opened = this->openRaphnetPreview();
        break;
    case InputPluginType::Gamecube:
        opened = this->openGamecubePreview();
        break;
    case InputPluginType::USB:
    default:
        opened = this->openUsbPreview();
        break;
    }

    if (disabledGamecubePort) clear_status(page->statusLabel);
    this->updateWarningLabel();
    this->updateRaphnetDiagnostics();
    if (opened)
    {
        this->pollTimer->start();
    }
    else
    {
        this->closePreviewSource();
    }
}

void UnifiedInputDialog::closePreviewSource(void)
{
    if (this->pollTimer != nullptr)
    {
        this->pollTimer->stop();
    }

    if (this->hidDevice != nullptr)
    {
        this->setRaphnetPollingSuspended(false);
        hid_close(this->hidDevice);
        this->hidDevice = nullptr;
        hidapi_done();
    }

    if (this->gamecubeHandle != nullptr)
    {
        if (this->gamecubeInterfaceClaimed)
        {
            libusb_release_interface(this->gamecubeHandle, 0);
        }
        libusb_close(this->gamecubeHandle);
        this->gamecubeHandle = nullptr;
        this->gamecubeInterfaceClaimed = false;
    }
    if (this->usbContext != nullptr)
    {
        libusb_exit(this->usbContext);
        this->usbContext = nullptr;
    }

    if (this->sdlGamepad != nullptr)
    {
        SDL_CloseGamepad(this->sdlGamepad);
        this->sdlGamepad = nullptr;
        this->sdlJoystick = nullptr;
    }
    else if (this->sdlJoystick != nullptr)
    {
        SDL_CloseJoystick(this->sdlJoystick);
        this->sdlJoystick = nullptr;
    }

    this->previewBackend = PreviewBackend::None;
}

void UnifiedInputDialog::pollPreview(void)
{
    bool ok = false;
    switch (this->previewBackend)
    {
    case PreviewBackend::Raphnet:
        ok = this->pollRaphnetPreview();
        break;
    case PreviewBackend::Gamecube:
        ok = this->pollGamecubePreview();
        break;
    case PreviewBackend::USB:
        ok = this->pollUsbPreview();
        break;
    case PreviewBackend::None:
    default:
        break;
    }

    if (!ok)
    {
        this->clearPreview();
    }

    if (this->listeningPageIndex >= 0)
    {
        if (this->listeningTimer.elapsed() >= 5000)
        {
            this->stopListeningForBinding(true);
        }
    }
}

// As the plugin numbers them (plugin_back.c, pb_scanControllersInternal): at
// most four adapters and four channels in all. Only lists them, so it leaves
// hidapi as it was for the input plugin, which may have them open.
QVector<UnifiedInputDialog::RaphnetChannel> UnifiedInputDialog::FindRaphnetChannels(void)
{
    QVector<RaphnetChannel> channels;
    struct hid_device_info* devices = hid_enumerate(kRaphnetVendorId, 0);
    int adapters = 0;
    for (auto* current = devices; current != nullptr && adapters < 4; current = current->next)
    {
        const RaphnetAdapterDef* adapter = find_raphnet_adapter(
            static_cast<uint16_t>(current->product_id), current->interface_number);
        if (adapter == nullptr) continue;
        for (int channel = 0; channel < adapter->rawChannels && channels.size() < 4; ++channel)
            channels.append({QString::fromUtf8(current->path), adapter->reportSize, adapters, channel});
        ++adapters;
    }
    hid_free_enumeration(devices);
    return channels;
}

bool UnifiedInputDialog::openRaphnetPreview(void)
{
    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];

    // The adapter with this player's port.
    const int port = this->raphnetPorts[static_cast<size_t>(pageIndex)];
    if (this->raphnetChannels.isEmpty())
    {
        this->raphnetPollingHealth.reset();
        this->raphnetMeasurementDevice.clear();
        show_status(page->statusLabel, tr("No raphnet raw-access adapter was detected."));
        return false;
    }
    if (port >= this->raphnetChannels.size())
    {
        show_status(page->statusLabel, tr("No connected adapter has this player's port. Choose another adapter port."));
        return false;
    }
    const RaphnetChannel& channel = this->raphnetChannels[port];

    hid_init();
    this->hidDevice = hid_open_path(channel.path.toUtf8().constData());
    if (this->hidDevice == nullptr)
    {
        show_status(page->statusLabel, tr("No raphnet raw-access adapter was detected."));
        hidapi_done();
        return false;
    }
    if (!this->raphnetMeasurementDevice.isEmpty() && this->raphnetMeasurementDevice != channel.path)
    {
        this->raphnetPollingHealth.reset();
    }
    this->raphnetMeasurementDevice = channel.path;
    this->raphnetReportSize = channel.reportSize;
    this->raphnetPreviewChannel = channel.channel;
    hid_set_nonblocking(this->hidDevice, 1);
    this->raphnetUnanswered = 0;

    if (!this->setRaphnetPollingSuspended(true))
    {
        show_status(page->statusLabel, tr("The Raphnet adapter didn't respond. Retrying automatically."));
        return false;
    }
    this->previewBackend = PreviewBackend::Raphnet;
    clear_status(page->statusLabel);
    return true;
}

bool UnifiedInputDialog::exchangeRaphnetCommand(const unsigned char* command, int commandLength, unsigned char* response, int& responseLength)
{
    if (this->hidDevice == nullptr || command == nullptr || response == nullptr ||
        commandLength <= 0 || commandLength > this->raphnetReportSize)
    {
        return false;
    }

    unsigned char buffer[64] = {};
    buffer[0] = 0x00;
    std::memcpy(buffer + 1, command, static_cast<size_t>(commandLength));

    const bool answeredLast = this->raphnetUnanswered == 0;
    ++this->raphnetUnanswered; // until it answers
    int result = hid_send_feature_report(this->hidDevice, buffer, this->raphnetReportSize + 1);
    if (result < 0)
    {
        return false;
    }

    // Empty reports mean the adapter is still busy. With both ports in
    // use, suspending its own polling can take dozens of USB transfers.
    // Keep ordinary reads bounded by the preview timer's interval, and so the
    // resume sent to an adapter that has just stopped answering: this waits on
    // the UI thread.
    const int timeoutMs = command[0] == kRaphnetSuspendPolling && answeredLast ?
        100 : this->pollTimer->interval();
    QElapsedTimer wait;
    wait.start();
    do
    {
        std::memset(buffer, 0, sizeof(buffer));
        buffer[0] = 0x00;

        result = hid_get_feature_report(this->hidDevice, buffer, this->raphnetReportSize + 1);
        if (result < 0)
        {
            return false;
        }
        if (result <= 1)
        {
            continue;
        }

        responseLength = result - 1;
        std::memcpy(response, buffer + 1, static_cast<size_t>(responseLength));
        if (response[0] == command[0])
        {
            this->raphnetUnanswered = 0;
            return true;
        }
    } while (wait.elapsed() < timeoutMs);

    return false;
}

bool UnifiedInputDialog::setRaphnetPollingSuspended(bool suspended)
{
    unsigned char command[2] = { kRaphnetSuspendPolling, static_cast<unsigned char>(suspended ? 1 : 0) };
    unsigned char response[64] = {};
    int responseLength = 0;
    return this->exchangeRaphnetCommand(command, sizeof(command), response, responseLength);
}

bool UnifiedInputDialog::pollRaphnetPreview(void)
{
    if (this->hidDevice == nullptr)
    {
        return false;
    }

    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];
    const int channel = this->raphnetPreviewChannel;
    unsigned char command[4] = { kRaphnetRawSiCommand, static_cast<unsigned char>(channel), 0x01, kN64GetStatus };
    unsigned char response[64] = {};
    int responseLength = 0;

    QElapsedTimer timer;
    timer.start();
    const bool success = this->exchangeRaphnetCommand(command, sizeof(command), response, responseLength);
    const qint64 elapsedUs = timer.nsecsElapsed() / 1000;
    if (!success || responseLength < 7 || response[1] != channel || response[2] != 4)
    {
        this->raphnetPollingHealth.missingResponse();
        this->updateWarningLabel();
        this->updateRaphnetDiagnostics();
        // An adapter without a controller still answers. One that doesn't would
        // hold up the UI thread at every tick: let it go, and the device timer
        // tries again.
        constexpr int kMaxUnanswered = 3;
        if (this->raphnetUnanswered >= kMaxUnanswered)
        {
            this->closePreviewSource();
            show_status(page->statusLabel, tr("The Raphnet adapter didn't respond. Retrying automatically."));
            return false;
        }
        show_status(page->statusLabel, tr("No valid controller response. Check the selected adapter port and connection."));
        return false;
    }
    auto& health = this->raphnetPollingHealth;
    const bool wasWarning = health.shouldWarn();
    health.observe(elapsedUs, this->raphnetMeasurementTimer.nsecsElapsed() / 1000);
    if (health.shouldWarn() != wasWarning) this->updateWarningLabel();
    this->updateRaphnetDiagnostics();

    const uint16_t buttons = (static_cast<uint16_t>(response[3]) << 8) | response[4];
    const int8_t xAxis = static_cast<int8_t>(response[5]);
    const int8_t yAxis = static_cast<int8_t>(response[6]);

    apply_n64_buttons(page->controllerImageWidget, buttons);
    page->controllerImageWidget->SetXAxisState(-normalize_axis_to_percent(xAxis, 127));
    page->controllerImageWidget->SetYAxisState(normalize_axis_to_percent(yAxis, 127));
    page->controllerImageWidget->UpdateImage();
    page->axisXLabel->setText(QString::number(xAxis));
    page->axisYLabel->setText(QString::number(yAxis));
    clear_status(page->statusLabel);
    return true;
}

void UnifiedInputDialog::updateRaphnetDiagnostics(void)
{
    if (this->raphnetTimingLabel == nullptr) return;
    // (the shared box below the tabs: about the shown player's type)
    const bool raphnet = this->typeOf(this->currentPageIndex()) == InputPluginType::Raphnet;
    this->raphnetSummaryLabel->setVisible(raphnet);
    this->debugDevicesCheckBox->setText(raphnet ? tr("Advanced settings") : tr("Device details and troubleshooting"));
    this->detectedDevicesGroupBox->setTitle(raphnet ? tr("Advanced settings") : tr("Device details"));
    this->raphnetTimingLabel->setVisible(raphnet);
    this->raphnetPollingControls->setVisible(raphnet);
    const auto& health = this->raphnetPollingHealth;
    const bool cached = raphnet_polling_uses_cache(
        static_cast<raphnet_polling_mode>(this->raphnetPollingMode), health.connection.cached);
    const QString speed = health.samples > 0 ?
        tr("%1ms").arg(qRound64(health.totalUs / (1000.0 * health.samples))) : tr("Waiting for response");
    this->raphnetSummaryLabel->setText(tr("USB Port Speed: %1 • %2")
        .arg(speed, cached ? tr("Cached Mode") : tr("Default Mode")));
    this->raphnetTimingLabel->setText(health.samples == 0 ?
        tr("Plug a controller into the adapter and select its port.") :
        tr("Controller response: %1 samples · average %2 ms · peak %3 ms.")
            .arg(health.samples).arg(health.totalUs / (1000.0 * health.samples), 0, 'f', 2)
            .arg(health.maximumUs / 1000.0, 0, 'f', 2));
}

bool UnifiedInputDialog::confirmRaphnetDirectPolling(void)
{
    if (this->raphnetDirectWarningAccepted || !this->raphnetPollingHealth.shouldWarn()) return true;

    QMessageBox warning(QMessageBox::Warning, tr("Default mode may reduce FPS"),
        tr("Slow USB polling has been detected (cutoff: %1 ms). "
           "Default mode makes the game wait for controller reads, which may reduce FPS.\n\n"
           "Use Default mode anyway?").arg(RAPHNET_WARNING_POLL_US / 1000.0, 0, 'g', 3),
        QMessageBox::Cancel, this);
    warning.setObjectName("raphnetDirectPollingWarning");
    QPushButton* proceed = warning.addButton(tr("Proceed Anyway"), QMessageBox::AcceptRole);
    warning.setDefaultButton(QMessageBox::Cancel);
    warning.setEscapeButton(QMessageBox::Cancel);
    warning.exec();
    if (warning.clickedButton() != proceed) return false;
    this->raphnetDirectWarningAccepted = true;
    return true;
}

void UnifiedInputDialog::selectRaphnetPollingMode(int index)
{
    if (index < 0) return;
    const int mode = raphnet_polling_mode_from_int(this->raphnetPollingModeComboBox->itemData(index).toInt());
    if (mode == this->raphnetPollingMode) return;
    if (mode == RAPHNET_POLLING_DIRECT && !this->confirmRaphnetDirectPolling())
    {
        QSignalBlocker blocker(this->raphnetPollingModeComboBox);
        this->raphnetPollingModeComboBox->setCurrentIndex(
            this->raphnetPollingModeComboBox->findData(this->raphnetPollingMode));
        return;
    }
    this->raphnetPollingMode = mode;
    if (mode != RAPHNET_POLLING_DIRECT) this->raphnetDirectWarningAccepted = false;
    this->updateRaphnetDiagnostics();
}

bool UnifiedInputDialog::openGamecubePreview(void)
{
    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];

    if (this->inGame)
    {
        if (!this->readGameCubeState) return false;
        this->previewBackend = PreviewBackend::Gamecube;
        clear_status(page->statusLabel);
        return true;
    }

    int result = libusb_init(&this->usbContext);
    if (result != LIBUSB_SUCCESS)
    {
        show_status(page->statusLabel,
            tr("GameCube adapter scan unavailable: %1").arg(QString::fromLatin1(libusb_error_name(result))));
        this->usbContext = nullptr;
        return false;
    }

    this->gamecubeHandle = libusb_open_device_with_vid_pid(
        this->usbContext, kGameCubeAdapterVendorId, kGameCubeAdapterProductId);
    if (this->gamecubeHandle == nullptr)
    {
        show_status(page->statusLabel, tr("No GameCube adapter detected in Wii U/NS (native) mode."));
        return false;
    }

    libusb_control_transfer(this->gamecubeHandle, 0x21, 11, 0x0001, 0, nullptr, 0, 1000);

    if (libusb_kernel_driver_active(this->gamecubeHandle, 0) == 1)
    {
        result = libusb_detach_kernel_driver(this->gamecubeHandle, 0);
        if (result != LIBUSB_SUCCESS)
        {
            show_status(page->statusLabel, tr("GameCube adapter access failed. Check the driver and close other apps using the adapter."));
            return false;
        }
    }

    result = libusb_claim_interface(this->gamecubeHandle, 0);
    if (result != LIBUSB_SUCCESS)
    {
        show_status(page->statusLabel, tr("GameCube adapter access failed. Check the driver and close other apps using the adapter."));
        return false;
    }
    this->gamecubeInterfaceClaimed = true;

    // Match the native plugin's endpoint discovery, including GC Pocket/RP2040 adapters.
    this->gamecubeEndpointIn = 0x81;
    this->gamecubeEndpointOut = 0x02;
    libusb_config_descriptor* config = nullptr;
    if (libusb_get_active_config_descriptor(libusb_get_device(this->gamecubeHandle), &config) == LIBUSB_SUCCESS)
    {
        for (int i = 0; i < config->bNumInterfaces; ++i)
        {
            const auto& usbInterface = config->interface[i];
            for (int alt = 0; alt < usbInterface.num_altsetting; ++alt)
            {
                const auto& descriptor = usbInterface.altsetting[alt];
                if (descriptor.bInterfaceNumber != 0 || descriptor.bAlternateSetting != 0) continue;
                for (int ep = 0; ep < descriptor.bNumEndpoints; ++ep)
                {
                    const auto& endpoint = descriptor.endpoint[ep];
                    if ((endpoint.bmAttributes & LIBUSB_TRANSFER_TYPE_MASK) != LIBUSB_TRANSFER_TYPE_INTERRUPT) continue;
                    if (endpoint.bEndpointAddress & LIBUSB_ENDPOINT_IN)
                        this->gamecubeEndpointIn = endpoint.bEndpointAddress;
                    else
                        this->gamecubeEndpointOut = endpoint.bEndpointAddress;
                }
            }
        }
        libusb_free_config_descriptor(config);
    }

    uint8_t command = kGameCubeCommandPoll;
    result = libusb_interrupt_transfer(this->gamecubeHandle, this->gamecubeEndpointOut, &command, sizeof(command), nullptr, 16);
    if (result != LIBUSB_SUCCESS)
    {
        show_status(page->statusLabel,
            tr("GameCube adapter detected, but polling failed: %1")
                .arg(QString::fromLatin1(libusb_error_name(result))));
        return false;
    }

    this->previewBackend = PreviewBackend::Gamecube;
    clear_status(page->statusLabel);
    return true;
}

bool UnifiedInputDialog::pollGamecubePreview(void)
{
    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];
    const int port = std::clamp(page->deviceComboBox->currentData().toInt(), 0, 3);
    std::array<GameCubeAdapterControllerState, 4> states{};
    if (this->inGame)
    {
        if (this->gamecubeTriggerPromptShown)
            this->readGameCubeState(port, states[port]);
        else
            for (int i = 0; i < static_cast<int>(states.size()); ++i)
                this->readGameCubeState(i, states[i]);
    }
    else
    {
        if (this->gamecubeHandle == nullptr) return false;
        uint8_t readBuffer[37] = {};
        int transferred = 0;
        const int result = libusb_interrupt_transfer(
            this->gamecubeHandle, this->gamecubeEndpointIn, readBuffer, sizeof(readBuffer), &transferred, 16);
        if (result == LIBUSB_ERROR_NO_DEVICE) this->gamecubeTriggerObservations = {};
        if (result != LIBUSB_SUCCESS || transferred != static_cast<int>(sizeof(readBuffer))) return false;

        for (size_t i = 0; i < states.size(); ++i)
        {
            auto& state = states[i];
            const size_t offset = i * 9;
            state.Status       = readBuffer[offset + 1];
            state.Buttons1     = readBuffer[offset + 2];
            state.Buttons2     = readBuffer[offset + 3];
            state.LeftStickX  = readBuffer[offset + 4];
            state.LeftStickY  = readBuffer[offset + 5];
            state.RightStickX = readBuffer[offset + 6];
            state.RightStickY = readBuffer[offset + 7];
            state.LeftTrigger = readBuffer[offset + 8];
            state.RightTrigger = readBuffer[offset + 9];
        }
    }

    if (!this->gamecubeTriggerPromptShown)
    {
        // Observe all ports so changing tabs can't turn a new press into the first sample.
        for (size_t i = 0; i < states.size(); ++i)
            this->gamecubeTriggerObservations[i].observe(states[i]);
        this->offerGamecubeTriggerMode(pageIndex, port);
    }

    if (!page->gamecubeEnabled) return false;
    const auto& state = states[port];
    if (!GCA_IsControllerConnected(state))
    {
        clear_status(page->statusLabel);
        if (!this->gamecubeSelectedPortMissingController)
        {
            this->gamecubeSelectedPortMissingController = true;
            this->updateWarningLabel();
        }
        return false;
    }

    if (this->gamecubeSelectedPortMissingController)
    {
        this->gamecubeSelectedPortMissingController = false;
        this->updateWarningLabel();
    }

    ControllerPage* settingsPage = page;
    const double triggerThreshold = static_cast<double>(settingsPage->gamecubeTriggerThresholdSlider->value()) / 100.0;
    const double cStickThreshold = static_cast<double>(settingsPage->gamecubeCButtonThreshold) / 100.0;
    const bool leftTriggerAnalog = settingsPage->gamecubeLeftTriggerAnalogRadioButton->isChecked();
    const bool rightTriggerAnalog = settingsPage->gamecubeRightTriggerAnalogRadioButton->isChecked();

    if (this->listeningPageIndex == pageIndex && this->listeningBindingIndex >= 0)
    {
        const GCInput detected = detect_gamecube_input(state, triggerThreshold, cStickThreshold,
            leftTriggerAnalog, rightTriggerAnalog);
        if (detected == GCInput::None) this->listeningArmed = true;
        if (detected != GCInput::None && this->listeningArmed)
        {
            this->assignGamecubeBinding(pageIndex, this->listeningBindingIndex, static_cast<int>(detected));
            this->manualInputChoice = true;
            const int oldPageIndex = this->listeningPageIndex;
            this->stopListeningForBinding(false);
            this->updatePageBindingButtons(oldPageIndex);
        }
    }

    for (int i = 0; i < static_cast<int>(kBindingTargets.size()); i++)
    {
        const BindingTarget& target = kBindingTargets[static_cast<size_t>(i)];
        if (!target.hasGamecubeMapping)
        {
            continue;
        }

        set_button(page->controllerImageWidget, target.imageButton,
            isGCInputActive(state, static_cast<GCInput>(settingsPage->gamecubeBindings[i]), triggerThreshold, cStickThreshold,
                leftTriggerAnalog, rightTriggerAnalog));
    }

    const int8_t x = static_cast<int8_t>(state.LeftStickX + 128);
    const int8_t y = static_cast<int8_t>(state.LeftStickY + 128);
    const double inputX = static_cast<double>(x) / static_cast<double>(INT8_MAX);
    const double inputY = static_cast<double>(y) / static_cast<double>(INT8_MAX);
    const double deadzone = static_cast<double>(settingsPage->gamecubeDeadzoneSlider->value()) / 100.0;
    const double n64Max = kGameCubeN64AxisPeak *
        gamecube_sensitivity_percent_to_scale(settingsPage->gamecubeSensitivitySlider->value());
    const int xValue = std::clamp(scale_axis(inputX, deadzone, n64Max), -INT8_MAX, INT8_MAX);
    const int yValue = std::clamp(scale_axis(inputY, deadzone, n64Max), -INT8_MAX, INT8_MAX);

    page->controllerImageWidget->SetXAxisState(-normalize_axis_to_percent(xValue, 127));
    page->controllerImageWidget->SetYAxisState(normalize_axis_to_percent(yValue, 127));
    page->controllerImageWidget->UpdateImage();
    page->axisXLabel->setText(QString::number(xValue));
    page->axisYLabel->setText(QString::number(yValue));
    clear_status(page->statusLabel);
    return true;
}

void UnifiedInputDialog::GamecubeTriggerObservation::observe(const GameCubeAdapterControllerState& state)
{
    if (!GCA_IsControllerConnected(state))
    {
        *this = {};
        return;
    }
    if (!this->connectedSince.isValid()) this->connectedSince.start();

    // A release, click, or large value change disqualifies this trigger until disconnect.
    const auto observeTrigger = [](Trigger& trigger, int value, bool clicked)
    {
        trigger.minimum = std::min(trigger.minimum, clicked ? 0 : value);
        trigger.maximum = std::max(trigger.maximum, value);
    };
    observeTrigger(this->left, state.LeftTrigger, state.L);
    observeTrigger(this->right, state.RightTrigger, state.R);
}

void UnifiedInputDialog::offerGamecubeTriggerMode(int pageIndex, int port)
{
    auto* page = this->controllerPages[pageIndex];
    const auto& observation = this->gamecubeTriggerObservations[port];
    if (!page->gamecubeEnabled || !this->isActiveWindow() ||
        !observation.connectedSince.isValid() || !observation.connectedSince.hasExpired(500)) return;

    const int threshold = INT8_MAX * page->gamecubeTriggerThresholdSlider->value() / 100;
    const bool left = page->gamecubeLeftTriggerAnalogRadioButton->isChecked() && observation.left.wasHeld(threshold);
    const bool right = page->gamecubeRightTriggerAnalogRadioButton->isChecked() && observation.right.wasHeld(threshold);
    if (!left && !right) return;

    const QString message = left && right
        ? tr("Both triggers are reporting a continuous analog press. Switch them to Digital so only the clicks count?")
        : (left ? tr("The L trigger is reporting a continuous analog press. Switch it to Digital so only the click counts?")
                : tr("The R trigger is reporting a continuous analog press. Switch it to Digital so only the click counts?"));
    auto* prompt = new QMessageBox(QMessageBox::Question, tr("GameCube trigger input"), message, QMessageBox::NoButton, this);
    auto* switchButton = prompt->addButton(tr("Switch to Digital"), QMessageBox::AcceptRole);
    auto* keepButton = prompt->addButton(tr("Keep Analog"), QMessageBox::RejectRole);
    prompt->setDefaultButton(switchButton);
    prompt->setEscapeButton(keepButton);
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    connect(prompt, &QMessageBox::buttonClicked, this, [page, switchButton, left, right](QAbstractButton* button)
    {
        if (button != switchButton) return;
        if (left) page->gamecubeLeftTriggerDigitalRadioButton->setChecked(true);
        if (right) page->gamecubeRightTriggerDigitalRadioButton->setChecked(true);
    });
    this->gamecubeTriggerPromptShown = true;
    CoreSettingsSetValue(SettingsID::GCAInput_TriggerModePromptShown, true);
    CoreSettingsSave();
    prompt->open();
}

bool UnifiedInputDialog::openUsbPreview(void)
{
    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];
    const int deviceIndex = page->deviceComboBox->currentData().toInt();
    if (deviceIndex < 0 || deviceIndex >= static_cast<int>(this->usbDevices.size()))
    {
        show_status(page->statusLabel, tr("No SDL controller selected."));
        return false;
    }

    UsbDeviceChoice device = this->usbDevices[deviceIndex];
    if (device.type == InputDeviceType::Automatic)
    {
        // (as the game does: raphnet adapters are left to the raphnet players)
        const bool raphnetPlayers = this->anyPlayerUses(InputPluginType::Raphnet);
        const auto found = std::find_if(this->usbDevices.begin(), this->usbDevices.end(), [raphnetPlayers](const UsbDeviceChoice& candidate)
            { return candidate.connected && candidate.type == InputDeviceType::Joystick &&
                     !(raphnetPlayers && candidate.vendorId == kRaphnetVendorId); });
        if (found != this->usbDevices.end()) device = *found;
        else device.type = InputDeviceType::Keyboard;
    }
    if (!device.connected)
    {
        show_status(page->statusLabel, tr("Selected controller is disconnected. Reconnect it or select another controller."));
        return false;
    }
    if (device.type == InputDeviceType::Keyboard)
    {
        this->previewBackend = PreviewBackend::USB;
        clear_status(page->statusLabel);
        return true;
    }

    if (!SDL_WasInit(SDL_INIT_GAMEPAD) && !SDL_InitSubSystem(SDL_INIT_GAMEPAD))
    {
        show_status(page->statusLabel, tr("SDL input unavailable: %1").arg(QString::fromUtf8(SDL_GetError())));
        return false;
    }

    const int controllerMode = this->usbControllerMode;
    if ((controllerMode == 0 && SDL_IsGamepad(device.id)) || controllerMode == 2)
    {
        this->sdlGamepad = SDL_OpenGamepad(device.id);
        if (this->sdlGamepad == nullptr)
        {
            show_status(page->statusLabel, tr("Could not open SDL gamepad: %1").arg(QString::fromUtf8(SDL_GetError())));
            return false;
        }

        this->sdlJoystick = SDL_GetGamepadJoystick(this->sdlGamepad);
    }
    else
    {
        this->sdlJoystick = SDL_OpenJoystick(device.id);
        if (this->sdlJoystick == nullptr)
        {
            show_status(page->statusLabel, tr("Could not open SDL joystick: %1").arg(QString::fromUtf8(SDL_GetError())));
            return false;
        }
    }

    this->previewBackend = PreviewBackend::USB;
    clear_status(page->statusLabel);
    return true;
}

bool UnifiedInputDialog::pollUsbPreview(void)
{
    const int pageIndex = this->currentPageIndex();
    ControllerPage* page = this->controllerPages[pageIndex];
    const int deviceIndex = page->deviceComboBox->currentData().toInt();
    if (deviceIndex < 0 || deviceIndex >= static_cast<int>(this->usbDevices.size()))
    {
        return false;
    }

    const UsbDeviceChoice& device = this->usbDevices[deviceIndex];
    if (device.type == InputDeviceType::Joystick)
    {
        if (this->sdlGamepad == nullptr && this->sdlJoystick == nullptr)
        {
            return false;
        }
    }
    SDL_PumpEvents();
    SDL_UpdateJoysticks();

    auto bindingPressed = [this](const BindingValue& binding) -> bool
    {
        const int count = std::min(static_cast<int>(binding.types.size()),
            std::min(static_cast<int>(binding.data.size()), static_cast<int>(binding.extraData.size())));
        for (int i = 0; i < count; i++)
        {
            switch (static_cast<InputType>(binding.types[i]))
            {
            case InputType::Keyboard:
            {
                const auto it = this->keyboardState.find(binding.data[i]);
                if (it != this->keyboardState.end() && it->second)
                {
                    return true;
                }
                break;
            }
            case InputType::GamepadButton:
                if (this->sdlGamepad != nullptr &&
                    SDL_GetGamepadButton(this->sdlGamepad, static_cast<SDL_GamepadButton>(binding.data[i])))
                {
                    return true;
                }
                break;
            case InputType::GamepadAxis:
                if (this->sdlGamepad != nullptr)
                {
                    const int value = SDL_GetGamepadAxis(this->sdlGamepad, static_cast<SDL_GamepadAxis>(binding.data[i]));
                    if (std::abs(value) >= kAxisMotionThreshold && ((binding.extraData[i] != 0) == (value > 0)))
                    {
                        return true;
                    }
                }
                break;
            case InputType::JoystickButton:
                if (this->sdlJoystick != nullptr && SDL_GetJoystickButton(this->sdlJoystick, binding.data[i]))
                {
                    return true;
                }
                break;
            case InputType::JoystickAxis:
                if (this->sdlJoystick != nullptr)
                {
                    const int value = SDL_GetJoystickAxis(this->sdlJoystick, binding.data[i]);
                    if (std::abs(value) >= kAxisMotionThreshold && ((binding.extraData[i] != 0) == (value > 0)))
                    {
                        return true;
                    }
                }
                break;
            case InputType::JoystickHat:
                if (this->sdlJoystick != nullptr &&
                    (SDL_GetJoystickHat(this->sdlJoystick, binding.data[i]) & binding.extraData[i]) != 0)
                {
                    return true;
                }
                break;
            default:
                break;
            }
        }

        return false;
    };

    auto bindingAxis = [this](const BindingValue& binding, int direction) -> double
    {
        double axisState = 0.0;
        const int count = std::min(static_cast<int>(binding.types.size()),
            std::min(static_cast<int>(binding.data.size()), static_cast<int>(binding.extraData.size())));
        for (int i = 0; i < count; i++)
        {
            switch (static_cast<InputType>(binding.types[i]))
            {
            case InputType::Keyboard:
            {
                const auto it = this->keyboardState.find(binding.data[i]);
                if (it != this->keyboardState.end() && it->second)
                {
                    return static_cast<double>(direction);
                }
                break;
            }
            case InputType::GamepadButton:
                if (this->sdlGamepad != nullptr &&
                    SDL_GetGamepadButton(this->sdlGamepad, static_cast<SDL_GamepadButton>(binding.data[i])))
                {
                    return static_cast<double>(direction);
                }
                break;
            case InputType::JoystickButton:
                if (this->sdlJoystick != nullptr && SDL_GetJoystickButton(this->sdlJoystick, binding.data[i]))
                {
                    return static_cast<double>(direction);
                }
                break;
            case InputType::JoystickHat:
                if (this->sdlJoystick != nullptr &&
                    (SDL_GetJoystickHat(this->sdlJoystick, binding.data[i]) & binding.extraData[i]) != 0)
                {
                    return static_cast<double>(direction);
                }
                break;
            case InputType::GamepadAxis:
                if (this->sdlGamepad != nullptr)
                {
                    int value = SDL_GetGamepadAxis(this->sdlGamepad, static_cast<SDL_GamepadAxis>(binding.data[i]));
                    if (value < -SDL_AXIS_PEAK)
                    {
                        value = -SDL_AXIS_PEAK;
                    }
                    if ((binding.extraData[i] != 0) == (value > 0))
                    {
                        axisState = std::abs(static_cast<double>(value) / SDL_AXIS_PEAK) * direction;
                    }
                }
                break;
            case InputType::JoystickAxis:
                if (this->sdlJoystick != nullptr)
                {
                    int value = SDL_GetJoystickAxis(this->sdlJoystick, binding.data[i]);
                    if (value < -SDL_AXIS_PEAK)
                    {
                        value = -SDL_AXIS_PEAK;
                    }
                    if ((binding.extraData[i] != 0) == (value > 0))
                    {
                        axisState = std::abs(static_cast<double>(value) / SDL_AXIS_PEAK) * direction;
                    }
                }
                break;
            default:
                break;
            }
        }

        return axisState;
    };

    // Match the legacy editor: consume fresh SDL events, even while idle, so
    // an unrelated held button or an axis resting at an endpoint cannot block capture.
    SDL_Event event;
    while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) > 0)
    {
        if (this->currentHotkeysDialog != nullptr)
        {
            this->currentHotkeysDialog->on_MainDialog_SdlEvent(&event);
            continue;
        }
        if (this->listeningPageIndex != pageIndex || this->listeningBindingIndex < 0 ||
            this->sdlJoystick == nullptr) continue;

        const SDL_JoystickID selectedId = SDL_GetJoystickID(this->sdlJoystick);
        const bool isGamepad = this->sdlGamepad != nullptr;
        BindingValue capturedBinding;
        switch (event.type)
        {
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
            if (event.gbutton.which != selectedId || (!isGamepad && page->usbFilterButtons)) continue;
            set_single_binding(capturedBinding, InputType::GamepadButton, event.gbutton.button, 0,
                UICommon::GetGamepadButtonText(this->sdlGamepad, static_cast<SDL_GamepadButton>(event.gbutton.button)));
            break;
        case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
            if (event.jbutton.which != selectedId || (isGamepad && page->usbFilterButtons)) continue;
            set_single_binding(capturedBinding, InputType::JoystickButton, event.jbutton.button, 0,
                QStringLiteral("button %1").arg(event.jbutton.button));
            break;
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        {
            if (event.gaxis.which != selectedId || (!isGamepad && page->usbFilterAxis) ||
                std::abs(int(event.gaxis.value)) < kAxisMotionThreshold) continue;
            QString text = string_from_const_char(SDL_GetGamepadStringForAxis(static_cast<SDL_GamepadAxis>(event.gaxis.axis)));
            text += event.gaxis.value > 0 ? QStringLiteral("+") : QStringLiteral("-");
            set_single_binding(capturedBinding, InputType::GamepadAxis, event.gaxis.axis, event.gaxis.value > 0 ? 1 : 0, text);
            break;
        }
        case SDL_EVENT_JOYSTICK_AXIS_MOTION:
            if (event.jaxis.which != selectedId || (isGamepad && page->usbFilterAxis) ||
                std::abs(int(event.jaxis.value)) < kAxisMotionThreshold) continue;
            set_single_binding(capturedBinding, InputType::JoystickAxis, event.jaxis.axis, event.jaxis.value > 0 ? 1 : 0,
                QStringLiteral("axis %1%2").arg(event.jaxis.axis).arg(event.jaxis.value > 0 ? QStringLiteral("+") : QStringLiteral("-")));
            break;
        case SDL_EVENT_JOYSTICK_HAT_MOTION:
            if (event.jhat.which != selectedId || (isGamepad && page->usbFilterButtons) ||
                event.jhat.value == SDL_HAT_CENTERED) continue;
            set_single_binding(capturedBinding, InputType::JoystickHat, event.jhat.hat, event.jhat.value,
                QStringLiteral("hat %1:%2").arg(event.jhat.hat).arg(event.jhat.value));
            break;
        default:
            continue;
        }

        page->usbDirty = true;
        this->assignUsbBinding(pageIndex, this->listeningBindingIndex, capturedBinding);
        this->manualInputChoice = true;
        const int oldPageIndex = this->listeningPageIndex;
        this->stopListeningForBinding(false);
        this->updatePageBindingButtons(oldPageIndex);
    }

    for (int i = 0; i < static_cast<int>(kBindingTargets.size()); i++)
    {
        const BindingTarget& target = kBindingTargets[static_cast<size_t>(i)];
        if (target.imageButton != N64ControllerButton::Invalid)
        {
            set_button(page->controllerImageWidget, target.imageButton, bindingPressed(page->usbBindings[i]));
        }
    }

    double inputY = bindingAxis(page->usbBindings[15], 1);
    const double inputYDown = bindingAxis(page->usbBindings[16], -1);
    if (inputY != 0.0 && inputYDown != 0.0)
    {
        inputY = 0.0;
    }
    else if (inputYDown != 0.0)
    {
        inputY = inputYDown;
    }

    double inputX = bindingAxis(page->usbBindings[18], 1);
    const double inputXLeft = bindingAxis(page->usbBindings[17], -1);
    if (inputX != 0.0 && inputXLeft != 0.0)
    {
        inputX = 0.0;
    }
    else if (inputXLeft != 0.0)
    {
        inputX = inputXLeft;
    }

    const double deadzone = static_cast<double>(page->usbDeadzoneSlider->value()) / 100.0;
    const int n64Max = page->usbRangeSlider->value();
    const int xValue = ScaleUsbStickAxis(inputX, deadzone, n64Max);
    const int yValue = ScaleUsbStickAxis(inputY, deadzone, n64Max);

    page->controllerImageWidget->SetXAxisState(n64Max > 0 ? static_cast<int>(-xValue * 100.0 / 127.0) : 0);
    page->controllerImageWidget->SetYAxisState(n64Max > 0 ? static_cast<int>(yValue * 100.0 / 127.0) : 0);
    page->controllerImageWidget->UpdateImage();
    page->axisXLabel->setText(QString::number(xValue));
    page->axisYLabel->setText(QString::number(yValue));
    return true;
}

bool UnifiedInputDialog::IsUsbModeGamecubeAdapter(uint16_t vendorId, uint16_t productId, const QString& name)
{
    // The Mayflash PC/USB identities in the bundled gamecontrollerdb can report
    // "Nintendo GameCube Controller", without "Mayflash" in either SDL name.
    if (vendorId == 0x0079 && (productId == 0x1843 || productId == 0x1844)) return true;
    if (vendorId == kGameCubeAdapterVendorId && productId == kGameCubeAdapterProductId) return false;
    const QString lowered = name.toLower();
    return lowered.contains("mayflash") && (lowered.contains("gamecube") || lowered.contains("gcn"));
}

UnifiedInputDialog::InputDetectionReport UnifiedInputDialog::ScanInputDevices(void)
{
    struct MonitorPause {
        MonitorPause() { CorePauseRaphnetMonitoring(true); }
        ~MonitorPause() { CorePauseRaphnetMonitoring(false); }
    } monitorPause;
    InputDetectionReport report;

    if (hid_init() == 0)
    {
        struct hid_device_info* devices = hid_enumerate(kRaphnetVendorId, 0);
        for (struct hid_device_info* current = devices; current != nullptr; current = current->next)
        {
            const RaphnetAdapterDef* adapter = find_raphnet_adapter(
                static_cast<uint16_t>(current->product_id), current->interface_number);
            if (adapter == nullptr)
            {
                continue;
            }

            report.foundRaphnet = true;
            report.lines.append((adapter->rawChannels == 1 ?
                tr("raphnet adapter: HID %1 raw interface detected (%2 channel)") :
                tr("raphnet adapter: HID %1 raw interface detected (%2 channels)"))
                .arg(format_usb_id(kRaphnetVendorId, static_cast<uint16_t>(current->product_id)))
                .arg(adapter->rawChannels));
        }
        hid_free_enumeration(devices);
        hidapi_done();
    }

    libusb_context* context = nullptr;
    int usbResult = libusb_init(&context);
    if (usbResult == LIBUSB_SUCCESS)
    {
        libusb_device** devices = nullptr;
        const ssize_t deviceCount = libusb_get_device_list(context, &devices);
        bool sawNativeGamecube = false;
        bool openedNativeGamecube = false;

        if (deviceCount >= 0)
        {
            for (ssize_t i = 0; i < deviceCount; i++)
            {
                libusb_device_descriptor descriptor = {};
                if (libusb_get_device_descriptor(devices[i], &descriptor) != LIBUSB_SUCCESS)
                {
                    continue;
                }
                if (descriptor.idVendor != kGameCubeAdapterVendorId ||
                    descriptor.idProduct != kGameCubeAdapterProductId)
                {
                    continue;
                }

                sawNativeGamecube = true;
                libusb_device_handle* handle = nullptr;
                const int openResult = libusb_open(devices[i], &handle);
                if (openResult == LIBUSB_SUCCESS)
                {
                    openedNativeGamecube = true;
                    libusb_close(handle);
                }
            }

            libusb_free_device_list(devices, 1);
        }

        if (openedNativeGamecube)
        {
            report.foundNativeGamecube = true;
            report.lines.append(tr("Native GameCube adapter: USB %1 detected and openable -> GameCube native")
                .arg(format_usb_id(kGameCubeAdapterVendorId, kGameCubeAdapterProductId)));
        }
        else if (sawNativeGamecube)
        {
            report.foundBlockedNativeGamecube = true;
            report.lines.append(tr("Native GameCube adapter: USB %1 detected, but access failed (check the driver and other apps)")
                .arg(format_usb_id(kGameCubeAdapterVendorId, kGameCubeAdapterProductId)));
        }
        else if (deviceCount >= 0)
        {
            report.lines.append(tr("Native GameCube adapter: USB %1 not detected")
                .arg(format_usb_id(kGameCubeAdapterVendorId, kGameCubeAdapterProductId)));
        }
        else
        {
            report.lines.append(tr("Native GameCube adapter scan failed: %1")
                .arg(QString::fromLatin1(libusb_error_name(static_cast<int>(deviceCount)))));
        }

        libusb_exit(context);
    }
    else
    {
        report.lines.append(tr("Native GameCube adapter scan unavailable: %1")
            .arg(QString::fromLatin1(libusb_error_name(usbResult))));
    }

    if (!SDL_WasInit(SDL_INIT_GAMEPAD) && !SDL_InitSubSystem(SDL_INIT_GAMEPAD))
    {
        report.lines.append(tr("SDL scan unavailable: %1").arg(QString::fromUtf8(SDL_GetError())));
        return report;
    }

    SDL_UpdateJoysticks();

    int joysticksCount = 0;
    SDL_JoystickID* joysticks = SDL_GetJoysticks(&joysticksCount);
    for (int i = 0; i < joysticksCount; i++)
    {
        const SDL_JoystickID joystickId = joysticks[i];
        const bool isGamepad = SDL_IsGamepad(joystickId);
        const char* deviceNamePtr = isGamepad ?
            SDL_GetGamepadNameForID(joystickId) :
            SDL_GetJoystickNameForID(joystickId);
        const uint16_t vendorId = isGamepad ?
            SDL_GetGamepadVendorForID(joystickId) :
            SDL_GetJoystickVendorForID(joystickId);
        const uint16_t productId = isGamepad ?
            SDL_GetGamepadProductForID(joystickId) :
            SDL_GetJoystickProductForID(joystickId);

        const QString deviceKind = isGamepad ? tr("SDL gamepad") : tr("SDL joystick");
        const QString deviceName = QString::fromUtf8(deviceNamePtr == nullptr ? "" : deviceNamePtr);
        const QString usbId = (vendorId == 0 && productId == 0) ?
            tr("VID:PID unknown") :
            tr("VID:PID %1").arg(format_usb_id(vendorId, productId));

        const bool usbModeGamecube = IsUsbModeGamecubeAdapter(vendorId, productId, deviceName);
        if (deviceName.isEmpty() && !usbModeGamecube)
        {
            report.lines.append(tr("%1 id %2: name unavailable [%3] -> ignored")
                .arg(deviceKind)
                .arg(static_cast<qlonglong>(joystickId))
                .arg(usbId));
            continue;
        }

        report.foundAnySdlDevice = true;

        const QString lowered = deviceName.toLower();
        QString classification;
        if (lowered.contains("raphnet"))
        {
            classification = report.foundRaphnet ? tr("Raphnet raw interface confirmed") : tr("Raphnet USB device; compatible raw interface not detected");
        }
        else if (usbModeGamecube)
        {
            report.foundUsbModeMayflash = true;
            classification = tr("Mayflash GameCube adapter in USB mode; switch to Wii U/NS (native) mode for better support");
        }
        else if (lowered.contains("gamecube") || lowered.contains("gcn") || lowered.contains("mayflash"))
        {
            classification = tr("GameCube-like SDL name; native mode not confirmed");
        }
        else
        {
            classification = tr("Other USB");
        }

        report.lines.append(tr("%1 id %2: \"%3\" [%4] -> %5")
            .arg(deviceKind)
            .arg(static_cast<qlonglong>(joystickId))
            .arg(deviceName, usbId, classification));
    }

    if (joysticks != nullptr)
    {
        SDL_free(joysticks);
    }

    if (!report.foundAnySdlDevice)
    {
        report.lines.append(tr("SDL scan: no named gamepad or joystick devices detected"));
    }

    return report;
}

UnifiedInputDialog::InputPluginType UnifiedInputDialog::DetectStartupPlugin(
    InputPluginType currentPlugin, const InputDetectionReport& report, std::optional<InputPluginType> preferredPlugin)
{
    // USB/keyboard is always available, including when no controller is plugged
    // in. Native adapter preferences require the corresponding usable hardware.
    if (preferredPlugin && (*preferredPlugin == InputPluginType::USB ||
        (*preferredPlugin == InputPluginType::Raphnet && report.foundRaphnet) ||
        (*preferredPlugin == InputPluginType::Gamecube && report.foundNativeGamecube)))
        return *preferredPlugin;

    // Prefer the last selected native adapter when it is still present, so
    // connecting both adapter types does not undo the user's choice.
    if (currentPlugin == InputPluginType::Raphnet && report.foundRaphnet) return currentPlugin;
    if (currentPlugin == InputPluginType::Gamecube && report.foundNativeGamecube) return currentPlugin;
    if (report.foundRaphnet) return InputPluginType::Raphnet;
    if (report.foundNativeGamecube) return InputPluginType::Gamecube;
    if (report.foundAnySdlDevice) return InputPluginType::USB;

    // A missing preferred adapter falls back to keyboard without forgetting it.
    return InputPluginType::USB;
}

std::array<UnifiedInputDialog::ControllerSource, 4> UnifiedInputDialog::DescribeControllers(void)
{
    std::array<ControllerSource, 4> sources{};
    const QString plugin = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::Core_INPUT_Plugin)).toLower();
    if (!plugin.contains(QStringLiteral("raphnetraw")) && !plugin.contains(QStringLiteral("rmg-input")))
        return sources;

    // each player as their own controller type has them
    const auto types = CoreGetInputPlayerTypes();
    const auto typeOf = [&types](size_t i) { return static_cast<InputPluginType>(types[i]); };
    const auto anyUses = [&](InputPluginType type) {
        for (size_t i = 0; i < types.size(); ++i)
            if (typeOf(i) == type) return true;
        return false;
    };

    if (anyUses(InputPluginType::Raphnet))
    {
        const auto channels = FindRaphnetChannels();
        const auto ports = raphnet_player_ports();
        const unsigned responding = CoreRaphnetRespondingPorts();
        for (size_t i = 0; i < sources.size(); ++i)
        {
            if (typeOf(i) != InputPluginType::Raphnet) continue;
            const int port = ports[i];
            sources[i].name = port >= channels.size() || channels.last().adapter == 0 ?
                tr("adapter port %1").arg(port + 1) :
                tr("adapter %1, port %2").arg(channels[port].adapter + 1).arg(channels[port].channel + 1);
            sources[i].key = QStringLiteral("raphnet:%1").arg(port);
            sources[i].connected = port < channels.size();
            sources[i].answering = responding & (1u << port);
        }
    }

    if (anyUses(InputPluginType::Gamecube))
    {
        std::array<bool, 4> enabled{};
        const std::array<SettingsID, 4> enabledSettings = {{
            SettingsID::GCAInput_Port1Enabled, SettingsID::GCAInput_Port2Enabled,
            SettingsID::GCAInput_Port3Enabled, SettingsID::GCAInput_Port4Enabled
        }};
        for (size_t port = 0; port < enabled.size(); ++port)
            enabled[port] = CoreSettingsGetBoolValue(enabledSettings[port]);
        const auto ports = ResolveGameCubeControllerPorts(
            CoreSettingsGetIntListValue(SettingsID::GCAInput_ControllerPorts), enabled);
        // Only the adapter can be seen from here, not the controllers in it.
        bool adapter = false;
        libusb_context* context = nullptr;
        if (libusb_init(&context) == LIBUSB_SUCCESS)
        {
            libusb_device** devices = nullptr;
            const ssize_t count = libusb_get_device_list(context, &devices);
            for (ssize_t i = 0; i < count && !adapter; ++i)
            {
                libusb_device_descriptor descriptor = {};
                adapter = libusb_get_device_descriptor(devices[i], &descriptor) == LIBUSB_SUCCESS &&
                    descriptor.idVendor == kGameCubeAdapterVendorId && descriptor.idProduct == kGameCubeAdapterProductId;
            }
            if (count >= 0) libusb_free_device_list(devices, 1);
            libusb_exit(context);
        }
        for (size_t i = 0; i < sources.size(); ++i)
        {
            if (typeOf(i) != InputPluginType::Gamecube) continue;
            const int port = ports[i] >= 0 ? ports[i] : static_cast<int>(i);
            sources[i].name = tr("GameCube port %1").arg(port + 1);
            sources[i].key = QStringLiteral("gamecube:%1").arg(port);
            sources[i].on = ports[i] >= 0;
            sources[i].connected = adapter;
        }
    }

    if (!anyUses(InputPluginType::USB))
        return sources;

    // The USB controllers RMG-Input can use, in its order (open_controllers).
    // Automatic leaves raphnet adapters to the raphnet players, when there are.
    const bool raphnetPlayers = anyUses(InputPluginType::Raphnet);
    std::vector<SDL_JoystickID> joysticks;
    std::vector<InputDeviceIdentity> identities;
    std::vector<int> automaticChoices;
    const bool sdl = SDL_WasInit(SDL_INIT_GAMEPAD) || SDL_InitSubSystem(SDL_INIT_GAMEPAD);
    if (sdl)
    {
        SDL_UpdateJoysticks();
        int count = 0;
        SDL_JoystickID* list = SDL_GetJoysticks(&count);
        // Reading one opens it, which can take a while, and the lobby asks at a
        // match's start. SDL gives every connection a new id, so what was read
        // holds until it's unplugged.
        static std::map<SDL_JoystickID, InputDeviceIdentity> known;
        for (auto it = known.begin(); it != known.end();)
        {
            const bool connected = std::find(list, list + count, it->first) != list + count;
            it = connected ? std::next(it) : known.erase(it);
        }
        for (int i = 0; i < count; ++i)
        {
            auto it = known.find(list[i]);
            if (it == known.end())
            {
                auto read = ReadInputDeviceIdentity(list[i]);
                // (also when it couldn't be opened: read again next time)
                if (!read.hasInputs) continue;
                it = known.emplace(list[i], std::move(read)).first;
            }
            InputDeviceIdentity identity = it->second;
            if (!raphnetPlayers || SDL_GetJoystickVendorForID(list[i]) != kRaphnetVendorId)
                automaticChoices.push_back(static_cast<int>(joysticks.size()));
            joysticks.push_back(list[i]);
            identities.push_back(std::move(identity));
        }
        if (list != nullptr) SDL_free(list);
    }
    const auto describe = [&](ControllerSource& source, int found) {
        UsbDeviceChoice device;
        device.type = InputDeviceType::Joystick;
        device.name = QString::fromStdString(identities[static_cast<size_t>(found)].name);
        device.path = QString::fromStdString(identities[static_cast<size_t>(found)].path);
        source.name = usb_device_label(device, string_from_const_char(SDL_GetJoystickNameForID(joysticks[static_cast<size_t>(found)])));
        // SDL's id for the connected device: some have no path to tell them apart.
        source.key = QStringLiteral("usb:%1").arg(joysticks[static_cast<size_t>(found)]);
    };
    // (the place among the USB/keyboard players, which Automatic goes by)
    size_t usbRank = 0;
    for (size_t i = 0; i < sources.size(); ++i)
    {
        if (typeOf(i) != InputPluginType::USB) continue;
        const size_t rank = usbRank++;
        ControllerSource& source = sources[i];
        const std::string section = usb_effective_section(static_cast<int>(i));
        const bool exists = CoreSettingsSectionExists(section);
        source.on = exists && CoreSettingsGetBoolValue(SettingsID::Input_PluggedIn, section);
        // (RMG-Input has no stock layout: with nothing bound, nothing reaches the game)
        source.bound = exists && std::any_of(kBindingTargets.begin(), kBindingTargets.end(),
            [&section](const BindingTarget& target) { return !binding_is_empty(load_usb_binding(target, section)); });
        const auto type = exists ? InputDeviceType(CoreSettingsGetIntValue(SettingsID::Input_DeviceType, section)) :
            InputDeviceType::Automatic;
        if (type == InputDeviceType::Keyboard)
        {
            source.name = tr("the keyboard");
            source.keyboard = true;
        }
        else if (type == InputDeviceType::Joystick)
        {
            const InputDeviceIdentity saved{
                CoreSettingsGetStringValue(SettingsID::Input_DeviceName, section),
                CoreSettingsGetStringValue(SettingsID::Input_DevicePath, section),
                CoreSettingsGetStringValue(SettingsID::Input_DeviceSerial, section),
                CoreSettingsGetStringValue(SettingsID::Input_DeviceGUID, section) };
            const int found = FindInputDevice(saved, identities);
            if (found >= 0)
            {
                describe(source, found);
            }
            else
            {
                source.name = saved.name.empty() ? tr("USB controller %1").arg(i + 1) : QString::fromStdString(saved.name);
                source.connected = !sdl;
            }
        }
        else
        {
            // Automatic: the Nth USB/keyboard player takes the Nth one; the
            // first, the keyboard when there's none.
            if (rank < automaticChoices.size())
            {
                describe(source, automaticChoices[rank]);
            }
            else if (rank == 0)
            {
                source.name = tr("the keyboard");
                source.keyboard = true;
            }
            else
            {
                source.name = tr("USB controller %1").arg(i + 1);
                source.connected = !sdl;
            }
        }
    }
    return sources;
}
