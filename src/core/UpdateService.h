#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <QNetworkAccessManager>
#include <QByteArray>
#include <QVersionNumber>
#include <functional>

class SyncEngine;

class UpdateService : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString currentVersion READ currentVersion CONSTANT)
    Q_PROPERTY(QString latestVersion READ latestVersion NOTIFY updateStateChanged)
    Q_PROPERTY(bool updateAvailable READ updateAvailable NOTIFY updateStateChanged)
    Q_PROPERTY(bool requiresMajorConfirmation READ requiresMajorConfirmation NOTIFY updateStateChanged)
    Q_PROPERTY(QString releaseNotesUrl READ releaseNotesUrl NOTIFY updateStateChanged)
    Q_PROPERTY(QString installKind READ installKind NOTIFY updateStateChanged)
    Q_PROPERTY(QString channel READ channel WRITE setChannel NOTIFY channelChanged)
    Q_PROPERTY(QString state READ state NOTIFY updateStateChanged)
    Q_PROPERTY(QString errorMessage READ errorMessage NOTIFY updateStateChanged)
    Q_PROPERTY(int downloadProgress READ downloadProgress NOTIFY downloadProgressChanged)
    Q_PROPERTY(bool autoCheckEnabled READ autoCheckEnabled WRITE setAutoCheckEnabled NOTIFY autoCheckEnabledChanged)

public:
    explicit UpdateService(SyncEngine *syncEngine = nullptr, QObject *parent = nullptr);
    ~UpdateService() override;

    QString currentVersion() const { return m_currentVersion; }
    QString latestVersion() const { return m_latestVersion; }
    bool updateAvailable() const { return m_updateAvailable; }
    bool requiresMajorConfirmation() const { return m_requiresMajorConfirmation; }
    QString releaseNotesUrl() const { return m_releaseNotesUrl; }
    QString installKind() const { return m_installKind; }
    QString channel() const { return m_channel; }
    void setChannel(const QString &channel);
    QString state() const { return m_state; }
    QString errorMessage() const { return m_errorMessage; }
    int downloadProgress() const { return m_downloadProgress; }

    bool autoCheckEnabled() const { return m_autoCheckEnabled; }
    void setAutoCheckEnabled(bool enabled);

    void startPeriodicChecks(int initialDelayMs = 30'000, int intervalMs = 43'200'000);
    void stopPeriodicChecks();

    Q_INVOKABLE void checkForUpdates(bool userInitiated = false);
    Q_INVOKABLE void downloadAndApply();
    Q_INVOKABLE void restartApp();
    Q_INVOKABLE void openReleaseNotes();
    Q_INVOKABLE QString statusJson() const;

    // Helpers criptográficos y de validación reutilizables (y testeables)
    static bool verifyEd25519Signature(const QByteArray &data,
                                       const QByteArray &signature,
                                       const QByteArray &publicKeyPem,
                                       QString *errorOut = nullptr);
    static bool verifySha256SumsEntry(const QByteArray &sumsContent,
                                      const QString &fileName,
                                      const QString &filePath,
                                      QString *errorOut = nullptr);
    static bool isValidSemVerString(const QString &version);
    static QString normalizeArch(const QString &qtArch);
    static bool isTrustedUpdateUrl(const QUrl &url);
    static bool isSafeArchiveEntryPath(const QString &entryPath);

    // Hooks estrictamente limitados a QStandardPaths::isTestModeEnabled()
    void setApiUrlForTesting(const QString &url);
    void setPublicKeyPemForTesting(const QByteArray &pem);
    void setInstallPathsForTesting(const QString &installKind,
                                   const QString &targetBinPath,
                                   const QString &stagingRootDir);
    void setSilentAutoApplyEnabledForTesting(bool enabled);

signals:
    void updateStateChanged();
    void downloadProgressChanged();
    void autoCheckEnabledChanged();
    void channelChanged();
    void checkCompleted(bool updateFound, const QString &latestVersion, const QString &error);
    void applyFinished(bool success, const QString &error);

private:
    QString detectInstallKind() const;
    QNetworkAccessManager *networkAccessManager();
    QString stagingDirForVersion(const QString &version) const;
    void setState(const QString &newState, const QString &error = QString());
    void startDownloadSequence(bool autoApply);
    void downloadFile(const QString &urlStr,
                      const QString &destPath,
                      qint64 maxBytes,
                      bool reportProgress,
                      std::function<void(bool ok, const QString &error)> callback);
    void verifyAndApplyDownloaded(const QString &versionDir,
                                  const QString &artifactName,
                                  const QString &artifactPath,
                                  const QString &sumsPath,
                                  const QString &sigPath);
    void applyPacmanPackage(const QString &pkgPath);
    void applyUserLocalTarball(const QString &tarPath, const QString &extractDir);
    void scheduleDaemonRestart();
    void performDaemonRestart();
    void cleanupStagingDir(const QString &dirPath);
    void persistStatusSnapshot() const;

    SyncEngine             *m_syncEngine = nullptr;
    QNetworkAccessManager  *m_nam = nullptr;
    QTimer                 *m_initialTimer = nullptr;
    QTimer                 *m_periodicTimer = nullptr;
    QTimer                 *m_restartRetryTimer = nullptr;

    QString                 m_currentVersion;
    QString                 m_latestVersion;
    QString                 m_releaseNotesUrl;
    QString                 m_installKind;
    QString                 m_channel = QStringLiteral("ltsc");
    QString                 m_targetBinPath;
    QString                 m_stagingRootDir;
    QString                 m_apiUrl;
    bool                    m_apiUrlOverride = false;
    QByteArray              m_publicKeyPem;

    QString                 m_pkgAssetName;
    QString                 m_pkgAssetUrl;
    QString                 m_tarAssetName;
    QString                 m_tarAssetUrl;
    QString                 m_sumsAssetUrl;
    QString                 m_sigAssetUrl;

    QString                 m_state = QStringLiteral("idle");
    QString                 m_errorMessage;
    int                     m_downloadProgress = 0;
    int                     m_restartWaitTicks = 0;

    bool                    m_updateAvailable = false;
    bool                    m_requiresMajorConfirmation = false;
    bool                    m_autoCheckEnabled = true;
    bool                    m_allowSilentSameMajor = true;
    bool                    m_inFlightCheck = false;
    bool                    m_inFlightApply = false;

    static constexpr const char *kDefaultApiUrl = "https://api.github.com/repos/nicodiaz101/omado/releases/latest";
    static constexpr const char *kDefaultLtscApiUrl = "https://api.github.com/repos/nicodiaz101/omado/releases?per_page=30";
    static constexpr const char *kDefaultReleaseKeyPem =
        "-----BEGIN PUBLIC KEY-----\n"
        "MCowBQYDK2VwAyEAus1FcYtiQCcPsxRsfyPm/S816gItIyb3Bg0C6qYgdtA=\n"
        "-----END PUBLIC KEY-----\n";
    static constexpr qint64 kMaxApiBytes = 1024 * 1024;
    static constexpr qint64 kMaxSumsBytes = 64 * 1024;
    static constexpr qint64 kMaxSigBytes = 4 * 1024;
    static constexpr qint64 kMaxArtifactBytes = 100LL * 1024 * 1024;
};
