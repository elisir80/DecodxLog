#include "app/RigController.h"

#include "core/CatBaudProbe.h"
#include "core/QslUpload.h"
#include "core/SerialPorts.h"

#include <QRegularExpression>
#include <QSettings>
#include <utility>

namespace decolog::app {

// Read configuration and model limits from exactly the Hamlib installation
// which will open the radio. Neither -L nor -u opens a serial port.
void RigController::readModelInfo(const QString& exe, const QString& option,
                                  std::function<void(const QString&)> done)
{
    m_capsProcess = std::make_unique<QProcess>();
    QProcess* process = m_capsProcess.get();
    auto finish = [this, process, done = std::move(done)](const QString& text) {
        if (m_capsProcess.get() != process)
            return;
        process->disconnect(this);
        m_capsProcess.release()->deleteLater();
        done(text);
    };
    connect(process, &QProcess::finished, this, [process, finish](int code, QProcess::ExitStatus status) {
        finish(code == 0 && status == QProcess::NormalExit
                   ? QString::fromUtf8(process->readAllStandardOutput()) : QString());
    });
    connect(process, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finish({});
    });
    QTimer::singleShot(4000, process, [this, process, finish] {
        if (m_capsProcess.get() == process) {
            process->kill();
            finish({});
        }
    });
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    process->setProcessEnvironment(env);
    process->start(exe, {QStringLiteral("-m"), QString::number(m_capsModel), option});
}

void RigController::requestCapabilities(std::function<void()> then)
{
    if (then)
        m_afterCapabilities.append(std::move(then));
    auto flush = [this] {
        const auto waiting = std::exchange(m_afterCapabilities, {});
        for (const auto& callback : waiting)
            callback();
    };
    if (m_rigModel <= 0 || m_capabilitiesForModel == m_rigModel) {
        flush();
        return;
    }
    if (m_capsProcess)
        return;

    const QString exe = core::qsl::findRigctld();
    if (exe.isEmpty()) {
        flush();
        return;
    }
    m_capsModel = m_rigModel;
    readModelInfo(exe, QStringLiteral("-L"), [this, exe, flush](const QString& options) {
        if (m_capsModel != m_rigModel) {
            requestCapabilities({});
            return;
        }
        readModelInfo(exe, QStringLiteral("-u"), [this, options, flush](const QString& caps) {
            if (m_capsModel != m_rigModel) {
                requestCapabilities({});
                return;
            }
            static const QRegularExpression name(QStringLiteral("^[a-z_]+$"));
            m_serialCapabilities.clear();
            for (const auto& line : options.split(QLatin1Char('\n'))) {
                const int colon = line.indexOf(QLatin1Char(':'));
                const auto key = line.left(colon).trimmed();
                if (colon > 0 && name.match(key).hasMatch())
                    m_serialCapabilities << key;
            }
            m_serialCapabilities.removeDuplicates();
            m_serialDefaults = core::cat::parseSerialDefaults(options, caps);
            // Retry an incomplete query on the next explicit refresh/connect.
            m_capabilitiesForModel = options.isEmpty() || caps.isEmpty() ? 0 : m_capsModel;
            emit serialCapabilitiesChanged();
            emit changed();
            flush();
        });
    });
}

QStringList RigController::freshSerialPorts() const
{
    return core::availableSerialPorts(true);
}

bool RigController::lineUsedByPtt(const QString& line) const
{
    return m_pttType == line && (m_pttPort.isEmpty()
        || core::serialPortKey(m_serialPort) == core::serialPortKey(m_pttPort));
}

QString RigController::dtrOwner() const
{
    if (lineUsedByPtt(QStringLiteral("DTR")))
        return QStringLiteral("ptt");
    return supportsSerialParameter(QStringLiteral("dtr_state")) ? QString() : QStringLiteral("driver");
}

QString RigController::rtsOwner() const
{
    if (lineUsedByPtt(QStringLiteral("RTS")))
        return QStringLiteral("ptt");
    if (resolvedSerial().handshake == QLatin1String("hardware"))
        return QStringLiteral("flow");
    return supportsSerialParameter(QStringLiteral("rts_state")) ? QString() : QStringLiteral("driver");
}

core::cat::SerialDefaults RigController::resolvedSerial() const
{
    auto s = m_serialDefaults;
    if (m_dataBits != QLatin1String("Default") && supportsSerialParameter(QStringLiteral("data_bits")))
        s.dataBits = m_dataBits.toInt();
    if (m_stopBits != QLatin1String("Default") && supportsSerialParameter(QStringLiteral("stop_bits")))
        s.stopBits = m_stopBits.toInt();
    if (m_parity != QLatin1String("Default") && supportsSerialParameter(QStringLiteral("serial_parity")))
        s.parity = m_parity.isEmpty() ? QLatin1Char('N') : m_parity.front().toUpper();
    if (supportsSerialParameter(QStringLiteral("serial_handshake"))) {
        // Preserve the established behaviour of old profiles with forced RTS.
        const auto hs = core::serialHandshakeFor(m_handshake, lineUsedByPtt(QStringLiteral("RTS"))
                                                               ? QStringLiteral("Unset") : m_rtsState);
        if (hs != QLatin1String("Default"))
            s.handshake = hs.toLower();
    }
    if (!m_civAddress.isEmpty() && supportsSerialParameter(QStringLiteral("civaddr")))
        s.civ = m_civAddress.toInt(nullptr, 0);
    return s;
}

QString RigController::baudHistoryKey(const QString& port) const
{
    const auto key = m_radioProfiles.activeId().toUtf8() + '\0' + QByteArray::number(m_rigModel)
        + '\0' + core::serialPortKey(port).toUtf8();
    return QStringLiteral("CATSerialHistory/") + QString::fromLatin1(key.toHex());
}

int RigController::preferredBaud(const QString& port) const
{
    if (m_baud > 0)
        return m_baud;
    if (!m_serialDefaults.serial)
        return 0; // let rigctld decide if there is no serial metadata
    const int last = port.isEmpty() ? 0 : QSettings().value(baudHistoryKey(port)).toInt();
    return m_serialDefaults.preferredBaud(last);
}

bool RigController::canProbeBaud() const
{
    const auto s = resolvedSerial();
    return s.serial && s.minimum > 0 && s.maximum > s.minimum
        && (m_pttType == QLatin1String("RIG") || m_pttType == QLatin1String("NONE")
            || m_pttType == QLatin1String("RIGDATA"))
        && m_dtrState == QLatin1String("Unset") && m_rtsState == QLatin1String("Unset")
        && s.dataBits == 8 && (s.stopBits == 1 || s.stopBits == 2) && s.parity == QLatin1Char('N')
        && !core::cat::frequencyRequest(s.query, s.civ).isEmpty();
}

QString RigController::serialDefaultsSummary() const
{
    const auto s = resolvedSerial();
    if (!s.serial)
        return {};
    const int speed = m_openBaud > 0 ? m_openBaud : preferredBaud(m_serialPort);
    const auto flow = s.handshake == QLatin1String("hardware") ? QStringLiteral("RTS/CTS")
                    : s.handshake == QLatin1String("xonxoff") ? QStringLiteral("XON/XOFF")
                    : tr("No flow control");
    const auto line = [this](const QString& owner, const QString& state) {
        if (owner == QLatin1String("ptt")) return QStringLiteral("PTT");
        if (owner == QLatin1String("flow")) return QStringLiteral("RTS/CTS");
        return state == QLatin1String("Unset") || !owner.isEmpty() ? tr("Driver") : state;
    };
    QString summary = tr("%1 baud · %2%3%4 · %5 · DTR %6 · RTS %7")
        .arg(speed).arg(s.dataBits).arg(s.parity).arg(s.stopBits).arg(flow)
        .arg(line(dtrOwner(), m_dtrState), line(rtsOwner(), m_rtsState));
    if (s.civ > 0 && supportsSerialParameter(QStringLiteral("civaddr")))
        summary += QStringLiteral(" · CI-V 0x") + QString::number(s.civ, 16).rightJustified(2, QLatin1Char('0')).toUpper();
    return summary;
}

QString RigController::baudRateWarning() const
{
    const auto s = resolvedSerial();
    if (lineUsedByPtt(QStringLiteral("RTS")) && s.handshake == QLatin1String("hardware"))
        return tr("RTS is used by flow control. Choose a separate PTT port or change the handshake.");
    if (!m_civAddress.isEmpty() && supportsSerialParameter(QStringLiteral("civaddr"))
        && (s.civ <= 0 || s.civ >= 0xe0))
        return tr("Enter a valid CI-V radio address, for example 0x94, or leave it blank.");
    if (!m_serialWarning.isEmpty())
        return m_serialWarning;
    if (m_baud > 0 && s.serial && !s.accepts(m_baud))
        return tr("%1 baud is outside the model range (%2–%3). Select Auto or check the radio.")
            .arg(m_baud).arg(s.minimum).arg(s.maximum);
    if (m_rtsState != QLatin1String("Unset") && !lineUsedByPtt(QStringLiteral("RTS"))
        && (m_handshake == QLatin1String("Hardware") || (m_handshake == QLatin1String("Default")
            && m_serialDefaults.handshake == QLatin1String("hardware"))))
        return tr("Forced RTS disables hardware flow control. Return RTS to Driver to restore it.");
    return {};
}

void RigController::resetSerialDefaults()
{
    m_baud = 0;
    m_dataBits = m_stopBits = m_parity = m_handshake = QStringLiteral("Default");
    m_dtrState = m_rtsState = QStringLiteral("Unset");
    m_civAddress.clear();
    QSettings().remove(baudHistoryKey(m_serialPort));
    QSettings settings;
    const auto profile = captureRadioProfile();
    for (const auto* key : {"baud", "dataBits", "stopBits", "parity", "handshake", "dtrState", "rtsState", "civAddress"})
        settings.setValue(QStringLiteral("rig/") + QLatin1String(key), profile.value(QLatin1String(key)));
    syncRadioProfile();
    scheduleSerialRestart();
    emit changed();
}

void RigController::serialWarning(const QString& message)
{
    m_serialWarning = message;
    if (m_ctx.activity)
        m_ctx.activity(QStringLiteral("CAT"), message, QStringLiteral("warning"));
    emit changed();
}

bool RigController::canUseCatPort(const QString& port) const
{
    return !port.isEmpty() && !core::isHiddenVirtualPort(port) && !core::isSerialPortReserved(port)
        && (m_keyerPort.isEmpty() || core::serialPortKey(m_keyerPort) != core::serialPortKey(port));
}

void RigController::startBaudCheck(const QString& port, const QList<int>& rates,
                                   std::function<void(int, const QString&)> done)
{
    const auto s = resolvedSerial();
    auto* probe = new core::cat::BaudProbe(this, s, s.civ, rates,
        [this, done = std::move(done)](int baud, const QString& error) {
            m_baudProbe = nullptr;
            emit stateChanged();
            done(baud, error);
        });
    m_baudProbe = probe;
    emit stateChanged();
    if (m_baudProbe == probe)
        probe->start(port, false, false);   // Unset lines stay with the driver
}

QString RigController::serialSearchStatus() const
{
    if (checkingBaud())
        return m_serialPort;
    if (probing() && m_probeIndex < m_probe.size())
        return m_probe.at(m_probeIndex).toMap().value(QStringLiteral("port")).toString();
    return {};
}

bool RigController::serialConfigValid() const
{
    const auto s = resolvedSerial();
    return !(s.handshake == QLatin1String("hardware") && lineUsedByPtt(QStringLiteral("RTS")))
        && (m_civAddress.isEmpty() || !supportsSerialParameter(QStringLiteral("civaddr"))
            || (s.civ > 0 && s.civ < 0xe0));
}

void RigController::prepareSerialConnection(quint64 generation, int verified)
{
    if (generation != m_launchGeneration || !canUseCatPort(m_serialPort))
        return;
    const auto s = resolvedSerial();
    if (!serialConfigValid()) {
        serialWarning(baudRateWarning());
        return;
    }
    m_hamlib.setSupportedModes(s.modes);
    const int rate = verified > 0 ? verified : preferredBaud(m_serialPort);
    const auto rates = s.rates(rate);
    if (!verified && !m_baud && canProbeBaud() && rates.size() > 1
        && !core::virtualSerialPorts().contains(m_serialPort)) {
        if (m_ctx.activity)
            m_ctx.activity(QStringLiteral("CAT"), tr("Checking CAT speed on %1…").arg(m_serialPort),
                           QStringLiteral("info"));
        if (generation != m_launchGeneration)
            return;
        startBaudCheck(m_serialPort, rates, [this, generation](int baud, const QString& error) {
            if (generation != m_launchGeneration)
                return;
            if (baud <= 0) {
                serialWarning(error);
                return;
            }
            m_openBaud = baud;
            launchRigctld(generation);
        });
        return;
    }
    m_openBaud = rate;
    launchRigctld(generation);
}

} // namespace decolog::app
