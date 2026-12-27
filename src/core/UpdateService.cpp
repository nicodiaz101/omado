#include "UpdateService.h"
#include "SyncEngine.h"

#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>
#include <QUrl>
#include <QCryptographicHash>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QDebug>

#include <openssl/bio.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>

#include <memory>

namespace {
constexpr const char *kSettingAutoCheck = "updater/autoCheckEnabled";
constexpr const char *kSettingChannel = "updater/channel";

QString normalizeChannel(const QString &raw) {
    const QString c = raw.trimmed().toLower();
    if (c == QLatin1String("latest")) return QStringLiteral("latest");
    return QStringLiteral("ltsc");
}

bool isAllowedHttpsHost(const QString &hostLower) {
    return hostLower == QLatin1String("api.github.com")
        || hostLower == QLatin1String("github.com")
        || hostLower == QLatin1String("objects.githubusercontent.com")
        || hostLower == QLatin1String("release-assets.githubusercontent.com");
}

bool removeDirRecursivelySafe(const QString &path) {
    if (path.isEmpty() || path == QLatin1String("/")) return false;
    QDir dir(path);
    if (!dir.exists()) return true;
    return dir.removeRecursively();
}
} // namespace

UpdateService::UpdateService(SyncEngine *syncEngine, QObject *parent)
    : QObject(parent)
    , m_syncEngine(syncEngine)
    , m_initialTimer(new QTimer(this))
    , m_periodicTimer(new QTimer(this))
    , m_restartRetryTimer(new QTimer(this))
    , m_currentVersion(QCoreApplication::applicationVersion().trimmed())
    , m_apiUrl(QString::fromLatin1(kDefaultApiUrl))
    , m_publicKeyPem(QByteArray(kDefaultReleaseKeyPem))
{
    if (m_currentVersion.isEmpty()) {
        m_currentVersion = QStringLiteral("2.0.4");
    }

    m_targetBinPath = QCoreApplication::applicationFilePath();
    m_installKind = detectInstallKind();

    QString dataDir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    m_stagingRootDir = dataDir + QStringLiteral("/updates");

    QSettings settings(QStringLiteral("omacom-io"), QStringLiteral("OmaDo"));
    m_autoCheckEnabled = settings.value(QLatin1String(kSettingAutoCheck), true).toBool();
    const QString savedChannel = settings.value(QLatin1String(kSettingChannel)).toString().trimmed();
    m_channel = savedChannel.isEmpty() ? QStringLiteral("ltsc") : normalizeChannel(savedChannel);
    if (!m_apiUrlOverride) {
        m_apiUrl = (m_channel == QLatin1String("ltsc"))
            ? QString::fromLatin1(kDefaultLtscApiUrl)
            : QString::fromLatin1(kDefaultApiUrl);
    }

    m_initialTimer->setSingleShot(true);
    connect(m_initialTimer, &QTimer::timeout, this, [this]() {
        if (m_autoCheckEnabled) {
            checkForUpdates(false);
        }
    });

    m_periodicTimer->setSingleShot(false);
    connect(m_periodicTimer, &QTimer::timeout, this, [this]() {
        if (m_autoCheckEnabled) {
            checkForUpdates(false);
        }
    });

    m_restartRetryTimer->setSingleShot(true);
    m_restartRetryTimer->setInterval(1000);
    connect(m_restartRetryTimer, &QTimer::timeout, this, &UpdateService::performDaemonRestart);
}

UpdateService::~UpdateService() {
    stopPeriodicChecks();
}

QString UpdateService::detectInstallKind() const {
    const QString binPath = QFileInfo(m_targetBinPath).canonicalFilePath().isEmpty()
        ? m_targetBinPath
        : QFileInfo(m_targetBinPath).canonicalFilePath();

    if (binPath.startsWith(QLatin1String("/usr/")) || binPath.startsWith(QLatin1String("/opt/"))) {
        return QStringLiteral("pacman");
    }
    const QString localPrefix = QDir::homePath() + QStringLiteral("/.local/");
    if (binPath.startsWith(localPrefix)) {
        return QStringLiteral("user-local");
    }
    return QStringLiteral("dev");
}

QNetworkAccessManager *UpdateService::networkAccessManager() {
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    return m_nam;
}

void UpdateService::setAutoCheckEnabled(bool enabled) {
    if (m_autoCheckEnabled == enabled) return;
    m_autoCheckEnabled = enabled;
    QSettings settings(QStringLiteral("omacom-io"), QStringLiteral("OmaDo"));
    settings.setValue(QLatin1String(kSettingAutoCheck), enabled);
    settings.sync();
    emit autoCheckEnabledChanged();
}

void UpdateService::setChannel(const QString &channel) {
    const QString normalized = normalizeChannel(channel);
    if (m_channel == normalized) return;
    m_channel = normalized;
    if (!m_apiUrlOverride) {
        m_apiUrl = (m_channel == QLatin1String("ltsc"))
            ? QString::fromLatin1(kDefaultLtscApiUrl)
            : QString::fromLatin1(kDefaultApiUrl);
    }
    m_updateAvailable = false;
    m_latestVersion.clear();
    m_requiresMajorConfirmation = false;
    m_releaseNotesUrl.clear();
    QSettings settings(QStringLiteral("omacom-io"), QStringLiteral("OmaDo"));
    settings.setValue(QLatin1String(kSettingChannel), m_channel);
    settings.sync();
    persistStatusSnapshot();
    emit channelChanged();
    emit updateStateChanged();
}

void UpdateService::startPeriodicChecks(int initialDelayMs, int intervalMs) {
    if (!m_autoCheckEnabled) return;
    m_initialTimer->start(qMax(1000, initialDelayMs));
    m_periodicTimer->start(qMax(60'000, intervalMs));
}

void UpdateService::stopPeriodicChecks() {
    if (m_initialTimer) m_initialTimer->stop();
    if (m_periodicTimer) m_periodicTimer->stop();
    if (m_restartRetryTimer) m_restartRetryTimer->stop();
}

void UpdateService::setApiUrlForTesting(const QString &url) {
    if (QStandardPaths::isTestModeEnabled() && !url.trimmed().isEmpty()) {
        m_apiUrl = url.trimmed();
        m_apiUrlOverride = true;
    }
}

void UpdateService::setPublicKeyPemForTesting(const QByteArray &pem) {
    if (QStandardPaths::isTestModeEnabled() && !pem.trimmed().isEmpty()) {
        m_publicKeyPem = pem;
    }
}

void UpdateService::setInstallPathsForTesting(const QString &installKind,
                                              const QString &targetBinPath,
                                              const QString &stagingRootDir) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_installKind = installKind;
    m_targetBinPath = targetBinPath;
    m_stagingRootDir = stagingRootDir;
    emit updateStateChanged();
}

void UpdateService::setSilentAutoApplyEnabledForTesting(bool enabled) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_allowSilentSameMajor = enabled;
}

void UpdateService::setState(const QString &newState, const QString &error) {
    m_state = newState;
    m_errorMessage = error;
    persistStatusSnapshot();
    emit updateStateChanged();
}

void UpdateService::persistStatusSnapshot() const {
    if (QStandardPaths::isTestModeEnabled()) return;
    QSettings settings(QStringLiteral("omacom-io"), QStringLiteral("OmaDo"));
    settings.setValue(QStringLiteral("updater/lastStateJson"), statusJson());
}

QString UpdateService::statusJson() const {
    QJsonObject obj;
    obj.insert(QStringLiteral("currentVersion"), m_currentVersion);
    obj.insert(QStringLiteral("latestVersion"), m_latestVersion);
    obj.insert(QStringLiteral("updateAvailable"), m_updateAvailable);
    obj.insert(QStringLiteral("requiresMajorConfirmation"), m_requiresMajorConfirmation);
    obj.insert(QStringLiteral("installKind"), m_installKind);
    obj.insert(QStringLiteral("channel"), m_channel);
    obj.insert(QStringLiteral("state"), m_state);
    obj.insert(QStringLiteral("releaseNotesUrl"), m_releaseNotesUrl);
    obj.insert(QStringLiteral("error"), m_errorMessage);
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

bool UpdateService::isValidSemVerString(const QString &version) {
    static const QRegularExpression kSemVerRe(QStringLiteral(R"(^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$)"));
    return kSemVerRe.match(version).hasMatch();
}

QString UpdateService::normalizeArch(const QString &qtArch) {
    const QString a = qtArch.trimmed().toLower();
    if (a == QLatin1String("x86_64") || a == QLatin1String("amd64")) {
        return QStringLiteral("x86_64");
    }
    if (a == QLatin1String("arm64") || a == QLatin1String("aarch64")) {
        return QStringLiteral("aarch64");
    }
    return a;
}

bool UpdateService::isTrustedUpdateUrl(const QUrl &url) {
    if (!url.isValid()) return false;
    const QString scheme = url.scheme().toLower();
    const QString host = url.host().toLower();

    if (scheme == QLatin1String("https") && isAllowedHttpsHost(host)) {
        return true;
    }
    if (QStandardPaths::isTestModeEnabled() && scheme == QLatin1String("http")
        && (host == QLatin1String("127.0.0.1") || host == QLatin1String("localhost"))) {
        return true;
    }
    return false;
}

bool UpdateService::isSafeArchiveEntryPath(const QString &entryPath) {
    if (entryPath.isEmpty()) return false;
    if (entryPath.startsWith(QLatin1Char('/')) || entryPath.contains(QLatin1Char('\\'))) return false;
    static const QRegularExpression kCtrlRe(QStringLiteral("[\\x00-\\x1f\\x7f]"));
    if (kCtrlRe.match(entryPath).hasMatch()) return false;

    const QStringList parts = entryPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &p : parts) {
        if (p == QLatin1String("..")) {
            return false;
        }
    }
    return true;
}

bool UpdateService::verifyEd25519Signature(const QByteArray &data,
                                           const QByteArray &signature,
                                           const QByteArray &publicKeyPem,
                                           QString *errorOut) {
    if (publicKeyPem.trimmed().isEmpty() || signature.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Missing public key or signature");
        return false;
    }

    using BioPtr = std::unique_ptr<BIO, decltype(&BIO_free)>;
    using PkeyPtr = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
    using MdCtxPtr = std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)>;

    BioPtr bio(BIO_new_mem_buf(publicKeyPem.constData(), publicKeyPem.size()), &BIO_free);
    if (!bio) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate BIO for public key");
        return false;
    }

    PkeyPtr pkey(PEM_read_bio_PUBKEY(bio.get(), nullptr, nullptr, nullptr), &EVP_PKEY_free);
    if (!pkey) {
        if (errorOut) *errorOut = QStringLiteral("Invalid Ed25519 public key PEM");
        return false;
    }

    if (EVP_PKEY_base_id(pkey.get()) != EVP_PKEY_ED25519) {
        if (errorOut) *errorOut = QStringLiteral("Release signing key is not Ed25519");
        return false;
    }

    MdCtxPtr ctx(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!ctx) {
        if (errorOut) *errorOut = QStringLiteral("Failed to allocate EVP_MD_CTX");
        return false;
    }

    if (EVP_DigestVerifyInit(ctx.get(), nullptr, nullptr, nullptr, pkey.get()) != 1) {
        if (errorOut) *errorOut = QStringLiteral("EVP_DigestVerifyInit failed");
        return false;
    }

    const int ok = EVP_DigestVerify(
        ctx.get(),
        reinterpret_cast<const unsigned char *>(signature.constData()),
        static_cast<size_t>(signature.size()),
        reinterpret_cast<const unsigned char *>(data.constData()),
        static_cast<size_t>(data.size())
    );

    if (ok != 1) {
        if (errorOut) *errorOut = QStringLiteral("Ed25519 signature verification failed");
        return false;
    }
    return true;
}

bool UpdateService::verifySha256SumsEntry(const QByteArray &sumsContent,
                                          const QString &fileName,
                                          const QString &filePath,
                                          QString *errorOut) {
    if (fileName.isEmpty() || !QFile::exists(filePath)) {
        if (errorOut) *errorOut = QStringLiteral("Artifact file missing for SHA-256 check");
        return false;
    }

    QByteArray expectedDigest;
    const QString text = QString::fromUtf8(sumsContent);
    static const QRegularExpression kLineRe(QStringLiteral(R"(^([0-9a-fA-F]{64})\s+\*?(.+)$)"));

    for (const QString &rawLine : text.split(QLatin1Char('\n'))) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) continue;
        const auto m = kLineRe.match(line);
        if (!m.hasMatch()) continue;
        const QString entryName = m.captured(2).trimmed();
        if (entryName == fileName || entryName == QStringLiteral("./") + fileName) {
            expectedDigest = QByteArray::fromHex(m.captured(1).toLatin1());
            break;
        }
    }

    if (expectedDigest.size() != 32) {
        if (errorOut) *errorOut = QStringLiteral("SHA256SUMS entry not found for %1").arg(fileName);
        return false;
    }

    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Could not open downloaded artifact for hashing");
        return false;
    }

    QCryptographicHash hasher(QCryptographicHash::Sha256);
    if (!hasher.addData(&f)) {
        if (errorOut) *errorOut = QStringLiteral("Failed reading artifact during SHA-256 hashing");
        return false;
    }
    const QByteArray actualDigest = hasher.result();
    if (actualDigest.size() != 32 || CRYPTO_memcmp(actualDigest.constData(), expectedDigest.constData(), 32) != 0) {
        if (errorOut) *errorOut = QStringLiteral("SHA-256 checksum mismatch for %1").arg(fileName);
        return false;
    }
    return true;
}

QString UpdateService::stagingDirForVersion(const QString &version) const {
    return m_stagingRootDir + QLatin1Char('/') + version;
}

void UpdateService::cleanupStagingDir(const QString &dirPath) {
    removeDirRecursivelySafe(dirPath);
}

void UpdateService::openReleaseNotes() {
    if (m_releaseNotesUrl.isEmpty()) return;
    QUrl url(m_releaseNotesUrl);
    if (url.isValid() && isTrustedUpdateUrl(url)) {
        QDesktopServices::openUrl(url);
    }
}

void UpdateService::checkForUpdates(bool userInitiated) {
    if (m_inFlightCheck || m_inFlightApply) return;

    const QUrl apiUrl(m_apiUrl);
    if (!isTrustedUpdateUrl(apiUrl)) {
        qWarning() << "[UpdateService] Untrusted update API URL rejected:" << m_apiUrl;
        setState(QStringLiteral("error"), tr("Untrusted update endpoint."));
        emit checkCompleted(false, QString(), m_errorMessage);
        return;
    }

    m_inFlightCheck = true;
    setState(QStringLiteral("checking"));

    QNetworkRequest req(apiUrl);
    req.setTransferTimeout(10000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("User-Agent", ("OmaDo/" + m_currentVersion).toUtf8());

    QNetworkReply *reply = networkAccessManager()->get(req);
    QPointer<UpdateService> guard(this);
    auto receivedBytes = std::make_shared<qint64>(0);

    connect(reply, &QNetworkReply::downloadProgress, this, [guard, reply, receivedBytes](qint64 rec, qint64) {
        *receivedBytes = rec;
        if (rec > kMaxApiBytes) {
            reply->abort();
        }
    });

    connect(reply, &QNetworkReply::finished, this, [guard, reply, userInitiated]() {
        reply->deleteLater();
        if (!guard) return;
        guard->m_inFlightCheck = false;

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        if (raw.size() > kMaxApiBytes) {
            guard->setState(QStringLiteral("error"), tr("Update response exceeded size limit."));
            emit guard->checkCompleted(false, QString(), guard->m_errorMessage);
            return;
        }

        if (reply->error() != QNetworkReply::NoError || statusCode < 200 || statusCode >= 300) {
            QString err = reply->errorString();
            if (statusCode == 404) {
                // Sin releases publicadas todavía: estado limpio al día
                guard->m_updateAvailable = false;
                guard->setState(QStringLiteral("idle"));
                emit guard->checkCompleted(false, QString(), QString());
                return;
            }
            qWarning() << "[UpdateService] Error checking updates HTTP" << statusCode << err;
            guard->setState(userInitiated ? QStringLiteral("error") : QStringLiteral("idle"),
                            userInitiated ? err : QString());
            emit guard->checkCompleted(false, QString(), err);
            return;
        }

        QJsonParseError parseErr;
        const QJsonDocument doc = QJsonDocument::fromJson(raw, &parseErr);
        if (parseErr.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
            guard->setState(QStringLiteral("error"), tr("Invalid release metadata JSON."));
            emit guard->checkCompleted(false, QString(), guard->m_errorMessage);
            return;
        }

        const QVersionNumber currentVer = QVersionNumber::fromString(guard->m_currentVersion);
        QJsonObject obj;
        if (doc.isArray()) {
            // Lista de releases (/releases?per_page=30): elegir la mayor SemVer estable acorde al canal
            const bool filterLtscMajor = (guard->m_channel == QLatin1String("ltsc"));
            QVersionNumber bestVer;
            bool foundCandidate = false;
            const QJsonArray arr = doc.array();
            for (const auto &entry : arr) {
                if (!entry.isObject()) continue;
                const QJsonObject rel = entry.toObject();
                if (rel.value(QStringLiteral("draft")).toBool() || rel.value(QStringLiteral("prerelease")).toBool()) {
                    continue;
                }
                QString relTag = rel.value(QStringLiteral("tag_name")).toString().trimmed();
                if (relTag.startsWith(QLatin1Char('v')) || relTag.startsWith(QLatin1Char('V'))) {
                    relTag = relTag.mid(1);
                }
                if (!isValidSemVerString(relTag)) continue;
                const QVersionNumber candVer = QVersionNumber::fromString(relTag);
                if (filterLtscMajor && candVer.majorVersion() != currentVer.majorVersion()) {
                    continue;
                }
                if (!foundCandidate || candVer > bestVer) {
                    bestVer = candVer;
                    obj = rel;
                    foundCandidate = true;
                }
            }
            if (!foundCandidate) {
                guard->m_updateAvailable = false;
                guard->m_requiresMajorConfirmation = false;
                guard->setState(QStringLiteral("idle"));
                emit guard->checkCompleted(false, QString(), QString());
                return;
            }
        } else {
            obj = doc.object();
            if (obj.value(QStringLiteral("draft")).toBool() || obj.value(QStringLiteral("prerelease")).toBool()) {
                guard->m_updateAvailable = false;
                guard->setState(QStringLiteral("idle"));
                emit guard->checkCompleted(false, QString(), QString());
                return;
            }
        }

        QString tag = obj.value(QStringLiteral("tag_name")).toString().trimmed();
        if (tag.startsWith(QLatin1Char('v')) || tag.startsWith(QLatin1Char('V'))) {
            tag = tag.mid(1);
        }

        if (!isValidSemVerString(tag)) {
            guard->setState(QStringLiteral("error"), tr("Release tag is not valid SemVer."));
            emit guard->checkCompleted(false, QString(), guard->m_errorMessage);
            return;
        }

        const QVersionNumber latestVer = QVersionNumber::fromString(tag);

        if (guard->m_channel == QLatin1String("ltsc") && latestVer.majorVersion() != currentVer.majorVersion()) {
            guard->m_updateAvailable = false;
            guard->m_requiresMajorConfirmation = false;
            guard->setState(QStringLiteral("idle"));
            emit guard->checkCompleted(false, tag, QString());
            return;
        }

        guard->m_latestVersion = tag;
        guard->m_releaseNotesUrl = obj.value(QStringLiteral("html_url")).toString();

        if (latestVer <= currentVer) {
            guard->m_updateAvailable = false;
            guard->m_requiresMajorConfirmation = false;
            guard->setState(QStringLiteral("idle"));
            emit guard->checkCompleted(false, tag, QString());
            return;
        }

        const QString arch = normalizeArch(QSysInfo::currentCpuArchitecture());
        guard->m_pkgAssetName.clear();
        guard->m_pkgAssetUrl.clear();
        guard->m_tarAssetName.clear();
        guard->m_tarAssetUrl.clear();
        guard->m_sumsAssetUrl.clear();
        guard->m_sigAssetUrl.clear();

        const QString pkgPattern = QStringLiteral("omado-%1-.*-%2\\.pkg\\.tar\\.zst$").arg(QRegularExpression::escape(tag), QRegularExpression::escape(arch));
        const QRegularExpression pkgRe(pkgPattern);
        const QString expectedTar = QStringLiteral("omado-v%1-linux-%2.tar.gz").arg(tag, arch);

        const QJsonArray assets = obj.value(QStringLiteral("assets")).toArray();
        for (const auto &v : assets) {
            const QJsonObject a = v.toObject();
            const QString name = a.value(QStringLiteral("name")).toString();
            const QString url = a.value(QStringLiteral("browser_download_url")).toString();
            if (!isTrustedUpdateUrl(QUrl(url))) continue;

            if (pkgRe.match(name).hasMatch()) {
                guard->m_pkgAssetName = name;
                guard->m_pkgAssetUrl = url;
            } else if (name == expectedTar) {
                guard->m_tarAssetName = name;
                guard->m_tarAssetUrl = url;
            } else if (name == QLatin1String("SHA256SUMS")) {
                guard->m_sumsAssetUrl = url;
            } else if (name == QLatin1String("SHA256SUMS.sig")) {
                guard->m_sigAssetUrl = url;
            }
        }

        const bool hasNeededAsset = (guard->m_installKind == QLatin1String("pacman") && !guard->m_pkgAssetUrl.isEmpty())
                                 || (guard->m_installKind == QLatin1String("user-local") && !guard->m_tarAssetUrl.isEmpty())
                                 || (guard->m_installKind == QLatin1String("dev") && (!guard->m_pkgAssetUrl.isEmpty() || !guard->m_tarAssetUrl.isEmpty()));
        if (!hasNeededAsset || guard->m_sumsAssetUrl.isEmpty() || guard->m_sigAssetUrl.isEmpty()) {
            guard->m_updateAvailable = false;
            guard->setState(QStringLiteral("idle"));
            emit guard->checkCompleted(false, tag, tr("Release artifacts or signature missing for %1.").arg(arch));
            return;
        }

        guard->m_updateAvailable = true;
        // Regla de seguridad de versión mayor: saltos mayores (ej. 2.x -> 3.0.0) siempre requieren confirmación explícita
        guard->m_requiresMajorConfirmation = (latestVer.majorVersion() > currentVer.majorVersion());
        guard->setState(QStringLiteral("available"));
        emit guard->checkCompleted(true, tag, QString());

        // Auto-actualización silenciosa únicamente para user-local dentro de la misma versión mayor
        if (!userInitiated
            && guard->m_allowSilentSameMajor
            && guard->m_installKind == QLatin1String("user-local")
            && !guard->m_requiresMajorConfirmation) {
            guard->startDownloadSequence(true);
        }
    });
}

void UpdateService::downloadAndApply() {
    if (m_inFlightApply || !m_updateAvailable) return;
    if (m_installKind == QLatin1String("dev")) {
        setState(QStringLiteral("available"), tr("Automatic overwrite disabled for development builds."));
        emit applyFinished(false, m_errorMessage);
        return;
    }
    startDownloadSequence(true);
}

void UpdateService::startDownloadSequence(bool autoApply) {
    Q_UNUSED(autoApply);
    if (m_inFlightApply || !isValidSemVerString(m_latestVersion)) return;

    const bool isPacman = (m_installKind == QLatin1String("pacman"));
    const QString artifactName = isPacman ? m_pkgAssetName : m_tarAssetName;
    const QString artifactUrl = isPacman ? m_pkgAssetUrl : m_tarAssetUrl;
    if (artifactName.isEmpty() || artifactUrl.isEmpty() || m_sumsAssetUrl.isEmpty() || m_sigAssetUrl.isEmpty()) {
        setState(QStringLiteral("error"), tr("Missing release asset URL."));
        emit applyFinished(false, m_errorMessage);
        return;
    }

    const QString versionDir = stagingDirForVersion(m_latestVersion);
    cleanupStagingDir(versionDir);
    QDir().mkpath(m_stagingRootDir);
    QFile::setPermissions(m_stagingRootDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QDir().mkpath(versionDir);
    QFile::setPermissions(versionDir, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    const QString sumsPath = versionDir + QStringLiteral("/SHA256SUMS");
    const QString sigPath = versionDir + QStringLiteral("/SHA256SUMS.sig");
    const QString artifactPath = versionDir + QLatin1Char('/') + artifactName;

    m_inFlightApply = true;
    m_downloadProgress = 0;
    emit downloadProgressChanged();
    setState(QStringLiteral("downloading"));

    QPointer<UpdateService> guard(this);
    downloadFile(m_sumsAssetUrl, sumsPath, kMaxSumsBytes, false, [guard, versionDir, artifactName, artifactUrl, artifactPath, sumsPath, sigPath](bool okSums, const QString &errSums) {
        if (!guard) return;
        if (!okSums) {
            guard->cleanupStagingDir(versionDir);
            guard->m_inFlightApply = false;
            guard->setState(QStringLiteral("error"), errSums);
            emit guard->applyFinished(false, errSums);
            return;
        }
        guard->downloadFile(guard->m_sigAssetUrl, sigPath, kMaxSigBytes, false, [guard, versionDir, artifactName, artifactUrl, artifactPath, sumsPath, sigPath](bool okSig, const QString &errSig) {
            if (!guard) return;
            if (!okSig) {
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                guard->setState(QStringLiteral("error"), errSig);
                emit guard->applyFinished(false, errSig);
                return;
            }
            guard->downloadFile(artifactUrl, artifactPath, kMaxArtifactBytes, true, [guard, versionDir, artifactName, artifactPath, sumsPath, sigPath](bool okArt, const QString &errArt) {
                if (!guard) return;
                if (!okArt) {
                    guard->cleanupStagingDir(versionDir);
                    guard->m_inFlightApply = false;
                    guard->setState(QStringLiteral("error"), errArt);
                    emit guard->applyFinished(false, errArt);
                    return;
                }
                guard->verifyAndApplyDownloaded(versionDir, artifactName, artifactPath, sumsPath, sigPath);
            });
        });
    });
}

void UpdateService::downloadFile(const QString &urlStr,
                                 const QString &destPath,
                                 qint64 maxBytes,
                                 bool reportProgress,
                                 std::function<void(bool ok, const QString &error)> callback) {
    const QUrl url(urlStr);
    if (!isTrustedUpdateUrl(url)) {
        if (callback) callback(false, tr("Untrusted download URL rejected."));
        return;
    }

    auto outFile = std::make_shared<QSaveFile>(destPath);
    outFile->setDirectWriteFallback(false);
    if (!outFile->open(QIODevice::WriteOnly)) {
        if (callback) callback(false, tr("Could not create staging file."));
        return;
    }

    QNetworkRequest req(url);
    req.setTransferTimeout(60000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", ("OmaDo/" + m_currentVersion).toUtf8());

    QNetworkReply *reply = networkAccessManager()->get(req);
    QPointer<UpdateService> guard(this);
    auto abortedForSafety = std::make_shared<bool>(false);
    auto writtenBytes = std::make_shared<qint64>(0);

    connect(reply, &QNetworkReply::redirected, this, [reply, abortedForSafety](const QUrl &newUrl) {
        if (!isTrustedUpdateUrl(newUrl)) {
            *abortedForSafety = true;
            reply->abort();
        }
    });

    connect(reply, &QNetworkReply::readyRead, this, [reply, outFile, maxBytes, abortedForSafety, writtenBytes]() {
        const QByteArray chunk = reply->readAll();
        if (chunk.isEmpty()) return;
        *writtenBytes += chunk.size();
        if (*writtenBytes > maxBytes) {
            *abortedForSafety = true;
            reply->abort();
            return;
        }
        if (outFile->write(chunk) != chunk.size()) {
            *abortedForSafety = true;
            reply->abort();
        }
    });

    if (reportProgress) {
        connect(reply, &QNetworkReply::downloadProgress, this, [guard](qint64 received, qint64 total) {
            if (!guard || total <= 0) return;
            const int pct = qBound(0, static_cast<int>((received * 100) / total), 100);
            if (guard->m_downloadProgress != pct) {
                guard->m_downloadProgress = pct;
                emit guard->downloadProgressChanged();
            }
        });
    }

    connect(reply, &QNetworkReply::finished, this, [guard, reply, outFile, destPath, abortedForSafety, callback]() {
        reply->deleteLater();
        if (!guard) {
            outFile->cancelWriting();
            return;
        }

        if (*abortedForSafety) {
            outFile->cancelWriting();
            if (callback) callback(false, tr("Download aborted for security or size limit."));
            return;
        }

        const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || statusCode < 200 || statusCode >= 300) {
            outFile->cancelWriting();
            if (callback) callback(false, tr("Download failed: %1").arg(reply->errorString()));
            return;
        }

        const QByteArray tail = reply->readAll();
        if (!tail.isEmpty() && outFile->write(tail) != tail.size()) {
            outFile->cancelWriting();
            if (callback) callback(false, tr("Failed writing downloaded file."));
            return;
        }

        if (!outFile->commit()) {
            outFile->cancelWriting();
            if (callback) callback(false, tr("Failed committing downloaded file."));
            return;
        }
        QFile::setPermissions(destPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        if (callback) callback(true, QString());
    });
}

void UpdateService::verifyAndApplyDownloaded(const QString &versionDir,
                                             const QString &artifactName,
                                             const QString &artifactPath,
                                             const QString &sumsPath,
                                             const QString &sigPath) {
    setState(QStringLiteral("verifying"));

    QFile sumsFile(sumsPath);
    QFile sigFile(sigPath);
    if (!sumsFile.open(QIODevice::ReadOnly) || !sigFile.open(QIODevice::ReadOnly)) {
        cleanupStagingDir(versionDir);
        m_inFlightApply = false;
        const QString err = tr("Could not read checksum or signature files.");
        setState(QStringLiteral("error"), err);
        emit applyFinished(false, err);
        return;
    }

    const QByteArray sumsBytes = sumsFile.readAll();
    const QByteArray sigBytes = sigFile.readAll();
    sumsFile.close();
    sigFile.close();

    QString verifyErr;
    if (!verifyEd25519Signature(sumsBytes, sigBytes, m_publicKeyPem, &verifyErr)) {
        qWarning() << "[UpdateService]" << verifyErr;
        cleanupStagingDir(versionDir);
        m_inFlightApply = false;
        setState(QStringLiteral("error"), tr("Cryptographic signature verification failed."));
        emit applyFinished(false, m_errorMessage);
        return;
    }

    if (!verifySha256SumsEntry(sumsBytes, artifactName, artifactPath, &verifyErr)) {
        qWarning() << "[UpdateService]" << verifyErr;
        cleanupStagingDir(versionDir);
        m_inFlightApply = false;
        setState(QStringLiteral("error"), tr("Package checksum verification failed."));
        emit applyFinished(false, m_errorMessage);
        return;
    }

    setState(QStringLiteral("applying"));
    if (m_installKind == QLatin1String("pacman")) {
        applyPacmanPackage(artifactPath);
    } else if (m_installKind == QLatin1String("user-local")) {
        applyUserLocalTarball(artifactPath, versionDir + QStringLiteral("/extracted"));
    } else {
        m_inFlightApply = false;
        setState(QStringLiteral("available"), tr("Verified update ready, but development builds are not overwritten."));
        emit applyFinished(false, m_errorMessage);
    }
}

void UpdateService::applyPacmanPackage(const QString &pkgPath) {
    // Registrar motivo en el diálogo polkit nativo de Omarchy antes de invocar pkexec
    const QString cmdText = QStringLiteral("pacman -U --noconfirm ") + pkgPath;
    const QString reason = tr("OmaDo needs to install the verified update v%1").arg(m_latestVersion);
    QProcess::startDetached(
        QStringLiteral("omarchy-shell"),
        {QStringLiteral("-q"), QStringLiteral("omarchy.polkit"), QStringLiteral("expect"), cmdText, reason}
    );

    auto *proc = new QProcess(this);
    QPointer<UpdateService> guard(this);
    const QString versionDir = QFileInfo(pkgPath).absolutePath();
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [guard, proc, versionDir](int exitCode, QProcess::ExitStatus exitStatus) {
        const QString stdErr = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();
        if (!guard) return;
        guard->m_inFlightApply = false;

        if (exitStatus == QProcess::NormalExit && exitCode == 0) {
            guard->cleanupStagingDir(versionDir);
            guard->scheduleDaemonRestart();
            guard->setState(QStringLiteral("installed_restart_required"));
            emit guard->applyFinished(true, QString());
        } else if (exitCode == 126) {
            // Usuario canceló el diálogo de contraseña polkit: no es un error
            guard->setState(QStringLiteral("available"));
            emit guard->applyFinished(false, QString());
        } else {
            const QString msg = stdErr.isEmpty()
                ? tr("Package installation failed (exit %1).").arg(exitCode)
                : stdErr.split(QLatin1Char('\n')).last();
            guard->setState(QStringLiteral("error"), msg);
            emit guard->applyFinished(false, msg);
        }
    });
    proc->start(QStringLiteral("pkexec"), {QStringLiteral("pacman"), QStringLiteral("-U"), QStringLiteral("--noconfirm"), pkgPath});
}

void UpdateService::applyUserLocalTarball(const QString &tarPath, const QString &extractDir) {
    auto *listProc = new QProcess(this);
    QPointer<UpdateService> guard(this);
    const QString versionDir = QFileInfo(tarPath).absolutePath();

    connect(listProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
            this, [guard, listProc, tarPath, extractDir, versionDir](int exitCode, QProcess::ExitStatus exitStatus) {
        const QString listing = QString::fromUtf8(listProc->readAllStandardOutput());
        listProc->deleteLater();
        if (!guard) return;

        if (exitStatus != QProcess::NormalExit || exitCode != 0) {
            guard->cleanupStagingDir(versionDir);
            guard->m_inFlightApply = false;
            const QString err = tr("Failed inspecting update archive.");
            guard->setState(QStringLiteral("error"), err);
            emit guard->applyFinished(false, err);
            return;
        }

        // Validar cada entrada: sin path traversal, sin rutas absolutas, sin symlinks/hardlinks/dispositivos
        const QStringList lines = listing.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        for (const QString &line : lines) {
            const QChar typeChar = line.at(0);
            if (typeChar != QLatin1Char('-') && typeChar != QLatin1Char('d')) {
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                const QString err = tr("Update archive contains unsafe link or special entry.");
                guard->setState(QStringLiteral("error"), err);
                emit guard->applyFinished(false, err);
                return;
            }
            const QStringList tokens = line.simplified().split(QLatin1Char(' '));
            const QString entryPath = tokens.size() >= 6 ? tokens.mid(5).join(QLatin1Char(' ')) : QString();
            if (!isSafeArchiveEntryPath(entryPath)) {
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                const QString err = tr("Update archive contains unsafe path.");
                guard->setState(QStringLiteral("error"), err);
                emit guard->applyFinished(false, err);
                return;
            }
        }

        QDir().mkpath(extractDir);
        auto *extProc = new QProcess(guard);
        connect(extProc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished),
                guard, [guard, extProc, extractDir, versionDir](int eCode, QProcess::ExitStatus eStatus) {
            extProc->deleteLater();
            if (!guard) return;
            if (eStatus != QProcess::NormalExit || eCode != 0) {
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                const QString err = tr("Failed extracting update archive.");
                guard->setState(QStringLiteral("error"), err);
                emit guard->applyFinished(false, err);
                return;
            }

            QString newBinPath = extractDir + QStringLiteral("/usr/bin/omado");
            if (!QFile::exists(newBinPath)) {
                newBinPath = extractDir + QStringLiteral("/bin/omado");
            }
            if (!QFile::exists(newBinPath)) {
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                const QString err = tr("Extracted archive does not contain omado binary.");
                guard->setState(QStringLiteral("error"), err);
                emit guard->applyFinished(false, err);
                return;
            }

            const QFileInfo targetInfo(guard->m_targetBinPath);
            QDir().mkpath(targetInfo.absolutePath());
            const QString stagingBin = targetInfo.absolutePath() + QStringLiteral("/.omado.staging.%1").arg(QCoreApplication::applicationPid());
            QFile::remove(stagingBin);
            if (!QFile::copy(newBinPath, stagingBin)) {
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                const QString err = tr("Failed copying updated binary.");
                guard->setState(QStringLiteral("error"), err);
                emit guard->applyFinished(false, err);
                return;
            }
            QFile::setPermissions(stagingBin,
                                  QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner |
                                  QFileDevice::ReadGroup | QFileDevice::ExeGroup |
                                  QFileDevice::ReadOther | QFileDevice::ExeOther);

            if (::rename(QFile::encodeName(stagingBin).constData(),
                         QFile::encodeName(guard->m_targetBinPath).constData()) != 0) {
                QFile::remove(stagingBin);
                guard->cleanupStagingDir(versionDir);
                guard->m_inFlightApply = false;
                const QString err = tr("Failed atomically replacing omado binary.");
                guard->setState(QStringLiteral("error"), err);
                emit guard->applyFinished(false, err);
                return;
            }

            guard->cleanupStagingDir(versionDir);
            guard->m_inFlightApply = false;
            guard->scheduleDaemonRestart();
            guard->setState(QStringLiteral("installed_restart_required"));
            emit guard->applyFinished(true, QString());
        });
        extProc->start(QStringLiteral("tar"), {QStringLiteral("-xzf"), tarPath, QStringLiteral("-C"), extractDir});
    });

    listProc->start(QStringLiteral("tar"), {QStringLiteral("-tvzf"), tarPath});
}

void UpdateService::scheduleDaemonRestart() {
    if (QStandardPaths::isTestModeEnabled()) return;
    m_restartWaitTicks = 0;
    performDaemonRestart();
}

void UpdateService::performDaemonRestart() {
    if (m_syncEngine && m_syncEngine->isSyncing() && m_restartWaitTicks < 30) {
        m_restartWaitTicks++;
        m_restartRetryTimer->start();
        return;
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("org.freedesktop.systemd1"),
        QStringLiteral("/org/freedesktop/systemd1"),
        QStringLiteral("org.freedesktop.systemd1.Manager"),
        QStringLiteral("RestartUnit")
    );
    msg << QStringLiteral("omado.service") << QStringLiteral("replace");
    bus.send(msg);
}

void UpdateService::restartApp() {
    if (QStandardPaths::isTestModeEnabled()) return;
    QProcess::startDetached(m_targetBinPath, {});
    QCoreApplication::quit();
}
