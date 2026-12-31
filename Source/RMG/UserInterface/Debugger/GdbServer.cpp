/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 */
#include "GdbServer.hpp"
#include "DebugController.hpp"

#include <QHostAddress>

namespace Debugger
{

// GDB's MIPS register numbers
constexpr int kStatus = 32, kLo = 33, kHi = 34, kBadVAddr = 35, kCause = 36, kPC = 37;
constexpr int kFirstFpr = 38, kFcsr = 70, kFir = 71, kRegisterCount = 72;
constexpr int kMaxPacket = 0x4000;

static QByteArray hex8(uint32_t value)
{
    return QByteArray::number(value, 16).rightJustified(8, '0');
}

static QByteArray targetDescription()
{
    auto reg = [](const QByteArray& name, int number, const char* type = "int32") {
        return "<reg name=\"" + name + "\" bitsize=\"32\" regnum=\"" + QByteArray::number(number) +
               "\" type=\"" + type + "\"/>";
    };
    QByteArray xml = "<?xml version=\"1.0\"?><!DOCTYPE target SYSTEM \"gdb-target.dtd\">"
                     "<target version=\"1.0\"><architecture>mips</architecture>"
                     "<feature name=\"org.gnu.gdb.mips.cpu\">";
    for (int i = 0; i < 32; i++)
        xml += reg("r" + QByteArray::number(i), i);
    xml += reg("lo", kLo) + reg("hi", kHi) + reg("pc", kPC, "code_ptr");
    xml += "</feature><feature name=\"org.gnu.gdb.mips.cp0\">";
    xml += reg("status", kStatus) + reg("badvaddr", kBadVAddr) + reg("cause", kCause);
    xml += "</feature><feature name=\"org.gnu.gdb.mips.fpu\">";
    for (int i = 0; i < 32; i++)
        xml += reg("f" + QByteArray::number(i), kFirstFpr + i, "ieee_single");
    xml += reg("fcsr", kFcsr) + reg("fir", kFir);
    xml += "</feature></target>";
    return xml;
}

// GDB sends addresses as wide as it likes; the CPU's are 32 bits here
static uint32_t parseAddress(const QByteArray& text)
{
    return static_cast<uint32_t>(text.toULongLong(nullptr, 16));
}

GdbServer::GdbServer(QObject* parent) : QObject(parent)
{
    connect(&m_server, &QTcpServer::newConnection, this, &GdbServer::onConnection);
    connect(&DebugController::instance(), &DebugController::halted, this, &GdbServer::onHalted);
    connect(&DebugController::instance(), &DebugController::statusChanged, this, [this]() {
        // GDB waits for a stop: a game that ended has to be reported too
        if (m_waitingForStop && DebugController::instance().status() == CoreDebugStatus::NotRunning)
        {
            m_waitingForStop = false;
            reply("W00");
        }
    });
}

GdbServer::~GdbServer()
{
    m_server.close();
    if (m_client)
        m_client->disconnect(this);
}

bool GdbServer::start(quint16 port, QString& error)
{
    if (!m_server.listen(QHostAddress::LocalHost, port))
    {
        error = m_server.errorString();
        return false;
    }
    DebugController::instance().setUser(this, true);
    emit message(QString("GDB server listening: target remote localhost:%1").arg(port));
    return true;
}

void GdbServer::stop()
{
    m_server.close();
    if (m_client)
        m_client->disconnectFromHost();
    DebugController::instance().setUser(this, false);
}

void GdbServer::onConnection()
{
    while (QTcpSocket* socket = m_server.nextPendingConnection())
    {
        if (m_client)
        {
            socket->abort(); // one client at a time
            socket->deleteLater();
            continue;
        }
        m_client = socket;
        m_buffer.clear();
        m_noAck = false;
        m_waitingForStop = false;
        m_interrupted = false;
        m_greeted = false;
        connect(socket, &QTcpSocket::readyRead, this, &GdbServer::onData);
        connect(socket, &QTcpSocket::disconnected, this, &GdbServer::onDisconnected);
    }
}

void GdbServer::onDisconnected()
{
    if (m_client)
        m_client->deleteLater();
    m_client = nullptr;
    if (!m_greeted)
        return; // never was GDB: the game is left as it is
    DebugController::instance().removeBreakpoints(CoreDebugBreakOwner::Gdb);
    DebugController::instance().resume();
    emit message("GDB disconnected");
}

void GdbServer::onData()
{
    if (!m_client)
        return;
    m_buffer += m_client->readAll();

    // GDB opens with a packet, an acknowledgement or Ctrl-C. Anything else is
    // turned away: a web page can send here too, with packets in an HTTP body.
    if (!m_greeted && !m_buffer.isEmpty())
    {
        if (!QByteArray("$+-\x03").contains(m_buffer.at(0)))
        {
            m_client->abort();
            return;
        }
        m_greeted = true;
        emit message("GDB connected");
        // GDB expects a stopped target
        DebugController::instance().pause();
    }

    while (!m_buffer.isEmpty())
    {
        const char first = m_buffer.at(0);
        if (first == '\x03') // Ctrl-C
        {
            m_buffer.remove(0, 1);
            m_interrupted = true;
            DebugController::instance().pause();
            continue;
        }
        if (first != '$') // acknowledgements and noise
        {
            m_buffer.remove(0, 1);
            continue;
        }
        const qsizetype end = m_buffer.indexOf('#');
        if (end < 0 || end + 2 >= m_buffer.size())
        {
            if (m_buffer.size() > 2 * kMaxPacket)
                m_client->abort();
            return; // the rest is still on its way
        }
        const QByteArray packet = m_buffer.mid(1, end - 1);
        uint8_t sum = 0;
        for (const char c : packet)
            sum += static_cast<uint8_t>(c);
        const bool valid = m_buffer.mid(end + 1, 2).toUInt(nullptr, 16) == sum;
        m_buffer.remove(0, end + 3);
        if (!m_noAck)
            m_client->write(valid ? "+" : "-");
        if (valid)
            handle(packet);
        if (!m_client)
            return;
    }
}

void GdbServer::reply(const QByteArray& data)
{
    if (!m_client)
        return;
    uint8_t sum = 0;
    for (const char c : data)
        sum += static_cast<uint8_t>(c);
    m_client->write("$" + data + "#" + QByteArray::number(sum, 16).rightJustified(2, '0'));
    m_client->flush();
}

void GdbServer::sendStop(int signal)
{
    QByteArray text = "T" + QByteArray::number(signal, 16).rightJustified(2, '0');
    const CoreDebugHalt& halt = DebugController::instance().lastHalt();
    if (signal == 5 && halt.types != 0)
    {
        // report the address GDB asked to watch, not the physical one
        for (const CoreDebugBreakpoint& bp : CoreDebugGetBreakpoints())
        {
            uint32_t start = 0;
            if ((bp.types & halt.types) && CoreDebugTranslateAddress(bp.address, false, start) &&
                halt.accessed + 4 > start && halt.accessed < start + bp.length)
            {
                const char* kind = bp.types == CoreDebugBreakWrite ? "watch"
                                 : bp.types == CoreDebugBreakRead ? "rwatch" : "awatch";
                text += QByteArray(kind) + ":" + hex8(bp.address) + ";";
                break;
            }
        }
    }
    reply(text);
}

void GdbServer::onHalted()
{
    if (!m_waitingForStop)
        return;
    m_waitingForStop = false;
    sendStop(m_interrupted ? 2 : 5);
    m_interrupted = false;
}

QByteArray GdbServer::readRegister(int number) const
{
    CoreDebugRegisters r;
    if (!CoreDebugGetRegisters(r) || number < 0 || number >= kRegisterCount)
        return "xxxxxxxx";
    if (number < 32)       return hex8(static_cast<uint32_t>(r.gpr[number]));
    if (number >= kFirstFpr && number < kFirstFpr + 32)
        return hex8(r.fpr[number - kFirstFpr]);
    switch (number)
    {
    case kStatus:   return hex8(r.status);
    case kLo:       return hex8(static_cast<uint32_t>(r.lo));
    case kHi:       return hex8(static_cast<uint32_t>(r.hi));
    case kBadVAddr: return hex8(r.badVAddr);
    case kCause:    return hex8(r.cause);
    case kPC:       return hex8(r.pc);
    default:        return "xxxxxxxx"; // FCSR and FIR aren't available
    }
}

QByteArray GdbServer::readRegisters() const
{
    QByteArray out;
    for (int i = 0; i < kRegisterCount; i++)
        out += readRegister(i);
    return out;
}

bool GdbServer::writeRegister(int number, uint32_t value)
{
    const uint64_t extended = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(value)));
    if (number == 0)
        return true;
    if (number > 0 && number < 32)
        return CoreDebugSetGPR(number, extended);
    if (number == kLo || number == kHi)
        return CoreDebugSetHiLo(number == kHi, extended);
    if (number >= kFirstFpr && number < kFirstFpr + 32)
        return CoreDebugSetFPR(number - kFirstFpr, value);
    // the rest, the PC among them, can't be set: accept only what they hold
    return readRegister(number) == hex8(value);
}

// "addr,length"
QByteArray GdbServer::readMemory(const QByteArray& arguments) const
{
    const QList<QByteArray> parts = arguments.split(',');
    if (parts.size() != 2)
        return "E01";
    const uint32_t address = parseAddress(parts[0]);
    const uint32_t length = std::min<uint32_t>(parseAddress(parts[1]), kMaxPacket / 2);
    QByteArray out;
    for (uint32_t i = 0; i < length; i++)
    {
        uint8_t byte = 0;
        if (!CoreDebugReadByte(address + i, byte))
            break; // a short answer covers the readable part
        out += QByteArray::number(byte, 16).rightJustified(2, '0');
    }
    return out.isEmpty() && length > 0 ? "E01" : out;
}

// "addr,length:bytes"
QByteArray GdbServer::writeMemory(const QByteArray& arguments)
{
    const qsizetype comma = arguments.indexOf(','), colon = arguments.indexOf(':');
    if (comma < 0 || colon < comma)
        return "E01";
    const uint32_t address = parseAddress(arguments.left(comma));
    const QByteArray data = QByteArray::fromHex(arguments.mid(colon + 1));
    if (static_cast<uint32_t>(data.size()) != parseAddress(arguments.mid(comma + 1, colon - comma - 1)))
        return "E01";

    qsizetype i = 0;
    while (i < data.size())
    {
        const uint32_t at = address + static_cast<uint32_t>(i);
        bool ok;
        if ((at & 3) == 0 && data.size() - i >= 4)
        {
            uint32_t word = 0;
            for (int b = 0; b < 4; b++)
                word = (word << 8) | static_cast<uint8_t>(data[i + b]);
            ok = CoreDebugWriteWord(at, word);
            i += 4;
        }
        else
        {
            ok = CoreDebugWriteByte(at, static_cast<uint8_t>(data[i]));
            i += 1;
        }
        if (!ok)
            return "E01";
    }
    DebugController::instance().notifyChanged();
    return "OK";
}

// "Z<type>,addr,kind" inserts, "z..." removes
QByteArray GdbServer::breakpoint(const QByteArray& packet)
{
    const QList<QByteArray> parts = packet.mid(1).split(',');
    if (parts.size() < 3)
        return "E01";
    CoreDebugBreakpoint bp;
    bp.owner = CoreDebugBreakOwner::Gdb;
    bp.address = parseAddress(parts[1]);
    bp.length = std::max<uint32_t>(parseAddress(parts[2]), 1);
    switch (parts[0].toInt())
    {
    case 0: case 1: bp.types = CoreDebugBreakExec; bp.length = 4; break;
    case 2: bp.types = CoreDebugBreakWrite; break;
    case 3: bp.types = CoreDebugBreakRead; break;
    case 4: bp.types = CoreDebugBreakRead | CoreDebugBreakWrite; break;
    default: return "";
    }
    if (packet[0] == 'z')
    {
        DebugController::instance().removeBreakpoint(bp.address, bp.types, bp.owner);
        return "OK";
    }
    return DebugController::instance().addBreakpoint(bp) ? "OK" : "E01";
}

void GdbServer::handle(const QByteArray& packet)
{
    auto& controller = DebugController::instance();
    if (packet.isEmpty())
    {
        reply("");
        return;
    }
    const QByteArray rest = packet.mid(1);
    const bool halted = controller.isHalted();

    // while the target runs, GDB only sends Ctrl-C
    switch (packet[0])
    {
    case '?':
        if (halted)
            sendStop(5);
        else if (controller.status() == CoreDebugStatus::Ready)
        {
            m_waitingForStop = true;
            controller.pause();
        }
        else
        {
            emit message("GDB: " + controller.statusText());
            reply("E01");
        }
        return;
    case 'g': reply(halted ? readRegisters() : "E01"); return;
    case 'G':
    {
        bool ok = halted;
        for (int i = 0; ok && i < kRegisterCount && (i + 1) * 8 <= rest.size(); i++)
        {
            bool number = false;
            const uint32_t value = rest.mid(i * 8, 8).toUInt(&number, 16);
            if (number)
                ok = writeRegister(i, value);
        }
        controller.notifyChanged();
        reply(ok ? "OK" : "E01");
        return;
    }
    case 'p': reply(halted ? readRegister(rest.toInt(nullptr, 16)) : "E01"); return;
    case 'P':
    {
        const qsizetype equals = rest.indexOf('=');
        const bool ok = halted && equals > 0 &&
            writeRegister(rest.left(equals).toInt(nullptr, 16), parseAddress(rest.mid(equals + 1)));
        controller.notifyChanged();
        reply(ok ? "OK" : "E01");
        return;
    }
    case 'm': reply(readMemory(rest)); return;
    case 'M': reply(writeMemory(rest)); return;
    case 'c':
    case 's':
        if (!halted || !rest.isEmpty()) // resuming elsewhere isn't possible
        {
            reply("E01");
            return;
        }
        m_waitingForStop = true;
        if (packet[0] == 'c')
            controller.resume();
        else
            controller.stepInto();
        return;
    case 'Z':
    case 'z': reply(breakpoint(packet)); return;
    case 'H':
    case 'T': reply("OK"); return;
    case 'D':
        reply("OK");
        m_client->disconnectFromHost();
        return;
    case 'k': // detach: GDB doesn't get to close the emulator
        m_client->disconnectFromHost();
        return;
    case 'Q':
        if (packet == "QStartNoAckMode")
        {
            reply("OK");
            m_noAck = true;
            return;
        }
        break;
    case 'q':
        if (packet.startsWith("qSupported"))
        {
            reply("PacketSize=" + QByteArray::number(kMaxPacket, 16) +
                  ";qXfer:features:read+;QStartNoAckMode+");
            return;
        }
        if (packet.startsWith("qXfer:features:read:target.xml:"))
        {
            const QList<QByteArray> range = packet.mid(packet.lastIndexOf(':') + 1).split(',');
            if (range.size() == 2)
            {
                const QByteArray xml = targetDescription();
                const qsizetype offset = range[0].toLongLong(nullptr, 16);
                const qsizetype length = std::min<qsizetype>(range[1].toLongLong(nullptr, 16), kMaxPacket - 16);
                const QByteArray chunk = offset < xml.size() ? xml.mid(offset, length) : QByteArray();
                reply((offset + chunk.size() < xml.size() ? "m" : "l") + chunk);
                return;
            }
        }
        if (packet == "qAttached")   { reply("1"); return; }
        if (packet == "qC")          { reply("QC1"); return; }
        if (packet == "qfThreadInfo") { reply("m1"); return; }
        if (packet == "qsThreadInfo") { reply("l"); return; }
        break;
    default:
        break;
    }
    reply(""); // not supported
}

} // namespace Debugger
