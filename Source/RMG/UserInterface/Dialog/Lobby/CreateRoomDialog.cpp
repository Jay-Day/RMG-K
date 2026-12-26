/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifdef NETPLAY

#include "CreateRoomDialog.hpp"

#include "GameSettingsDialog.hpp"
#include "LobbyWidgets.hpp"

#include <QApplication>
#include <QButtonGroup>
#include <QComboBox>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QLabel>
#include <QSettings>
#include <QFileInfo>
#include <QFocusEvent>
#include <QIcon>
#include <QPainter>
#include <QSignalBlocker>
#include <QStyle>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
    constexpr int kFieldGap = 13;

    // Red text under a field, and its red border, or neither.
    void showFieldError(QLineEdit* field, QLabel* label, const QString& error)
    {
        label->setText(error);
        const QString state = error.isEmpty() ? QString() : QStringLiteral("error");
        if (field->property("state").toString() != state)
        {
            field->setProperty("state", state);
            field->style()->unpolish(field);
            field->style()->polish(field);
        }
    }

    // The gap under a field's row, with the line its error goes on: nothing
    // moves as that comes and goes.
    QLabel* fieldErrorLabel(QWidget* parent)
    {
        auto* label = new QLabel(parent);
        label->setFont(LobbyTheme::uiFont(11));
        label->setProperty("role", "bad");
        label->setFixedHeight(std::max(kFieldGap, label->fontMetrics().height() + 2));
        return label;
    }
} // namespace

CreateRoomDialog::CreateRoomDialog(const QString& defaultUsername, const QString& defaultRoomName,
                                   const QString& gameName, const QString& gameMd5,
                                   QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(tr("Create Room"));
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setModal(true);
    setFixedWidth(450);
    // The game comes from the lobby's shared picker, not a picker of our own.
    m_romName = gameName;
    m_romMd5  = gameMd5;
    buildUi(defaultUsername, defaultRoomName);
    if (m_gameLabel)
        m_gameLabel->setText(gameName.isEmpty() ? QStringLiteral("—") : gameName);
    if (m_tile)
        m_tile->setGame(gameName);
    loadDefaults();
    validateInput();
}

void CreateRoomDialog::setCoverPath(const QString& coverPath)
{
    if (m_tile)
        m_tile->setGame(m_romName, coverPath);
}

void CreateRoomDialog::setGameOptionsCheck(
    std::function<bool(const QStringList&, const QMap<QString, QString>&, QString&)> check)
{
    m_gameOptionsCheck = std::move(check);
}

void CreateRoomDialog::setRomPath(const QString& romPath)
{
    m_romPath = romPath;
}

void CreateRoomDialog::setMinimumPlayers(int players)
{
    m_minimumPlayers = players;
    for (auto* button : m_playersGroup->buttons())
    {
        const bool fits = m_playersGroup->id(button) >= players;
        button->setEnabled(fits);
        button->setToolTip(fits ? QString() : tr("You have %1 players on this PC.").arg(players));
    }
    if (m_playersGroup->checkedId() < players)
    {
        if (auto* button = m_playersGroup->button(players))
            button->setChecked(true);
    }
}

void CreateRoomDialog::setJoinLimitsAllowed(bool wiredOnly, bool maxPing)
{
    if (wiredOnly == m_wiredOnlyAllowed && maxPing == m_maxPingAllowed)
        return;
    m_wiredOnlyAllowed = wiredOnly;
    m_maxPingAllowed = maxPing;
    // Hidden, a field keeps what's picked in it (saveDefaults).
    m_maxPingBox->setVisible(maxPing);
    m_connectionBox->setVisible(wiredOnly);
    m_limitsRow->setVisible(maxPing || wiredOnly);
    // Open, the window fits the form again, measured with the fields as they
    // are now (the layout only catches up later on its own); on its way to
    // being shown, it does that anyway.
    if (isVisible())
    {
        layout()->activate();
        adjustSize();
    }
}

void CreateRoomDialog::buildUi(const QString& defaultUsername, const QString& defaultRoomName)
{
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Header: the game this room will play.
    auto* header = new LobbyBand(this);
    auto* headerLay = new QHBoxLayout(header);
    headerLay->setContentsMargins(18, 12, 18, 12);
    headerLay->setSpacing(12);
    m_tile = new CartridgeTile(CartridgeTile::Size::Small, header);
    headerLay->addWidget(m_tile);
    auto* titles = new QVBoxLayout;
    titles->setSpacing(1);
    auto* title = new QLabel(tr("Create Room").toUpper(), header);
    title->setFont(LobbyTheme::pixelFont(15, 0.5));
    titles->addWidget(title);
    m_gameLabel = new QLabel(header);
    m_gameLabel->setFont(LobbyTheme::uiFont(11));
    m_gameLabel->setProperty("role", "muted");
    m_gameLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    titles->addWidget(m_gameLabel);
    headerLay->addLayout(titles, 1);
    root->addWidget(header);

    auto* rule = new QFrame(this);
    rule->setObjectName("FieldRule");
    root->addWidget(rule);

    auto* body = new QVBoxLayout;
    m_body = body;
    body->setContentsMargins(18, 14, 18, 14);
    body->setSpacing(0);

    const auto makeFieldLabel = [this](const QString& text) {
        auto* label = new QLabel(text.toUpper(), this);
        QFont font = LobbyTheme::uiFont(10, QFont::DemiBold);
        font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
        label->setFont(font);
        label->setProperty("role", "muted");
        return label;
    };
    const auto makeSegment = [this](const QString& text) {
        auto* button = new SegmentButton(text, this);
        button->setProperty("seg", true);
        button->setCheckable(true);
        button->setAutoDefault(false);
        button->setCursor(Qt::PointingHandCursor);
        button->setFont(LobbyTheme::uiFont(12, QFont::DemiBold));
        return button;
    };

    auto* nameBox = new QVBoxLayout;
    nameBox->setSpacing(6);
    nameBox->addWidget(makeFieldLabel(tr("Room name")));
    m_nameEdit = new QLineEdit(this);
    m_nameEdit->setMaxLength(48);
    m_nameEdit->setMinimumHeight(38);
    if (!defaultRoomName.isEmpty())
        m_nameEdit->setText(defaultRoomName);
    else if (!defaultUsername.isEmpty())
        m_nameEdit->setText(QString(tr("%1's Room")).arg(defaultUsername));
    else
        m_nameEdit->setPlaceholderText(tr("My Room"));
    nameBox->addWidget(m_nameEdit);
    body->addLayout(nameBox);
    m_nameError = fieldErrorLabel(this);
    m_nameError->setObjectName("RoomNameError");
    body->addWidget(m_nameError);

    auto* choices = new QHBoxLayout;
    choices->setSpacing(14);

    auto* playersBox = new QVBoxLayout;
    playersBox->setSpacing(6);
    playersBox->addWidget(makeFieldLabel(tr("Players")));
    auto* playersSeg = new QFrame(this);
    playersSeg->setObjectName("Seg");
    auto* playersLay = new QHBoxLayout(playersSeg);
    playersLay->setContentsMargins(3, 3, 3, 3);
    playersLay->setSpacing(3);
    m_playersGroup = new QButtonGroup(this);
    for (int seats = 2; seats <= 4; ++seats)
    {
        auto* button = makeSegment(QString::number(seats));
        button->setObjectName(QString("PlayersSeg%1").arg(seats));
        m_playersGroup->addButton(button, seats);
        playersLay->addWidget(button);
    }
    m_playersGroup->button(2)->setChecked(true);
    playersBox->addWidget(playersSeg);
    choices->addLayout(playersBox);

    auto* joinBox = new QVBoxLayout;
    joinBox->setSpacing(6);
    joinBox->addWidget(makeFieldLabel(tr("Who can join")));
    auto* joinSeg = new QFrame(this);
    joinSeg->setObjectName("Seg");
    auto* joinLay = new QHBoxLayout(joinSeg);
    joinLay->setContentsMargins(3, 3, 3, 3);
    joinLay->setSpacing(3);
    m_anyoneButton = makeSegment(tr("Anyone"));
    m_anyoneButton->setChecked(true);
    m_anyoneButton->setIcon(LobbyTheme::segmentIcon(QStringLiteral("global-line"), 14, devicePixelRatioF()));
    m_passwordButton = makeSegment(tr("Password"));
    m_passwordButton->setObjectName("PasswordSeg");
    m_passwordButton->setIcon(LobbyTheme::segmentIcon(QStringLiteral("lock-line"), 14, devicePixelRatioF()));
    auto* joinGroup = new QButtonGroup(this);
    joinGroup->addButton(m_anyoneButton);
    joinGroup->addButton(m_passwordButton);
    joinLay->addWidget(m_anyoneButton, 1);
    joinLay->addWidget(m_passwordButton, 1);
    joinBox->addWidget(joinSeg);
    choices->addLayout(joinBox, 1);
    body->addLayout(choices);

    // The password's own line, while the room has one. Without, its room is
    // at the form's end (onPasswordToggled), so the window stays as it is.
    m_passwordBox = new QWidget(this);
    auto* passwordLay = new QVBoxLayout(m_passwordBox);
    passwordLay->setContentsMargins(0, kFieldGap, 0, 0);
    m_passwordEdit = new QLineEdit(m_passwordBox);
    m_passwordEdit->setObjectName("RoomPasswordEdit");
    m_passwordEdit->setPlaceholderText(tr("Room password"));
    m_passwordEdit->setEnabled(false);
    passwordLay->addWidget(m_passwordEdit);
    QSizePolicy passwordPolicy = m_passwordBox->sizePolicy();
    passwordPolicy.setRetainSizeWhenHidden(true);
    m_passwordBox->setSizePolicy(passwordPolicy);
    m_passwordBox->setVisible(false);
    m_passwordError = fieldErrorLabel(this);
    m_passwordError->setObjectName("RoomPasswordError");
    body->addWidget(m_passwordError);

    // Who the room takes, by connection. The server checks both on every join.
    // A lobby can turn either off (setJoinLimitsAllowed): its field goes and
    // the other has the row; with both off, the row goes, its gap with it.
    m_limitsRow = new QWidget(this);
    auto* limits = new QHBoxLayout(m_limitsRow);
    limits->setContentsMargins(0, 0, 0, kFieldGap);
    limits->setSpacing(14);
    m_maxPingBox = new QWidget(m_limitsRow);
    auto* pingBox = new QVBoxLayout(m_maxPingBox);
    pingBox->setContentsMargins(0, 0, 0, 0);
    pingBox->setSpacing(6);
    pingBox->addWidget(makeFieldLabel(tr("Max ping")));
    m_maxPingCombo = new LobbyComboBox(this);
    m_maxPingCombo->setObjectName("MaxPingCombo");
    m_maxPingCombo->setMinimumHeight(36); // the Connection segments' height
    fillPingLimitCombo(m_maxPingCombo);
    m_maxPingCombo->setToolTip(tr("Uses their measured ping to you, or an estimate from where they are."));
    pingBox->addWidget(m_maxPingCombo);
    limits->addWidget(m_maxPingBox, 1);

    m_connectionBox = new QWidget(m_limitsRow);
    auto* wifiBox = new QVBoxLayout(m_connectionBox);
    wifiBox->setContentsMargins(0, 0, 0, 0);
    wifiBox->setSpacing(6);
    wifiBox->addWidget(makeFieldLabel(tr("Connection")));
    auto* wifiSeg = new QFrame(this);
    wifiSeg->setObjectName("Seg");
    auto* wifiLay = new QHBoxLayout(wifiSeg);
    wifiLay->setContentsMargins(3, 3, 3, 3);
    wifiLay->setSpacing(3);
    m_anyConnectionButton = makeSegment(tr("Any"));
    m_anyConnectionButton->setChecked(true);
    m_anyConnectionButton->setIcon(LobbyTheme::segmentIcon(QStringLiteral("wifi-line"), 14, devicePixelRatioF()));
    m_wiredOnlyButton = makeSegment(tr("Wired only"));
    m_wiredOnlyButton->setObjectName("WiredOnlySeg");
    const auto wiredIcon = [ratio = devicePixelRatioF()](const QColor& color) {
        QPixmap icon(QSize(14, 14) * ratio);
        icon.setDevicePixelRatio(ratio);
        icon.fill(Qt::transparent);
        QPainter painter(&icon);
        ConnectionGlyph::paintSymbol(painter, QRectF(0, 0, 14, 14), QStringLiteral("lan"), color);
        painter.end();
        return icon;
    };
    m_wiredOnlyButton->setIcon(LobbyTheme::segmentIcon(wiredIcon(LobbyTheme::tokens().ink2),
                                                       wiredIcon(LobbyTheme::tokens().ink)));
    auto* wifiGroup = new QButtonGroup(this);
    wifiGroup->addButton(m_anyConnectionButton);
    wifiGroup->addButton(m_wiredOnlyButton);
    wifiLay->addWidget(m_anyConnectionButton, 1);
    wifiLay->addWidget(m_wiredOnlyButton, 1);
    wifiBox->addWidget(wifiSeg);
    limits->addWidget(m_connectionBox, 1);
    body->addWidget(m_limitsRow);

    // What the game options packs offer for this game: a preset, a set saved
    // under a name, or one made in the Custom view, the same list and button
    // as the room's. The room starts with it; the room's own list changes it later.
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
    if (!catalog.isEmpty())
    {
        auto* settingsBox = new QVBoxLayout;
        settingsBox->setSpacing(6);
        settingsBox->addWidget(makeFieldLabel(tr("Game settings")));
        auto* settingsRow = new QHBoxLayout;
        settingsRow->setSpacing(8);
        m_gameSettingsCombo = new GameSettingsCombo(this);
        connect(m_gameSettingsCombo, &GameSettingsCombo::entriesChanged, this,
                [this]() { fillGameSettings(gameSettingsChoice()); });
        m_gameSettingsCombo->setObjectName("CreateGameSettingsCombo");
        m_gameSettingsCombo->setMinimumHeight(34);
        m_gameSettingsCombo->setAccessibleName(tr("Game settings"));
        settingsRow->addWidget(m_gameSettingsCombo, 1);
        m_gameSettingsButton = new LobbyButton(tr("Customize..."), LobbyButton::Kind::Secondary, this);
        m_gameSettingsButton->setObjectName("CreateGameSettingsButton");
        m_gameSettingsButton->setIconName(QStringLiteral("edit-line"));
        m_gameSettingsButton->setButtonSize(LobbyButton::Size::Medium);
        settingsRow->addWidget(m_gameSettingsButton);
        settingsBox->addLayout(settingsRow);
        body->addLayout(settingsBox);
        body->addSpacing(kFieldGap);
        fillGameSettings(GameSettingsChoice());
        connect(m_gameSettingsCombo, QOverload<int>::of(&QComboBox::activated), this, &CreateRoomDialog::onGameSettingsPicked);
        connect(m_gameSettingsButton, &QPushButton::clicked, this, &CreateRoomDialog::openCustomGameSettings);
    }

    m_liveReplaySwitch = new ToggleSwitch(tr("Allow spectators"), this);
    m_liveReplaySwitch->setObjectName("LiveReplaySwitch");
    body->addWidget(m_liveReplaySwitch);
    body->addWidget(m_passwordBox);
    root->addLayout(body);
    // a taller window keeps the form together, its buttons at the bottom
    root->addStretch(1);

    auto* footRule = new QFrame(this);
    footRule->setObjectName("FieldRule");
    root->addWidget(footRule);

    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(18, 11, 18, 15);
    footer->setSpacing(10);
    // Beside the button: what's in the way of creating, or how it's going.
    m_statusLabel = new QLabel(this);
    m_statusLabel->setObjectName("CreateRoomStatus");
    m_statusLabel->setFont(LobbyTheme::uiFont(11));
    m_statusLabel->setProperty("role", "bad");
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    m_statusLabel->setVisible(false);
    footer->addWidget(m_statusLabel, 1);
    // Takes the room only while the line is hidden.
    footer->addStretch(0);
    m_cancelButton = new LobbyButton(tr("Cancel"), LobbyButton::Kind::Ghost, this);
    m_createButton = new LobbyButton(tr("Create"), LobbyButton::Kind::Primary, this);
    m_createButton->setObjectName("CreateButton");
    m_createButton->setIconName(QStringLiteral("add-line"));
    m_createButton->setPixelLabel(true);
    m_createButton->setButtonSize(LobbyButton::Size::Large);
    m_cancelButton->setButtonSize(LobbyButton::Size::Large);
    m_createButton->setDefault(true); // explicitly: Enter = Create when focus is on Create
    footer->addWidget(m_cancelButton);
    footer->addWidget(m_createButton);
    root->addLayout(footer);

    connect(m_cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(m_createButton, &QPushButton::clicked, this, &CreateRoomDialog::onCreateClicked);

    // Validation hooks
    connect(m_nameEdit,       &QLineEdit::textChanged, this, &CreateRoomDialog::validateInput);
    connect(m_passwordButton, &QPushButton::toggled,   this, &CreateRoomDialog::onPasswordToggled);
    connect(m_passwordEdit,   &QLineEdit::textChanged, this, &CreateRoomDialog::validateInput);
    m_nameEdit->installEventFilter(this);
    m_passwordEdit->installEventFilter(this);
}

bool CreateRoomDialog::eventFilter(QObject* watched, QEvent* event)
{
    // Leaving a field empty is when it says what it needs; switching to
    // another window isn't, nor is pressing what does away with the field.
    if (event->type() == QEvent::FocusOut && isVisible() && (watched == m_nameEdit || watched == m_passwordEdit))
    {
        const Qt::FocusReason reason = static_cast<QFocusEvent*>(event)->reason();
        const QWidget* to = QApplication::focusWidget();
        if (reason != Qt::ActiveWindowFocusReason && reason != Qt::PopupFocusReason && to != m_cancelButton &&
            !(watched == m_passwordEdit && to == m_anyoneButton))
        {
            if (watched == m_nameEdit && m_nameEdit->text().trimmed().isEmpty())
                m_nameChecked = true;
            if (watched == m_passwordEdit && m_passwordEdit->text().isEmpty())
                m_passwordChecked = true;
            validateInput();
        }
    }
    return QDialog::eventFilter(watched, event);
}

void CreateRoomDialog::setStatus(const QString& text, bool bad)
{
    m_statusLabel->setText(text);
    m_statusLabel->setVisible(!text.isEmpty());
    const QString role = bad ? QStringLiteral("bad") : QStringLiteral("muted");
    if (m_statusLabel->property("role").toString() != role)
    {
        m_statusLabel->setProperty("role", role);
        m_statusLabel->style()->unpolish(m_statusLabel);
        m_statusLabel->style()->polish(m_statusLabel);
    }
}

QString CreateRoomDialog::displayGameName(const QString& goodName, const QString& filePath)
{
    QString name = goodName.trimmed();
    if (name.isEmpty() || name.endsWith("(unknown rom)") || name.endsWith("(unknown disk)"))
    {
        name = QFileInfo(filePath).fileName();
    }
    // Strip "(unknown rom)" suffix even from otherwise-named entries, matches
    // what the Kaillera dialog does.
    const QString suffix = " (unknown rom)";
    if (name.endsWith(suffix))
        name.chop(suffix.length());
    return name;
}

QString CreateRoomDialog::pingLimitText(int maxPingMs)
{
    return maxPingMs > 0 ? tr("≤ %1 ms").arg(maxPingMs) : tr("Any ping");
}

void CreateRoomDialog::fillPingLimitCombo(QComboBox* combo)
{
    const qreal ratio = combo->devicePixelRatioF();
    combo->setIconSize(QSize(16, 14));
    for (const int limit : pingLimits())
        combo->addItem(QIcon(LobbyTheme::pingLimitIcon(limit, LobbyTheme::tokens().ink2, ratio)),
                       pingLimitText(limit), limit);
}

void CreateRoomDialog::onPasswordToggled(bool enabled)
{
    m_passwordEdit->setEnabled(enabled);
    m_body->removeWidget(m_passwordBox);
    m_body->insertWidget(enabled ? m_body->indexOf(m_passwordError) : -1, m_passwordBox);
    m_passwordBox->setVisible(enabled);
    // A fresh field: nothing to say until it's left empty or Create is pressed.
    m_passwordChecked = false;
    if (!enabled)
        m_passwordEdit->clear();
    validateInput();
    if (enabled)
        m_passwordEdit->setFocus();
}

void CreateRoomDialog::validateInput()
{
    const QString name = m_nameEdit->text().trimmed();
    const bool   hasRom = !m_romMd5.isEmpty();
    const bool passwordRequired = m_passwordButton->isChecked();
    const QString pwd  = m_passwordEdit->text();

    // A field's problem goes under it, once it was left empty or Create was
    // pressed; Create then points at it. What the form can't fix goes by the
    // button, which stays off.
    showFieldError(m_nameEdit, m_nameError,
                   m_nameChecked && name.isEmpty() ? tr("Room name is required.") : QString());
    showFieldError(m_passwordEdit, m_passwordError,
                   m_passwordChecked && passwordRequired && pwd.isEmpty() ? tr("Password is required.") : QString());
    setStatus(hasRom ? QString() : tr("Add a ROM to your library before creating a room."), true);
    m_createButton->setEnabled(hasRom);
}

void CreateRoomDialog::onCreateClicked()
{
    m_nameChecked = true;
    m_passwordChecked = m_passwordButton->isChecked();
    validateInput();
    if (!m_nameError->text().isEmpty())
    {
        m_nameEdit->setFocus();
        return;
    }
    if (!m_passwordError->text().isEmpty())
    {
        m_passwordEdit->setFocus();
        return;
    }
    if (!m_createButton->isEnabled())
        return;

    // The legacy room seeds stay at their loadDefaults() values.
    m_name = m_nameEdit->text().trimmed();
    // m_romName / m_romMd5 were set from the lobby picker in the constructor.
    m_romRegion  = ""; // baked into the ROM; resolved later via md5 lookup
    m_maxPlayers = m_playersGroup->checkedId();
    m_password   = m_passwordButton->isChecked() ? m_passwordEdit->text() : QString();
    m_maxPing    = m_maxPingAllowed ? m_maxPingCombo->currentData().toInt() : 0;
    m_wiredOnly  = m_wiredOnlyAllowed && m_wiredOnlyButton->isChecked();

    setFormEnabled(false);
    setStatus(tr("Creating room..."), false);
    adjustSize();
    emit createRequested();
}

void CreateRoomDialog::accept()
{
    saveDefaults();
    QDialog::accept();
}

QString CreateRoomDialog::romSettingsGroup(const QString& romMd5)
{
    return QStringLiteral("Lobby/CreateRoom/%1").arg(romMd5.toUpper());
}

void CreateRoomDialog::showCreateFailure(const QString& reason)
{
    setFormEnabled(true);
    QString human = reason;
    if (reason == "already_in_room") human = tr("You're already in a room. Leave it first.");
    else if (reason == "invalid_payload") human = tr("Server rejected the room settings.");
    else if (reason == "not_enough_seats") human = tr("It needs a seat for everyone on this PC.");
    setStatus(QString(tr("Couldn't create room: %1")).arg(human), true);
    adjustSize();
}

void CreateRoomDialog::setFormEnabled(bool enabled)
{
    m_nameEdit->setEnabled(enabled);
    for (auto* button : m_playersGroup->buttons())
        button->setEnabled(enabled && m_playersGroup->id(button) >= m_minimumPlayers);
    m_anyoneButton->setEnabled(enabled);
    m_passwordButton->setEnabled(enabled);
    m_maxPingCombo->setEnabled(enabled);
    m_anyConnectionButton->setEnabled(enabled);
    m_wiredOnlyButton->setEnabled(enabled);
    m_liveReplaySwitch->setEnabled(enabled);
    if (m_gameSettingsCombo)
    {
        m_gameSettingsCombo->setEnabled(enabled);
        m_gameSettingsButton->setEnabled(enabled);
    }
    m_passwordEdit->setEnabled(enabled && m_passwordButton->isChecked());
    m_createButton->setEnabled(enabled);
}

void CreateRoomDialog::loadDefaults()
{
    QSettings s("RMG-K", "n02");
    s.beginGroup("Lobby/CreateRoom");
    if (s.contains("MaxPlayers"))
    {
        if (auto* button = m_playersGroup->button(s.value("MaxPlayers").toInt()))
            button->setChecked(true);
    }
    // Seed legacy room fields for older clients. Current clients publish their
    // own rollback settings after entering the room.
    if (s.contains("Delay")) m_delay = s.value("Delay").toInt();
    m_prediction = 7;
    const int maxPing = m_maxPingCombo->findData(s.value("MaxPing", 0).toInt());
    m_maxPingCombo->setCurrentIndex(std::max(0, maxPing));
    (s.value("WiredOnly", false).toBool() ? m_wiredOnlyButton : m_anyConnectionButton)->setChecked(true);
    s.endGroup();
    m_liveReplaySwitch->setChecked(s.value("RollbackLobby/LiveReplayEnabled", true).toBool());

    // The last room made for this game, where there was one, goes before the
    // last room made for any game.
    if (m_romMd5.isEmpty())
        return;
    s.beginGroup(romSettingsGroup(m_romMd5));
    if (auto* button = m_playersGroup->button(s.value("MaxPlayers").toInt()))
        button->setChecked(true);
    const int romMaxPing = m_maxPingCombo->findData(s.value("MaxPing", -1).toInt());
    if (romMaxPing >= 0)
        m_maxPingCombo->setCurrentIndex(romMaxPing);
    if (s.contains("WiredOnly"))
        (s.value("WiredOnly").toBool() ? m_wiredOnlyButton : m_anyConnectionButton)->setChecked(true);
    if (s.contains("LiveReplay"))
        m_liveReplaySwitch->setChecked(s.value("LiveReplay").toBool());

    // The last named game settings: Default with none remembered, a preset
    // by id, or a saved set by id (Default once it's deleted).
    if (m_gameSettingsCombo)
    {
        const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
        fillGameSettings(catalog.rememberedChoice(s, catalog.savedSets(m_romMd5)));
    }
    s.endGroup();
}

void CreateRoomDialog::fillGameSettings(const GameSettingsChoice& current)
{
    if (!m_gameSettingsCombo)
        return;
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
    int index = 0;
    // The server's own limit isn't known before the room exists; the room
    // checks the set again against it.
    const auto items = catalog.listItems(catalog.savedSets(m_romMd5), current, unsavedChoice(),
                                         CoreGameOptionsMaxOptions, &index);
    m_gameSettingsCombo->setItems(m_romMd5, items);
    const QSignalBlocker blocker(m_gameSettingsCombo);
    m_gameSettingsCombo->setCurrentIndex(index);
    m_gameSettingsData = current.data();
    m_gameSettingsOptions = current.Options;
    m_gameSettingsLists = current.Lists;
    const CoreGameOptionPresetInfo* preset =
        current.Type == GameSettingsChoice::Kind::Preset ? catalog.offeredPreset(current.Id) : nullptr;
    m_gameSettingsRuleset = preset && preset->Server;
    QString tip = catalog.choiceTip(current, items.at(index));
    if (current.Type != GameSettingsChoice::Kind::Default)
        tip += QLatin1Char('\n') + tr("Every player's game is changed for the match, and so is its replay.");
    m_gameSettingsCombo->setToolTip(tip);
}

GameSettingsChoice CreateRoomDialog::unsavedChoice() const
{
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
    const QList<SavedGameSettings> saved = catalog.savedSets(m_romMd5);
    const GameSettingsChoice made = catalog.choiceFor(m_customGameOptions, m_customGameLists, saved);
    return made.Type == GameSettingsChoice::Kind::Custom ? made : catalog.lastUnsaved(saved);
}

GameSettingsChoice CreateRoomDialog::gameSettingsChoice() const
{
    if (!m_gameSettingsCombo)
        return {};
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
    const QList<SavedGameSettings> saved = catalog.savedSets(m_romMd5);
    // A deleted saved set is Default; a custom set saved since is that set.
    const GameSettingsChoice choice = catalog.choiceFromData(m_gameSettingsData, saved, m_customGameOptions, m_customGameLists);
    return catalog.choiceFor(choice.Options, choice.Lists, saved,
                             choice.Type == GameSettingsChoice::Kind::Saved ? choice.Id : QString());
}

void CreateRoomDialog::refreshGameSettings()
{
    if (!m_gameSettingsCombo)
        return;
    const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
    // The lobby took back the ruleset that's picked: the host keeps its
    // options, as a set of their own, rather than the room quietly going
    // without them. A pack's preset the ruleset replaced has its id again, but
    // isn't what was picked.
    const CoreGameOptionPresetInfo* offered = m_gameSettingsData.startsWith(QLatin1String("preset:"))
        ? catalog.offeredPreset(m_gameSettingsData.mid(7)) : nullptr;
    const bool gone = !offered || (m_gameSettingsRuleset && !offered->Server);
    if (m_gameSettingsData.startsWith(QLatin1String("preset:")) && gone && !m_gameSettingsOptions.isEmpty())
    {
        m_customGameOptions = m_gameSettingsOptions;
        m_customGameLists = m_gameSettingsLists;
        m_gameSettingsData = QStringLiteral("custom");
    }
    fillGameSettings(gameSettingsChoice());
    if (m_customGameSettings)
        m_customGameSettings->refreshPresets();
}

void CreateRoomDialog::onGameSettingsPicked()
{
    if (m_customGameSettingsOpen)
        return;
    // "Custom (n)" is only listed while it's the choice, so picking it again
    // changes nothing.
    m_gameSettingsData = m_gameSettingsCombo->currentData().toString();
    if (m_gameSettingsData == QLatin1String("unsaved"))
    {
        const GameSettingsChoice unsaved = unsavedChoice();
        m_customGameOptions = unsaved.Options;
        m_customGameLists = unsaved.Lists;
        m_gameSettingsData = unsaved.data();
    }
    fillGameSettings(gameSettingsChoice());
}

void CreateRoomDialog::openCustomGameSettings()
{
    if (m_customGameSettingsOpen)
        return;
    GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
    if (catalog.isEmpty())
        return;
    // It starts from what's picked: Default, a preset, a saved set or the custom set.
    const GameSettingsChoice start = gameSettingsChoice();
    auto* dialog = new GameSettingsDialog(m_romName, std::move(catalog), start.Options, start.Lists, true,
                                          CoreGameOptionsMaxOptions, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setRomPath(m_romPath);
    dialog->enableSavedSets(m_romMd5, start.Type == GameSettingsChoice::Kind::Saved ? start.Id : QString());
    if (m_gameOptionsCheck)
        dialog->setApplyCheck(m_gameOptionsCheck);
    m_customGameSettingsOpen = true;
    m_customGameSettings = dialog;
    // Save as in the editor also updates the picker.
    connect(dialog, &GameSettingsDialog::savedSetsChanged, this, [this]() { fillGameSettings(gameSettingsChoice()); });
    connect(dialog, &QDialog::finished, this, [this, dialog](int result) {
        m_customGameSettingsOpen = false;
        if (result == QDialog::Accepted)
        {
            const GameSettingsCatalog catalog = GameSettingsCatalog::forRom(m_romMd5);
            const GameSettingsChoice choice = catalog.choiceFor(dialog->chosen(), dialog->chosenLists(),
                                                                catalog.savedSets(m_romMd5));
            if (choice.Type == GameSettingsChoice::Kind::Custom)
            {
                m_customGameOptions = choice.Options;
                m_customGameLists = choice.Lists;
            }
            m_gameSettingsData = choice.data();
        }
        // Cancel goes back to what was picked before.
        fillGameSettings(gameSettingsChoice());
    });
    dialog->open();
}

void CreateRoomDialog::saveDefaults()
{
    // The join limits as picked, not as sent: a limit the lobby turned off
    // keeps what was picked before, for a lobby that allows it.
    const int maxPing = m_maxPingCombo->currentData().toInt();
    const bool wiredOnly = m_wiredOnlyButton->isChecked();
    QSettings s("RMG-K", "n02");
    s.beginGroup("Lobby/CreateRoom");
    // The game selection is persisted by the lobby's shared picker, not here.
    s.setValue("MaxPlayers", m_maxPlayers);
    s.setValue("MaxPing", maxPing);
    s.setValue("WiredOnly", wiredOnly);
    // Rollback-setting persistence lives in the room view.
    s.endGroup();
    // The room view publishes this preference when the new room arrives.
    s.setValue("RollbackLobby/LiveReplayEnabled", m_liveReplaySwitch->isChecked());

    // And for this game's next room. The room view adds what's chosen there.
    s.beginGroup(romSettingsGroup(m_romMd5));
    s.setValue("MaxPlayers", m_maxPlayers);
    s.setValue("MaxPing", maxPing);
    s.setValue("WiredOnly", wiredOnly);
    s.setValue("LiveReplay", m_liveReplaySwitch->isChecked());
    // The room view applies these, or the custom set picked here, once the
    // server says the room takes game options
    // (RollbackLobbyDialog::restoreRoomChoices).
    if (m_gameSettingsCombo)
    {
        const QVariantMap values = gameSettingsChoice().settingsValues();
        for (auto it = values.cbegin(); it != values.cend(); ++it)
            s.setValue(it.key(), it.value());
    }
    s.endGroup();
}

#endif // NETPLAY
