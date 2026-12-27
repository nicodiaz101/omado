#include <QtTest>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QUrl>

#include <openssl/bio.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include "core/UpdateService.h"

namespace {

struct TestKeyPair {
    QByteArray pubPem;
    EVP_PKEY *pkey = nullptr;

    ~TestKeyPair() {
        if (pkey) EVP_PKEY_free(pkey);
    }

    bool generate() {
        EVP_PKEY_CTX *kctx = EVP_PKEY_CTX_new_id(EVP_PKEY_ED25519, nullptr);
        if (!kctx) return false;
        if (EVP_PKEY_keygen_init(kctx) != 1 || EVP_PKEY_keygen(kctx, &pkey) != 1) {
            EVP_PKEY_CTX_free(kctx);
            return false;
        }
        EVP_PKEY_CTX_free(kctx);

        BIO *bio = BIO_new(BIO_s_mem());
        if (!bio) return false;
        if (PEM_write_bio_PUBKEY(bio, pkey) != 1) {
            BIO_free(bio);
            return false;
        }
        BUF_MEM *bptr = nullptr;
        BIO_get_mem_ptr(bio, &bptr);
        pubPem = QByteArray(bptr->data, static_cast<int>(bptr->length));
        BIO_free(bio);
        return true;
    }

    QByteArray sign(const QByteArray &data) const {
        if (!pkey) return {};
        EVP_MD_CTX *ctx = EVP_MD_CTX_new();
        if (!ctx) return {};
        if (EVP_DigestSignInit(ctx, nullptr, nullptr, nullptr, pkey) != 1) {
            EVP_MD_CTX_free(ctx);
            return {};
        }
        size_t sigLen = 0;
        if (EVP_DigestSign(ctx, nullptr, &sigLen,
                           reinterpret_cast<const unsigned char *>(data.constData()),
                           static_cast<size_t>(data.size())) != 1) {
            EVP_MD_CTX_free(ctx);
            return {};
        }
        QByteArray sig(static_cast<int>(sigLen), '\0');
        if (EVP_DigestSign(ctx, reinterpret_cast<unsigned char *>(sig.data()), &sigLen,
                           reinterpret_cast<const unsigned char *>(data.constData()),
                           static_cast<size_t>(data.size())) != 1) {
            EVP_MD_CTX_free(ctx);
            return {};
        }
        sig.resize(static_cast<int>(sigLen));
        EVP_MD_CTX_free(ctx);
        return sig;
    }
};

class MockHttpServer : public QObject {
    Q_OBJECT
public:
    QTcpServer server;
    QMap<QString, QByteArray> bodies;
    QMap<QString, QByteArray> contentTypes;

    explicit MockHttpServer(QObject *parent = nullptr) : QObject(parent) {
        connect(&server, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *sock = server.nextPendingConnection()) {
                connect(sock, &QTcpSocket::readyRead, this, [this, sock]() {
                    const QByteArray req = sock->readAll();
                    const QList<QByteArray> firstLine = req.split('\n').value(0).trimmed().split(' ');
                    const QString path = QString::fromUtf8(firstLine.value(1));
                    if (bodies.contains(path)) {
                        const QByteArray body = bodies.value(path);
                        const QByteArray ctype = contentTypes.value(path, QByteArrayLiteral("application/octet-stream"));
                        QByteArray resp = "HTTP/1.1 200 OK\r\n"
                                          "Content-Type: " + ctype + "\r\n"
                                          "Content-Length: " + QByteArray::number(body.size()) + "\r\n"
                                          "Connection: close\r\n\r\n" + body;
                        sock->write(resp);
                    } else {
                        sock->write("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
                    }
                    sock->disconnectFromHost();
                });
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });
    }

    bool listen() {
        return server.listen(QHostAddress::LocalHost, 0);
    }

    QString baseUrl() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    }
};

QByteArray buildReleaseJson(const QString &tag, const QString &baseUrl, const QString &arch) {
    const QString pkgName = QStringLiteral("omado-%1-1-%2.pkg.tar.zst").arg(tag, arch);
    const QString tarName = QStringLiteral("omado-v%1-linux-%2.tar.gz").arg(tag, arch);

    QJsonArray assets;
    auto addAsset = [&](const QString &name, const QString &path) {
        QJsonObject a;
        a.insert(QStringLiteral("name"), name);
        a.insert(QStringLiteral("browser_download_url"), baseUrl + path);
        assets.append(a);
    };
    addAsset(pkgName, QStringLiteral("/") + pkgName);
    addAsset(tarName, QStringLiteral("/") + tarName);
    addAsset(QStringLiteral("SHA256SUMS"), QStringLiteral("/SHA256SUMS"));
    addAsset(QStringLiteral("SHA256SUMS.sig"), QStringLiteral("/SHA256SUMS.sig"));

    QJsonObject obj;
    obj.insert(QStringLiteral("tag_name"), QStringLiteral("v") + tag);
    obj.insert(QStringLiteral("draft"), false);
    obj.insert(QStringLiteral("prerelease"), false);
    obj.insert(QStringLiteral("html_url"), QStringLiteral("https://github.com/nicodiaz101/omado/releases/tag/v") + tag);
    obj.insert(QStringLiteral("assets"), assets);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QByteArray createTarballBytes(const QString &workDir, const QByteArray &binaryPayload, bool includeSymlink = false) {
    QDir root(workDir);
    root.mkpath(QStringLiteral("pkg/usr/bin"));
    QFile bin(workDir + QStringLiteral("/pkg/usr/bin/omado"));
    if (!bin.open(QIODevice::WriteOnly)) return {};
    bin.write(binaryPayload);
    bin.close();
    QFile::setPermissions(bin.fileName(),
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    if (includeSymlink) {
        QFile::link(QStringLiteral("/etc/passwd"), workDir + QStringLiteral("/pkg/usr/bin/evil-link"));
    }

    const QString tarPath = workDir + QStringLiteral("/release.tar.gz");
    QProcess tar;
    tar.start(QStringLiteral("tar"), {QStringLiteral("-czf"), tarPath, QStringLiteral("-C"), workDir + QStringLiteral("/pkg"), QStringLiteral("usr")});
    if (!tar.waitForFinished(5000) || tar.exitCode() != 0) return {};

    QFile f(tarPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return f.readAll();
}

} // namespace

class tst_UpdateService : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        QCoreApplication::setApplicationVersion(QStringLiteral("2.0.3"));
    }

    void testHelpers() {
        QVERIFY(UpdateService::isValidSemVerString(QStringLiteral("2.0.3")));
        QVERIFY(UpdateService::isValidSemVerString(QStringLiteral("10.20.30")));
        QVERIFY(!UpdateService::isValidSemVerString(QStringLiteral("v2.0.3")));
        QVERIFY(!UpdateService::isValidSemVerString(QStringLiteral("2.0")));
        QVERIFY(!UpdateService::isValidSemVerString(QStringLiteral("2.0.3-beta")));
        QVERIFY(!UpdateService::isValidSemVerString(QStringLiteral("02.0.3")));

        QCOMPARE(UpdateService::normalizeArch(QStringLiteral("x86_64")), QStringLiteral("x86_64"));
        QCOMPARE(UpdateService::normalizeArch(QStringLiteral("amd64")), QStringLiteral("x86_64"));
        QCOMPARE(UpdateService::normalizeArch(QStringLiteral("arm64")), QStringLiteral("aarch64"));
        QCOMPARE(UpdateService::normalizeArch(QStringLiteral("aarch64")), QStringLiteral("aarch64"));

        QVERIFY(UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("https://api.github.com/repos/nicodiaz101/omado/releases/latest"))));
        QVERIFY(UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("https://github.com/nicodiaz101/omado/releases/download/v2.0.4/SHA256SUMS"))));
        QVERIFY(UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("https://objects.githubusercontent.com/file"))));
        QVERIFY(UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("https://release-assets.githubusercontent.com/file"))));
        QVERIFY(!UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("http://api.github.com/repos/nicodiaz101/omado/releases/latest"))));
        QVERIFY(!UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("https://evil.example.com/omado.tar.gz"))));
        QVERIFY(!UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("file:///tmp/omado.tar.gz"))));
        QVERIFY(UpdateService::isTrustedUpdateUrl(QUrl(QStringLiteral("http://127.0.0.1:12345/api"))));

        QVERIFY(UpdateService::isSafeArchiveEntryPath(QStringLiteral("usr/bin/omado")));
        QVERIFY(UpdateService::isSafeArchiveEntryPath(QStringLiteral("usr/")));
        QVERIFY(!UpdateService::isSafeArchiveEntryPath(QStringLiteral("/usr/bin/omado")));
        QVERIFY(!UpdateService::isSafeArchiveEntryPath(QStringLiteral("../omado")));
        QVERIFY(!UpdateService::isSafeArchiveEntryPath(QStringLiteral("usr/../../etc/passwd")));
        QVERIFY(!UpdateService::isSafeArchiveEntryPath(QStringLiteral("usr\\bin\\omado")));
        QVERIFY(!UpdateService::isSafeArchiveEntryPath(QStringLiteral("usr/bin/omado\n")));
    }

    void testEd25519AndSha256Verification() {
        TestKeyPair kp;
        QVERIFY(kp.generate());

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        const QByteArray payload = QByteArrayLiteral("omado-verified-payload-v2.0.4");
        const QString filePath = tmp.filePath(QStringLiteral("artifact.bin"));
        QFile f(filePath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(payload);
        f.close();

        const QByteArray hashHex = QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex();
        const QByteArray sums = hashHex + "  artifact.bin\n";
        const QByteArray sig = kp.sign(sums);

        QString err;
        QVERIFY(UpdateService::verifyEd25519Signature(sums, sig, kp.pubPem, &err));
        QVERIFY(UpdateService::verifySha256SumsEntry(sums, QStringLiteral("artifact.bin"), filePath, &err));

        // Tamper signature
        QByteArray badSig = sig;
        badSig[0] = badSig[0] ^ 0xFF;
        QVERIFY(!UpdateService::verifyEd25519Signature(sums, badSig, kp.pubPem, &err));

        // Tamper SHA256SUMS
        QByteArray badSums = sums;
        badSums[0] = (badSums[0] == 'a') ? 'b' : 'a';
        QVERIFY(!UpdateService::verifyEd25519Signature(badSums, sig, kp.pubPem, &err));

        // Tamper artifact bytes
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("tampered-payload");
        f.close();
        QVERIFY(!UpdateService::verifySha256SumsEntry(sums, QStringLiteral("artifact.bin"), filePath, &err));

        // Invalid PEM
        QVERIFY(!UpdateService::verifyEd25519Signature(sums, sig, QByteArrayLiteral("not-a-key"), &err));
    }

    void testMajorVersionConfirmationGuard() {
        MockHttpServer server;
        QVERIFY(server.listen());
        const QString arch = UpdateService::normalizeArch(QSysInfo::currentCpuArchitecture());

        TestKeyPair kp;
        QVERIFY(kp.generate());

        // Same major: 2.0.3 -> 2.0.4
        server.bodies[QStringLiteral("/latest")] = buildReleaseJson(QStringLiteral("2.0.4"), server.baseUrl(), arch);
        server.contentTypes[QStringLiteral("/latest")] = QByteArrayLiteral("application/json");

        UpdateService updater;
        updater.setApiUrlForTesting(server.baseUrl() + QStringLiteral("/latest"));
        updater.setPublicKeyPemForTesting(kp.pubPem);
        updater.setSilentAutoApplyEnabledForTesting(false);
        updater.setInstallPathsForTesting(QStringLiteral("pacman"), QStringLiteral("/usr/bin/omado"), QStringLiteral("/tmp/unused"));

        QSignalSpy spy(&updater, &UpdateService::checkCompleted);
        updater.checkForUpdates(true);
        QTRY_COMPARE(spy.count(), 1);
        QVERIFY(updater.updateAvailable());
        QCOMPARE(updater.latestVersion(), QStringLiteral("2.0.4"));
        QVERIFY(!updater.requiresMajorConfirmation());

        // Major bump: 2.0.3 -> 3.0.0 (on "latest" channel)
        updater.setChannel(QStringLiteral("latest"));
        server.bodies[QStringLiteral("/latest")] = buildReleaseJson(QStringLiteral("3.0.0"), server.baseUrl(), arch);
        updater.checkForUpdates(true);
        QTRY_COMPARE(spy.count(), 2);
        QVERIFY(updater.updateAvailable());
        QCOMPARE(updater.latestVersion(), QStringLiteral("3.0.0"));
        QVERIFY(updater.requiresMajorConfirmation());
    }

    void testLtscChannelFiltersToMajorTwo() {
        MockHttpServer server;
        QVERIFY(server.listen());
        const QString arch = UpdateService::normalizeArch(QSysInfo::currentCpuArchitecture());

        TestKeyPair kp;
        QVERIFY(kp.generate());

        QJsonArray arr;
        arr.append(QJsonDocument::fromJson(buildReleaseJson(QStringLiteral("3.1.0"), server.baseUrl(), arch)).object());
        arr.append(QJsonDocument::fromJson(buildReleaseJson(QStringLiteral("2.0.5"), server.baseUrl(), arch)).object());
        arr.append(QJsonDocument::fromJson(buildReleaseJson(QStringLiteral("2.0.4"), server.baseUrl(), arch)).object());
        QJsonObject preRel = QJsonDocument::fromJson(buildReleaseJson(QStringLiteral("2.1.0"), server.baseUrl(), arch)).object();
        preRel.insert(QStringLiteral("prerelease"), true);
        arr.append(preRel);

        server.bodies[QStringLiteral("/releases")] = QJsonDocument(arr).toJson(QJsonDocument::Compact);
        server.contentTypes[QStringLiteral("/releases")] = QByteArrayLiteral("application/json");

        UpdateService updater;
        updater.setApiUrlForTesting(server.baseUrl() + QStringLiteral("/releases"));
        updater.setPublicKeyPemForTesting(kp.pubPem);
        updater.setSilentAutoApplyEnabledForTesting(false);
        updater.setInstallPathsForTesting(QStringLiteral("pacman"), QStringLiteral("/usr/bin/omado"), QStringLiteral("/tmp/unused"));
        updater.setChannel(QStringLiteral("ltsc"));

        QSignalSpy spy(&updater, &UpdateService::checkCompleted);
        updater.checkForUpdates(true);
        QTRY_COMPARE(spy.count(), 1);
        QVERIFY(updater.updateAvailable());
        QCOMPARE(updater.latestVersion(), QStringLiteral("2.0.5"));
        QVERIFY(!updater.requiresMajorConfirmation());
        QVERIFY(updater.statusJson().contains(QStringLiteral("\"channel\":\"ltsc\"")));

        // Switching to "latest" selects 3.1.0 with major confirmation
        updater.setChannel(QStringLiteral("latest"));
        updater.checkForUpdates(true);
        QTRY_COMPARE(spy.count(), 2);
        QVERIFY(updater.updateAvailable());
        QCOMPARE(updater.latestVersion(), QStringLiteral("3.1.0"));
        QVERIFY(updater.requiresMajorConfirmation());
    }

    void testAtomicUserLocalApplyAndRejectsTamperedAndSymlink() {
        MockHttpServer server;
        QVERIFY(server.listen());
        const QString arch = UpdateService::normalizeArch(QSysInfo::currentCpuArchitecture());

        TestKeyPair kp;
        QVERIFY(kp.generate());

        QTemporaryDir targetDir;
        QTemporaryDir stagingDir;
        QTemporaryDir buildWork;
        QVERIFY(targetDir.isValid() && stagingDir.isValid() && buildWork.isValid());

        const QString targetBin = targetDir.filePath(QStringLiteral("omado"));
        QFile origBin(targetBin);
        QVERIFY(origBin.open(QIODevice::WriteOnly));
        origBin.write("OLD_BIN_2_0_3");
        origBin.close();

        const QString tarName = QStringLiteral("omado-v2.0.4-linux-%1.tar.gz").arg(arch);
        server.bodies[QStringLiteral("/latest")] = buildReleaseJson(QStringLiteral("2.0.4"), server.baseUrl(), arch);
        server.contentTypes[QStringLiteral("/latest")] = QByteArrayLiteral("application/json");

        // 1. Valid signed tarball -> atomic swap succeeds and staging cleaned
        const QByteArray goodTar = createTarballBytes(buildWork.filePath(QStringLiteral("good")), QByteArrayLiteral("NEW_BIN_2_0_4"));
        QVERIFY(!goodTar.isEmpty());
        const QByteArray goodSums = QCryptographicHash::hash(goodTar, QCryptographicHash::Sha256).toHex() + "  " + tarName.toUtf8() + "\n";
        server.bodies[QStringLiteral("/") + tarName] = goodTar;
        server.bodies[QStringLiteral("/SHA256SUMS")] = goodSums;
        server.bodies[QStringLiteral("/SHA256SUMS.sig")] = kp.sign(goodSums);

        UpdateService updater;
        updater.setApiUrlForTesting(server.baseUrl() + QStringLiteral("/latest"));
        updater.setPublicKeyPemForTesting(kp.pubPem);
        updater.setSilentAutoApplyEnabledForTesting(false);
        updater.setInstallPathsForTesting(QStringLiteral("user-local"), targetBin, stagingDir.path());

        QSignalSpy checkSpy(&updater, &UpdateService::checkCompleted);
        updater.checkForUpdates(true);
        QTRY_COMPARE(checkSpy.count(), 1);
        QVERIFY(updater.updateAvailable());

        QSignalSpy applySpy(&updater, &UpdateService::applyFinished);
        updater.downloadAndApply();
        QTRY_COMPARE_WITH_TIMEOUT(applySpy.count(), 1, 10000);
        QCOMPARE(applySpy.last().at(0).toBool(), true);
        QCOMPARE(updater.state(), QStringLiteral("installed_restart_required"));

        QFile afterGood(targetBin);
        QVERIFY(afterGood.open(QIODevice::ReadOnly));
        QCOMPARE(afterGood.readAll(), QByteArrayLiteral("NEW_BIN_2_0_4"));
        afterGood.close();
        QVERIFY(!QDir(stagingDir.filePath(QStringLiteral("2.0.4"))).exists());

        // 2. Tampered tarball -> rejected and binary preserved
        QByteArray tamperedTar = goodTar;
        tamperedTar[tamperedTar.size() - 1] = tamperedTar[tamperedTar.size() - 1] ^ 0x55;
        server.bodies[QStringLiteral("/") + tarName] = tamperedTar;

        updater.downloadAndApply();
        QTRY_COMPARE_WITH_TIMEOUT(applySpy.count(), 2, 10000);
        QCOMPARE(applySpy.last().at(0).toBool(), false);
        QCOMPARE(updater.state(), QStringLiteral("error"));

        QFile afterTamper(targetBin);
        QVERIFY(afterTamper.open(QIODevice::ReadOnly));
        QCOMPARE(afterTamper.readAll(), QByteArrayLiteral("NEW_BIN_2_0_4"));
        afterTamper.close();

        // 3. Signed tarball containing symlink -> rejected and binary preserved
        const QByteArray symlinkTar = createTarballBytes(buildWork.filePath(QStringLiteral("sym")), QByteArrayLiteral("EVIL_BIN"), true);
        QVERIFY(!symlinkTar.isEmpty());
        const QByteArray symSums = QCryptographicHash::hash(symlinkTar, QCryptographicHash::Sha256).toHex() + "  " + tarName.toUtf8() + "\n";
        server.bodies[QStringLiteral("/") + tarName] = symlinkTar;
        server.bodies[QStringLiteral("/SHA256SUMS")] = symSums;
        server.bodies[QStringLiteral("/SHA256SUMS.sig")] = kp.sign(symSums);

        updater.downloadAndApply();
        QTRY_COMPARE_WITH_TIMEOUT(applySpy.count(), 3, 10000);
        QCOMPARE(applySpy.last().at(0).toBool(), false);
        QCOMPARE(updater.state(), QStringLiteral("error"));

        QFile afterSymlink(targetBin);
        QVERIFY(afterSymlink.open(QIODevice::ReadOnly));
        QCOMPARE(afterSymlink.readAll(), QByteArrayLiteral("NEW_BIN_2_0_4"));
        afterSymlink.close();
    }
};

QTEST_MAIN(tst_UpdateService)
#include "tst_UpdateService.moc"
