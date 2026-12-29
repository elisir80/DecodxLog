#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QStringList>
#include <QString>

namespace decolog::core::cat {

enum class FrequencyQuery { None, Yaesu, Kenwood, Icom };

struct SerialDefaults {
    int minimum = 0;
    int maximum = 0;
    int dataBits = 8;
    int stopBits = 1;
    QChar parity = QLatin1Char('N');
    QString handshake;
    FrequencyQuery query = FrequencyQuery::None;
    int civ = 0;
    QStringList modes;
    bool serial = false;

    bool accepts(int rate) const
    {
        return rate > 0 && (!minimum || rate >= minimum) && (!maximum || rate <= maximum);
    }

    int preferredBaud(int lastGood) const
    {
        if (accepts(lastGood))
            return lastGood;
        if (query == FrequencyQuery::Icom && accepts(19200))
            return 19200;
        if (query == FrequencyQuery::Yaesu && accepts(38400))
            return 38400;
        // Match rig_init for drivers without a more specific recommendation.
        return maximum > 0 ? maximum : qMax(minimum, 4800);
    }

    QList<int> rates(int preferred) const
    {
        QList<int> result;
        if (query == FrequencyQuery::None || minimum <= 0 || maximum < minimum)
            return result;
        for (int rate : {preferred, 38400, 19200, 9600, 4800, 57600, 115200, 2400, 1200}) {
            if (accepts(rate) && !result.contains(rate))
                result.append(rate);
        }
        return result;
    }
};

// rigctld -L prints the generic option default and the value initialised by
// this backend. Only the latter describes the selected model. The range
// under serial_speed is the option's global range, not the radio's limits.
inline SerialDefaults parseSerialDefaults(const QString& options, const QString& caps)
{
    SerialDefaults s;
    QString make, model, port, format, flow;
    int modelId = 0;
    static const QRegularExpression speed(
        QStringLiteral(R"(^([0-9]+)(?:\s*(?:\.\.|-|–|to)\s*([0-9]+))?\s*(?:bauds?|bps)?(?:\s*[,;]\s*(.*))?$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression frame(
        QStringLiteral(R"(\b([78])\s*([NEOMS])\s*([12])\b)"), QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression control(
        QStringLiteral(R"(\b(?:ctrl|handshake|flow control)\s*[:=]\s*([^,;]+))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression separator(QStringLiteral(R"([,\s]+)"));
    for (const QString& line : caps.split(QLatin1Char('\n'))) {
        const auto colon = line.indexOf(QLatin1Char(':'));
        if (colon < 0)
            continue;
        const QString key = line.left(colon).simplified().toLower();
        const QString value = line.mid(colon + 1).trimmed();
        // Subsequent "Mode list" lines apply to individual TX/RX ranges.
        if (key.startsWith("tx range") || key.startsWith("rx range"))
            break;
        if (key == "caps dump for model" || key == "model number")
            modelId = value.toInt();
        else if (key == "mfg name" || key == "manufacturer")
            make = value.toUpper();
        else if (key == "model name")
            model = value.toUpper();
        else if (key == "port type")
            port = value.toUpper();
        else if (key == "serial speed") {
            const auto m = speed.match(value);
            if (!m.hasMatch())
                continue;
            const int low = m.captured(1).toInt();
            const int high = m.captured(2).isEmpty() ? low : m.captured(2).toInt();
            if (low > 0 && high >= low) {
                s.minimum = low;
                s.maximum = high;
            }
            format = m.captured(3);
            flow = control.match(format).captured(1);
        } else if (key == "mode list" && s.modes.isEmpty() && !value.startsWith("None", Qt::CaseInsensitive)) {
            s.modes = value.toUpper().split(separator, Qt::SkipEmptyParts);
            s.modes.removeDuplicates();
        }
    }

    static const QRegularExpression heading(
        QStringLiteral(R"(^\s*([a-zA-Z0-9_]+)\s*[:=]\s*(.*)$)"));
    static const QRegularExpression current(
        QStringLiteral(R"(\bValue\s*[:=]\s*["']?([^\s,"']+))"), QRegularExpression::CaseInsensitiveOption);
    QHash<QString, QString> values;
    QString option;
    for (const QString& line : options.split(QLatin1Char('\n'))) {
        const auto h = heading.match(line.trimmed());
        if (h.hasMatch()) {
            const QString key = h.captured(1).toLower();
            if (key != "default" && key != "value")
                option = key;
        }
        if (!option.isEmpty()) {
            const auto m = current.match(line);
            if (m.hasMatch()) {
                values.insert(option, m.captured(1));
                option.clear();
            }
        }
    }

    const int baud = values.value("serial_speed").toInt();
    s.serial = port.isEmpty() ? (s.minimum > 0 || baud > 0)
                              : port == "RS-232" || port == "RS232" || port == "SERIAL";
    if (!s.serial) {
        s.minimum = s.maximum = 0;
        return s;
    }
    // With no usable model range, keep a known rate but never scan.
    if (!s.maximum && baud > 0)
        s.minimum = s.maximum = baud;
    const auto f = frame.match(format);
    const int bits = values.value("data_bits", f.captured(1)).toInt();
    const int stop = values.value("stop_bits", f.captured(3)).toInt();
    if (bits == 7 || bits == 8)
        s.dataBits = bits;
    if (stop == 1 || stop == 2)
        s.stopBits = stop;
    const QString parity = values.value("serial_parity", f.captured(2)).toUpper();
    if (!parity.isEmpty() && QStringLiteral("NEOMS").contains(parity.front()))
        s.parity = parity.front();
    flow = values.value("serial_handshake", flow).trimmed().toUpper();
    flow.remove(QLatin1Char('/')).remove(QLatin1Char(' ')).remove(QLatin1Char('-'));
    if (flow == "HARDWARE" || flow == "RTSCTS" || flow == "CTSRTS")
        s.handshake = QStringLiteral("hardware");
    else if (flow == "XONXOFF" || flow == "SOFTWARE")
        s.handshake = QStringLiteral("xonxoff");
    else if (flow == "NONE")
        s.handshake = QStringLiteral("none");

    // Same protocol allowlist as Decodium. The IC-PCR receivers have a
    // separate backend (4xxx) despite the same maker and IC- prefix.
    if (make == "ICOM" && model.startsWith("IC-") && !model.startsWith("IC-PCR")
        && (!modelId || modelId / 1000 == 3)) {
        const QString address = values.value("civaddr");
        const int civ = address.toInt(nullptr, address.startsWith("0x", Qt::CaseInsensitive) ? 16 : 10);
        if (civ > 0 && civ < 0xe0)
            s.civ = civ;
        s.query = FrequencyQuery::Icom;
    } else if (make == "KENWOOD" && model.startsWith("TS-")) {
        s.query = FrequencyQuery::Kenwood;
    } else if (make == "YAESU") {
        static const QStringList newCat = {"FT-450", "FT-450D", "FT-950", "FT-2000",
            "FTDX-9000", "FTDX-5000", "FTDX-1200", "FT-991", "FT-891", "FTDX-3000",
            "FTDX-101D", "FTDX-10", "FTDX-101MP", "FT-710"};
        if (newCat.contains(model))
            s.query = FrequencyQuery::Yaesu;
    }
    return s;
}

// Read the dial. Never use a broadcast address, a mode change, VFO
// selection, auto-information setup or a PTT transaction to identify a rate.
inline QByteArray frequencyRequest(FrequencyQuery query, int civ)
{
    if (query == FrequencyQuery::Yaesu || query == FrequencyQuery::Kenwood)
        return QByteArrayLiteral("FA;");
    if (query == FrequencyQuery::Icom && civ > 0 && civ < 0xe0)
        return QByteArray("\xfe\xfe", 2) + char(civ) + QByteArray("\xe0\x03\xfd", 3);
    return {};
}

inline bool validFrequencyReply(FrequencyQuery query, int civ, QByteArray const& buffer)
{
    if (query == FrequencyQuery::Icom) {
        if (civ <= 0 || civ >= 0xe0)
            return false;
        // Match the addressed reply in the reverse direction, never the USB
        // echo or a transceive broadcast. Older radios have four BCD bytes.
        const QByteArray header = QByteArray("\xfe\xfe\xe0", 3) + char(civ) + char(3);
        for (auto pos = buffer.indexOf(header); pos >= 0; pos = buffer.indexOf(header, pos + 1)) {
            const auto first = pos + header.size();
            const auto count = buffer.indexOf(char(0xfd), first) - first;
            if (count < 4 || count > 6)
                continue;
            bool valid = true, nonzero = false;
            for (auto i = first; i < first + count; ++i) {
                const auto b = static_cast<unsigned char>(buffer.at(i));
                valid &= b <= 0x99 && (b & 15) <= 9;
                nonzero |= b != 0;
            }
            if (valid && nonzero)
                return true;
        }
        return false;
    }
    if (query != FrequencyQuery::Yaesu && query != FrequencyQuery::Kenwood)
        return false;
    for (auto pos = buffer.indexOf("FA"); pos >= 0; pos = buffer.indexOf("FA", pos + 2)) {
        if (pos && buffer.at(pos - 1) != ';' && buffer.at(pos - 1) != '\r' && buffer.at(pos - 1) != '\n')
            continue;
        const auto first = pos + 2;
        const auto count = buffer.indexOf(';', first) - first;
        if (query == FrequencyQuery::Yaesu ? (count != 8 && count != 9) : count != 11)
            continue;
        bool valid = true, nonzero = false;
        for (auto i = first; i < first + count; ++i) {
            const char c = buffer.at(i);
            valid &= c >= '0' && c <= '9';
            nonzero |= c != '0';
        }
        if (valid && nonzero)
            return true;
    }
    return false;
}

} // namespace decolog::core::cat
