#include "AuthManager.h"
#include <QRandomGenerator>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QUrlQuery>
#include <QTcpSocket>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcessEnvironment>
#include <QUuid>
#include <QTimer>
#include <QPointer>
#include <QSettings>
#include <QStandardPaths>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QDebug>
#include <memory>

AuthManager::AuthManager(KeychainStore *keychain, QObject *parent)
    : QObject(parent), m_keychain(keychain), m_nam(nullptr), m_tokenEndpoint(QString::fromLatin1(kTokenEndpoint)) {
    
    QString envId = QProcessEnvironment::systemEnvironment().value("OMADO_CLIENT_ID");
    m_clientId = !envId.trimmed().isEmpty() ? envId.trimmed() : QString::fromLatin1(kDefaultClientId);

    QPointer<AuthManager> guard(this);
    checkSavedCredentials([guard](bool success) {
        if (!guard) return;
        if (!success) {
            // Si las credenciales fallan al iniciar (p.ej. keyring no desbloqueado en inicio del sistema),
            // reintentar cada 5s hasta 6 veces (30 segundos).
            auto *retryTimer = new QTimer(guard);
            retryTimer->setInterval(5000);
            auto attemptCount = std::make_shared<int>(0);
            connect(retryTimer, &QTimer::timeout, guard, [guard, retryTimer, attemptCount]() {
                if (!guard) return;
                (*attemptCount)++;
                guard->checkSavedCredentials([guard, retryTimer, attemptCount](bool ok) {
                    if (!guard) return;
                    if (ok || *attemptCount >= 6) {
                        retryTimer->stop();
                        retryTimer->deleteLater();
                    }
                });
            });
            retryTimer->start();
        }
    });
}

AuthManager::~AuthManager() {
    stopLocalServer();
}

QNetworkAccessManager *AuthManager::networkAccessManager() {
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    return m_nam;
}

void AuthManager::setClientId(const QString &id) {
    if (m_clientId == id || id.trimmed().isEmpty()) return;
    m_clientId = id.trimmed();
    emit clientIdChanged();
}

bool AuthManager::shouldShowMsToDoDeprecationNotice() const {
    QSettings settings(QStringLiteral("omacom-io"), QStringLiteral("OmaDo"));
    return !settings.value(QStringLiteral("notices/msTodoDeprecationSeen_v2_0_2"), false).toBool();
}

void AuthManager::dismissMsToDoDeprecationNotice() {
    QSettings settings(QStringLiteral("omacom-io"), QStringLiteral("OmaDo"));
    if (!settings.value(QStringLiteral("notices/msTodoDeprecationSeen_v2_0_2"), false).toBool()) {
        settings.setValue(QStringLiteral("notices/msTodoDeprecationSeen_v2_0_2"), true);
        settings.sync();
        emit deprecationNoticeChanged();
    }
}

void AuthManager::setTokenEndpointForTesting(const QString &url) {
    if (QStandardPaths::isTestModeEnabled() && !url.trimmed().isEmpty()) {
        m_tokenEndpoint = url.trimmed();
    }
}

void AuthManager::setTokensForTesting(const QString &accessToken, const QString &refreshToken, const QDateTime &expiry) {
    if (!QStandardPaths::isTestModeEnabled()) return;
    m_accessToken = accessToken;
    m_refreshToken = refreshToken;
    m_tokenExpiry = expiry;
    m_isAuthenticated = !refreshToken.isEmpty() || !accessToken.isEmpty();
    emit authStatusChanged();
}

void AuthManager::notifyDaemonAuthChanged() {
    if (QStandardPaths::isTestModeEnabled()) return;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.isConnected()) return;
    QDBusMessage msg = QDBusMessage::createMethodCall(
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("/io/omarchy/OmaDo"),
        QStringLiteral("io.omarchy.OmaDo"),
        QStringLiteral("NotifyAuthChanged")
    );
    bus.send(msg);
}

QString AuthManager::generateCodeVerifier() {
    // 32 bytes criptográficamente seguros desde el CSPRNG del sistema convertidos a Base64URL sin padding
    QByteArray bytes;
    bytes.resize(32);
    auto *rng = QRandomGenerator::system();
    for (int i = 0; i < 32; ++i) {
        bytes[i] = static_cast<char>(rng->generate() & 0xFF);
    }
    return QString::fromLatin1(bytes.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

QString AuthManager::generateCodeChallenge(const QString &verifier) {
    QByteArray hash = QCryptographicHash::hash(verifier.toUtf8(), QCryptographicHash::Sha256);
    return QString::fromLatin1(hash.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

void AuthManager::checkSavedCredentials(std::function<void(bool success)> callback) {
    if (!m_keychain) {
        if (callback) callback(false);
        return;
    }

    QPointer<AuthManager> guard(this);
    m_keychain->readKey(KeychainStore::kKeyRefreshToken, [guard, callback](const QString &refreshToken, bool success) {
        if (!guard) return;
        if (!success || refreshToken.trimmed().isEmpty()) {
            guard->m_isAuthenticated = false;
            emit guard->authStatusChanged();
            if (callback) callback(false);
            return;
        }

        guard->m_refreshToken = refreshToken;
        guard->m_isAuthenticated = true;

        guard->m_keychain->readKey(KeychainStore::kKeyAccessToken, [guard, callback](const QString &accessToken, bool okToken) {
            if (!guard) return;
            if (okToken) guard->m_accessToken = accessToken;

            guard->m_keychain->readKey(KeychainStore::kKeyTokenExpiry, [guard, callback](const QString &expiryStr, bool okExpiry) {
                if (!guard) return;
                if (okExpiry && !expiryStr.isEmpty()) {
                    guard->m_tokenExpiry = QDateTime::fromString(expiryStr, Qt::ISODate);
                }

                guard->m_keychain->readKey(KeychainStore::kKeyUserEmail, [guard, callback](const QString &email, bool okEmail) {
                    if (!guard) return;
                    if (okEmail) guard->m_userEmail = email;

                    guard->m_keychain->readKey(KeychainStore::kKeyUserName, [guard, callback](const QString &name, bool okName) {
                        if (!guard) return;
                        if (okName) guard->m_userName = name;
                        emit guard->userChanged();
                        emit guard->authStatusChanged();
                        qDebug() << "[AuthManager] Sesión restaurada exitosamente";
                        if (callback) callback(true);
                    });
                });
            });
        });
    });
}

void AuthManager::startLogin() {
    if (m_isAuthenticating) return;

    stopLocalServer();
    m_server = new QTcpServer(this);
    connect(m_server, &QTcpServer::newConnection, this, &AuthManager::handleNewConnection);

    quint16 port = kDefaultPort;
    if (!m_server->listen(QHostAddress::LocalHost, port)) {
        qWarning() << "[AuthManager] Puerto 8080 ocupado, buscando puerto dinámico...";
        if (!m_server->listen(QHostAddress::LocalHost, 0)) {
            qWarning() << "[AuthManager] No se pudo iniciar el servidor local para OAuth:" << m_server->errorString();
            emit authFailed(m_server->errorString());
            return;
        }
        port = m_server->serverPort();
    }

    m_codeVerifier = generateCodeVerifier();
    QString challenge = generateCodeChallenge(m_codeVerifier);
    QString redirectUri = QStringLiteral("http://localhost:%1").arg(port);
    m_state = QUuid::createUuid().toString(QUuid::WithoutBraces);

    QUrl url(kAuthEndpoint);
    QUrlQuery query;
    query.addQueryItem("client_id", m_clientId);
    query.addQueryItem("response_type", "code");
    query.addQueryItem("redirect_uri", redirectUri);
    query.addQueryItem("response_mode", "query");
    query.addQueryItem("scope", kScopes);
    query.addQueryItem("code_challenge", challenge);
    query.addQueryItem("code_challenge_method", "S256");
    query.addQueryItem("state", m_state);
    url.setQuery(query);

    m_isAuthenticating = true;
    emit authStatusChanged();

    m_oauthTimeoutTimer = new QTimer(this);
    m_oauthTimeoutTimer->setSingleShot(true);
    m_oauthTimeoutTimer->setInterval(120000);
    connect(m_oauthTimeoutTimer, &QTimer::timeout, this, [this]() {
        if (m_isAuthenticating) {
            qWarning() << "[AuthManager] Timeout de login excedido (120s)";
            stopLocalServer();
            m_isAuthenticating = false;
            emit authStatusChanged();
            emit authFailed("Timeout esperando autorización del navegador");
        }
    });
    m_oauthTimeoutTimer->start();

    qDebug() << "[AuthManager] Abriendo navegador para login con Client ID:" << m_clientId;
    QDesktopServices::openUrl(url);
}

void AuthManager::handleNewConnection() {
    if (!m_server) return;

    while (m_server && m_server->hasPendingConnections()) {
        QTcpSocket *socket = m_server->nextPendingConnection();
        if (!socket) continue;

        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);

        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer]() {
            buffer->append(socket->readAll());
            if (buffer->size() > 8192) {
                socket->write("HTTP/1.1 413 Payload Too Large\r\nConnection: close\r\n\r\n");
                socket->flush();
                socket->disconnectFromHost();
                return;
            }

            if (!buffer->contains("\r\n\r\n")) {
                return; // Esperar a que la cabecera HTTP esté completa
            }

            QString request = QString::fromUtf8(*buffer);
            QString firstLine = request.split("\r\n").value(0);
            QStringList parts = firstLine.split(" ");
            if (parts.size() < 2 || parts.value(0) != "GET") {
                socket->write("HTTP/1.1 405 Method Not Allowed\r\nConnection: close\r\n\r\n");
                socket->flush();
                socket->disconnectFromHost();
                return;
            }

            QString path = parts.value(1);
            if (path.startsWith("/favicon.ico")) {
                socket->write("HTTP/1.1 404 Not Found\r\nConnection: close\r\n\r\n");
                socket->flush();
                socket->disconnectFromHost();
                return;
            }

            QUrl callbackUrl("http://localhost" + path);
            QUrlQuery query(callbackUrl);

            QString code = query.queryItemValue("code");
            QString error = query.queryItemValue("error");
            QString errorDesc = query.queryItemValue("error_description");
            QString state = query.queryItemValue("state");

            if (state.isEmpty() || state != m_state || m_state.isEmpty()) {
                // Solicitud no esperada o state no coincide - rechazar pero NO cancelar el login general
                socket->write("HTTP/1.1 400 Bad Request\r\nContent-Type: text/plain\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\nInvalid state or unexpected request\r\n");
                socket->flush();
                socket->disconnectFromHost();
                return;
            }

            QString responseHtml = QStringLiteral(
                "HTTP/1.1 200 OK\r\n"
                "Content-Type: text/html; charset=utf-8\r\n"
                "Cache-Control: no-store\r\n"
                "X-Content-Type-Options: nosniff\r\n"
                "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n"
                "Connection: close\r\n\r\n"
                "<!DOCTYPE html><html>"
                "<head><meta charset='utf-8'><title>%1</title>"
                "<style>body{background:#181818;color:#f0f0f0;font-family:'iA Writer Mono',monospace,sans-serif;display:flex;align-items:center;justify-content:center;height:100vh;margin:0;}"
                ".card{background:#222;padding:32px 40px;border-radius:8px;border:1px solid #333;text-align:center;box-shadow:0 8px 24px rgba(0,0,0,0.5);}"
                "h2{color:#4CAF50;margin-top:0;}p{color:#aaa;line-height:1.6;}</style></head>"
                "<body><div class='card'>"
                "<h2>%2</h2>"
                "<p>%3</p>"
                "</div></body></html>"
            ).arg(
                tr("OmaDo - Authentication").toHtmlEscaped(),
                tr("✓ Connected to OmaDo").toHtmlEscaped(),
                tr("You can now close this browser tab and return to OmaDo.").toHtmlEscaped()
            );

            if (!error.isEmpty()) {
                QString safeError = (errorDesc.isEmpty() ? error : errorDesc).toHtmlEscaped();
                responseHtml = QStringLiteral(
                    "HTTP/1.1 400 Bad Request\r\n"
                    "Content-Type: text/html; charset=utf-8\r\n"
                    "Cache-Control: no-store\r\n"
                    "X-Content-Type-Options: nosniff\r\n"
                    "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'\r\n"
                    "Connection: close\r\n\r\n"
                    "<!DOCTYPE html><html>"
                    "<head><meta charset='utf-8'><title>%1</title>"
                    "<style>body{background:#181818;color:#f0f0f0;font-family:sans-serif;display:flex;align-items:center;justify-content:center;height:100vh;margin:0;}"
                    ".card{background:#222;padding:32px;border-radius:8px;border:1px solid #ff5555;text-align:center;}"
                    "h2{color:#ff5555;}p{color:#aaa;}</style></head>"
                    "<body><div class='card'>"
                    "<h2>%2</h2>"
                    "<p>%3</p>"
                    "</div></body></html>"
                ).arg(
                    tr("OmaDo - Authentication").toHtmlEscaped(),
                    tr("✕ Authentication Error").toHtmlEscaped(),
                    safeError
                );
            }

            socket->write(responseHtml.toUtf8());
            socket->flush();
            socket->disconnectFromHost();

            quint16 port = m_server ? m_server->serverPort() : kDefaultPort;
            QString redirectUri = QStringLiteral("http://localhost:%1").arg(port);
            stopLocalServer();

            if (!code.isEmpty()) {
                qDebug() << "[AuthManager] Código de autorización recibido con éxito";
                exchangeCodeForTokens(code, redirectUri);
            } else {
                qWarning() << "[AuthManager] Error en callback de autenticación:" << error;
                m_isAuthenticating = false;
                emit authStatusChanged();
                emit authFailed(!errorDesc.isEmpty() ? errorDesc : error);
            }
        });
    }
}

void AuthManager::exchangeCodeForTokens(const QString &code, const QString &redirectUri) {
    QNetworkRequest req{QUrl(m_tokenEndpoint)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);

    QUrlQuery body;
    body.addQueryItem("client_id", m_clientId);
    body.addQueryItem("grant_type", "authorization_code");
    body.addQueryItem("code", code);
    body.addQueryItem("redirect_uri", redirectUri);
    body.addQueryItem("code_verifier", m_codeVerifier);

    QPointer<AuthManager> guard(this);
    QNetworkReply *reply = networkAccessManager()->post(req, body.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [guard, reply]() {
        reply->deleteLater();
        if (!guard) return;
        guard->m_isAuthenticating = false;

        QByteArray rawBody = reply->readAll();
        QJsonParseError parseErr;
        QJsonDocument doc = QJsonDocument::fromJson(rawBody, &parseErr);
        QJsonObject obj = (parseErr.error == QJsonParseError::NoError && doc.isObject()) ? doc.object() : QJsonObject();

        if (reply->error() != QNetworkReply::NoError) {
            QString errStr = obj.value("error_description").toString(obj.value("error").toString());
            if (errStr.isEmpty()) errStr = reply->errorString();
            qWarning() << "[AuthManager] Error al canjear tokens:" << errStr;
            emit guard->authStatusChanged();
            emit guard->authFailed(errStr);
            return;
        }

        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            qWarning() << "[AuthManager] Respuesta de tokens JSON inválida";
            emit guard->authStatusChanged();
            emit guard->authFailed(QStringLiteral("Respuesta de tokens JSON inválida"));
            return;
        }

        guard->m_accessToken = obj.value("access_token").toString();
        guard->m_refreshToken = obj.value("refresh_token").toString();
        QString tokenType = obj.value("token_type").toString();

        if (guard->m_accessToken.isEmpty() || tokenType.compare(QLatin1String("Bearer"), Qt::CaseInsensitive) != 0) {
            QString errStr = obj.value("error_description").toString(obj.value("error").toString());
            qWarning() << "[AuthManager] Token no recibido o tipo no soportado:" << errStr;
            emit guard->authStatusChanged();
            emit guard->authFailed(errStr.isEmpty() ? QStringLiteral("No se recibió access_token válido") : errStr);
            return;
        }

        int expiresIn = obj.value("expires_in").toInt(3600);
        guard->m_tokenExpiry = QDateTime::currentDateTime().addSecs(expiresIn - 60);

        auto finishAuth = [guard]() {
            if (!guard) return;
            guard->m_isAuthenticated = true;
            guard->notifyDaemonAuthChanged();
            emit guard->authStatusChanged();
            qDebug() << "[AuthManager] Tokens obtenidos. Consultando perfil de usuario...";
            guard->fetchUserProfile();
        };

        if (guard->m_keychain) {
            auto remainingWrites = std::make_shared<int>(3);
            auto onWriteDone = [remainingWrites, finishAuth](bool, const QString &) {
                (*remainingWrites)--;
                if (*remainingWrites == 0) {
                    finishAuth();
                }
            };
            guard->m_keychain->writeKey(KeychainStore::kKeyAccessToken, guard->m_accessToken, onWriteDone);
            guard->m_keychain->writeKey(KeychainStore::kKeyRefreshToken, guard->m_refreshToken, onWriteDone);
            guard->m_keychain->writeKey(KeychainStore::kKeyTokenExpiry, guard->m_tokenExpiry.toString(Qt::ISODate), onWriteDone);
        } else {
            finishAuth();
        }
    });
}

void AuthManager::fetchUserProfile() {
    if (m_accessToken.isEmpty()) return;

    QNetworkRequest req(QUrl(QString::fromLatin1(kGraphMeEndpoint)));
    req.setRawHeader("Authorization", "Bearer " + m_accessToken.toUtf8());
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);

    QPointer<AuthManager> guard(this);
    QNetworkReply *reply = networkAccessManager()->get(req);
    connect(reply, &QNetworkReply::finished, this, [guard, reply]() {
        reply->deleteLater();
        if (!guard) return;
        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "[AuthManager] No se pudo obtener el perfil de Graph:" << reply->errorString();
            emit guard->authSuccess();
            return;
        }

        QJsonObject obj = QJsonDocument::fromJson(reply->readAll()).object();
        guard->m_userName = obj.value("displayName").toString();
        guard->m_userEmail = obj.value("mail").toString();
        if (guard->m_userEmail.isEmpty()) {
            guard->m_userEmail = obj.value("userPrincipalName").toString();
        }

        if (guard->m_keychain) {
            guard->m_keychain->writeKey(KeychainStore::kKeyUserEmail, guard->m_userEmail);
            guard->m_keychain->writeKey(KeychainStore::kKeyUserName, guard->m_userName);
        }

        guard->notifyDaemonAuthChanged();
        emit guard->userChanged();
        emit guard->authSuccess();
        qDebug() << "[AuthManager] Autenticación completada exitosamente";
    });
}

void AuthManager::refreshAccessToken(std::function<void(bool success)> callback) {
    if (m_refreshToken.isEmpty()) {
        if (callback) callback(false);
        return;
    }

    if (m_isRefreshingToken) {
        if (callback) {
            m_refreshWaiters.append(callback);
        }
        return;
    }

    m_isRefreshingToken = true;
    if (callback) {
        m_refreshWaiters.append(callback);
    }

    QPointer<AuthManager> guard(this);
    auto notifyWaiters = [guard](bool success) {
        if (!guard) return;
        guard->m_isRefreshingToken = false;
        auto waiters = guard->m_refreshWaiters;
        guard->m_refreshWaiters.clear();
        for (const auto &cb : waiters) {
            if (cb) cb(success);
        }
    };

    QNetworkRequest req{QUrl(m_tokenEndpoint)};
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);

    QUrlQuery body;
    body.addQueryItem("client_id", m_clientId);
    body.addQueryItem("grant_type", "refresh_token");
    body.addQueryItem("refresh_token", m_refreshToken);

    QNetworkReply *reply = networkAccessManager()->post(req, body.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [guard, reply, notifyWaiters]() {
        reply->deleteLater();
        if (!guard) return;

        // Leer cuerpo ANTES de verificar reply->error(), porque OAuth2 RFC 6749 §5.2 devuelve HTTP 400 en invalid_grant
        QByteArray rawBody = reply->readAll();
        QJsonParseError parseErr;
        QJsonDocument doc = QJsonDocument::fromJson(rawBody, &parseErr);
        QJsonObject obj = (parseErr.error == QJsonParseError::NoError && doc.isObject()) ? doc.object() : QJsonObject();

        QString errCode = obj.value("error").toString();
        if (errCode == QLatin1String("invalid_grant") ||
            errCode == QLatin1String("interaction_required") ||
            errCode == QLatin1String("invalid_client")) {
            qWarning() << "[AuthManager] Refresh token inválido o revocado (" << errCode << "). Cerrando sesión...";
            guard->logout();
            notifyWaiters(false);
            return;
        }

        if (reply->error() != QNetworkReply::NoError) {
            qWarning() << "[AuthManager] Error refrescando token:" << reply->errorString();
            notifyWaiters(false);
            return;
        }

        if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
            qWarning() << "[AuthManager] Respuesta de refresco de tokens inválida";
            notifyWaiters(false);
            return;
        }

        QString newAccessToken = obj.value("access_token").toString();
        if (newAccessToken.isEmpty()) {
            qWarning() << "[AuthManager] No se recibió access_token en refresco:" << obj.value("error_description").toString();
            notifyWaiters(false);
            return;
        }

        guard->m_accessToken = newAccessToken;
        if (obj.contains("refresh_token")) {
            guard->m_refreshToken = obj.value("refresh_token").toString();
        }
        int expiresIn = obj.value("expires_in").toInt(3600);
        guard->m_tokenExpiry = QDateTime::currentDateTime().addSecs(expiresIn - 60);

        if (guard->m_keychain) {
            guard->m_keychain->writeKey(KeychainStore::kKeyAccessToken, guard->m_accessToken);
            guard->m_keychain->writeKey(KeychainStore::kKeyRefreshToken, guard->m_refreshToken);
            guard->m_keychain->writeKey(KeychainStore::kKeyTokenExpiry, guard->m_tokenExpiry.toString(Qt::ISODate));
        }

        qDebug() << "[AuthManager] Access token refrescado con éxito";
        notifyWaiters(true);
    });
}

void AuthManager::ensureValidToken(std::function<void(const QString &accessToken, bool success)> callback) {
    QPointer<AuthManager> guard(this);
    if (!m_isAuthenticated) {
        checkSavedCredentials([guard, callback](bool restored) {
            if (!guard) return;
            if (!restored) {
                if (callback) callback(QString(), false);
                return;
            }
            guard->ensureValidToken(callback);
        });
        return;
    }

    if (!m_accessToken.isEmpty() && m_tokenExpiry.isValid() && QDateTime::currentDateTime() < m_tokenExpiry) {
        if (callback) callback(m_accessToken, true);
        return;
    }

    refreshAccessToken([guard, callback](bool ok) {
        if (!guard) return;
        if (ok && !guard->m_accessToken.isEmpty()) {
            if (callback) callback(guard->m_accessToken, true);
        } else {
            if (callback) callback(QString(), false);
        }
    });
}

void AuthManager::clearMemorySession() {
    stopLocalServer();
    m_isAuthenticated = false;
    m_isAuthenticating = false;
    m_accessToken.fill(QChar(u'\0'));
    m_accessToken.clear();
    m_refreshToken.fill(QChar(u'\0'));
    m_refreshToken.clear();
    m_codeVerifier.fill(QChar(u'\0'));
    m_codeVerifier.clear();
    m_tokenExpiry = QDateTime();
    m_userEmail.clear();
    m_userName.clear();

    emit authStatusChanged();
    emit userChanged();
}

void AuthManager::logout() {
    clearMemorySession();

    QPointer<AuthManager> guard(this);
    if (m_keychain) {
        m_keychain->clearAll([guard]() {
            if (guard) {
                guard->notifyDaemonAuthChanged();
            }
        });
    } else {
        notifyDaemonAuthChanged();
    }

    qDebug() << "[AuthManager] Sesión cerrada";
}

void AuthManager::stopLocalServer() {
    if (m_oauthTimeoutTimer) {
        m_oauthTimeoutTimer->stop();
        m_oauthTimeoutTimer->deleteLater();
        m_oauthTimeoutTimer = nullptr;
    }
    if (m_server) {
        if (m_server->isListening()) {
            m_server->close();
        }
        m_server->deleteLater();
        m_server = nullptr;
    }
}
