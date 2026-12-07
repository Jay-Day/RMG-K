#ifndef ROMLIBRARY_HPP
#define ROMLIBRARY_HPP

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

namespace UserInterface
{
namespace Widget
{
// Which games are favorites and when each was last played, by the game's MD5,
// so a ROM keeps both when its file moves or is renamed. Kept in
// RomLibrary.json in the user data directory, apart from the ROM cache, which
// View > Clear ROM Cache throws away. A live replay viewer window reads it but
// never writes it (its user files are read-only).
class RomLibrary : public QObject
{
    Q_OBJECT

  public:
    static RomLibrary* Instance(void);

    bool IsFavorite(const QString& md5);
    void SetFavorite(const QString& md5, bool favorite);

    // Seconds since the epoch, or 0 when it was never played here.
    qint64 LastPlayed(const QString& md5);
    void MarkPlayed(const QString& md5);

    // "Today", "Yesterday", a short date ("Nov 28"), or nothing when never.
    static QString LastPlayedText(qint64 secondsSinceEpoch);
    // The date and time in full, for a tooltip (nothing when never).
    static QString LastPlayedToolTip(qint64 secondsSinceEpoch);

  signals:
    void Changed(const QString& md5);

  private:
    RomLibrary(void);

    void load(void);
    void save(void);
    QString filePath(void) const;

    bool loaded = false;
    QSet<QString> favorites;
    QHash<QString, qint64> lastPlayed;
};
} // namespace Widget
} // namespace UserInterface

#endif // ROMLIBRARY_HPP
