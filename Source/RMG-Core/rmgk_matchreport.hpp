/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef RMGK_MATCHREPORT_HPP
#define RMGK_MATCHREPORT_HPP

#include <filesystem>
#include <string>

// Match reports (Settings > Diagnostics): one zip per GekkoNet match in
// Logs/Reports with a summary, the netplay log, the state checks and the
// replay. While a match runs, its files collect in the log folder. A note
// next to the zips (<prefix>.pending) says what belongs together, so a match
// that ended in a crash gets its zip at the next start.

// For the frontend. Prepare reads the setting, right before a GekkoNet match
// launches and its replay capture opens. Finish follows every emulation, once
// the replay is closed; the zip is made on a background thread.
void CoreMatchReportPrepare(void);
void CoreMatchReportFinish(void);
// At the start of the program: zips for matches that never finished.
void CoreMatchReportRecover(void);
// At its end: waits for the zips.
void CoreMatchReportShutdown(void);
// Where the zips go. Not created here.
std::filesystem::path CoreGetMatchReportsDirectory(void);
// What the report says about this PC's graphics, from any thread.
void CoreMatchReportSetGraphics(const std::string& card, const std::string& driver);
void CoreMatchReportSetScreen(const std::string& screen);
// Who has a port from session `epoch` on, after a late join or port swap
// (empty: nobody), and who left it or lost the connection to the match.
void CoreMatchReportSetPlayer(int epoch, int port, const std::string& name);
void CoreMatchReportPlayerLeft(int epoch, int port, const std::string& name);
void CoreMatchReportPlayerLost(int epoch, int port, const std::string& name);

// For the netplay session (emulation thread).
namespace rmgk_matchreport
{
struct Match
{
    std::filesystem::path logDirectory;
    std::string logPrefix;
    bool keepLog = false; // the netplay log stays after the zip is made
    bool direct = false;  // a direct connection, not a lobby
    bool lateJoiner = false;
    bool states = false;  // the states are checked for desyncs
    double frameRate = 60.0;
    int localPlayer = 1;
    int localPlayers = 1; // on this PC
    int players = 0;      // everyone
    int otherPcs = 0;     // the PCs the other players are on
    int localDelay = 0;
    int predictionWindow = 0;
};

// The match being launched gets a report.
bool wanted();
std::filesystem::path states_file(const Match& match);
void begin(const Match& match);
void end();
bool running();
// One line for the summary.
void event(const std::string& key, const std::string& value);
std::string clock_text();
} // namespace rmgk_matchreport

#endif // RMGK_MATCHREPORT_HPP
