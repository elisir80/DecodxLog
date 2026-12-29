#pragma once

#include "CatSerialDefaults.h"

#include <QSerialPort>
#include <QTimer>
#include <functional>
#include <utility>

namespace decolog::core::cat {

// The caller checks reserved ports and holds the selected endpoint throughout
// the check. One open, bounded read requests, no event-loop nesting.
class BaudProbe final : public QObject
{
public:
    using Completion = std::function<void(int, QString const&)>;
    BaudProbe(QObject* parent, SerialDefaults const& settings, int civ,
              QList<int> const& rates, Completion done)
        : QObject(parent), settings_(settings), civ_(civ), rates_(rates), done_(std::move(done))
    {
        timer_.setSingleShot(true);
        connect(&timer_, &QTimer::timeout, this, [this] { next(); });
        connect(&port_, &QSerialPort::readyRead, this, [this] {
            if (index_ < 0 || finished_)
                return;
            buffer_.append(port_.readAll());
            if (buffer_.size() > 1024)
                buffer_ = buffer_.right(1024);
            if (validFrequencyReply(settings_.query, civ_, buffer_)
                || (standbyCheck_ && buffer_.trimmed() == "PS0;")) {
                finish(rates_.at(index_), {});
                return;
            }
            // NewCAT in standby can explicitly reject FA. Confirm standby
            // with a status read so that Power On stays available. A bare
            // rejection, echo, or silence never establishes a baud rate.
            if (!standbyCheck_ && settings_.query == FrequencyQuery::Yaesu && buffer_.trimmed() == "?;") {
                standbyCheck_ = true;
                buffer_.clear();
                if (port_.write("PS;", 3) != 3)
                    finish(0, QObject::tr("Cannot read the CAT power state on %1. %2")
                           .arg(port_.portName(), port_.errorString()));
            }
        });
    }

    void start(QString const& port, bool lowerDtr, bool lowerRts)
    {
        if (finished_ || index_ >= 0)
            return;
        if (port.trimmed().isEmpty() || !settings_.serial || rates_.isEmpty()
            || frequencyRequest(settings_.query, civ_).isEmpty()) {
            finish(0, QObject::tr("No supported CAT frequency request for %1.").arg(port));
            return;
        }
        for (int rate : rates_) {
            if (!settings_.accepts(rate)) {
                finish(0, QObject::tr("Unsupported CAT speed for %1.").arg(port));
                return;
            }
        }
        if ((settings_.dataBits != 7 && settings_.dataBits != 8)
            || (settings_.stopBits != 1 && settings_.stopBits != 2)
            || (settings_.handshake != "hardware" && settings_.handshake != "xonxoff"
                && settings_.handshake != "none")
            || (lowerRts && settings_.handshake == "hardware")) {
            finish(0, QObject::tr("Incompatible serial or handshake settings for %1.").arg(port));
            return;
        }
        QSerialPort::Parity parity;
        switch (settings_.parity.toUpper().unicode()) {
        case 'N': parity = QSerialPort::NoParity; break;
        case 'E': parity = QSerialPort::EvenParity; break;
        case 'O': parity = QSerialPort::OddParity; break;
        case 'M': parity = QSerialPort::MarkParity; break;
        case 'S': parity = QSerialPort::SpaceParity; break;
        default:
            finish(0, QObject::tr("Unsupported CAT parity for %1.").arg(port));
            return;
        }
        port_.setPortName(port);
        port_.setReadBufferSize(1024);
        const auto flow = settings_.handshake == "hardware" ? QSerialPort::HardwareControl
                        : settings_.handshake == "xonxoff" ? QSerialPort::SoftwareControl
                                                           : QSerialPort::NoFlowControl;
        if (!port_.setBaudRate(rates_.first())
            || !port_.setDataBits(settings_.dataBits == 7 ? QSerialPort::Data7 : QSerialPort::Data8)
            || !port_.setStopBits(settings_.stopBits == 2 ? QSerialPort::TwoStop : QSerialPort::OneStop)
            || !port_.setParity(parity)
            || !port_.setFlowControl(flow) || !port_.open(QIODevice::ReadWrite)) {
            finish(0, QObject::tr("Cannot open CAT port %1. %2").arg(port, port_.errorString()));
            return;
        }
        if ((lowerDtr && !port_.setDataTerminalReady(false))
            || (lowerRts && !port_.setRequestToSend(false))) {
            finish(0, QObject::tr("CAT port %1 cannot set DTR/RTS low. Check the adapter and "
                         "the handshake setting. %2").arg(port, port_.errorString()));
            return;
        }
        next();
    }

    void cancel()
    {
        if (finished_)
            return;
        finished_ = true;
        timer_.stop();
        port_.disconnect(this);
        if (port_.isOpen())
            port_.close();
        deleteLater();
    }

private:
    void finish(int rate, QString const& error)
    {
        if (finished_)
            return;
        auto done = std::move(done_);
        cancel();
        done(rate, error);
    }

    void next()
    {
        if (finished_)
            return;
        // Give the radio a second chance at each rate, in particular CI-V
        // adapters that first echo a command or need to lock to the speed.
        if (attempt_++ % 2 == 0) {
            if (++index_ >= rates_.size()) {
                finish(0, QObject::tr("No valid frequency reply on %1 at %2–%3 baud. Check the "
                             "model, port, CAT rate, handshake and CI-V address, or select a manual rate.")
                       .arg(port_.portName()).arg(settings_.minimum).arg(settings_.maximum));
                return;
            }
            buffer_.clear();
            standbyCheck_ = false;
            port_.clear();
            if (index_ && !port_.setBaudRate(rates_.at(index_))) {
                finish(0, QObject::tr("Cannot set %1 baud on %2. %3")
                       .arg(rates_.at(index_)).arg(port_.portName(), port_.errorString()));
                return;
            }
        }
        const auto request = frequencyRequest(settings_.query, civ_);
        if (request.isEmpty() || port_.write(request) != request.size()) {
            finish(0, QObject::tr("Cannot read the CAT frequency on %1. %2")
                   .arg(port_.portName(), port_.errorString()));
            return;
        }
        timer_.start(300);
    }

    QTimer timer_;
    QSerialPort port_;
    SerialDefaults settings_;
    int civ_;
    QList<int> rates_;
    Completion done_;
    QByteArray buffer_;
    int index_ = -1;
    int attempt_ = 0;
    bool standbyCheck_ = false;
    bool finished_ = false;
};

} // namespace decolog::core::cat
