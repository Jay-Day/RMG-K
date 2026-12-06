#ifdef NETPLAY

#include "NetplaySaveDialogs.hpp"

#include "LobbyTheme.hpp"
#include "LobbyWidgets.hpp"

#include <RMG-Core/Error.hpp>

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMessageBox>
#include <QVBoxLayout>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
constexpr int kMaxListedSaves = 200;
constexpr const char* kKindNames[CoreSaveDataKindCount] = { "EEPROM", "SRAM", "FlashRAM" };

QString okHex()
{
    return LobbyTheme::tokens().ok.name();
}

QString warnHex()
{
    return LobbyTheme::tokens().warn.name();
}

QLabel* fieldLabel(const QString& text, QWidget* parent)
{
    auto* label = new QLabel(text.toUpper(), parent);
    QFont font = LobbyTheme::uiFont(10, QFont::DemiBold);
    font.setLetterSpacing(QFont::AbsoluteSpacing, 0.9);
    label->setFont(font);
    label->setProperty("role", "muted");
    return label;
}

QFrame* rule(QWidget* parent)
{
    auto* line = new QFrame(parent);
    line->setObjectName("FieldRule");
    return line;
}

// The dialog's band: the game's tile, a pixel-font title and the game's name.
QWidget* makeHeader(CartridgeTile* tile, const QString& title, const QString& gameName, QWidget* parent)
{
    auto* header = new LobbyBand(parent);
    auto* lay = new QHBoxLayout(header);
    lay->setContentsMargins(18, 12, 18, 12);
    lay->setSpacing(12);
    tile->setParent(header);
    lay->addWidget(tile);
    auto* words = new QVBoxLayout;
    words->setSpacing(1);
    auto* titleLabel = new QLabel(title.toUpper(), header);
    titleLabel->setFont(LobbyTheme::pixelFont(15, 0.5));
    words->addWidget(titleLabel);
    auto* gameLabel = new QLabel(gameName.isEmpty() ? QStringLiteral("—") : gameName, header);
    gameLabel->setFont(LobbyTheme::uiFont(11));
    gameLabel->setProperty("role", "muted");
    words->addWidget(gameLabel);
    lay->addLayout(words, 1);
    return header;
}

QHBoxLayout* makeFooter(LobbyButton* cancel, LobbyButton* confirm)
{
    auto* footer = new QHBoxLayout;
    footer->setContentsMargins(18, 11, 18, 15);
    footer->setSpacing(10);
    footer->addStretch(1);
    cancel->setButtonSize(LobbyButton::Size::Large);
    confirm->setButtonSize(LobbyButton::Size::Large);
    confirm->setDefault(true);
    footer->addWidget(cancel);
    footer->addWidget(confirm);
    return footer;
}

QString sizeText(size_t bytes)
{
    return QObject::tr("%1 KB").arg((bytes + 1023) / 1024);
}

QString dateText(const QDateTime& when)
{
    return QLocale().toString(when, QLocale::ShortFormat);
}

// Strips what Windows can't put in a file name.
QString safeFileName(QString name)
{
    static const QString invalid = QStringLiteral("<>:\"/\\|?*");
    for (QChar& c : name)
    {
        if (invalid.contains(c) || c.unicode() < 0x20)
            c = QLatin1Char('_');
    }
    return name.trimmed();
}

// The same file, however each path spells it: the save folder can be relative
// to the app's folder, and a file browsed for is absolute.
bool sameFile(const QString& a, const QString& b)
{
    if (a.isEmpty() || b.isEmpty())
        return false;
    const QString canonicalA = QFileInfo(a).canonicalFilePath();
    const QString canonicalB = QFileInfo(b).canonicalFilePath();
    if (!canonicalA.isEmpty() && !canonicalB.isEmpty())
        return canonicalA == canonicalB;
    return QFileInfo(a).absoluteFilePath().compare(QFileInfo(b).absoluteFilePath(), Qt::CaseInsensitive) == 0;
}

QString defaultSaveFolder(const QString& gameName)
{
    QString folder = QString::fromStdU32String(CoreGetNetplaySaveDirectory().u32string());
    const QString game = safeFileName(gameName);
    if (!game.isEmpty())
        folder = QDir(folder).filePath(game);
    return QDir::toNativeSeparators(folder);
}
}

QStringList UserInterface::Dialog::netplaySaveKindLabels(const CoreNetplaySaveData& data)
{
    QStringList labels;
    for (int kind = 0; kind < CoreSaveDataKindCount; kind++)
    {
        if (!data.Kinds[kind].empty())
            labels << QString::fromLatin1(kKindNames[kind]);
    }
    return labels;
}

QString UserInterface::Dialog::netplaySaveSummary(const CoreNetplaySaveData& data)
{
    if (data.IsEmpty())
        return QObject::tr("blank");
    return QStringLiteral("%1 · %2").arg(netplaySaveKindLabels(data).join(QStringLiteral(" + ")),
                                         sizeText(data.TotalBytes()));
}

QString UserInterface::Dialog::netplaySaveHash(const CoreNetplaySaveData& data)
{
    std::string raw;
    CoreSerializeNetplaySaveData(data, raw);
    quint64 hash = 1469598103934665603ull;
    for (unsigned char byte : raw)
    {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    return QStringLiteral("%1").arg(hash, 16, 16, QLatin1Char('0'));
}

//
// StartingSaveDialog
//

StartingSaveDialog::StartingSaveDialog(const QString& romFile, const QString& romMd5, const QString& gameName,
                                       const std::optional<NetplaySaveChoice>& current,
                                       const std::optional<CoreNetplaySaveData>& lastMatch, QWidget* parent)
    : QDialog(parent), m_romMd5(romMd5), m_gameName(gameName)
{
    setWindowTitle(tr("Starting Save Data"));
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setMinimumWidth(520);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    m_tile = new CartridgeTile(CartridgeTile::Size::Small, this);
    m_tile->setGame(gameName);
    root->addWidget(makeHeader(m_tile, tr("Starting Save Data"), gameName, this));
    root->addWidget(rule(this));

    auto* layout = new QVBoxLayout;
    layout->setContentsMargins(18, 14, 18, 14);
    layout->setSpacing(10);
    auto* intro = new QLabel(tr("Everyone in the match starts from this save. During the match the game saves "
                                "to memory only, so nobody's own save files are read or changed."), this);
    intro->setFont(LobbyTheme::uiFont(11));
    intro->setProperty("role", "muted");
    intro->setWordWrap(true);
    layout->addWidget(intro);

    auto* listHead = new QHBoxLayout;
    listHead->setSpacing(8);
    listHead->addWidget(fieldLabel(tr("Saves"), this), 1, Qt::AlignBottom);
    auto* browseButton = new LobbyButton(tr("Browse for a Save File..."), LobbyButton::Kind::Secondary, this);
    browseButton->setObjectName("StartingSaveBrowse");
    browseButton->setButtonSize(LobbyButton::Size::Small);
    browseButton->setIconName(QStringLiteral("search-line"));
    listHead->addWidget(browseButton);
    layout->addLayout(listHead);

    m_list = new QListWidget(this);
    m_list->setObjectName("StartingSaveList");
    m_list->setFont(LobbyTheme::uiFont(12));
    m_list->setMinimumHeight(220);
    m_list->setUniformItemSizes(false);
    m_list->setTextElideMode(Qt::ElideRight);
    m_list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(m_list, 1);

    m_details = new QLabel(this);
    m_details->setObjectName("StartingSaveDetails");
    m_details->setFont(LobbyTheme::uiFont(12));
    m_details->setTextFormat(Qt::RichText);
    m_details->setWordWrap(true);
    m_details->setMinimumHeight(3 * QFontMetrics(m_details->font()).lineSpacing());
    layout->addWidget(m_details);

    // Playing on a kept netplay save: the game's saves go back into the file,
    // and each match starts from it as the last one left it. Off, the file
    // stays as it is.
    m_keepFileCheck = new ToggleSwitch(tr("Keep this save file updated as the game saves"), this);
    m_keepFileCheck->setObjectName("StartingSaveKeepFile");
    m_keepFileCheck->setToolTip(tr("Rewrites the picked file each time the game saves, so it always holds your latest progress\n"
                                   "and each match starts where the last one left off.\n"
                                   "Turn this off to leave the file as it is: every match then starts from it as it is now."));
    m_keepFileWanted = !current || current->File.isEmpty() || current->KeepFileUpdated;
    layout->addWidget(m_keepFileCheck);
    root->addLayout(layout, 1);
    root->addWidget(rule(this));

    auto* cancelButton = new LobbyButton(tr("Cancel"), LobbyButton::Kind::Ghost, this);
    m_useButton = new LobbyButton(tr("Use This Save"), LobbyButton::Kind::Primary, this);
    m_useButton->setObjectName("StartingSaveUse");
    m_useButton->setIconName(QStringLiteral("check-line"));
    root->addLayout(makeFooter(cancelButton, m_useButton));

    connect(m_useButton, &QPushButton::clicked, this, &QDialog::accept);
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(browseButton, &QPushButton::clicked, this, &StartingSaveDialog::browse);
    connect(m_list, &QListWidget::currentRowChanged, this, &StartingSaveDialog::showDetails);
    connect(m_keepFileCheck, &QCheckBox::clicked, this, [this](bool checked) {
        m_keepFileWanted = checked;
        showDetails();
    });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this]() {
        if (m_useButton->isEnabled())
            accept();
    });

    // For a game nobody has a save for yet: the match makes one.
    {
        Entry entry;
        entry.Title = tr("Blank save");
        entry.Detail = tr("new cartridge · nothing saved yet");
        entry.Blank = true;
        addEntry(std::move(entry), false);
    }

    // The host's own offline save for this game.
    {
        Entry entry;
        std::vector<std::filesystem::path> files;
        if (CoreReadOfflineSaveData(romFile.toStdU32String(), entry.Data, files))
        {
            QDateTime changed;
            for (const std::filesystem::path& file : files)
            {
                const QDateTime modified = QFileInfo(QString::fromStdU32String(file.u32string())).lastModified();
                if (!changed.isValid() || modified > changed)
                    changed = modified;
            }
            entry.Title = tr("Your save for this game");
            entry.Detail = tr("%1 · changed %2").arg(netplaySaveSummary(entry.Data), dateText(changed));
            entry.Native = false;
            entry.Offline = true;
            addEntry(std::move(entry), false);
        }
    }

    // The room's last match, as it ended: picked, every match carries on from
    // the one before it.
    if (lastMatch)
    {
        Entry entry;
        entry.Title = tr("Where the last match left off");
        entry.Detail = tr("%1 · from this room's last match").arg(netplaySaveSummary(*lastMatch));
        entry.Data = *lastMatch;
        entry.LastMatch = true;
        addEntry(std::move(entry), false);
    }

    // Netplay saves kept for this ROM, newest first.
    std::vector<Entry> kept;
    const QString folder = QString::fromStdU32String(CoreGetNetplaySaveDirectory().u32string());
    QDirIterator it(folder, { QStringLiteral("*.rmgsave") }, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext() && int(kept.size()) < kMaxListedSaves)
    {
        Entry entry;
        entry.File = it.next();
        if (!CoreReadNetplaySaveFile(entry.File.toStdU32String(), entry.Data, entry.Info) ||
            QString::fromStdString(entry.Info.RomMD5).compare(m_romMd5, Qt::CaseInsensitive) != 0)
            continue;
        entry.Title = QString::fromStdString(entry.Info.Name);
        QString detail = tr("netplay save · %1").arg(netplaySaveSummary(entry.Data));
        if (entry.Info.CreatedUnix > 0)
            detail += QStringLiteral(" · ") + dateText(QDateTime::fromSecsSinceEpoch(entry.Info.CreatedUnix));
        if (!entry.Info.Players.empty())
        {
            QStringList players;
            for (const std::string& player : entry.Info.Players)
                players << QString::fromStdString(player);
            detail += QStringLiteral(" · ") + tr("with %1").arg(players.join(QStringLiteral(", ")));
        }
        entry.Detail = detail;
        kept.push_back(std::move(entry));
    }
    std::sort(kept.begin(), kept.end(), [](const Entry& a, const Entry& b) {
        return a.Info.CreatedUnix > b.Info.CreatedUnix;
    });
    for (Entry& entry : kept)
        addEntry(std::move(entry), false);

    // Reselect what the room uses now, marked as such: the same entry, or for
    // a file, the same file (it may hold newer progress by now). A file
    // that's not listed (browsed for) is added again. Otherwise offer the
    // first real save, if there is one.
    int select = m_entries.size() > 1 ? 1 : 0;
    int inUse = -1;
    if (current)
    {
        for (int i = 0; i < int(m_entries.size()) && inUse < 0; i++)
        {
            const Entry& entry = m_entries[size_t(i)];
            const bool same = current->Source == QLatin1String("blank")   ? entry.Blank
                            : current->Source == QLatin1String("offline") ? entry.Offline
                            : current->Source == QLatin1String("last")    ? entry.LastMatch
                            : sameFile(entry.File, current->File);
            if (same)
                inUse = i;
        }
        if (inUse < 0 && current->Source == QLatin1String("file") && !current->File.isEmpty())
        {
            Entry entry;
            entry.File = current->File;
            entry.Data = current->Data;
            entry.Title = current->Label;
            entry.Native = QFileInfo(current->File).suffix().toLower() != QStringLiteral("rmgsave");
            entry.Detail = entry.Native ? tr("emulator save file · %1").arg(netplaySaveSummary(entry.Data))
                                        : tr("netplay save · %1").arg(netplaySaveSummary(entry.Data));
            addEntry(std::move(entry), false);
            inUse = int(m_entries.size()) - 1;
        }
    }
    if (inUse >= 0)
    {
        select = inUse;
        QListWidgetItem* item = m_list->item(inUse);
        const Entry& entry = m_entries[size_t(inUse)];
        item->setText(QStringLiteral("%1\n%2 · %3").arg(entry.Title, entry.Detail, tr("in use now")));
    }
    m_list->setCurrentRow(select);
}

void StartingSaveDialog::addEntry(Entry entry, bool select)
{
    auto* item = new QListWidgetItem(QStringLiteral("%1\n%2").arg(entry.Title, entry.Detail), m_list);
    item->setToolTip(QStringLiteral("%1\n%2").arg(entry.Detail,
        entry.File.isEmpty() ? entry.Title : QDir::toNativeSeparators(entry.File)));
    m_entries.push_back(std::move(entry));
    if (select)
        m_list->setCurrentItem(item);
}

void StartingSaveDialog::browse(void)
{
    const QString file = QFileDialog::getOpenFileName(this, tr("Choose Save Data"),
        QString::fromStdU32String(CoreGetNetplaySaveDirectory().u32string()),
        tr("Save data (*.rmgsave *.eep *.sra *.fla);;All files (*)"));
    if (file.isEmpty())
        return;

    Entry entry;
    entry.File = file;
    if (!CoreReadNetplaySaveFile(file.toStdU32String(), entry.Data, entry.Info))
    {
        QMessageBox::warning(this, tr("Choose Save Data"),
            tr("RMG-K couldn't read %1 as save data.").arg(QFileInfo(file).fileName()));
        return;
    }

    const QString extension = QFileInfo(file).suffix().toLower();
    entry.Native = extension != QStringLiteral("rmgsave");
    entry.OtherRom = !entry.Native &&
        QString::fromStdString(entry.Info.RomMD5).compare(m_romMd5, Qt::CaseInsensitive) != 0;
    entry.Title = QString::fromStdString(entry.Info.Name);
    entry.Detail = entry.Native
        ? tr("emulator save file · %1").arg(netplaySaveSummary(entry.Data))
        : tr("netplay save · %1").arg(netplaySaveSummary(entry.Data));
    addEntry(std::move(entry), true);
}

bool StartingSaveDialog::canKeepFile(int row) const
{
    if (row < 0 || row >= int(m_entries.size()))
        return false;
    const Entry& entry = m_entries[size_t(row)];
    return !entry.File.isEmpty() && !entry.Native && !entry.OtherRom && !entry.Blank;
}

void StartingSaveDialog::showDetails(void)
{
    const int row = m_list->currentRow();
    // Only a netplay save file is written back to: the host's offline save
    // and emulator save files are never changed.
    const bool keepable = canKeepFile(row);
    m_keepFileCheck->setVisible(keepable);
    m_keepFileCheck->setChecked(keepable && m_keepFileWanted);
    if (row < 0 || row >= int(m_entries.size()))
    {
        m_details->clear();
        m_useButton->setEnabled(false);
        return;
    }

    const Entry& entry = m_entries[size_t(row)];
    if (entry.Blank)
    {
        m_details->setText(tr("%1 starts as on a new cartridge, with nothing saved, and so does every match. "
                              "Use Save As during a match to keep what the game saves.")
                               .arg(m_gameName.toHtmlEscaped()));
        m_useButton->setEnabled(true);
        return;
    }

    QStringList lines;
    QStringList kinds;
    for (int kind = 0; kind < CoreSaveDataKindCount; kind++)
    {
        if (entry.Data.Kinds[kind].empty())
            continue;
        kinds << QStringLiteral("%1 (%2)").arg(QString::fromLatin1(kKindNames[kind]),
                                               sizeText(entry.Data.Kinds[kind].size()));
    }
    lines << (kinds.isEmpty() ? tr("Holds: nothing yet") : tr("Holds: %1").arg(kinds.join(QStringLiteral(", "))));

    if (entry.OtherRom)
    {
        const QString other = QString::fromStdString(entry.Info.GoodName);
        lines << QStringLiteral("<span style='color:%1; font-weight:600;'>&#9888; %2</span>")
            .arg(warnHex(), tr("Made with a different ROM (%1). Pick a save made for %2.")
                .arg(other.toHtmlEscaped(), m_gameName.toHtmlEscaped()));
    }
    else if (entry.Native)
    {
        lines << QStringLiteral("<span style='color:%1;'>&#9888; %2</span>")
            .arg(warnHex(), tr("An emulator save file doesn't say which game it's from. Make sure it's for %1.")
                .arg(m_gameName.toHtmlEscaped()));
    }
    else if (!entry.LastMatch)
    {
        lines << QStringLiteral("<span style='color:%1;'>&#10003; %2</span>")
            .arg(okHex(), tr("Made for %1.").arg(m_gameName.toHtmlEscaped()));
    }

    // What the matches start from with it, said once here rather than in a
    // switch of its own.
    if (entry.LastMatch)
        lines << tr("Every match starts where the one before it left off, so the progress carries on "
                    "from match to match.");
    else if (entry.Offline)
        lines << tr("Every match starts from a copy of your save. Your own save file isn't changed.");
    else if (!entry.OtherRom && m_keepFileCheck->isChecked())
        lines << tr("Every match starts from this file, and the game's saves are written back to it, "
                    "so the progress carries on from match to match.");
    else if (!entry.OtherRom)
        lines << tr("Every match starts from this save as it is now. The file isn't changed.");
    m_details->setText(lines.join(QStringLiteral("<br>")));
    m_useButton->setEnabled(!entry.OtherRom);
}

void StartingSaveDialog::setCoverPath(const QString& coverPath)
{
    m_tile->setGame(m_gameName, coverPath);
}

NetplaySaveChoice StartingSaveDialog::choice(void) const
{
    NetplaySaveChoice choice;
    const int row = m_list->currentRow();
    if (row >= 0 && row < int(m_entries.size()))
    {
        const Entry& entry = m_entries[size_t(row)];
        choice.Data = entry.Data;
        choice.Label = entry.Title;
        choice.File = entry.File;
        choice.FromLastMatch = entry.LastMatch;
        choice.Source = entry.Blank ? QStringLiteral("blank")
                      : entry.Offline ? QStringLiteral("offline")
                      : entry.LastMatch ? QStringLiteral("last")
                                        : QStringLiteral("file");
    }
    choice.KeepFileUpdated = canKeepFile(row) && m_keepFileCheck->isChecked();
    return choice;
}

std::optional<NetplaySaveChoice> StartingSaveDialog::pickAgain(const QString& source, const QString& file,
                                                               bool keepFileUpdated,
                                                               const QString& romFile, const QString& romMd5)
{
    NetplaySaveChoice choice;
    choice.Source = source;
    if (source == QLatin1String("blank"))
    {
        choice.Label = tr("Blank save");
        return choice;
    }
    if (source == QLatin1String("offline"))
    {
        std::vector<std::filesystem::path> files;
        if (romFile.isEmpty() || !CoreReadOfflineSaveData(romFile.toStdU32String(), choice.Data, files))
            return std::nullopt;
        choice.Label = tr("Your save for this game");
        return choice;
    }
    if (source != QLatin1String("file") || file.isEmpty() || !QFileInfo(file).isFile())
        return std::nullopt;

    // The same checks as picking it in the dialog.
    CoreNetplaySaveInfo info;
    if (!CoreReadNetplaySaveFile(file.toStdU32String(), choice.Data, info))
        return std::nullopt;
    const bool native = QFileInfo(file).suffix().toLower() != QStringLiteral("rmgsave");
    if (!native && QString::fromStdString(info.RomMD5).compare(romMd5, Qt::CaseInsensitive) != 0)
        return std::nullopt;
    choice.Label = QString::fromStdString(info.Name);
    choice.File = file;
    choice.KeepFileUpdated = keepFileUpdated && !native;
    return choice;
}

//
// SaveNetplaySaveDialog
//

SaveNetplaySaveDialog::SaveNetplaySaveDialog(const QString& gameName, const QString& currentFile,
                                             bool keepUpdated, QWidget* parent)
    : QDialog(parent), m_gameName(gameName)
{
    setWindowTitle(tr("Save Game Save"));
    setWindowIcon(QIcon(":Resource/RMG.png"));
    setMinimumWidth(480);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    m_tile = new CartridgeTile(CartridgeTile::Size::Small, this);
    m_tile->setGame(gameName);
    root->addWidget(makeHeader(m_tile, tr("Save Game Save"), gameName, this));
    root->addWidget(rule(this));

    auto* layout = new QVBoxLayout;
    layout->setContentsMargins(18, 14, 18, 14);
    layout->setSpacing(13);
    auto* intro = new QLabel(tr("Saves the game's save data as everyone has it now. Only your copy is written."), this);
    intro->setFont(LobbyTheme::uiFont(11));
    intro->setProperty("role", "muted");
    intro->setWordWrap(true);
    layout->addWidget(intro);
    m_intro = intro;

    auto* nameBox = new QVBoxLayout;
    nameBox->setSpacing(6);
    nameBox->addWidget(fieldLabel(tr("Name"), this));
    m_name = new QLineEdit(this);
    m_name->setObjectName("SaveNetplayName");
    m_name->setMinimumHeight(38);
    nameBox->addWidget(m_name);
    layout->addLayout(nameBox);

    auto* folderBox = new QVBoxLayout;
    folderBox->setSpacing(6);
    folderBox->addWidget(fieldLabel(tr("Folder"), this));
    auto* folderRow = new QHBoxLayout;
    folderRow->setSpacing(8);
    m_folder = new QLineEdit(this);
    m_folder->setObjectName("SaveNetplayFolder");
    m_folder->setMinimumHeight(38);
    folderRow->addWidget(m_folder, 1);
    auto* browseButton = new LobbyButton(tr("Browse..."), LobbyButton::Kind::Secondary, this);
    browseButton->setButtonSize(LobbyButton::Size::Medium);
    folderRow->addWidget(browseButton);
    folderBox->addLayout(folderRow);
    layout->addLayout(folderBox);

    m_keepCheck = new ToggleSwitch(tr("Keep this file updated while you play"), this);
    m_keepCheck->setObjectName("SaveNetplayKeep");
    m_keepCheck->setSubText(tr("Rewritten each time the game saves"));
    m_keepCheck->setChecked(keepUpdated);
    m_keepCheck->setToolTip(tr("Rewrites the file each time the game saves, once every player's game agrees on it."));
    layout->addWidget(m_keepCheck);
    root->addLayout(layout);
    // a taller window keeps the form together, its buttons at the bottom
    root->addStretch(1);
    root->addWidget(rule(this));

    auto* cancelButton = new LobbyButton(tr("Cancel"), LobbyButton::Kind::Ghost, this);
    auto* saveButton = new LobbyButton(tr("Save"), LobbyButton::Kind::Primary, this);
    saveButton->setObjectName("SaveNetplaySave");
    saveButton->setIconName(QStringLiteral("check-line"));
    m_saveButton = saveButton;
    root->addLayout(makeFooter(cancelButton, saveButton));

    if (!currentFile.isEmpty())
    {
        const QFileInfo info(currentFile);
        m_name->setText(info.completeBaseName());
        m_folder->setText(QDir::toNativeSeparators(info.absolutePath()));
    }
    else
    {
        m_name->setText(safeFileName(QStringLiteral("%1 %2").arg(gameName,
            QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH.mm")))));
        m_folder->setText(defaultSaveFolder(gameName));
    }
    m_name->selectAll();

    connect(saveButton, &QPushButton::clicked, this, &SaveNetplaySaveDialog::accept);
    connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);
    connect(browseButton, &QPushButton::clicked, this, [this]() {
        const QString folder = QFileDialog::getExistingDirectory(this, tr("Choose a Folder"), m_folder->text());
        if (!folder.isEmpty())
            m_folder->setText(QDir::toNativeSeparators(folder));
    });
}

void SaveNetplaySaveDialog::setCoverPath(const QString& coverPath)
{
    m_tile->setGame(m_gameName, coverPath);
}

void SaveNetplaySaveDialog::setBeforeMatch(void)
{
    m_intro->setText(tr("The match's save goes into this file when the match starts, and the file is rewritten "
                        "each time the game saves. Only your copy is written."));
    m_keepCheck->setChecked(true);
    m_keepCheck->setVisible(false);
    m_saveButton->setText(tr("Keep Updated"));
}

QString SaveNetplaySaveDialog::filePath(void) const
{
    return QDir(m_folder->text().trimmed()).filePath(safeFileName(m_name->text()) + QStringLiteral(".rmgsave"));
}

bool SaveNetplaySaveDialog::keepUpdated(void) const
{
    return m_keepCheck->isChecked();
}

void SaveNetplaySaveDialog::accept(void)
{
    if (safeFileName(m_name->text()).isEmpty() || m_folder->text().trimmed().isEmpty())
    {
        QMessageBox::warning(this, windowTitle(), tr("Give the save a name and a folder."));
        return;
    }
    if (QFileInfo::exists(filePath()) &&
        QMessageBox::question(this, windowTitle(),
            tr("%1 already exists. Replace it?").arg(QFileInfo(filePath()).fileName())) != QMessageBox::Yes)
    {
        return;
    }
    QDialog::accept();
}

#endif // NETPLAY
