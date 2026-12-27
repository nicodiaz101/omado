#include "core/Database.h"
#include "core/ThemeReader.h"
#include "core/NotificationService.h"
#include "core/ReminderService.h"
#include "core/DaemonService.h"
#include "core/KeychainStore.h"
#include "core/QrImageProvider.h"
#include "core/SettingsBridge.h"
#include "core/SyncEngine.h"
#include "core/WeatherService.h"
#include "models/LocalRepository.h"
#include "models/TaskListModel.h"
#include "models/TaskModel.h"
#include "models/TimelineModel.h"
#include "core/Translator.h"
#include "core/CliRunner.h"
#include "core/UpdateService.h"
#include <QCoreApplication>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QFontDatabase>
#include <QCommandLineParser>
#include <QCommandLineOption>
#include <QIcon>
#include <QStandardPaths>
#include <QtDBus/QDBusConnection>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusContext>
#include <QLocalSocket>
#include <QTimer>
#include <QDebug>
#include <QTextStream>
#include <QLoggingCategory>
#include <cstdio>

namespace {

void sendHyprlandIpcCommand(const QByteArray &command) {
    QString sig = qEnvironmentVariable("HYPRLAND_INSTANCE_SIGNATURE");
    if (sig.isEmpty()) return;

    QString runtimeDir = qEnvironmentVariable("XDG_RUNTIME_DIR");
    QString socketPath = !runtimeDir.isEmpty()
        ? QStringLiteral("%1/hypr/%2/.socket.sock").arg(runtimeDir, sig)
        : QStringLiteral("/tmp/hypr/%1/.socket.sock").arg(sig);

    QLocalSocket sock;
    sock.connectToServer(socketPath);
    if (sock.waitForConnected(100)) {
        sock.write(command);
        sock.flush();
        sock.waitForBytesWritten(100);
        sock.disconnectFromServer();
    }
}

} // namespace

class GuiDBusRefreshBridge : public QObject, protected QDBusContext {
    Q_OBJECT
public:
    GuiDBusRefreshBridge(TaskModel *taskModel, TaskListModel *listModel, const QString &selfService, QObject *parent = nullptr)
        : QObject(parent), m_taskModel(taskModel), m_listModel(listModel), m_selfService(selfService)
    {
        m_debounceTimer.setSingleShot(true);
        m_debounceTimer.setInterval(60);
        connect(&m_debounceTimer, &QTimer::timeout, this, [this]() {
            if (m_reloadLists && m_listModel) {
                m_listModel->loadLists();
            }
            if (m_reloadTasks && m_taskModel) {
                m_taskModel->loadTasks();
            }
            m_reloadLists = false;
            m_reloadTasks = false;
        });
    }

public slots:
    void onTasksChanged(const QString &listId, const QDBusMessage &msg) {
        Q_UNUSED(listId);
        if (!m_selfService.isEmpty() && msg.service() == m_selfService) {
            return; // Ignorar auto-eco emitido por esta misma instancia GUI
        }
        m_reloadTasks = true;
        m_reloadLists = true;
        m_debounceTimer.start();
    }

    void onTodayTasksChanged(const QDBusMessage &msg) {
        if (!m_selfService.isEmpty() && msg.service() == m_selfService) {
            return; // Ignorar auto-eco emitido por esta misma instancia GUI
        }
        m_reloadTasks = true;
        m_debounceTimer.start();
    }

private:
    TaskModel *m_taskModel = nullptr;
    TaskListModel *m_listModel = nullptr;
    QString m_selfService;
    QTimer m_debounceTimer;
    bool m_reloadTasks = false;
    bool m_reloadLists = false;
};

int main(int argc, char *argv[])
{
    QLoggingCategory::setFilterRules(QStringLiteral("qt.qpa.services.warning=false\nqt.svg.warning=false"));

    bool isDaemon = false;
    bool isQuickAdd = false;
    bool isSnooze = false;
    QString snoozeTaskId;
    QString quickAddInitialText;
    QStringList cliArgs;

    for (int i = 1; i < argc; ++i) {
        QString arg = QString::fromUtf8(argv[i]);
        if (arg == "--daemon" || arg == "-d") {
            isDaemon = true;
        } else if (arg == "--snooze") {
            isSnooze = true;
            if (i + 1 < argc) {
                snoozeTaskId = QString::fromUtf8(argv[i + 1]).trimmed();
            }
            if (!ReminderService::isSafeTaskId(snoozeTaskId)) {
                QTextStream(stderr) << "Uso: omado --snooze <task-id>" << Qt::endl;
                return 1;
            }
            break;
        } else if (arg == "--quick-add" || arg == "-q" || arg == "--quick" || arg == "quick-add" || arg == "quickadd") {
            isQuickAdd = true;
            QStringList textParts;
            for (int j = i + 1; j < argc; ++j) {
                textParts.append(QString::fromUtf8(argv[j]));
            }
            quickAddInitialText = textParts.join(QLatin1Char(' '));
            break;
        } else if (arg == "quick") {
            isQuickAdd = true;
            int next = i + 1;
            if (next < argc && QString::fromUtf8(argv[next]).compare("add", Qt::CaseInsensitive) == 0) {
                next++;
            }
            QStringList textParts;
            for (int j = next; j < argc; ++j) {
                textParts.append(QString::fromUtf8(argv[j]));
            }
            quickAddInitialText = textParts.join(QLatin1Char(' '));
            break;
        } else if (arg == "--version" || arg == "-v") {
            QTextStream(stdout) << "OmaDo v3.0.0 (Omarchy 4.5)" << Qt::endl;
            return 0;
        } else if (arg == "--help" || arg == "-h") {
            QTextStream(stdout) << "Uso: omado [opciones] [comando]\n\n"
                                << "Opciones:\n"
                                << "  -d, --daemon                  Ejecutar como daemon en segundo plano\n"
                                << "  -q, --quick-add, quick [add]  Abrir ventana flotante de creación rápida\n"
                                << "  --snooze <task-id>            Abrir ventana flotante de aplazo personalizado\n"
                                << "  -v, --version                 Mostrar versión\n"
                                << "  -h, --help                    Mostrar esta ayuda\n\n"
                                << "Comandos CLI:\n"
                                << "  add \"<texto>\" [--today|--my-day]   Crear tarea con lenguaje natural\n"
                                << "  list [--today|--overdue] [--json]  Listar tareas o listas\n"
                                << "  done <task-id>                     Marcar tarea como completada\n"
                                << "  reschedule <task-id>               Reprogramar tarea para Mi Día\n"
                                << "  sync                               Solicitar sincronización al daemon\n"
                                << "  mcp                                Ejecutar servidor MCP local sobre stdio\n"
                                << "  skill install                      Instalar SKILL.md y configurar mcp_config.json\n"
                                << "  update [--check|--status|--apply] [--json] [--confirm-major]\n"
                                << "                                     Comprobar o aplicar actualizaciones firmadas\n";
            return 0;
        } else if (!arg.startsWith("-")) {
            // Comandos CLI (add, list, done, reschedule)
            for (int j = i; j < argc; ++j) {
                cliArgs.append(QString::fromUtf8(argv[j]));
            }
            break;
        }
    }

    if (!cliArgs.isEmpty()) {
        if (cliArgs.first().compare(QLatin1String("mcp"), Qt::CaseInsensitive) == 0) {
            // Garantizar stdout 100% JSON-RPC puro redirigiendo logs Qt a stderr
            qInstallMessageHandler([](QtMsgType, const QMessageLogContext &, const QString &msg) {
                const QByteArray utf8 = msg.toUtf8();
                std::fwrite(utf8.constData(), 1, static_cast<size_t>(utf8.size()), stderr);
                std::fputc('\n', stderr);
                std::fflush(stderr);
            });
        }
        QCoreApplication app(argc, argv);
        app.setOrganizationName("omacom-io");
        app.setApplicationName("OmaDo");
        app.setApplicationVersion("3.0.0");

        Database db;
        if (!db.initialize()) {
            return 1;
        }
        LocalRepository repo;
        UpdateService updater;
        return CliRunner::run(cliArgs, &repo, &updater);
    }

    if (isDaemon) {
        QCoreApplication app(argc, argv);
        app.setOrganizationName("omacom-io");
        app.setApplicationName("OmaDo");
        app.setApplicationVersion("3.0.0");

        // Instalar traductor en vivo para notificaciones localizadas desde el daemon
        Translator daemonTranslator(nullptr, &app);
        app.installTranslator(&daemonTranslator);

        Database db;
        if (!db.initialize()) {
            qWarning() << "[Daemon] No se pudo inicializar la base de datos";
            return 1;
        }

        LocalRepository repo;
        NotificationService notifier;
        ReminderService reminderService(&repo, &notifier);
        reminderService.start();

        KeychainStore keychain;
        QString pendingPriv;
        if (!QStandardPaths::isTestModeEnabled()) {
            keychain.purgeLegacyMicrosoftCredentials();
            pendingPriv = db.takePendingIdentityPrivKeyBase64Url();
        }
        SyncEngine syncEngine(&repo, true);
        syncEngine.setKeychainStore(&keychain);

        DaemonService daemonService(&repo);
        daemonService.setSyncEngine(&syncEngine);
        UpdateService updateService(&syncEngine);
        updateService.setRepository(&repo);
        daemonService.setUpdateService(&updateService);
        QObject::connect(&reminderService, &ReminderService::reminderActionProcessed,
                         &daemonService, [&daemonService, &syncEngine](const QString &taskId, const QString &actionKey) {
            Q_UNUSED(taskId);
            Q_UNUSED(actionKey);
            emit daemonService.TodayTasksChanged();
            emit daemonService.TasksChanged(QString());
            syncEngine.notifyLocalDataChanged();
        });
        // Solo mutaciones locales reales disparan sincronización (nunca TasksChanged emitido tras syncFinished)
        QObject::connect(&daemonService, &DaemonService::LocalDataChanged, &syncEngine, [&syncEngine]() {
            syncEngine.notifyLocalDataChanged();
        });
        QObject::connect(&daemonService, &DaemonService::SyncRequested, &syncEngine, &SyncEngine::syncNow);
        QObject::connect(&daemonService, &DaemonService::SyncScheduled, &syncEngine, &SyncEngine::scheduleSync);
        QObject::connect(&daemonService, &DaemonService::ReloadMeshRequested, &syncEngine, &SyncEngine::reloadCredentialsFromStore);
        QObject::connect(&daemonService, &DaemonService::SyncWithPeerRequested, &syncEngine,
                         [&syncEngine](const QString &ip, quint16 port, const QString &expectedPeerId) {
            syncEngine.syncWithPeer(ip, port, expectedPeerId);
        });
        QObject::connect(&syncEngine, &SyncEngine::syncStarted, &daemonService, &DaemonService::SyncStarted);
        QObject::connect(&syncEngine, &SyncEngine::syncFinished, &daemonService, [&daemonService](bool success, const QString &message) {
            emit daemonService.SyncFinished(success, message);
            emit daemonService.TodayTasksChanged();
            emit daemonService.TasksChanged(QString());
        });

        if (!daemonService.registerService()) {
            qWarning() << "[Daemon] No se pudo registrar el servicio D-Bus";
            return 1;
        }

        syncEngine.initializeMesh(pendingPriv, SyncEngine::kDefaultMeshPort, true);
        updateService.startPeriodicChecks(60'000, 43'200'000);
        qDebug() << "[Daemon] OmaDo daemon iniciado correctamente";
        return app.exec();
    }

    // Modo GUI
    QGuiApplication app(argc, argv);
    app.setOrganizationName("omacom-io");
    app.setApplicationName("OmaDo");
    app.setApplicationVersion("3.0.0");
    app.setDesktopFileName(QStringLiteral("omado"));
    QIcon appIcon = QIcon::fromTheme(QStringLiteral("omado"), QIcon(QStringLiteral(":/OmaDo/icons/omado.svg")));
    if (appIcon.isNull()) {
        appIcon = QIcon(QStringLiteral(":/qt/qml/OmaDo/icons/omado.svg"));
    }
    app.setWindowIcon(appIcon);

    // Cargar fuentes
    int fontId = QFontDatabase::addApplicationFont(":/qt/qml/OmaDo/fonts/iAWriterMono-Regular.ttf");
    if (fontId == -1) {
        fontId = QFontDatabase::addApplicationFont(":/OmaDo/fonts/iAWriterMono-Regular.ttf"); // fallback Qt < 6.5
        if (fontId == -1) {
            qWarning() << "No se pudo cargar iAWriterMono-Regular.ttf";
        }
    }
    int boldFontId = QFontDatabase::addApplicationFont(":/qt/qml/OmaDo/fonts/iAWriterMono-Bold.ttf");
    if (boldFontId == -1) {
        boldFontId = QFontDatabase::addApplicationFont(":/OmaDo/fonts/iAWriterMono-Bold.ttf"); // fallback Qt < 6.5
        if (boldFontId == -1) {
            qWarning() << "No se pudo cargar iAWriterMono-Bold.ttf";
        }
    }

    Database *db = new Database(&app);
    if (!db->initialize()) {
        qWarning() << "No se pudo inicializar la base de datos";
        return 1;
    }
    QString pendingPriv;
    KeychainStore *keychain = nullptr;
    if (!QStandardPaths::isTestModeEnabled()) {
        pendingPriv = db->takePendingIdentityPrivKeyBase64Url();
        keychain = new KeychainStore(&app);
    }

    LocalRepository *repo = new LocalRepository(&app);

    SyncEngine *syncEngine = new SyncEngine(repo, false, &app);
    if (keychain) {
        syncEngine->setKeychainStore(keychain);
    }

    WeatherService *weatherService = new WeatherService(repo, &app);
    SettingsBridge *settingsBridge = new SettingsBridge(repo, &app);
    TimelineModel *timelineModel = new TimelineModel(repo, &app);
    timelineModel->setWeatherService(weatherService);

    TaskListModel *listModel = new TaskListModel(repo, syncEngine, &app);
    TaskModel *taskModel = new TaskModel(repo, syncEngine, &app);

    QTimer *timelineDebounce = new QTimer(&app);
    timelineDebounce->setSingleShot(true);
    timelineDebounce->setInterval(60);
    QObject::connect(timelineDebounce, &QTimer::timeout, timelineModel, &TimelineModel::reload);
    auto scheduleTimelineReload = [timelineDebounce]() {
        if (!timelineDebounce->isActive()) {
            timelineDebounce->start();
        }
    };

    QObject::connect(listModel, &QAbstractItemModel::modelReset, taskModel, &TaskModel::refreshCachedLists);
    QObject::connect(listModel, &QAbstractItemModel::rowsInserted, taskModel, &TaskModel::refreshCachedLists);
    QObject::connect(listModel, &QAbstractItemModel::rowsRemoved, taskModel, &TaskModel::refreshCachedLists);
    QObject::connect(listModel, &QAbstractItemModel::dataChanged, taskModel, &TaskModel::refreshCachedLists);
    QObject::connect(taskModel, &TaskModel::listCreated, listModel, &TaskListModel::loadLists);

    QObject::connect(taskModel, &QAbstractItemModel::modelReset, timelineDebounce, scheduleTimelineReload);
    QObject::connect(taskModel, &QAbstractItemModel::rowsInserted, timelineDebounce, scheduleTimelineReload);
    QObject::connect(taskModel, &QAbstractItemModel::rowsRemoved, timelineDebounce, scheduleTimelineReload);
    QObject::connect(taskModel, &QAbstractItemModel::dataChanged, timelineDebounce, scheduleTimelineReload);
    QObject::connect(taskModel, &TaskModel::taskPersisted, timelineDebounce, scheduleTimelineReload);
    QObject::connect(taskModel, &TaskModel::snoozeSaved, timelineDebounce, scheduleTimelineReload);

    QObject::connect(syncEngine, &SyncEngine::syncFinished, listModel, [listModel, taskModel, timelineDebounce](bool ok, const QString &) {
        if (ok) {
            listModel->loadLists();
            taskModel->loadTasks();
            timelineDebounce->start();
        }
    });

    // Escuchar cambios D-Bus externos (daemon, CLI, quick-add, omado.panel) ignorando auto-eco de esta ventana GUI
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (bus.isConnected()) {
        auto *dbusBridge = new GuiDBusRefreshBridge(taskModel, listModel, bus.baseService(), &app);
        bus.connect(
            QString(),
            QStringLiteral("/io/omarchy/OmaDo"),
            QStringLiteral("io.omarchy.OmaDo"),
            QStringLiteral("TodayTasksChanged"),
            dbusBridge,
            SLOT(onTodayTasksChanged(QDBusMessage))
        );
        bus.connect(
            QString(),
            QStringLiteral("/io/omarchy/OmaDo"),
            QStringLiteral("io.omarchy.OmaDo"),
            QStringLiteral("TasksChanged"),
            dbusBridge,
            SLOT(onTasksChanged(QString,QDBusMessage))
        );
        bus.connect(
            QString(),
            QStringLiteral("/io/omarchy/OmaDo"),
            QStringLiteral("io.omarchy.OmaDo"),
            QStringLiteral("SettingChanged"),
            weatherService,
            SLOT(reloadSettings())
        );
    }

    qmlRegisterSingletonInstance("OmaDo.Models", 1, 0, "TaskListModel", listModel);
    qmlRegisterSingletonInstance("OmaDo.Models", 1, 0, "TaskModel", taskModel);
    qmlRegisterSingletonInstance("OmaDo.Models", 1, 0, "TimelineModel", timelineModel);
    qmlRegisterSingletonInstance("OmaDo.Sync", 1, 0, "SyncEngine", syncEngine);
    qmlRegisterSingletonInstance("OmaDo.Weather", 1, 0, "Weather", weatherService);
    qmlRegisterSingletonInstance("OmaDo.Settings", 1, 0, "Settings", settingsBridge);

    UpdateService *updateService = new UpdateService(syncEngine, &app);
    updateService->setRepository(repo);
    qmlRegisterSingletonInstance("OmaDo.Updater", 1, 0, "Updater", updateService);
    if (!isQuickAdd && !isSnooze) {
        updateService->startPeriodicChecks(15'000, 43'200'000);
        syncEngine->initializeMesh(pendingPriv, SyncEngine::kDefaultMeshPort, false);
        weatherService->start();
        settingsBridge->reload();
        timelineModel->reload();
    }

    ThemeReader *themeReader = new ThemeReader(&app);
    qmlRegisterSingletonInstance("OmaDo.Theme", 1, 0, "Theme", themeReader);

    QQmlApplicationEngine engine;
    engine.addImportPath(":/");
    engine.addImportPath(":/qt/qml");

    auto *qrProvider = new QrImageProvider(themeReader);
    auto applyQrThemeColors = [themeReader, qrProvider]() {
        const QColor fg = themeReader->foreground();
        const QColor bg = themeReader->background();
        // Los lectores QR requieren módulos oscuros sobre fondo claro para escanear de forma confiable
        if (fg.lightness() > bg.lightness()) {
            qrProvider->setColors(bg, fg);
        } else {
            qrProvider->setColors(fg, themeReader->surface());
        }
    };
    applyQrThemeColors();
    engine.addImageProvider(QStringLiteral("meshqr"), qrProvider);
    syncEngine->setQrImageProvider(qrProvider);
    QObject::connect(&engine, &QObject::destroyed, syncEngine, [syncEngine]() {
        syncEngine->setQrImageProvider(nullptr);
    });
    QObject::connect(themeReader, &ThemeReader::themeChanged, &engine, applyQrThemeColors);

    // Instalar traductor multilenguaje con observación en vivo de Omarchy
    Translator *translator = new Translator(&engine, &app);
    app.installTranslator(translator);

    QObject::connect(
        &engine,
        &QQmlApplicationEngine::objectCreationFailed,
        &app,
        []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);
    
    if (isSnooze) {
        QVariantMap initialProps;
        initialProps.insert(QStringLiteral("taskId"), snoozeTaskId);
        engine.setInitialProperties(initialProps);

        if (qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE")) {
            sendHyprlandIpcCommand(QByteArrayLiteral("eval if o and o.window then o.window({ title = \"OmaDo Snooze\" }, { float = true, center = true, pin = true }) end"));
        }

        engine.loadFromModule("OmaDo", "SnoozeWindow");
    } else if (isQuickAdd) {
        if (!quickAddInitialText.isEmpty()) {
            QVariantMap initialProps;
            initialProps.insert(QStringLiteral("initialText"), quickAddInitialText);
            engine.setInitialProperties(initialProps);
        }

        // Si se ejecuta bajo Hyprland (Omarchy), asegurar que la ventana flote dinámicamente vía IPC nativo (sin QProcess)
        if (qEnvironmentVariableIsSet("HYPRLAND_INSTANCE_SIGNATURE")) {
            sendHyprlandIpcCommand(QByteArrayLiteral("eval if o and o.window then o.window({ title = \"OmaDo Quick Add\" }, { float = true, center = true, pin = true }) end"));
        }

        engine.loadFromModule("OmaDo", "QuickAddWindow");
    } else {
        engine.loadFromModule("OmaDo", "Main");
    }

    return app.exec();
}

#include "main.moc"
