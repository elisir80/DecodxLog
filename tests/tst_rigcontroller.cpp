// Il pulsante Stop deve fermare la radio che sta realmente trasmettendo.
#include "app/RigController.h"

#include "core/QslUpload.h"
#include "core/SerialPorts.h"
#include "core/SettingsTransfer.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QSignalSpy>
#include <QTest>
#include <QTemporaryDir>
#include <QLockFile>
#include <QStandardPaths>
#include <QDir>
#include <QTcpServer>
#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
#include <QScopeGuard>
#include <cstdlib>
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#endif

using namespace decolog;

namespace {

class FakeRig final : public core::RigLink {
public:
    bool connected() const override { return true; }
    qint64 frequencyHz() const override { return 0; }
    QString mode() const override { return QStringLiteral("CW"); }
    int speedWpm() const override { return speed; }
    QString status() const override { return {}; }
    void disconnectFromRig() override {}
    void refresh() override {}
    void setFrequency(qint64) override {}
    void setMode(const QString&) override {}
    void setPtt(bool on) override
    {
        pttStates << on;
        calls << (on ? QStringLiteral("ptt-on") : QStringLiteral("ptt-off"));
    }
    void setSpeedWpm(int value) override { speed = value; }
    void sendMorse(const QString& value) override { sent << value; }
    void stopMorse() override { ++stops; calls << QStringLiteral("stop"); }

    int speed{0};
    int stops{0};
    QStringList sent;
    QList<bool> pttStates;
    QStringList calls;
};

} // namespace

class TestRigController : public QObject {
    Q_OBJECT

private slots:
    void malformedRadioDoesNotStartDevicesAB()
    {
        QTcpServer radio; QVERIFY(radio.listen(QHostAddress::LocalHost,0));
        QTcpServer reserve; QVERIFY(reserve.listen(QHostAddress::LocalHost,0));
        const auto sharePort=reserve.serverPort(); reserve.close();
        QSettings settings; const QByteArray original=R"({"password":"synthetic")";
        settings.setValue("rig/profiles",original); settings.setValue("rig/activeProfile","old");
        settings.setValue("rig/enabled",true); settings.setValue("rig/link","network");
        settings.setValue("rig/host","127.0.0.1"); settings.setValue("rig/port",radio.serverPort());
        settings.setValue("rig/share/enabled",true); settings.setValue("rig/share/port",sharePort);
        settings.setValue("rig/share/lan",false); settings.setValue("rig/keyerPort","/nonexistent/synthetic-keyer");
        settings.setValue("rig/keyerAutoOpen",true); settings.sync();
        QStringList warnings; app::RigController::Context ctx;
        ctx.activity=[&](const QString& category,const QString& message,const QString&) {
            if (category==QLatin1String("CW")) warnings.append(message);
        };
        { app::RigController controller{ctx}; QVERIFY(controller.radioProfiles()->recoveryRequired());
          controller.start(); QTest::qWait(300);
          QVERIFY(!radio.hasPendingConnections()); QVERIFY(!controller.shareListening());
          QVERIFY(warnings.isEmpty()); QVERIFY(!controller.enabled()); }
        settings.sync(); QCOMPARE(settings.value("rig/profiles").toByteArray(),original);
        QVERIFY(settings.value("rig/enabled").toBool()); QVERIFY(settings.value("rig/keyerAutoOpen").toBool());
    }
    void importedRadioRecoveryAB()
    {
        const QByteArray original=R"({"password":"synthetic")";
        const QByteArray incoming=R"([{"id":"imported","name":"Incoming","serialPort":"COM9"}])";
        QSettings settings; settings.setValue("rig/profiles",original); settings.setValue("rig/activeProfile","old");
        settings.setValue("rig/enabled",true); settings.setValue("rig/keyerAutoOpen",true);
        settings.setValue("rig/share/enabled",true); settings.setValue("rig/share/lan",true);
        settings.setValue("rig/importedProfilesPending",incoming); settings.sync();
        {
            app::RigController controller{app::RigController::Context{}};
            auto* profiles=controller.radioProfiles(); QVERIFY(profiles->recoveryRequired()); QVERIFY(profiles->importedRecoveryAvailable());
            QCOMPARE(profiles->importedRecoveryNames(),QStringList{"Incoming"});
            const auto lockDir=QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
            QVERIFY(QDir().mkpath(lockDir)); QLockFile busy(QDir(lockDir).filePath("radio-profile-recovery.lock"));
            QVERIFY(busy.tryLock(0)); QVERIFY(!profiles->restoreImportedProfiles());
            QCOMPARE(settings.value("rig/profiles").toByteArray(),original); busy.unlock();
            QVERIFY(profiles->restoreImportedProfiles()); QVERIFY(profiles->recoveryRestartRequired());
            QVERIFY(!profiles->importedRecoveryAvailable()); QVERIFY(profiles->recoveryRequired());
        }
        settings.sync(); QCOMPARE(settings.value("rig/profilesRecovery").toByteArray(),original);
        QCOMPARE(settings.value("rig/profiles").toByteArray(),incoming);
        QVERIFY(!core::settingstransfer::exportSettings(settings).contains("synthetic"));
        QVERIFY(!settings.contains("rig/importedProfilesPending")); QVERIFY(!settings.value("rig/enabled").toBool());
        QVERIFY(!settings.value("rig/keyerAutoOpen",true).toBool());
        QVERIFY(!settings.value("rig/share/enabled",true).toBool()); QVERIFY(!settings.value("rig/share/lan",true).toBool());
        { app::RigController reopened{app::RigController::Context{}};
          QVERIFY(!reopened.radioProfiles()->recoveryRequired()); QCOMPARE(reopened.radioProfiles()->activeId(),QString("imported"));
          QVERIFY(!reopened.enabled()); }
        settings.clear(); settings.setValue("rig/profiles",original); settings.setValue("rig/enabled",false);
        settings.setValue("rig/importedProfilesPending",QByteArray(R"([{"id":"bad","password":"synthetic"}])"));
        { app::RigController bad{app::RigController::Context{}};
          QVERIFY(!bad.radioProfiles()->importedRecoveryAvailable()); QVERIFY(!bad.radioProfiles()->restoreImportedProfiles()); }
        QCOMPARE(settings.value("rig/profiles").toByteArray(),original);
        settings.clear(); settings.setValue("rig/profiles",original); settings.setValue("rig/enabled",false);
        settings.setValue("rig/importedProfilesPending",incoming); settings.setValue("rig/profilesRecovery",QByteArray("existing-backup"));
        { app::RigController conflict{app::RigController::Context{}}; QVERIFY(!conflict.radioProfiles()->restoreImportedProfiles()); }
        QCOMPARE(settings.value("rig/profiles").toByteArray(),original);
        QCOMPARE(settings.value("rig/profilesRecovery").toByteArray(),QByteArray("existing-backup"));
    }
    void malformedRadioProfilesArePreservedAB()
    {
        const QList<QByteArray> malformed{
            QByteArray(R"({"password":"synthetic")"),
            QByteArray(R"([{"id":"same","name":"A"},{"id":"same","name":"B"}])"),
            QByteArray(R"([{"id":"valid","name":"A"},{"name":"missing-id"}])")};
        for (const auto& raw : malformed) {
            QSettings settings; settings.clear(); settings.setValue("rig/profiles",raw);
            settings.setValue("rig/activeProfile","original"); settings.setValue("rig/enabled",false); settings.sync();
            QStringList warnings; app::RigController::Context ctx;
            ctx.activity=[&](const QString& category,const QString& message,const QString&) {
                if (category==QLatin1String("CAT")) warnings.append(message);
            };
            {
                app::RigController controller{ctx};
                settings.sync(); QCOMPARE(settings.value("rig/profiles").toByteArray(),raw);
                QCOMPARE(settings.value("rig/activeProfile").toString(),QString("original"));
                QVERIFY(controller.radioProfiles()->recoveryRequired());
                QCOMPARE(controller.radioProfiles()->count(),0);
                QVERIFY(controller.createRadioProfile("New").isEmpty());
                QVERIFY(!controller.renameRadioProfile("original","Changed"));
                QVERIFY(!controller.removeRadioProfile("original"));
                QVERIFY(!warnings.isEmpty());
            }
            settings.sync(); QCOMPARE(settings.value("rig/profiles").toByteArray(),raw);
            QCOMPARE(settings.value("rig/activeProfile").toString(),QString("original"));
        }
        QSettings settings; settings.clear(); settings.setValue("rig/profiles",QByteArray(R"([{"id":"ok","name":"Radio"}])"));
        settings.setValue("rig/activeProfile","ok");
        app::RigController valid{app::RigController::Context{}};
        QVERIFY(!valid.radioProfiles()->recoveryRequired()); QCOMPARE(valid.radioProfiles()->count(),1);
        QVERIFY(!valid.createRadioProfile("New").isEmpty()); QCOMPARE(valid.radioProfiles()->count(),2);
    }
    void ts590DataPttSelectionIsModelSpecific()
    {
        app::RigController controller{app::RigController::Context{}};
        controller.setRigModel(2031);
        controller.setPttType(QStringLiteral("RIGDATA"));
        QCOMPARE(controller.pttType(), QStringLiteral("RIGDATA"));
        controller.setRigModel(3073);
        QCOMPARE(controller.pttType(), QStringLiteral("RIG"));
        controller.setPttType(QStringLiteral("RIGDATA"));
        QCOMPARE(controller.pttType(), QStringLiteral("RIG"));
    }
    void radioProfileCountExposedAndUpdatesAB()
    {
        app::RigController controller{app::RigController::Context{}};
        auto *profiles = controller.radioProfiles();
        QCOMPARE(profiles->property("count").toInt(), 1);
        QSignalSpy changed(profiles, &app::RadioProfileModel::profilesChanged);
        const QString second = controller.createRadioProfile(QStringLiteral("Radio B"));
        QVERIFY(!second.isEmpty());
        QCOMPARE(profiles->property("count").toInt(), 2);
        QVERIFY(changed.size() >= 1);
        QVERIFY(controller.removeRadioProfile(second));
        QCOMPARE(profiles->property("count").toInt(), 1);
        QVERIFY(!controller.removeRadioProfile(profiles->activeId()));
    }
    void initTestCase()
    {
        QCoreApplication::setOrganizationName(QStringLiteral("DecoDXLogTest"));
        QCoreApplication::setApplicationName(QStringLiteral("tst_rigcontroller"));
    }

    void init()
    {
        // Never inherit an enabled serial rig/keyer from a preceding test.
        QSettings().clear();
    }

    void importedKeyerWaitsForReviewAB()
    {
        const QString port=QStringLiteral("/nonexistent/decolog-synthetic-keyer");
        QStringList messages; app::RigController::Context ctx;
        ctx.activity=[&](const QString& category,const QString& message,const QString&) {
            if (category==QLatin1String("CW")) messages.append(message);
        };
        QSettings settings; settings.setValue("rig/keyerPort",port); settings.setValue("rig/keyerAutoOpen",false); settings.sync();
        {
            app::RigController controller(std::move(ctx));
            QVERIFY(controller.keyerNeedsReview()); QCOMPARE(controller.keyerPort(),port);
            QTest::qWait(150); QVERIFY(messages.isEmpty()); QVERIFY(!controller.keyerOn());
            controller.enableKeyerAfterReview(); QVERIFY(!controller.keyerNeedsReview());
            QTRY_VERIFY_WITH_TIMEOUT(!messages.isEmpty(),3000);
            QVERIFY(!controller.keyerOn());
        }
        settings.sync(); QVERIFY(settings.value("rig/keyerAutoOpen",false).toBool());
        settings.remove("rig/keyerAutoOpen"); settings.sync(); messages.clear();
        app::RigController::Context legacy;
        legacy.activity=[&](const QString& category,const QString& message,const QString&) {
            if (category==QLatin1String("CW")) messages.append(message);
        };
        app::RigController existing(std::move(legacy));
        QVERIFY(!existing.keyerNeedsReview());
        QTRY_VERIFY_WITH_TIMEOUT(!messages.isEmpty(),3000); // pre-existing installations still try the configured port
    }

    void foreignWindowsRadioNeedsExplicitReviewAB()
    {
        using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings source(dir.filePath("windows-source.ini"),QSettings::IniFormat);
        source.setValue("ui/theme","synthetic-theme");
        source.setValue("rig/profiles",QByteArray(R"([{"id":"windows","name":"Windows radio","link":"serial","serialPort":"COM9","rigModel":2031,"keyerPort":"COM10"}])"));
        source.setValue("rig/activeProfile","windows"); source.setValue("rig/enabled",true);
        source.setValue("rig/keyerAutoOpen",true); source.setValue("rig/share/enabled",true); source.setValue("rig/share/lan",true);
        const auto json=exportSettings(source); QVariantMap portable,device; QString error;
        QVERIFY2(readSettings(json,&portable,&error),qPrintable(error));
        QVERIFY2(readDeviceSettings(json,&device,&error),qPrintable(error));
        for (const bool includeDevice : {false,true}) {
            QSettings destination; destination.clear();
            destination.setValue("rig/profiles",QByteArray(R"([{"id":"local","name":"Local","link":"network","host":"127.0.0.1"}])"));
            destination.setValue("rig/activeProfile","local"); destination.setValue("rig/enabled",false);
            destination.setValue("rig/keyerAutoOpen",false); destination.setValue("rig/share/enabled",false);
            destination.setValue("rig/serialPort","/dev/synthetic-local"); destination.sync();
            importSettings(destination,portable); importDeviceSettings(destination,device,includeDevice); destination.sync();
            { app::RigController controller{app::RigController::Context{}}; controller.start(); QTest::qWait(150);
              QCOMPARE(controller.radioProfiles()->activeId(),QString("local")); QVERIFY(!controller.enabled());
              QVERIFY(!controller.keyerOn()); QVERIFY(!controller.shareListening());
              QCOMPARE(controller.radioProfiles()->count(),includeDevice ? 2 : 1);
              if (includeDevice) {
                  const auto radio=controller.radioProfiles()->byId("windows");
                  QCOMPARE(radio.value("serialPort").toString(),QString("COM9"));
                  QCOMPARE(radio.value("keyerPort").toString(),QString("COM10"));
                  QVERIFY(controller.keyerNeedsReview());
              } }
            QCOMPARE(destination.value("ui/theme").toString(),QString("synthetic-theme"));
            QCOMPARE(destination.value("rig/serialPort").toString(),QString("/dev/synthetic-local"));
            QVERIFY(!destination.value("rig/share/enabled").toBool()); QVERIFY(!destination.value("rig/share/lan").toBool());
        }
    }

    void transferPreservesLegacyDefaultsOfLocalRadioAB()
    {
        using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings source(dir.filePath("source.ini"),QSettings::IniFormat), destination;
        source.setValue("rig/profiles",QByteArray(R"([{"id":"foreign","name":"Foreign","host":"foreign.invalid","port":4444}])"));
        source.setValue("rig/activeProfile","foreign");
        source.setValue("rig/host","foreign.invalid"); source.setValue("rig/port",4444);
        source.setValue("rig/model",2031); source.setValue("rig/keyerPort","/foreign/port");
        source.setValue("cw/audioInput","Foreign audio");
        source.setValue("serial/reserved","COM9"); source.setValue("serial/leaveDecodium",false);
        destination.setValue("rig/profiles",QByteArray(R"([{"id":"local","name":"Local"}])"));
        destination.setValue("rig/activeProfile","local"); destination.setValue("rig/host","local.invalid");
        destination.setValue("rig/port",5555); destination.setValue("rig/model",3073);
        destination.setValue("rig/keyerPort","/local/port"); destination.setValue("cw/audioInput","Local audio");
        destination.setValue("serial/reserved","COM3"); destination.setValue("serial/leaveDecodium",true);
        QVariantMap device; QString error;
        QVERIFY2(readDeviceSettings(exportSettings(source),&device,&error),qPrintable(error));
        QSettings empty(dir.filePath("empty.ini"),QSettings::IniFormat);
        importDeviceSettings(empty,device,true);
        QCOMPARE(empty.value("serial/reserved").toString(),QString("COM9"));
        QVERIFY(!empty.value("serial/leaveDecodium",true).toBool());
        QCOMPARE(importDeviceSettings(destination,device,false),0);
        importDeviceSettings(destination,device,true); destination.sync();
        QCOMPARE(destination.value("rig/host").toString(),QString("local.invalid"));
        QCOMPARE(destination.value("rig/keyerPort").toString(),QString("/local/port"));
        QCOMPARE(destination.value("cw/audioInput").toString(),QString("Local audio"));
        QCOMPARE(destination.value("serial/reserved").toString(),QString("COM3"));
        QVERIFY(destination.value("serial/leaveDecodium").toBool());
        app::RigController controller{app::RigController::Context{}};
        QCOMPARE(controller.radioProfiles()->count(),2);
        QCOMPARE(controller.radioProfiles()->activeId(),QString("local"));
        QCOMPARE(controller.host(),QString("local.invalid")); QCOMPARE(controller.port(),5555);
        QCOMPARE(controller.rigModel(),3073); QCOMPARE(controller.keyerPort(),QString("/local/port"));
        QCOMPARE(controller.reservedPorts(),QString("COM3")); QVERIFY(controller.leaveDecodiumPort());
        QVERIFY(controller.keyerNeedsReview()); QVERIFY(!controller.keyerOn());
        QVERIFY(controller.selectRadioProfile("foreign"));
        QCOMPARE(controller.host(),QString("foreign.invalid")); QCOMPARE(controller.port(),4444);
    }

    void transferPreservesNewerLocalRadioFieldsAfterEditAB()
    {
        using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings source(dir.filePath("source.ini"),QSettings::IniFormat),destination;
        source.setValue("rig/profiles",QByteArray(R"([{"id":"foreign","name":"Foreign","host":"foreign.invalid"}])"));
        destination.setValue("rig/profiles",QByteArray(R"([{"id":"local","name":"Local","host":"local.invalid","futureOption":{"keep":"value"}}])"));
        destination.setValue("rig/activeProfile","local"); destination.setValue("rig/enabled",false); destination.sync();
        QVariantMap device; QString error;
        QVERIFY2(readDeviceSettings(exportSettings(source),&device,&error),qPrintable(error));
        QCOMPARE(importDeviceSettings(destination,device,false),0);
        QCOMPARE(QJsonDocument::fromJson(destination.value("rig/profiles").toByteArray()).array().size(),1);
        importDeviceSettings(destination,device,true); destination.sync();
        {
            app::RigController controller{app::RigController::Context{}};
            QCOMPARE(controller.radioProfiles()->count(),2); QCOMPARE(controller.radioProfiles()->activeId(),QString("local"));
            controller.setHost(QStringLiteral("edited.invalid"));
            destination.sync(); const auto rows=QJsonDocument::fromJson(destination.value("rig/profiles").toByteArray()).array();
            QCOMPARE(rows.size(),2); const auto local=rows.at(0).toObject();
            QCOMPARE(local.value("host").toString(),QString("edited.invalid"));
            QCOMPARE(local.value("futureOption").toObject().value("keep").toString(),QString("value"));
            QVERIFY(controller.selectRadioProfile("foreign")); QCOMPARE(controller.host(),QString("foreign.invalid"));
        }
        app::RigController reopened{app::RigController::Context{}};
        QCOMPARE(reopened.radioProfiles()->activeId(),QString("foreign")); QCOMPARE(reopened.host(),QString("foreign.invalid"));
        QVERIFY(reopened.selectRadioProfile("local")); QCOMPARE(reopened.host(),QString("edited.invalid"));
        QCOMPARE(reopened.radioProfiles()->byId("local").value("futureOption").toMap().value("keep").toString(),QString("value"));
    }

    void transferPreservesFallbackLocalRadioAB_data()
    {
        QTest::addColumn<QString>("storedActive");
        QTest::newRow("missing-selection") << QString();
        QTest::newRow("invalid-selection") << QStringLiteral("missing-profile");
    }
    void transferPreservesFallbackLocalRadioAB()
    {
        QFETCH(QString,storedActive); using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings source(dir.filePath("source.ini"),QSettings::IniFormat), destination;
        source.setValue("rig/profiles",QByteArray(R"([{"id":"foreign","name":"Foreign","host":"foreign.invalid","port":4444}])"));
        source.setValue("rig/activeProfile","foreign"); source.setValue("rig/host","foreign.invalid");
        source.setValue("rig/port",4444); source.setValue("rig/model",2031);
        destination.setValue("rig/profiles",QByteArray(R"([{"id":"local","name":"Local"}])"));
        if (storedActive.isEmpty()) destination.remove("rig/activeProfile"); else destination.setValue("rig/activeProfile",storedActive);
        destination.setValue("rig/host","local.invalid"); destination.setValue("rig/port",5555);
        destination.setValue("rig/model",3073); destination.setValue("rig/enabled",true); destination.sync();
        QVariantMap device; QString error; QVERIFY2(readDeviceSettings(exportSettings(source),&device,&error),qPrintable(error));
        QCOMPARE(importDeviceSettings(destination,device,false),0);
        QCOMPARE(destination.value("rig/activeProfile").toString(),storedActive);
        QCOMPARE(destination.value("rig/host").toString(),QString("local.invalid"));
        QStringList kept; importDeviceSettings(destination,device,true,&kept); destination.sync();
        QCOMPARE(destination.value("rig/activeProfile").toString(),QString("local"));
        QCOMPARE(destination.value("rig/host").toString(),QString("local.invalid"));
        QVERIFY(!destination.value("rig/enabled").toBool()); QVERIFY(kept.contains("rig/activeProfile"));
        app::RigController controller{app::RigController::Context{}};
        QCOMPARE(controller.radioProfiles()->count(),2); QCOMPARE(controller.radioProfiles()->activeId(),QString("local"));
        QCOMPARE(controller.host(),QString("local.invalid")); QCOMPARE(controller.port(),5555);
        QCOMPARE(controller.rigModel(),3073); QVERIFY(!controller.enabled());
        QVERIFY(controller.selectRadioProfile("foreign")); QCOMPARE(controller.host(),QString("foreign.invalid"));
    }

    void transferPreservesUnprofiledLegacyRadioAB_data()
    {
        QTest::addColumn<bool>("emptyList");
        QTest::newRow("no-profile-list") << false;
        QTest::newRow("empty-profile-list") << true;
    }
    void transferPreservesUnprofiledLegacyRadioAB()
    {
        QFETCH(bool,emptyList); using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings source(dir.filePath("source.ini"),QSettings::IniFormat), destination;
        source.setValue("rig/profiles",QByteArray(R"([{"id":"foreign","name":"Foreign","host":"foreign.invalid","port":4444}])"));
        source.setValue("rig/activeProfile","foreign"); source.setValue("rig/host","foreign.invalid");
        source.setValue("rig/port",4444); source.setValue("rig/model",2031);
        if (emptyList) destination.setValue("rig/profiles",QByteArray("[]")); else destination.remove("rig/profiles");
        destination.setValue("rig/host","local.invalid"); destination.setValue("rig/port","5555");
        destination.setValue("rig/model","3073"); destination.setValue("rig/keyerPort","/local/keyer");
        destination.setValue("serial/reserved","COM3"); destination.setValue("serial/leaveDecodium",true);
        destination.setValue("rig/enabled",true); destination.sync();
        QVariantMap device; QString error; QVERIFY2(readDeviceSettings(exportSettings(source),&device,&error),qPrintable(error));
        QCOMPARE(importDeviceSettings(destination,device,false),0);
        QCOMPARE(destination.value("rig/host").toString(),QString("local.invalid"));
        importDeviceSettings(destination,device,true); destination.sync();
        QVERIFY(!destination.value("rig/enabled").toBool());
        const auto profiles=QJsonDocument::fromJson(destination.value("rig/profiles").toByteArray()).array();
        QCOMPARE(profiles.size(),2); const QString localId=profiles.first().toObject().value("id").toString();
        QVERIFY(!localId.isEmpty()); QVERIFY(localId!=QLatin1String("foreign"));
        QCOMPARE(destination.value("rig/activeProfile").toString(),localId);
        QCOMPARE(destination.value("rig/host").toString(),QString("local.invalid"));
        const auto firstProfiles=destination.value("rig/profiles").toByteArray();
        importDeviceSettings(destination,device,true); destination.sync();
        QCOMPARE(destination.value("rig/profiles").toByteArray(),firstProfiles);
        QCOMPARE(destination.value("rig/activeProfile").toString(),localId);
        QVariantMap reexported; QVERIFY2(readDeviceSettings(exportSettings(destination),&reexported,&error),qPrintable(error));
        QVERIFY(reexported.contains("rig/profiles"));
        app::RigController controller{app::RigController::Context{}};
        QCOMPARE(controller.radioProfiles()->count(),2); QCOMPARE(controller.radioProfiles()->activeId(),localId);
        QCOMPARE(controller.host(),QString("local.invalid")); QCOMPARE(controller.port(),5555);
        QCOMPARE(controller.rigModel(),3073); QCOMPARE(controller.keyerPort(),QString("/local/keyer"));
        QCOMPARE(controller.reservedPorts(),QString("COM3")); QVERIFY(controller.leaveDecodiumPort());
        QVERIFY(!controller.enabled()); QVERIFY(controller.selectRadioProfile("foreign"));
        QCOMPARE(controller.host(),QString("foreign.invalid")); QCOMPARE(controller.port(),4444);
    }

    void transferImportsLegacySourceRadioAB_data()
    {
        QTest::addColumn<int>("destinationKind");
        QTest::newRow("existing-profile") << 0;
        QTest::newRow("legacy-local") << 1;
        QTest::newRow("empty-destination") << 2;
    }
    void transferImportsLegacySourceRadioAB()
    {
        QFETCH(int,destinationKind); using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings source(dir.filePath("source.ini"),QSettings::IniFormat), destination;
        source.setValue("rig/link","rigctld"); source.setValue("rig/host","foreign.invalid");
        source.setValue("rig/port",4444); source.setValue("rig/model",2031);
        if (destinationKind==0) {
            destination.setValue("rig/profiles",QByteArray(R"([{"id":"local","name":"Local","host":"local.invalid","port":5555,"rigModel":3073}])"));
            destination.setValue("rig/activeProfile","local");
        }
        if (destinationKind<2) {
            destination.setValue("rig/host","local.invalid"); destination.setValue("rig/port",5555);
            destination.setValue("rig/model",3073);
        }
        destination.setValue("rig/enabled",true); destination.sync();
        QVariantMap device; QString error;
        QVERIFY2(readDeviceSettings(exportSettings(source),&device,&error),qPrintable(error));
        QCOMPARE(importDeviceSettings(destination,device,false),0);
        QVERIFY(destination.value("rig/enabled").toBool());
        importDeviceSettings(destination,device,true); destination.sync();
        const auto profiles=QJsonDocument::fromJson(destination.value("rig/profiles").toByteArray()).array();
        QCOMPARE(profiles.size(),destinationKind==2 ? 1 : 2);
        const auto imported=profiles.last().toObject(); const auto importedId=imported.value("id").toString();
        QVERIFY(!importedId.isEmpty()); QCOMPARE(imported.value("host").toString(),QString("foreign.invalid"));
        QCOMPARE(imported.value("port").toInt(),4444);
        if (destinationKind<2) QVERIFY(destination.value("rig/activeProfile").toString()!=importedId);
        QVERIFY(!destination.value("rig/enabled").toBool());
        const auto first=destination.value("rig/profiles").toByteArray();
        importDeviceSettings(destination,device,true); destination.sync();
        QCOMPARE(destination.value("rig/profiles").toByteArray(),first);
        app::RigController controller{app::RigController::Context{}};
        if (destinationKind<2) QCOMPARE(controller.host(),QString("local.invalid"));
        QVERIFY(controller.selectRadioProfile(importedId));
        QCOMPARE(controller.host(),QString("foreign.invalid")); QCOMPARE(controller.port(),4444);
        QVERIFY(!controller.enabled());
    }

    void transferRejectsInvalidLegacyRadioAB()
    {
        using namespace core::settingstransfer;
        QTemporaryDir dir; QVERIFY(dir.isValid());
        QSettings origin(dir.filePath("invalid.ini"),QSettings::IniFormat), destination;
        destination.clear(); origin.setValue("rig/host",QStringLiteral("foreign.invalid"));
        origin.setValue("rig/port",QStringLiteral("not-a-port")); origin.setValue("rig/model",2031);
        QVariantMap source; QString error;
        QVERIFY2(readDeviceSettings(exportSettings(origin),&source,&error),qPrintable(error));
        QStringList kept;
        importDeviceSettings(destination,source,false,&kept);
        QVERIFY(!destination.contains("rig/host")); QVERIFY(kept.isEmpty());
        importDeviceSettings(destination,source,true,&kept);
        QVERIFY(kept.contains(QStringLiteral("rig/profiles")));
        QVERIFY(!destination.contains("rig/host")); QVERIFY(!destination.contains("rig/port"));
        QVERIFY(!destination.contains("rig/model")); QVERIFY(!destination.contains("rig/profiles"));
        QVariantMap corrected=source; corrected.insert("rig/port",4444); kept.clear();
        importDeviceSettings(destination,corrected,true,&kept);
        const auto profiles=QJsonDocument::fromJson(destination.value("rig/profiles").toByteArray()).array();
        QCOMPARE(profiles.size(),1); QCOMPARE(profiles.first().toObject().value("port").toInt(),4444);
    }

    void importedDecoderModelWaitsForReviewAB()
    {
        const QString path=QStringLiteral("/nonexistent/synthetic-model.onnx");
        QSettings settings; settings.setValue("cw/neuralModel",path); settings.setValue("cw/neuralModelAutoLoad",false); settings.sync();
        {
            app::RigController imported{app::RigController::Context{}};
            QVERIFY(imported.decoderModelNeedsReview()); QCOMPARE(imported.decoderModelReviewPath(),path);
            QVERIFY(imported.decoderModel().isEmpty()); QVERIFY(!imported.decoderNeural());
        }
        settings.remove("cw/neuralModelAutoLoad"); settings.sync();
        app::RigController existing{app::RigController::Context{}};
        QVERIFY(!existing.decoderModelNeedsReview()); QVERIFY(existing.decoderModelReviewPath().isEmpty());
    }

    void radioProfilesKeepAAndBSeparateAndRestoreTheLastOne()
    {
        QString firstId;
        QString secondId;
        {
            app::RigController controller{app::RigController::Context{}};
            QCOMPARE(controller.radioProfiles()->count(), 1);
            firstId = controller.radioProfiles()->activeId();
            QVERIFY(!firstId.isEmpty());
            QVERIFY(controller.renameRadioProfile(firstId, QStringLiteral("Radio A")));
            controller.setLink(QStringLiteral("network"));
            controller.setHost(QStringLiteral("radio-a.local"));
            controller.setPort(4532);

            secondId = controller.createRadioProfile(QStringLiteral("Radio B"));
            QVERIFY(!secondId.isEmpty());
            QVERIFY(secondId != firstId);
            controller.setHost(QStringLiteral("radio-b.local"));
            controller.setPort(4534);
            controller.setLink(QStringLiteral("tci"));
            controller.setTciAddress(QStringLiteral("radio-b.local:40001"));

            // A e B devono restare distinti: cambiare profilo non deve
            // riscrivere i parametri dell'altro.
            QVERIFY(controller.selectRadioProfile(firstId));
            QCOMPARE(controller.host(), QStringLiteral("radio-a.local"));
            QCOMPARE(controller.port(), 4532);
            QCOMPARE(controller.link(), QStringLiteral("network"));
            QVERIFY(controller.selectRadioProfile(secondId));
            QCOMPARE(controller.host(), QStringLiteral("radio-b.local"));
            QCOMPARE(controller.port(), 4534);
            QCOMPARE(controller.link(), QStringLiteral("tci"));
            QCOMPARE(controller.tciAddress(), QStringLiteral("radio-b.local:40001"));
        }

        // B era l'ultimo usato: un nuovo controller deve ripristinare B senza
        // dover riconfigurare o riselezionare la radio.
        app::RigController restored{app::RigController::Context{}};
        QCOMPARE(restored.radioProfiles()->activeId(), secondId);
        QCOMPARE(restored.radioProfiles()->activeName(), QStringLiteral("Radio B"));
        QCOMPARE(restored.host(), QStringLiteral("radio-b.local"));
        QCOMPARE(restored.port(), 4534);
        QCOMPARE(restored.link(), QStringLiteral("tci"));
        QCOMPARE(restored.tciAddress(), QStringLiteral("radio-b.local:40001"));
        QCOMPARE(restored.radioProfiles()->byId(firstId).value(QStringLiteral("host")).toString(),
                 QStringLiteral("radio-a.local"));
    }

    // L'elenco delle radio di Hamlib arriva da un processo a parte: chiederlo non ferma la
    // finestra (prima si aspettava rigctld fino a 8 secondi nel filo della UI).
    void rigModelsDoNotBlockTheWindow()
    {
        if (core::qsl::findRigctld().isEmpty())
            QSKIP("Hamlib (rigctld) is not installed here");
        app::RigController controller{app::RigController::Context{}};
        QSignalSpy arrived(&controller, &app::RigController::rigModelsChanged);

        QElapsedTimer clock;
        clock.start();
        const QVariantList first = controller.rigModels();
        QVERIFY2(clock.elapsed() < 150, "rigModels() waited for rigctld");
        QVERIFY(first.isEmpty());

        QVERIFY(arrived.wait(20000));
        const QVariantList models = controller.rigModels();
        QVERIFY(models.size() > 100);
        // Il dummy di Hamlib c'e' sempre, con il numero 1.
        bool dummy = false;
        for (const QVariant& m : models)
            dummy = dummy || m.toMap().value(QStringLiteral("id")).toInt() == 1;
        QVERIFY(dummy);
    }

    void sharedIcomPttUsesFreshReadsAndNoBlindRetry()
    {
        const QStringList caps{"poll_interval", "retry", "timeout_retry", "cache_timeout"};
        const QStringList args{"-C", "poll_interval=0", "-C", "retry=0", "-C", "timeout_retry=0"};
        QCOMPARE(core::sharedPttArguments(3073, "RIG", caps), args);
        QCOMPARE(core::sharedPttArguments(3073, "RIGMICDATA", caps), args);
        QCOMPARE(core::sharedPttArguments(3073, "RIG", {"retry"}), QStringList({"-C", "retry=0"}));
        QVERIFY(core::sharedPttArguments(3073, "RIG", {}).isEmpty());
        QVERIFY(core::sharedPttArguments(3073, "RTS", caps).isEmpty());
        QVERIFY(core::sharedPttArguments(3073, "DTR", caps).isEmpty());
        QVERIFY(core::sharedPttArguments(1, "RIG", caps).isEmpty());
    }

    void serialAutoAndOverridesStayWithTheirProfile()
    {
        QString first, second;
        {
            app::RigController controller{app::RigController::Context{}};
            QCOMPARE(controller.baud(), 0);
            first = controller.radioProfiles()->activeId();
            controller.setSerialPort("CAT-A");
            controller.setBaud(57600);
            controller.setHandshake("None");
            controller.setDtrState("OFF");
            controller.setRtsState("ON");
            controller.setCivAddress("0x94");
            controller.setPttType("DTR");
            controller.setPttPort("PTT-B");
            second = controller.createRadioProfile("B");
            controller.setSerialPort("CAT-B");
            controller.resetSerialDefaults();
            QCOMPARE(controller.baud(), 0);
            QCOMPARE(controller.handshake(), QString("Default"));
            QCOMPARE(controller.dtrState(), QString("Unset"));
            QCOMPARE(controller.rtsState(), QString("Unset"));
            QVERIFY(controller.civAddress().isEmpty());
            QCOMPARE(controller.pttType(), QString("DTR"));
            QCOMPARE(controller.pttPort(), QString("PTT-B"));
            QCOMPARE(controller.serialPort(), QString("CAT-B"));
            controller.setBaud(-1);
            QCOMPARE(controller.baud(), 0);
        }
        app::RigController restored{app::RigController::Context{}};
        QCOMPARE(restored.radioProfiles()->activeId(), second);
        QCOMPARE(restored.baud(), 0);
        QVERIFY(restored.selectRadioProfile(first));
        QCOMPARE(restored.baud(), 57600);
        QCOMPARE(restored.rtsState(), QString("ON"));
        QCOMPARE(restored.civAddress(), QString("0x94"));
        QVERIFY(restored.selectRadioProfile(second));
        QCOMPARE(restored.baud(), 0);
        QCOMPARE(QSettings().value("rig/baud").toInt(), 0);
    }

    void aCancelledOrNonSerialSearchCannotChangeTheProfile()
    {
        if (core::qsl::findRigctld().isEmpty())
            QSKIP("Hamlib (rigctld) is not installed here");
        app::RigController r{app::RigController::Context{}};
        r.setLink("serial");
        r.setSerialPort("CAT-test");
        r.setRigModel(1); // Hamlib Dummy must never trigger serial discovery
        r.probeRadio();
        QTRY_VERIFY_WITH_TIMEOUT(!r.probing(), 7000);
        QVERIFY(!r.baudRateWarning().isEmpty());
        QVERIFY(!r.connected());
        r.setRigModel(2011);
        r.probeRadio();
        QVERIFY(r.probing());
        r.cancelSerialSearch(); // still waiting for -L / -u
        QTRY_VERIFY_WITH_TIMEOUT(r.serialDefaultsSummary().contains("4800"), 7000);
        QVERIFY(!r.probing());
        QVERIFY(!r.checkingBaud());
        QVERIFY(!r.enabled());
        QCOMPARE(r.serialPort(), QString("CAT-test"));
        QCOMPARE(r.baud(), 0);
    }

    void serialDefaultsFollowTheCurrentModel()
    {
        if (core::qsl::findRigctld().isEmpty())
            QSKIP("Hamlib (rigctld) is not installed here");
        QSettings().setValue("rig/baud", 38400);
        app::RigController r{app::RigController::Context{}};
        r.setLink("serial");
        r.setSerialPort("CAT-test");
        r.setRigModel(3073);
        r.setRigModel(2011);
        QTRY_VERIFY_WITH_TIMEOUT(r.serialDefaultsSummary().contains("8N2"), 10000);
        QVERIFY(r.serialDefaultsSummary().contains("RTS/CTS"));
        QCOMPARE(r.baud(), 38400);
        QVERIFY(!r.baudRateWarning().isEmpty());
        r.setBaud(0);
        QVERIFY(r.serialDefaultsSummary().contains("4800"));
        QVERIFY(r.baudRateWarning().isEmpty());
        QVERIFY(r.forceDtrAvailable());
        QVERIFY(!r.forceRtsAvailable());
        QCOMPARE(r.rtsOwner(), QString("flow"));
        r.setPttType("RTS");
        QCOMPARE(r.rtsOwner(), QString("ptt"));
        QVERIFY(!r.baudRateWarning().isEmpty());
        r.setPttPort("PTT-test");
        QVERIFY(r.baudRateWarning().isEmpty());
        r.setHandshake("None");
        QVERIFY(r.forceRtsAvailable());
        r.setPttType("DTR");
        r.setPttPort("CAT-test");
        QCOMPARE(r.dtrOwner(), QString("ptt"));
        QVERIFY(!r.forceDtrAvailable());
        r.setPttType("RIG");
        r.resetSerialDefaults();
        r.setRigModel(3073);
        QTRY_VERIFY_WITH_TIMEOUT(r.serialDefaultsSummary().contains("0x94"), 10000);
        QVERIFY(r.serialDefaultsSummary().contains("19200"));
        r.setCivAddress("0x00");
        QVERIFY(!r.baudRateWarning().isEmpty());
        r.setCivAddress("0x92");
        QVERIFY(r.serialDefaultsSummary().contains("0x92"));
        r.setRigModel(0);
        QVERIFY(r.serialDefaultsSummary().isEmpty());
    }

#if defined(Q_OS_MACOS) || defined(Q_OS_LINUX)
    void serialAutoReadsOnlyTheSelectedPty()
    {
        if (core::qsl::findRigctld().isEmpty())
            QSKIP("Hamlib (rigctld) is not installed here");
        const int master = ::posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK);
        QVERIFY(master >= 0);
        const auto closeMaster = qScopeGuard([&] { ::close(master); });
        QVERIFY(::grantpt(master) == 0 && ::unlockpt(master) == 0);
        const QString path = QString::fromLocal8Bit(::ptsname(master));
        QVERIFY(path.startsWith("/dev/ttys") || path.startsWith("/dev/pts/"));
        QStringList messages;
        app::RigController::Context ctx;
        ctx.activity = [&](const QString&, const QString& text, const QString&) { messages << text; };
        app::RigController r{ctx};
        r.setHost("saved-network.example");
        r.setPort(4921);
        r.setLink("serial");
        r.setSerialPort(path);
        r.setRigModel(2011);
        QList<QByteArray> requests;
        QList<int> earlyRates;
        QByteArray buffer;
        bool respond = false;
        QTimer poll;
        connect(&poll, &QTimer::timeout, &r, [&] {
            char chunk[1024];
            const auto n = ::read(master, chunk, sizeof chunk);
            if (n <= 0)
                return;
            buffer.append(chunk, n);
            while (buffer.contains(';')) {
                const auto end = buffer.indexOf(';');
                const auto cmd = buffer.left(end);
                buffer.remove(0, end + 1);
                requests << cmd;
                if (r.checkingBaud()) {
                    termios t{};
                    QVERIFY(::tcgetattr(master, &t) == 0);
                    const auto speed = ::cfgetospeed(&t);
                    earlyRates.append(speed == B2400 ? 2400 : speed == B4800 ? 4800 : 0);
                    if (speed != B2400)
                        continue;
                }
                if (!respond)
                    continue;
                const QHash<QByteArray, QByteArray> replies{
                    {"FA","FA00014198970;"}, {"FB","FB00014198970;"}, {"ID","ID001;"},
                    {"AI","AI0;"}, {"IF","IF0001419897000010+00200010102000    ;"},
                    {"AI0",""}, {"RX",""}, {"MD2",""}, {"PS","PS1;"}
                };
                const auto reply = replies.value(cmd, "?;");
                if (!reply.isEmpty())
                    QCOMPARE(::write(master, reply.constData(), reply.size()), reply.size());
            }
        });
        poll.start(10);
        r.setEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(!requests.isEmpty() || !messages.filter("Cannot").isEmpty(), 7000);
        QVERIFY2(r.checkingBaud(), qPrintable(messages.join(" | ")));
        r.cancelSerialSearch();
        QVERIFY(!r.checkingBaud());
        QTest::qWait(750);
        QVERIFY(!r.connected());
        QCOMPARE(r.baud(), 0);
        QCOMPARE(requests, QList<QByteArray>{"FA"});
        QCOMPARE(earlyRates, QList<int>{4800});
        requests.clear();
        earlyRates.clear();
        respond = true;
        r.reconnectSerial();
        QTRY_VERIFY_WITH_TIMEOUT(r.frequencyHz() == 14198970 || !messages.filter("No valid").isEmpty(), 12500);
        QVERIFY2(r.connected(), qPrintable(messages.join(" | ") + " - " + requests.join(' ')));
        QCOMPARE(r.frequencyHz(), 14198970);
        QCOMPARE(earlyRates, QList<int>({4800, 4800, 2400}));
        QCOMPARE(requests.mid(0, 3), QList<QByteArray>({"FA","FA","FA"}));
        QVERIFY(r.serialDefaultsSummary().contains("2400"));
        QCOMPARE(r.baud(), 0);
        r.tuneTo(0, "PKTUSB");
        QTRY_COMPARE_WITH_TIMEOUT(r.mode(), QString("USB"), 5000);
        r.setEnabled(false);
        QTRY_VERIFY_WITH_TIMEOUT(r.serialDefaultsSummary().contains("2400"), 2000);
        QVERIFY(!requests.contains("TX"));
        QVERIFY(!r.connected());
        QCOMPARE(r.port(), 4921);
        QCOMPARE(r.host(), QString("saved-network.example"));

        // The second connection must begin at the validated rate. A manual
        // change never overwrites the other profile's preferences.
        earlyRates.clear();
        r.setEnabled(true);
        QTRY_COMPARE_WITH_TIMEOUT(r.frequencyHz(), 14198970, 12000);
        QCOMPARE(earlyRates, QList<int>{2400});
        r.setEnabled(false);
        r.resetSerialDefaults();
        QVERIFY(r.serialDefaultsSummary().contains("4800"));
        QCOMPARE(QSettings().value("rig/host").toString(), QString("saved-network.example"));
        QCOMPARE(QSettings().value("rig/port").toInt(), 4921);
        r.shutdown();
    }
#endif

    void serialCapabilitiesAreAskedWithoutWaiting()
    {
        if (core::qsl::findRigctld().isEmpty())
            QSKIP("Hamlib (rigctld) is not installed here");
        app::RigController controller{app::RigController::Context{}};
        QSignalSpy arrived(&controller, &app::RigController::serialCapabilitiesChanged);

        QElapsedTimer clock;
        clock.start();
        controller.setRigModel(1);   // il dummy
        QVERIFY2(clock.elapsed() < 150, "setRigModel() waited for rigctld -L");
        // Per il dummy `rigctld -L` dice qualcosa sulla seriale: o almeno non si pianta.
        arrived.wait(8000);
        QVERIFY(clock.elapsed() < 9000);
    }

    // Cambiando la porta (o la velocita', il modello...) il rigctld in piedi ha ancora i
    // parametri di prima: nella 1.17.21 la nuova porta non veniva presa se non riavviando il
    // programma. Con il dummy di Hamlib si vede dal TCP di rigctld, che e' nuovo a ogni avvio.
    void changingTheSerialPortRestartsTheLocalRigctld()
    {
        if (core::qsl::findRigctld().isEmpty())
            QSKIP("Hamlib (rigctld) is not installed here");
        QSettings().clear();
        app::RigController controller{app::RigController::Context{}};
        controller.setLink(QStringLiteral("serial"));
        controller.setRigModel(1);   // il dummy: ignora la porta
        controller.setSerialPort(QStringLiteral("dummy-a"));
        controller.setEnabled(true);
        QTRY_VERIFY_WITH_TIMEOUT(controller.connected(), 20000);
        const int first = controller.port();
        QVERIFY(first > 0);

        controller.setSerialPort(QStringLiteral("dummy-b"));
        QTRY_VERIFY_WITH_TIMEOUT(controller.port() != first && controller.connected(), 20000);
    }

    void stopTargetsTheRadioThatReceivedTheMacro()
    {
        FakeRig radio2;
        app::RigController::Context context;
        context.alternateRig = [&radio2]() { return &radio2; };
        app::RigController controller(context);

        controller.sendText(QStringLiteral("CQ TEST"), {});
        QCOMPARE(radio2.sent, QStringList({QStringLiteral("CQ TEST")}));

        controller.stop();
        QCOMPARE(radio2.stops, 1);
        QCOMPARE(radio2.pttStates, QList<bool>({false}));
        QCOMPARE(radio2.calls, QStringList({QStringLiteral("ptt-off"), QStringLiteral("stop")}));
    }

    void everyMacroKeepsItsOwnIndexAndStopClearsIt()
    {
        FakeRig radio2;
        app::RigController::Context context;
        context.alternateRig = [&radio2]() { return &radio2; };
        app::RigController controller(context);
        controller.setMacro(0, QStringLiteral("F1 CQ"), QStringLiteral("CQ"));
        controller.setMacro(1, QStringLiteral("F2 Call"), QStringLiteral("{CALL}"));

        controller.sendMacro(1, {{QStringLiteral("call"), QStringLiteral("IU8LMC")}});
        QCOMPARE(radio2.sent, QStringList({QStringLiteral("IU8LMC")}));
        QCOMPARE(controller.activeMacroIndex(), 1);

        controller.stop();
        QCOMPARE(controller.activeMacroIndex(), -1);
        QCOMPARE(radio2.stops, 1);
        QCOMPARE(radio2.pttStates, QList<bool>({false}));
        QCOMPARE(radio2.calls, QStringList({QStringLiteral("ptt-off"), QStringLiteral("stop")}));
    }

    void repeatedStopNeverRetriggersTheLastMacro()
    {
        FakeRig radio;
        app::RigController::Context context;
        context.alternateRig = [&radio]() { return &radio; };
        app::RigController controller(context);
        controller.setMacro(0, QStringLiteral("F1 CQ"), QStringLiteral("CQ TEST"));
        controller.sendMacro(0, {});
        for (int i = 0; i < 20; ++i)
            controller.stop();
        QCOMPARE(controller.activeMacroIndex(), -1);
        QCOMPARE(radio.sent, QStringList{QStringLiteral("CQ TEST")});
        QCOMPARE(radio.stops, 20);
        QCOMPARE(radio.pttStates.size(), 20);
        QVERIFY(!radio.pttStates.contains(true));
    }

    void oneCharacterMacroKeepsItsText()
    {
        FakeRig radio;
        app::RigController::Context context;
        context.alternateRig = [&radio]() { return &radio; };
        app::RigController controller(context);
        controller.setMacro(4, QStringLiteral("F5 ?"), QStringLiteral("?"));
        controller.setMacro(5, QStringLiteral("F6 K"), QStringLiteral("K"));

        controller.sendMacro(4, {});
        controller.sendMacro(5, {});

        QCOMPARE(radio.sent, QStringList({QStringLiteral("?"), QStringLiteral("K")}));
    }

    void serialYaesuCwIsAllowedAndWarnsAboutMemoryOne()
    {
        QStringList activity;
        app::RigController::Context context;
        context.activity = [&activity](const QString&, const QString& text, const QString&) {
            activity << text;
        };
        app::RigController controller(context);
        controller.setLink(QStringLiteral("serial"));
        controller.setRigModel(1037); // Hamlib: Yaesu FTDX-3000
        controller.setMacro(0, QStringLiteral("F1 CQ"), QStringLiteral("UP UP"));

        QVERIFY(controller.cwUsesKeyerMemory());
        QVERIFY(controller.canKeyCw());
        QVERIFY(!controller.connected());
        controller.sendMacro(0, {});

        // The request now reaches RigControl. No radio is attached in this
        // test: the error must be connectivity, not a memory-protection veto.
        QCOMPARE(activity.size(), 1);
        QVERIFY(activity.constFirst().contains(QStringLiteral("not connected")));
        QVERIFY(!activity.constFirst().contains(QStringLiteral("memory 1")));
    }

    void yaesuMemoryWarningFollowsTheActualCwRoute()
    {
        FakeRig radio2;
        core::RigLink* activeAlternate = nullptr;
        app::RigController::Context context;
        context.alternateRig = [&activeAlternate] { return activeAlternate; };
        app::RigController controller(context);
        controller.setRigModel(1037);
        controller.setLink(QStringLiteral("serial"));
        QVERIFY(controller.cwUsesKeyerMemory());

        activeAlternate = &radio2;
        QVERIFY(!controller.cwUsesKeyerMemory());
        controller.sendText(QStringLiteral("?"), {});
        QCOMPARE(radio2.sent, QStringList({QStringLiteral("?")}));

        activeAlternate = nullptr;
        controller.setLink(QStringLiteral("network"));
        QVERIFY(!controller.cwUsesKeyerMemory()); // external rig model is unknown
        QVERIFY(controller.canKeyCw());
        controller.setLink(QStringLiteral("serial"));
        controller.setRigModel(1); // non-Yaesu dummy
        QVERIFY(!controller.cwUsesKeyerMemory());
        QVERIFY(controller.canKeyCw());
    }

    void decoderToneAndSpeedLocksAreSavedAndAcceptAuto()
    {
        app::RigController::Context context;
        app::RigController controller(context);
        QCOMPARE(controller.decoderToneLock(), 0);
        QCOMPARE(controller.decoderSpeedLock(), 0);

        controller.setDecoderToneLock(625);
        controller.setDecoderSpeedLock(18);
        QCOMPARE(controller.decoderToneLock(), 625);
        QCOMPARE(controller.decoderSpeedLock(), 18);

        app::RigController restored(context);
        QCOMPARE(restored.decoderToneLock(), 625);
        QCOMPARE(restored.decoderSpeedLock(), 18);

        restored.setDecoderToneLock(0);
        restored.setDecoderSpeedLock(0);
        QCOMPARE(restored.decoderToneLock(), 0);
        QCOMPARE(restored.decoderSpeedLock(), 0);
    }
};

QTEST_GUILESS_MAIN(TestRigController)
#include "tst_rigcontroller.moc"
