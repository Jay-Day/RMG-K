/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#ifndef DEBUGGER_GDBSERVER_HPP
#define DEBUGGER_GDBSERVER_HPP

#include <QByteArray>
#include <QObject>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>

#include <RMG-Core/Debugger.hpp>

namespace Debugger
{

// A GDB remote serial protocol stub for one client, on this machine only.
// Registers are presented as 32-bit big-endian MIPS.
class GdbServer : public QObject
{
    Q_OBJECT

  public:
    explicit GdbServer(QObject* parent = nullptr);
    ~GdbServer();

    bool start(quint16 port, QString& error);
    void stop();
    bool isConnected() const { return !m_client.isNull(); }

  signals:
    void message(const QString& text);

  private:
    void onConnection();
    void onData();
    void onDisconnected();
    void onHalted();

    void handle(const QByteArray& packet);
    void reply(const QByteArray& data);
    void sendStop(int signal);

    QByteArray readRegisters() const;
    QByteArray readRegister(int number) const;
    bool writeRegister(int number, uint32_t value);
    QByteArray readMemory(const QByteArray& arguments) const;
    QByteArray writeMemory(const QByteArray& arguments);
    QByteArray breakpoint(const QByteArray& packet);

    QTcpServer m_server;
    QPointer<QTcpSocket> m_client;
    QByteArray m_buffer;
    bool m_greeted = false; // the client has spoken as GDB does
    bool m_noAck = false;
    bool m_waitingForStop = false; // GDB expects a stop reply
    bool m_interrupted = false;
};

} // namespace Debugger

#endif // DEBUGGER_GDBSERVER_HPP
