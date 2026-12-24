/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 3.
 */
#ifndef CUSTOMCONTENT_HPP
#define CUSTOMCONTENT_HPP

#ifdef NETPLAY

#include <RMG-Core/Cheats.hpp>
#include <RMG-Core/GameOptions.hpp>

#include <QList>
#include <QSet>
#include <QString>

#include <vector>

// What a room's host adds that doesn't come with RMG-K: GameShark codes and
// patch files. Everyone else is asked before any of it is used on their PC.
// Each client tells shipped from custom by its own files, whatever the host
// says. UI thread.
namespace UserInterface
{
namespace Dialog
{
namespace CustomContent
{

// A GameShark code that isn't in the list RMG-K ships for the game.
struct Code
{
    // "gs-<number of lines>-<16 hex digits>", a hash of what the code does:
    // its lines with the chosen option filled in, not its name.
    QString Key;
    QString Name;
};

// One key for several codes: "gs-more-<how many>-<16 hex digits>".
QString moreKey(const QList<Code>& codes);

// The custom codes among these, in order, each once. Codes that can't run
// (an option that's missing or doesn't fit) do nothing and don't count.
QList<Code> customCodes(const QString& romFile, const std::vector<CoreCheat>& cheats);
void removeCustomCodes(const QString& romFile, std::vector<CoreCheat>& cheats);

// A patch file's key: its game option and, for a stage list, the list.
QString patchKey(const QString& optionId, const QString& param);
// Whether a game option comes from a pack in a config folder.
bool isCustomOption(const QString& optionId);

// Whether every custom code and patch in what the host sent is among the
// accepted keys.
bool isAccepted(const QString& romFile, const std::vector<CoreCheat>& cheats,
                const CoreNetplayGameOptions& gameOptions, const QSet<QString>& accepted);

} // namespace CustomContent
} // namespace Dialog
} // namespace UserInterface

#endif // NETPLAY
#endif // CUSTOMCONTENT_HPP
