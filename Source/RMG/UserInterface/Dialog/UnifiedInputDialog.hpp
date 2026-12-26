#ifndef UNIFIEDINPUTDIALOG_HPP
#define UNIFIEDINPUTDIALOG_HPP

#include "RaphnetPollingHealth.hpp"

#include <common.hpp>
#include <RMG-Core/Plugins.hpp>
#include <RMG-Input/UserInterface/OptionsDialog.hpp>
#include <RMG-Input/UserInterface/HotkeysDialog.hpp>

#include <QVector>
#include <QElapsedTimer>
#include <QDialog>
#include <QStringList>
#include <QSet>
#include <array>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <map>

class QCheckBox;
class QComboBox;
class QDialogButtonBox;
class QGroupBox;
class QKeyEvent;
class QLabel;
class QPlainTextEdit;
class QPushButton;
class QRadioButton;
class QScrollArea;
class QShowEvent;
class QSlider;
class QTabWidget;
class QTimer;
class QWidget;

struct hid_device_;
typedef struct hid_device_ hid_device;
typedef struct SDL_Gamepad SDL_Gamepad;
typedef struct SDL_Joystick SDL_Joystick;

struct libusb_context;
struct libusb_device_handle;

namespace UserInterface
{
namespace Widget
{
class ControllerImageWidget;
}

namespace Dialog
{
class ProfileComboBox;

class UnifiedInputDialog : public QDialog
{
    Q_OBJECT

  public:
    enum class InputPluginType
    {
        USB = 0,
        Raphnet = 1,
        Gamecube = 2
    };
    Q_ENUM(InputPluginType)

    struct InputDetectionReport
    {
        bool foundAnySdlDevice = false;
        bool foundRaphnet = false;
        bool foundNativeGamecube = false;
        bool foundBlockedNativeGamecube = false;
        bool foundUsbModeMayflash = false;
        QStringList lines;
    };

    UnifiedInputDialog(QWidget* parent, InputPluginType currentPlugin, bool inGame = false,
        ReadGameCubeControllerState readGameCubeState = nullptr);
    ~UnifiedInputDialog(void) override;

    // Turns to a player's tab, 0 for Player 1's.
    void ShowPlayer(int player);

    // Player 1's controller type, and each player's.
    InputPluginType GetSelectedPlugin(void) const;
    std::array<InputPluginType, 4> GetPlayerTypes(void) const { return this->playerTypes; }
    bool ShouldRememberInputChoice(void) const { return this->result() == QDialog::Accepted && this->manualInputChoice; }

    static InputDetectionReport ScanInputDevices(void);
    static bool IsUsbModeGamecubeAdapter(uint16_t vendorId, uint16_t productId, const QString& name);
    static InputPluginType DetectStartupPlugin(InputPluginType currentPlugin, const InputDetectionReport& report,
        std::optional<InputPluginType> preferredPlugin = std::nullopt);

    // What an emulated controller reads with the input plugin in use, as Input
    // settings have it, for the lobby's controller choice. The name is empty
    // with another input plugin, which decides for itself.
    struct ControllerSource
    {
        QString name;           // "adapter port 2", "GameCube port 2", a controller's name, "the keyboard"
        QString key;            // the same for controllers reading the same thing; empty when it can't be told
        bool on = true;         // turned on (Enable Port)
        bool connected = true;  // plugged in now, as far as can be seen
        bool answering = true;  // raphnet: a controller answers on the adapter's port
        bool bound = true;      // something set to play with: USB/keyboard players need a button or stick direction
        bool keyboard = false;  // reads the keyboard (it has keys, not buttons)
    };
    static std::array<ControllerSource, 4> DescribeControllers(void);

  private:
    enum class PreviewBackend
    {
        None,
        Raphnet,
        Gamecube,
        USB
    };

    // a controller type's name in the type list
    static QString backendName(InputPluginType type);

    void setupUi(void);
    // The window's size for its content, as far as its screen has room (the
    // content scrolls in the rest): its first size; taller for content just
    // shown (Advanced settings), and back once it's hidden again; or, when
    // shown, inside the screen it opens on.
    enum class SizeFit
    {
        Initial,
        Grow,
        Restore,
        Screen
    };
    void sizeToContent(SizeFit fit);
    int fittingHeight(int width) const;
    void updateContentMinimumWidth(int maxWidth);
    void showEvent(QShowEvent* event) override;
    QWidget* createControllerPage(int playerIndex);
    void refreshDetection(void);
    QStringList deviceTopology(void);
    void updateWarningLabel(void);
    void offerRaphnetInputType(int pageIndex);
    void refreshUsbDevices(void);
    void updateAllPages(void);
    void updateBackendChoices(int pageIndex);
    void updatePageMode(int pageIndex);
    void updatePagePortControls(int pageIndex);
    void updatePageDeviceChoices(int pageIndex);
    void updatePageBindingButtons(int pageIndex);
    void updateSliderLabels(int pageIndex);
    // Gives a player a controller type. Player 1's takes along the players
    // who had the same type, as when the type was one for all four.
    void setPlayerType(int pageIndex, InputPluginType type);
    void readyPlayerForType(int pageIndex);
    InputPluginType typeOf(int pageIndex) const { return this->playerTypes[static_cast<size_t>(pageIndex)]; }
    bool anyPlayerUses(InputPluginType type) const;
    int currentPageIndex(void) const;
    void saveAllSettings(void);
    void saveGamecubeSettings(void);
    void saveRaphnetSettings(void);
    void loadPageSettings(int pageIndex);
    void restoreCurrentPageDefaults(void);

    void startListeningForBinding(int pageIndex, int bindingIndex);
    void stopListeningForBinding(bool restoreText);
    void clearBinding(int pageIndex, int bindingIndex);
    void setGamecubeTriggerAnalog(int pageIndex, bool leftTrigger, bool analog);
    void keyPressEvent(QKeyEvent* event) override;
    void keyReleaseEvent(QKeyEvent* event) override;
    void done(int result) override;
    bool eventFilter(QObject* object, QEvent* event) override;
    void changeEvent(QEvent* event) override;

    void openPreviewSource(void);
    void closePreviewSource(void);
    void pollPreview(void);
    void clearPreview(void);

    QList<int> playersSharingSource(int pageIndex) const;
    bool openRaphnetPreview(void);
    bool pollRaphnetPreview(void);
    void updateRaphnetDiagnostics(void);
    void selectRaphnetPollingMode(int index);
    bool confirmRaphnetDirectPolling(void);
    bool setRaphnetPollingSuspended(bool suspended);
    bool exchangeRaphnetCommand(const unsigned char* command, int commandLength, unsigned char* response, int& responseLength);

    bool openGamecubePreview(void);
    bool pollGamecubePreview(void);
    void offerGamecubeTriggerMode(int pageIndex, int port);

    bool openUsbPreview(void);
    bool pollUsbPreview(void);

  public:
    struct BindingValue
    {
        QVector<int> types;
        QVector<int> data;
        QVector<int> extraData;
        QVector<QString> text;
    };

    struct UsbDeviceChoice
    {
        InputDeviceType type = InputDeviceType::Keyboard;
        SDL_JoystickID id = 0;
        bool isGamepad = false;
        QString name = QStringLiteral("Keyboard");
        QString path;
        QString serial;
        uint16_t vendorId = 0;
        uint16_t productId = 0;
        bool connected = true;
        QString guid;
        QString displayName;
    };

    struct ControllerPage
    {
        QComboBox* backendComboBox = nullptr;
        QComboBox* deviceComboBox = nullptr;
        // GameCube adapter only: the pak the game sees, offline and online
        QLabel* gamecubePakLabel = nullptr;
        QComboBox* gamecubePakComboBox = nullptr;
        QWidget* profileControls = nullptr;
        ProfileComboBox* profileComboBox = nullptr;
        QPushButton* usbOptionsButton = nullptr;
        QPushButton* usbHotkeysButton = nullptr;
        // Options and Hotkeys, stacked beside the profile's frame
        QWidget* profileActions = nullptr;
        QString usbProfileName;
        QString usbFallbackProfileName;
        QString gamecubeProfileName;
        std::string gamecubeSection;
        OptionsDialogSettings usbOptions;
        QList<UserInterface::HotkeySettingMapping> usbHotkeys;
        QLabel* statusLabel = nullptr;
        QCheckBox* pluggedInCheckBox = nullptr;
        QGroupBox* mappingsGroupBox = nullptr;
        QGroupBox* usbStickGroupBox = nullptr;
        QGroupBox* gamecubeStickGroupBox = nullptr;
        QGroupBox* gamecubeTriggerGroupBox = nullptr;
        QGroupBox* analogMappingsGroupBox = nullptr;
        QGroupBox* portGroupBox = nullptr;
        QWidget* messageArea = nullptr;
        QLabel* messages = nullptr;
        QVector<QPushButton*> bindingButtons;
        QVector<QPushButton*> clearButtons;
        QVector<BindingValue> usbBindings;
        QVector<int> gamecubeBindings;
        QSlider* usbDeadzoneSlider = nullptr;
        QSlider* usbRangeSlider = nullptr;
        QCheckBox* realN64RangeCheckBox = nullptr;
        QLabel* usbDeadzoneValueLabel = nullptr;
        QLabel* usbRangeValueLabel = nullptr;
        QSlider* gamecubeDeadzoneSlider = nullptr;
        QSlider* gamecubeSensitivitySlider = nullptr;
        QSlider* gamecubeTriggerThresholdSlider = nullptr;
        QRadioButton* gamecubeLeftTriggerDigitalRadioButton = nullptr;
        QRadioButton* gamecubeLeftTriggerAnalogRadioButton = nullptr;
        QRadioButton* gamecubeRightTriggerDigitalRadioButton = nullptr;
        QRadioButton* gamecubeRightTriggerAnalogRadioButton = nullptr;
        QLabel* gamecubeDeadzoneValueLabel = nullptr;
        QLabel* gamecubeSensitivityValueLabel = nullptr;
        QLabel* gamecubeTriggerThresholdValueLabel = nullptr;
        QLabel* axisXLabel = nullptr;
        QLabel* axisYLabel = nullptr;
        Widget::ControllerImageWidget* controllerImageWidget = nullptr;
        UsbDeviceChoice usbDevice;
        bool usbEnabled = false;
        bool usbDirty = false;
        bool usbFilterButtons = true;
        bool usbFilterAxis = true;
        bool gamecubeEnabled = false;
        int gamecubePort = 0;
        int gamecubeCButtonThreshold = 40;
        std::string usbSection;
        std::string usbGameSection;
    };

  private:
    struct ProfileState
    {
        QVector<BindingValue> bindings;
        QVector<int> gamecubeBindings;
        UsbDeviceChoice device;
        bool enabled = false;
        int deadzone = 0;
        int range = 100;
        bool n64Range = true;
        int triggerThreshold = 50;
        int cButtonThreshold = 40;
        bool leftAnalog = true;
        bool rightAnalog = true;
        OptionsDialogSettings options;
        QList<UserInterface::HotkeySettingMapping> hotkeys;
    };
    ProfileState readProfile(bool usb, const std::string& section, int player);
    ProfileState captureProfile(int player, bool usb) const;
    void applyProfile(int player, bool usb, const ProfileState& profile);
    void writeProfile(bool usb, const std::string& section, const ProfileState& profile);
    void rememberProfile(int player);
    void updateProfileChoices(int player);
    void selectProfile(int player);
    void addProfile(int player);
    // Why a new profile, or this one, can't have the name; empty when it can.
    // (usb: among the USB/keyboard profiles, else the GameCube ones)
    QString profileNameError(bool usb, const QString& newName, const QString& name = QString()) const;
    void renameProfile(bool usb, const QString& name, const QString& newName);
    void removeProfile(bool usb, const QString& name);
    void openUsbOptions(int player);
    void openUsbHotkeys(int player);
    void assignUsbBinding(int player, int binding, const BindingValue& value);
    void assignGamecubeBinding(int player, int binding, int input);
    std::map<std::string, ProfileState> usbProfileEdits;
    std::map<std::string, ProfileState> gamecubeProfileEdits;
    QStringList usbProfileNames;
    QStringList gamecubeProfileNames;
    QSet<QString> removedUsbProfiles;
    QSet<QString> removedGamecubeProfiles;
    UserInterface::HotkeysDialog* currentHotkeysDialog = nullptr;
    int usbControllerMode = 0;

    std::array<InputPluginType, 4> playerTypes{{ InputPluginType::USB, InputPluginType::USB,
        InputPluginType::USB, InputPluginType::USB }};
    bool inGame = false;
    ReadGameCubeControllerState readGameCubeState = nullptr;
    InputDetectionReport detectionReport;
    PreviewBackend previewBackend = PreviewBackend::None;

    QVector<ControllerPage*> controllerPages;
    QVector<UsbDeviceChoice> usbDevices;
    QScrollArea* settingsScrollArea = nullptr;
    // the height before Advanced settings made the window taller, and after
    int grownFromHeight = -1;
    int grownToHeight = -1;
    QTabWidget* tabWidget = nullptr;
    QCheckBox* debugDevicesCheckBox = nullptr;
    QGroupBox* detectedDevicesGroupBox = nullptr;
    QPlainTextEdit* detectedDevicesPlainTextEdit = nullptr;
    QTimer* deviceTimer = nullptr;
    QStringList lastDeviceTopology;
    QDialogButtonBox* buttonBox = nullptr;
    QTimer* pollTimer = nullptr;
    QLabel* raphnetTimingLabel = nullptr;
    QLabel* raphnetSummaryLabel = nullptr;
    QWidget* raphnetPollingControls = nullptr;
    QComboBox* raphnetPollingModeComboBox = nullptr;
    int raphnetPollingMode = 0;
    int initialRaphnetPollingMode = 0;
    bool raphnetDirectWarningAccepted = false;
    QElapsedTimer listeningTimer;
    // Each player's adapter port: an index into raphnetChannels, as the plugin numbers them.
    std::array<int, 4> raphnetPorts{{ 0, 1, 2, 3 }};
    // Each GameCube player's pak (CoreNetplayPak values: 0 none, 2 Rumble Pak),
    // offline and in online matches.
    std::array<int, 4> gamecubePaks{{ 0, 0, 0, 0 }};
    RaphnetPollingHealth raphnetPollingHealth;
    QString raphnetMeasurementDevice;
    QElapsedTimer raphnetMeasurementTimer;
    bool settingsLoaded = false;
    bool manualInputChoice = false;
    QSet<QString> raphnetUsbPrompts;
    int previousPageIndex = 0;
    uint8_t gamecubeEndpointIn = 0x81;
    uint8_t gamecubeEndpointOut = 0x02;

    hid_device* hidDevice = nullptr;
    int raphnetReportSize = 63;
    int raphnetUnanswered = 0; // commands in a row the adapter hasn't answered
    // The raw channels of every raphnet adapter, in the plugin's order: adapters
    // as HID lists them, each one's channels in turn.
    struct RaphnetChannel
    {
        QString path;
        int reportSize = 63;
        int adapter = 0;
        int channel = 0;
    };
    static QVector<RaphnetChannel> FindRaphnetChannels(void);
    static QString RaphnetPortName(const QVector<RaphnetChannel>& channels, int port);
    QVector<RaphnetChannel> raphnetChannels;
    // The open adapter's channel the input test reads.
    int raphnetPreviewChannel = 0;

    libusb_context* usbContext = nullptr;
    libusb_device_handle* gamecubeHandle = nullptr;
    bool gamecubeInterfaceClaimed = false;
    bool gamecubeSelectedPortMissingController = false;
    bool gamecubeTriggerPromptShown = false;
    struct GamecubeTriggerObservation
    {
        struct Trigger
        {
            int minimum = UINT8_MAX;
            int maximum = 0;

            bool wasHeld(int threshold) const { return minimum > threshold && maximum - minimum <= 4; }
        };
        QElapsedTimer connectedSince;
        Trigger left;
        Trigger right;
        void observe(const GameCubeAdapterControllerState& state);
    };
    std::array<GamecubeTriggerObservation, 4> gamecubeTriggerObservations;

    SDL_Gamepad* sdlGamepad = nullptr;
    SDL_Joystick* sdlJoystick = nullptr;

    int listeningPageIndex = -1;
    int listeningBindingIndex = -1;
    bool listeningArmed = false;
    std::unordered_map<int, bool> keyboardState;
};
} // namespace Dialog
} // namespace UserInterface

#endif // UNIFIEDINPUTDIALOG_HPP
