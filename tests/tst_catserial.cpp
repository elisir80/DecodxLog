#include "core/CatBaudProbe.h"

#include <QPointer>
#include <QTest>

using namespace decolog::core::cat;

class TestCatSerial final : public QObject {
    Q_OBJECT

private slots:
    void modelValuesAndOnlyGlobalModes()
    {
        const auto s = parseSerialDefaults(
            "serial_speed: \"Serial port baud rate\"\r\n\tDefault: 0, Value: 38400\r\n"
            "\tRange: 300..3000000, step 1.0\r\n"
            "data_bits: \"Serial port data bits\"\r\n\tDefault: 8, Value: 8\r\n"
            "stop_bits: \"Serial port stop bits\"\r\n\tDefault: 1, Value: 2\r\n"
            "serial_parity: \"Serial port parity\"\r\n\tDefault: None, Value: None\r\n"
            "serial_handshake: \"Serial port handshake\"\r\n\tDefault: None, Value: Hardware\r\n",
            "Caps dump for model: 1042\nModel name:\tFTDX-10\nMfg name:\tYaesu\nPort type:\tRS-232\n"
            "Serial speed: 4800..38400 baud, 8N2, ctrl=CTS/RTS\n"
            "Mode list: AM CW USB LSB FM-D PKTUSB\nTX ranges #1 for ITU1:\n"
            "\t\tMode list: RTTY\nRX ranges #1 for ITU1:\n\t\tMode list: WFM\n");
        QVERIFY(s.serial);
        QCOMPARE(s.minimum, 4800);
        QCOMPARE(s.maximum, 38400);
        QCOMPARE(s.dataBits, 8);
        QCOMPARE(s.stopBits, 2);
        QCOMPARE(s.parity, QLatin1Char('N'));
        QCOMPARE(s.handshake, QStringLiteral("hardware"));
        QCOMPARE(s.query, FrequencyQuery::Yaesu);
        QCOMPARE(s.modes, QStringList({"AM", "CW", "USB", "LSB", "FM-D", "PKTUSB"}));
        QCOMPARE(s.preferredBaud(57600), 38400);
        QCOMPARE(s.preferredBaud(9600), 9600);
        QCOMPARE(s.rates(9600), QList<int>({9600, 38400, 19200, 4800}));
        QVERIFY(!s.accepts(0));
        QVERIFY(!s.accepts(57600));
    }

    void optionsOverrideDescription()
    {
        const auto s = parseSerialDefaults(
            "data_bits: Default: 8, Value: 7\nstop_bits: Default: 2, Value: 1\n"
            "serial_parity: Default: None, Value: Even\n"
            "serial_handshake: Default: Hardware, Value: XONXOFF\n",
            "Port type: Serial\nSerial speed: 1200 - 4800 bauds, 8N2, ctrl=RTS/CTS\n");
        QCOMPARE(s.dataBits, 7);
        QCOMPARE(s.stopBits, 1);
        QCOMPARE(s.parity, QLatin1Char('E'));
        QCOMPARE(s.handshake, QStringLiteral("xonxoff"));
        QCOMPARE(s.minimum, 1200);
        QCOMPARE(s.maximum, 4800);
        QCOMPARE(s.query, FrequencyQuery::None);
        QVERIFY(s.rates(4800).isEmpty());
    }

    void kenwoodAndFixedRates()
    {
        const auto s = parseSerialDefaults({},
            "Model name: TS-940S\nMfg name: Kenwood\nPort type: RS-232\n"
            "Serial speed: 1200..4800 baud, 8N2, ctrl=CTS/RTS\n");
        QCOMPARE(s.query, FrequencyQuery::Kenwood);
        QCOMPARE(s.preferredBaud(0), 4800);
        QCOMPARE(s.rates(4800), QList<int>({4800, 2400, 1200}));
        QCOMPARE(s.handshake, QStringLiteral("hardware"));
        QCOMPARE(s.stopBits, 2);
        const auto fixed = parseSerialDefaults({}, "Port type: RS232\nSerial speed: 300 baud, 7O1, ctrl=NONE\n");
        QCOMPARE(fixed.minimum, 300);
        QCOMPARE(fixed.maximum, 300);
        QCOMPARE(fixed.dataBits, 7);
        QCOMPARE(fixed.parity, QLatin1Char('O'));
        QCOMPARE(fixed.handshake, QStringLiteral("none"));
        const auto partial = parseSerialDefaults("serial_speed: \"Speed\"\n  Default: 0, Value: 19200\n", {});
        QCOMPARE(partial.minimum, 19200);
        QCOMPARE(partial.maximum, 19200);
        QCOMPARE(partial.query, FrequencyQuery::None);
    }

    void noScanForNonSerialOrUnknownProtocols()
    {
        const auto network = parseSerialDefaults("serial_speed: Value: 9600\n",
            "Port type: Network link\nMode list: None. This backend might be bogus!\n"
            "TX ranges #1 for ITU1:\n\t\tMode list: USB\n");
        QVERIFY(!network.serial);
        QVERIFY(network.modes.isEmpty());
        QVERIFY(network.rates(9600).isEmpty());
        QVERIFY(!parseSerialDefaults({}, {}).serial);
        const QString speed = "\nSerial speed: 4800..115200 baud, 8N1, ctrl=NONE\n";
        for (const QString& name : QStringList({"Mfg name: Yaesu\nModel name: FT-847",
                                                "Mfg name: Yaesu\nModel name: FTDX-10X",
                                                "Mfg name: Kenwood\nModel name: TH-D74",
                                                "Mfg name: Icom\nModel name: IC-PCR1500",
                                                "Caps dump for model: 4001\nMfg name: Icom\nModel name: IC-7300"})) {
            const auto s = parseSerialDefaults("civaddr: Value: 148\n", name + speed);
            QCOMPARE(s.query, FrequencyQuery::None);
            QCOMPARE(s.preferredBaud(0), 115200);
            QVERIFY(s.rates(19200).isEmpty());
        }
    }

    void icomDirectedReadOnly()
    {
        const QString caps = "Caps dump for model: 3073\nModel name: IC-7300\nMfg name: Icom\n"
                             "Port type: RS-232\nSerial speed: 4800..115200 baud, 8N1, ctrl=NONE\n";
        const auto s = parseSerialDefaults("civaddr: \"CI-V address\"\n Default: 0, Value: 148\n", caps);
        QCOMPARE(s.query, FrequencyQuery::Icom);
        QCOMPARE(s.civ, 0x94);
        QCOMPARE(parseSerialDefaults("civaddr: Value: 0x94", caps).civ, 0x94);
        QCOMPARE(s.preferredBaud(0), 19200);
        QCOMPARE(s.preferredBaud(115200), 115200);
        const auto request = frequencyRequest(s.query, s.civ);
        QCOMPARE(request, QByteArray::fromHex("fefe94e003fd"));
        QVERIFY(!validFrequencyReply(s.query, s.civ, request));
        const auto reply = QByteArray::fromHex("fefee094030040071400fd");
        QVERIFY(validFrequencyReply(s.query, s.civ, request + reply));
        QVERIFY(!validFrequencyReply(s.query, 0x98, reply));
        for (const auto& invalid : {"fefe0094030040071400fd", "fefee094030000000000fd",
                                    "fefee09403004a071400fd", "fefee09403004007fd", "fefee094030040071400"})
            QVERIFY(!validFrequencyReply(s.query, s.civ, QByteArray::fromHex(invalid)));
        for (int bad : {-1, 0, 0xe0, 0xfe, 0xff})
            QVERIFY(frequencyRequest(s.query, bad).isEmpty());
    }

    void asciiFraming()
    {
        constexpr auto ken = FrequencyQuery::Kenwood;
        constexpr auto yaesu = FrequencyQuery::Yaesu;
        QCOMPARE(frequencyRequest(ken, 0), QByteArray("FA;"));
        QCOMPARE(frequencyRequest(yaesu, 0), QByteArray("FA;"));
        QVERIFY(frequencyRequest(FrequencyQuery::None, 0).isEmpty());
        QVERIFY(validFrequencyReply(ken, 0, "FA;FA00014074000;"));
        QVERIFY(validFrequencyReply(yaesu, 0, "FA14074000;"));
        QVERIFY(validFrequencyReply(yaesu, 0, "FA014074000;"));
        QVERIFY(!validFrequencyReply(ken, 0, "FA014074000;"));
        QVERIFY(!validFrequencyReply(yaesu, 0, "FA00014074000;"));
        for (const auto& invalid : {"FA;", "FA00000000;", "FA00000000000;", "FA01407a00;",
                                    "FA14074000", "XFA14074000;", "?;", "PS0;", "TX;"}) {
            QVERIFY(!validFrequencyReply(ken, 0, invalid));
            QVERIFY(!validFrequencyReply(yaesu, 0, invalid));
        }
    }

    void rejectedProbeNeverOpensPort()
    {
        // Each case must fail validation before QSerialPort::open.
        auto s = parseSerialDefaults({}, "Model name: TS-940S\nMfg name: Kenwood\n"
                                         "Serial speed: 1200..4800 baud, 8N2, ctrl=CTS/RTS\n");
        int completions = 0;
        auto failed = [&](int rate, const QString& error) {
            ++completions;
            QCOMPARE(rate, 0);
            QVERIFY(!error.isEmpty());
            QVERIFY(!error.contains("Cannot open"));
        };
        auto* conflict = new BaudProbe(this, s, 0, {4800}, failed);
        conflict->start("CAT-test-does-not-exist", false, true);
        QCOMPARE(completions, 1);
        auto* invalid = new BaudProbe(this, s, 0, {57600}, failed);
        invalid->start("CAT-test-does-not-exist", false, false);
        QCOMPARE(completions, 2);
        auto* cancelled = new BaudProbe(this, s, 0, {4800}, failed);
        cancelled->cancel();
        cancelled->start("CAT-test-does-not-exist", false, false);
        QCOMPARE(completions, 2);
    }
};

QTEST_GUILESS_MAIN(TestCatSerial)
#include "tst_catserial.moc"
