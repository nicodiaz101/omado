#include "Translator.h"
#include <QQmlEngine>
#include <QFile>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QDebug>

Translator::Translator(QQmlEngine *engine, QObject *parent)
    : QTranslator(parent)
    , m_engine(engine)
{
    QString configHome = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (configHome.trimmed().isEmpty()) {
        configHome = QDir::homePath() + QStringLiteral("/.config");
    }
    QString configDir = configHome + QStringLiteral("/omarchy");
    m_configPath = configDir + QStringLiteral("/language");

    // Observar directorio o archivo de configuración
    if (QFile::exists(m_configPath)) {
        m_watcher.addPath(m_configPath);
    } else {
        if (QDir(configDir).exists()) {
            m_watcher.addPath(configDir);
        }
    }

    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, &Translator::onConfigFileChanged);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, &Translator::onConfigFileChanged);

    // Cargar idioma inicial (sin emitir señales desde el constructor — REGLA 12)
    QString initialLang = detectSystemLanguage();
    applyLanguage(initialLang, false);
}

Translator::~Translator() = default;

void Translator::setCustomLanguageFilePath(const QString &path) {
    if (!m_watcher.files().isEmpty()) {
        m_watcher.removePaths(m_watcher.files());
    }
    if (!m_watcher.directories().isEmpty()) {
        m_watcher.removePaths(m_watcher.directories());
    }

    m_configPath = path;
    if (QFile::exists(m_configPath)) {
        m_watcher.addPath(m_configPath);
    } else {
        QFileInfo fi(path);
        if (fi.dir().exists()) {
            m_watcher.addPath(fi.dir().absolutePath());
        }
    }

    QString lang = detectSystemLanguage();
    loadLanguage(lang);
}

QString Translator::detectSystemLanguage() const {
    if (QFile::exists(m_configPath)) {
        QFile file(m_configPath);
        if (file.open(QIODevice::ReadOnly | QIODevice::Text)) {
            QString content = QString::fromUtf8(file.readAll()).trimmed();
            if (!content.isEmpty()) {
                content.replace(QLatin1Char('_'), QLatin1Char('-'));
                return content;
            }
        }
    }

    // Fallback: locale del sistema normalizado (ej: "pt_BR" -> "pt-BR", "fr_FR" -> "fr-FR")
    QString sysLocale = QLocale::system().name().trimmed();
    if (!sysLocale.isEmpty() && sysLocale != QLatin1String("C") && sysLocale != QLatin1String("POSIX")) {
        sysLocale.replace(QLatin1Char('_'), QLatin1Char('-'));
        return sysLocale;
    }
    return QStringLiteral("en");
}

void Translator::onConfigFileChanged(const QString &path) {
    Q_UNUSED(path);
    // Si el archivo fue recreado, asegurarnos de volver a vigilarlo
    if (QFile::exists(m_configPath) && !m_watcher.files().contains(m_configPath)) {
        m_watcher.addPath(m_configPath);
    }

    QString newLang = detectSystemLanguage();
    if (newLang != m_currentLanguage) {
        loadLanguage(newLang);
    }
}

void Translator::loadLanguage(const QString &langCode) {
    applyLanguage(langCode, true);
}

void Translator::applyLanguage(const QString &langCode, bool emitSignals) {
    QString normalized = langCode.trimmed();
    normalized.replace(QLatin1Char('_'), QLatin1Char('-'));
    if (normalized.isEmpty()) {
        normalized = QStringLiteral("en");
    }

    m_currentLanguage = normalized;
    m_translations.clear();
    m_plurals.clear();

    loadTranslationsFromJson(normalized);

    QLocale::setDefault(QLocale(QString(normalized).replace(QLatin1Char('-'), QLatin1Char('_'))));

    if (m_engine) {
        m_engine->retranslate();
    }
    if (emitSignals) {
        emit languageChanged(m_currentLanguage);
    }
}

void Translator::loadTranslationsFromJson(const QString &langCode) {
    // Normalizar y construir cadena de fallback: exacto (ej. "pt-BR"), base ("pt"), luego "en"
    QString normalized = langCode.trimmed();
    normalized.replace(QLatin1Char('_'), QLatin1Char('-'));

    QStringList candidates;
    if (!normalized.isEmpty()) {
        candidates.append(normalized);
        if (normalized.contains(QLatin1Char('-'))) {
            QString base = normalized.split(QLatin1Char('-')).first();
            if (!base.isEmpty() && !candidates.contains(base)) {
                candidates.append(base);
            }
        }
    }
    if (!candidates.contains(QStringLiteral("en"))) {
        candidates.append(QStringLiteral("en"));
    }

    for (const QString &code : candidates) {
        QStringList pathsToTry = {
            QStringLiteral(":/qt/qml/OmaDo/i18n/src/i18n/") + code + QStringLiteral(".json"),
            QStringLiteral(":/qt/qml/OmaDo/i18n/") + code + QStringLiteral(".json"),
            QStringLiteral(":/OmaDo/src/i18n/") + code + QStringLiteral(".json"),
            QStringLiteral(":/OmaDo/i18n/") + code + QStringLiteral(".json")
        };
        for (const QString &resPath : pathsToTry) {
            QFile file(resPath);
            if (file.open(QIODevice::ReadOnly)) {
                QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
                if (doc.isObject()) {
                    QJsonObject obj = doc.object();
                    for (auto it = obj.begin(); it != obj.end(); ++it) {
                        if (it.value().isObject()) {
                            if (!m_plurals.contains(it.key())) {
                                QJsonObject pObj = it.value().toObject();
                                m_plurals.insert(it.key(), {pObj.value(QStringLiteral("one")).toString(), pObj.value(QStringLiteral("other")).toString()});
                            }
                        } else if (!m_translations.contains(it.key())) {
                            m_translations.insert(it.key(), it.value().toString());
                        }
                    }
                    break;
                }
            }
        }
    }
}

QString Translator::translate(const char *context, const char *sourceText,
                             const char *disambiguation, int n) const {
    Q_UNUSED(context);
    Q_UNUSED(disambiguation);

    QString key = QString::fromUtf8(sourceText);
    if (n >= 0 && m_plurals.contains(key)) {
        const auto &pair = m_plurals.value(key);
        return (n == 1 && !pair.first.isEmpty()) ? pair.first : pair.second;
    }
    if (m_translations.contains(key)) {
        return m_translations.value(key);
    }

    return QString();
}

bool Translator::isEmpty() const {
    return m_translations.isEmpty() && m_plurals.isEmpty();
}
