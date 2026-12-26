#include "CliRunner.h"
#include "DaemonService.h"
#include "McpServer.h"
#include "UpdateService.h"
#include "models/LocalRepository.h"
#include "TaskInputParser.h"
#include <QTextStream>
#include <QCoreApplication>
#include <QEventLoop>
#include <QTimer>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QStandardPaths>
#include <QtDBus/QDBusInterface>
#include <QtDBus/QDBusReply>
#include <iostream>
#include <memory>

int CliRunner::run(const QStringList &args, LocalRepository *repo, UpdateService *updater) {
    if (args.isEmpty() || !repo) {
        return 1;
    }

    QString subCmd = args.at(0).toLower();
    bool useDBus = false;
    std::unique_ptr<QDBusInterface> daemonIface;

    if (!QStandardPaths::isTestModeEnabled()) {
        daemonIface = std::make_unique<QDBusInterface>(
            QStringLiteral("io.omarchy.OmaDo"),
            QStringLiteral("/io/omarchy/OmaDo"),
            QStringLiteral("io.omarchy.OmaDo"),
            QDBusConnection::sessionBus()
        );
        useDBus = daemonIface->isValid();
    }

    if (subCmd == QLatin1String("add")) {
        if (args.count() < 2) {
            std::cerr << "Uso: omado add \"<texto natural>\" [--today|--my-day]" << std::endl;
            return 1;
        }

        bool addToMyDay = false;
        QStringList textParts;
        for (int i = 1; i < args.count(); ++i) {
            if (args.at(i) == QLatin1String("--today") || args.at(i) == QLatin1String("--my-day")) {
                addToMyDay = true;
            } else {
                textParts.append(args.at(i));
            }
        }

        QString rawInput = textParts.join(QLatin1Char(' '));
        QString taskId;

        if (useDBus) {
            QDBusReply<QString> reply = daemonIface->call(QStringLiteral("CreateTaskFromNaturalText"), rawInput, addToMyDay);
            if (reply.isValid()) {
                taskId = reply.value();
            }
        }
        if (taskId.isEmpty()) {
            DaemonService daemon(repo);
            taskId = daemon.CreateTaskFromNaturalText(rawInput, addToMyDay);
        }

        if (!taskId.isEmpty()) {
            std::cout << "Tarea creada [" << taskId.toStdString() << "]" << std::endl;
            return 0;
        } else {
            std::cerr << "Error al crear la tarea" << std::endl;
            return 1;
        }
    } else if (subCmd == QLatin1String("list")) {
        bool jsonOutput = args.contains(QLatin1String("--json"));
        bool todayOnly = args.contains(QLatin1String("--today"));
        bool overdueOnly = args.contains(QLatin1String("--overdue"));

        if (overdueOnly) {
            QString jsonStr;
            if (useDBus) {
                QDBusReply<QString> reply = daemonIface->call(QStringLiteral("GetOverdueTasks"));
                if (reply.isValid()) {
                    jsonStr = reply.value();
                }
            }
            if (jsonStr.isEmpty()) {
                DaemonService daemon(repo);
                jsonStr = daemon.GetOverdueTasks();
            }

            if (jsonOutput) {
                std::cout << jsonStr.toStdString() << std::endl;
            } else {
                QJsonDocument doc = QJsonDocument::fromJson(jsonStr.toUtf8());
                QJsonArray arr = doc.array();
                if (arr.isEmpty()) {
                    std::cout << "No hay tareas vencidas." << std::endl;
                } else {
                    for (const auto &val : arr) {
                        QJsonObject o = val.toObject();
                        std::cout << "[!] "
                                  << o.value("title").toString().toStdString()
                                  << " (" << o.value("id").toString().toStdString() << ")"
                                  << std::endl;
                    }
                }
            }
            return 0;
        } else if (todayOnly) {
            QString jsonStr;
            if (useDBus) {
                QDBusReply<QString> reply = daemonIface->call(QStringLiteral("GetTasksForToday"));
                if (reply.isValid()) {
                    jsonStr = reply.value();
                }
            }
            if (jsonStr.isEmpty()) {
                DaemonService daemon(repo);
                jsonStr = daemon.GetTasksForToday();
            }

            if (jsonOutput) {
                std::cout << jsonStr.toStdString() << std::endl;
            } else {
                QJsonDocument doc = QJsonDocument::fromJson(jsonStr.toUtf8());
                QJsonArray arr = doc.array();
                if (arr.isEmpty()) {
                    std::cout << "No hay tareas para hoy." << std::endl;
                } else {
                    for (const auto &val : arr) {
                        QJsonObject o = val.toObject();
                        std::cout << (o.value("isCompleted").toBool() ? "[✓] " : "[ ] ")
                                  << o.value("title").toString().toStdString()
                                  << " (" << o.value("id").toString().toStdString() << ")"
                                  << std::endl;
                    }
                }
            }
            return 0;
        } else {
            DaemonService daemon(repo);
            auto lists = daemon.GetLists();
            if (jsonOutput) {
                QJsonArray arr;
                for (const auto &l : lists) {
                    QJsonObject o;
                    o["id"] = l.id;
                    o["displayName"] = l.displayName;
                    arr.append(o);
                }
                std::cout << QJsonDocument(arr).toJson(QJsonDocument::Compact).toStdString() << std::endl;
            } else {
                for (const auto &l : lists) {
                    std::cout << "• " << l.displayName.toStdString() << " [" << l.id.toStdString() << "]" << std::endl;
                }
            }
            return 0;
        }
    } else if (subCmd == QLatin1String("done")) {
        if (args.count() < 2) {
            std::cerr << "Uso: omado done <task-id>" << std::endl;
            return 1;
        }
        QString taskId = args.at(1);
        bool ok = false;
        bool handledViaDBus = false;
        if (useDBus) {
            QDBusReply<bool> reply = daemonIface->call(QStringLiteral("ToggleTask"), taskId, true);
            if (reply.isValid()) {
                ok = reply.value();
                handledViaDBus = true;
            }
        }
        if (!handledViaDBus) {
            DaemonService daemon(repo);
            ok = daemon.ToggleTask(taskId, true);
        }

        if (ok) {
            std::cout << "Tarea completada: " << taskId.toStdString() << std::endl;
            return 0;
        } else {
            std::cerr << "Error completando tarea: " << taskId.toStdString() << std::endl;
            return 1;
        }
    } else if (subCmd == QLatin1String("reschedule")) {
        if (args.count() < 2) {
            std::cerr << "Uso: omado reschedule <task-id>" << std::endl;
            return 1;
        }
        QString taskId = args.at(1);
        bool ok = false;
        bool handledViaDBus = false;
        if (useDBus) {
            QDBusReply<bool> reply = daemonIface->call(QStringLiteral("RescheduleTaskForMyDay"), taskId);
            if (reply.isValid()) {
                ok = reply.value();
                handledViaDBus = true;
            }
        }
        if (!handledViaDBus) {
            DaemonService daemon(repo);
            ok = daemon.RescheduleTaskForMyDay(taskId);
        }

        if (ok) {
            std::cout << "Tarea reprogramada para Mi Día: " << taskId.toStdString() << std::endl;
            return 0;
        } else {
            std::cerr << "Error reprogramando tarea: " << taskId.toStdString() << std::endl;
            return 1;
        }
    } else if (subCmd == QLatin1String("sync")) {
        if (useDBus) {
            daemonIface->call(QDBus::NoBlock, QStringLiteral("RequestSync"));
            std::cout << "Sincronización solicitada al daemon de OmaDo." << std::endl;
            return 0;
        }
        if (QStandardPaths::isTestModeEnabled()) {
            std::cout << "Sincronización solicitada (modo test)." << std::endl;
            return 0;
        }
        std::cerr << "Daemon de OmaDo no disponible. Inicia 'omado --daemon' primero." << std::endl;
        return 1;
    } else if (subCmd == QLatin1String("update")) {
        const bool jsonOutput = args.contains(QLatin1String("--json"));
        const bool checkOnly = args.contains(QLatin1String("--check"));
        const bool statusOnly = args.contains(QLatin1String("--status"));
        const bool confirmMajor = args.contains(QLatin1String("--confirm-major"));

        if (statusOnly) {
            QString statusStr;
            if (useDBus) {
                QDBusReply<QString> reply = daemonIface->call(QStringLiteral("GetUpdateStatus"));
                if (reply.isValid()) {
                    statusStr = reply.value();
                }
            }
            if (statusStr.isEmpty()) {
                UpdateService localUpdater;
                UpdateService *active = updater ? updater : &localUpdater;
                statusStr = active->statusJson();
            }
            if (jsonOutput) {
                std::cout << statusStr.toStdString() << std::endl;
            } else {
                const QJsonObject obj = QJsonDocument::fromJson(statusStr.toUtf8()).object();
                std::cout << "OmaDo v" << obj.value("currentVersion").toString().toStdString()
                          << " [" << obj.value("state").toString().toStdString() << "]";
                if (obj.value("updateAvailable").toBool()) {
                    std::cout << " -> v" << obj.value("latestVersion").toString().toStdString();
                }
                std::cout << std::endl;
            }
            return 0;
        }

        // En modo test sin UpdateService inyectado, no tocar la red externa
        if (QStandardPaths::isTestModeEnabled() && !updater) {
            UpdateService localUpdater;
            if (jsonOutput) {
                std::cout << localUpdater.statusJson().toStdString() << std::endl;
            } else {
                std::cout << "OmaDo v" << localUpdater.currentVersion().toStdString() << " (modo test)." << std::endl;
            }
            return 0;
        }

        std::unique_ptr<UpdateService> ownedUpdater;
        UpdateService *active = updater;
        if (!active) {
            ownedUpdater = std::make_unique<UpdateService>();
            active = ownedUpdater.get();
        }

        QEventLoop loop;
        QTimer timeout;
        timeout.setSingleShot(true);
        timeout.setInterval(20000);
        bool checkDone = false;
        QString checkErr;

        QObject::connect(&timeout, &QTimer::timeout, &loop, &QEventLoop::quit);
        QObject::connect(active, &UpdateService::checkCompleted, &loop,
                         [&](bool, const QString &, const QString &err) {
            checkDone = true;
            checkErr = err;
            loop.quit();
        });
        timeout.start();
        active->checkForUpdates(true);
        if (!checkDone) {
            loop.exec();
        }
        timeout.stop();

        if (!checkDone) {
            checkErr = QStringLiteral("Tiempo de espera agotado al comprobar actualizaciones.");
        }

        if (checkOnly) {
            if (jsonOutput) {
                std::cout << active->statusJson().toStdString() << std::endl;
            } else if (!checkErr.isEmpty()) {
                std::cerr << "Error: " << checkErr.toStdString() << std::endl;
                return 1;
            } else if (active->updateAvailable()) {
                std::cout << "Actualización disponible: v"
                          << active->currentVersion().toStdString()
                          << " -> v"
                          << active->latestVersion().toStdString()
                          << std::endl;
                if (active->requiresMajorConfirmation()) {
                    std::cout << "Nota: salto de versión mayor; requiere --confirm-major para aplicar desde CLI." << std::endl;
                }
            } else {
                std::cout << "OmaDo v" << active->currentVersion().toStdString() << " está al día." << std::endl;
            }
            return checkErr.isEmpty() ? 0 : 1;
        }

        if (!checkErr.isEmpty()) {
            if (jsonOutput) {
                std::cout << active->statusJson().toStdString() << std::endl;
            } else {
                std::cerr << "Error: " << checkErr.toStdString() << std::endl;
            }
            return 1;
        }

        if (!active->updateAvailable()) {
            if (jsonOutput) {
                std::cout << active->statusJson().toStdString() << std::endl;
            } else {
                std::cout << "OmaDo v" << active->currentVersion().toStdString() << " está al día." << std::endl;
            }
            return 0;
        }

        if (active->requiresMajorConfirmation() && !confirmMajor) {
            if (jsonOutput) {
                std::cout << active->statusJson().toStdString() << std::endl;
            } else {
                std::cerr << "Actualización mayor disponible (v"
                          << active->currentVersion().toStdString()
                          << " -> v"
                          << active->latestVersion().toStdString()
                          << "). Revisa las notas de versión y vuelve a ejecutar con --confirm-major."
                          << std::endl;
                if (!active->releaseNotesUrl().isEmpty()) {
                    std::cerr << "Notas: " << active->releaseNotesUrl().toStdString() << std::endl;
                }
            }
            return 2;
        }

        bool applyOk = false;
        bool applyDone = false;
        QString applyErr;
        QEventLoop applyLoop;
        QTimer applyTimeout;
        applyTimeout.setSingleShot(true);
        applyTimeout.setInterval(180000);
        QObject::connect(&applyTimeout, &QTimer::timeout, &applyLoop, &QEventLoop::quit);
        QObject::connect(active, &UpdateService::applyFinished, &applyLoop,
                         [&](bool ok, const QString &err) {
            applyDone = true;
            applyOk = ok;
            applyErr = err;
            applyLoop.quit();
        });
        applyTimeout.start();
        active->downloadAndApply();
        if (!applyDone) {
            applyLoop.exec();
        }
        applyTimeout.stop();

        if (jsonOutput) {
            std::cout << active->statusJson().toStdString() << std::endl;
        } else if (applyOk) {
            std::cout << "OmaDo actualizado a v" << active->latestVersion().toStdString()
                      << ". Reinicia la aplicación para completar." << std::endl;
        } else if (!applyErr.isEmpty()) {
            std::cerr << "Error aplicando actualización: " << applyErr.toStdString() << std::endl;
        } else if (!applyDone) {
            std::cerr << "Tiempo de espera agotado al aplicar la actualización." << std::endl;
        } else {
            std::cout << "Actualización cancelada." << std::endl;
        }
        return applyOk ? 0 : 1;
    } else if (subCmd == QLatin1String("mcp")) {
        McpServer server(repo);
        return server.runStdio();
    } else if (subCmd == QLatin1String("skill")) {
        if (args.size() >= 2 && args.at(1).compare(QLatin1String("install"), Qt::CaseInsensitive) == 0) {
            QString err;
            if (!McpServer::installSkill(QString(), &err)) {
                std::cerr << "Error instalando skill/MCP: " << err.toStdString() << std::endl;
                return 1;
            }
            std::cout << "Skill y configuración MCP de OmaDo instalados en ~/.gemini/config/." << std::endl;
            return 0;
        }
        std::cerr << "Uso: omado skill install" << std::endl;
        return 1;
    }

    std::cerr << "Subcomando desconocido: " << subCmd.toStdString() << std::endl;
    std::cerr << "Subcomandos disponibles: add, list, done, reschedule, sync, update, mcp, skill" << std::endl;
    return 1;
}
