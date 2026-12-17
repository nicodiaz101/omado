#include "SyncEngine.h"
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QDebug>
#include <QtDBus/QDBusMessage>
#include <QtDBus/QDBusConnection>
#include <QPointer>
#include <memory>

SyncEngine::SyncEngine(AuthManager *auth, GraphClient *graph, LocalRepository *repo, QObject *parent)
    : QObject(parent), m_auth(auth), m_graph(graph), m_repo(repo), m_timer(new QTimer(this)), m_debounceTimer(new QTimer(this)) {
    
    m_debounceTimer->setSingleShot(true);
    connect(m_debounceTimer, &QTimer::timeout, this, &SyncEngine::syncNow);
    connect(m_timer, &QTimer::timeout, this, &SyncEngine::syncNow);

    if (!m_graph) {
        // En modo cliente (GUI), conectarse a las señales D-Bus emitidas por el daemon
        QDBusConnection bus = QDBusConnection::sessionBus();
        bus.connect("io.omarchy.OmaDo", "/io/omarchy/OmaDo", "io.omarchy.OmaDo", "SyncStarted",
                    this, SLOT(onRemoteSyncStarted()));
        bus.connect("io.omarchy.OmaDo", "/io/omarchy/OmaDo", "io.omarchy.OmaDo", "SyncFinished",
                    this, SLOT(onRemoteSyncFinished(bool, QString)));
    }

    if (m_auth) {
        connect(m_auth, &AuthManager::authSuccess, this, [this]() {
            startPeriodicSync();
            scheduleSync(100);
        });
        connect(m_auth, &AuthManager::authStatusChanged, this, [this]() {
            if (m_auth->isAuthenticated()) {
                startPeriodicSync();
                scheduleSync(100);
            } else {
                stopPeriodicSync();
            }
        });
        if (m_auth->isAuthenticated()) {
            startPeriodicSync();
            scheduleSync(100);
        }
    }
}

void SyncEngine::onRemoteSyncStarted() {
    if (!m_isSyncing) {
        m_isSyncing = true;
        emit syncStatusChanged();
        emit syncStarted();
    }
}

void SyncEngine::onRemoteSyncFinished(bool success, const QString &message) {
    m_isSyncing = false;
    if (success) {
        m_lastSyncedAt = QDateTime::currentDateTime();
        emit lastSyncedAtChanged();
    }
    emit syncStatusChanged();
    emit syncFinished(success, message);
}

void SyncEngine::finishSyncCycle(bool success, const QString &message) {
    m_isSyncing = false;
    if (success) {
        m_lastSyncedAt = QDateTime::currentDateTime();
        emit lastSyncedAtChanged();
    }
    emit syncStatusChanged();
    emit syncFinished(success, message);

    if (m_pendingSync && m_graph && m_auth && m_auth->isAuthenticated()) {
        m_pendingSync = false;
        scheduleSync(400);
    } else {
        m_pendingSync = false;
    }
}

void SyncEngine::startPeriodicSync(int intervalMs) {
    if (!m_graph) return; // En modo cliente, el daemon se encarga de los chequeos periódicos
    if (!m_timer->isActive()) {
        m_timer->start(intervalMs);
        qDebug() << "[SyncEngine] Sincronización periódica iniciada cada" << intervalMs / 1000 << "segundos";
    }
}

void SyncEngine::stopPeriodicSync() {
    if (m_timer->isActive()) {
        m_timer->stop();
        qDebug() << "[SyncEngine] Sincronización periódica detenida";
    }
}

void SyncEngine::scheduleSync(int delayMs) {
    if (m_debounceTimer) {
        m_debounceTimer->stop();
        m_debounceTimer->start(delayMs);
    }
}

void SyncEngine::syncNow() {
    if (m_isSyncing) {
        if (m_graph) {
            m_pendingSync = true;
        }
        return;
    }

    if (!m_graph) {
        // Modo cliente: Solicitar al daemon vía D-Bus
        m_isSyncing = true;
        emit syncStatusChanged();
        emit syncStarted();

        QDBusMessage msg = QDBusMessage::createMethodCall("io.omarchy.OmaDo", "/io/omarchy/OmaDo", "io.omarchy.OmaDo", "RequestSync");
        bool sent = QDBusConnection::sessionBus().send(msg);
        if (!sent) {
            qWarning() << "[SyncEngine] Error enviando RequestSync por D-Bus al daemon";
            m_isSyncing = false;
            emit syncStatusChanged();
            emit syncFinished(false, "No se pudo conectar al daemon de OmaDo");
            return;
        }

        // Timeout de seguridad en caso de que el daemon esté colgado o no responda
        QTimer::singleShot(20000, this, [this]() {
            if (m_isSyncing) {
                m_isSyncing = false;
                emit syncStatusChanged();
                emit syncFinished(false, "Timeout esperando respuesta del daemon");
            }
        });
        return;
    }

    if (!m_auth) return;

    // En modo daemon, si aún no está autenticado, intentar leer credenciales de inmediato
    if (!m_auth->isAuthenticated()) {
        qDebug() << "[SyncEngine] Daemon no autenticado al solicitar sync, reintentando credenciales...";
        m_auth->checkSavedCredentials([this](bool restored) {
            if (restored) {
                syncNow();
            } else {
                qWarning() << "[SyncEngine] Sincronización omitida: usuario no autenticado";
                emit syncFinished(false, "No autenticado");
            }
        });
        return;
    }

    m_isSyncing = true;
    emit syncStatusChanged();
    emit syncStarted();

    performSync();
}

void SyncEngine::performSync() {
    qDebug() << "[SyncEngine] Iniciando ciclo de sincronización...";

    QPointer<SyncEngine> guard(this);

    // Paso A: Enviar primero eliminaciones locales de listas pendientes
    auto deletedListsFuture = m_repo->fetchDeletedLists();
    auto *delListsWatcher = new QFutureWatcher<QList<LocalRepository::DeletedListRecord>>(this);
    connect(delListsWatcher, &QFutureWatcher<QList<LocalRepository::DeletedListRecord>>::finished, this, [guard, delListsWatcher]() {
        QList<LocalRepository::DeletedListRecord> deletedLists = delListsWatcher->result();
        delListsWatcher->deleteLater();
        if (!guard) return;

        auto pendingDeletedRemoteIds = std::make_shared<QSet<QString>>();
        auto pendingDelOps = std::make_shared<int>(1);

        auto proceedToFetchLists = [guard, pendingDeletedRemoteIds]() {
            if (!guard) return;

            // Paso B: Obtener listas remotas de Microsoft Graph
            guard->m_graph->fetchLists([guard, pendingDeletedRemoteIds](bool ok, const QJsonArray &remoteLists, const QString &err) {
                if (!guard) return;
                if (!ok) {
                    qWarning() << "[SyncEngine] Error al obtener listas de Graph:" << err;
                    guard->finishSyncCycle(false, err);
                    return;
                }

                // Obtener listas locales de SQLite
                auto futureLists = guard->m_repo->fetchLists();
                auto *watcher = new QFutureWatcher<QList<TaskList>>(guard);
                connect(watcher, &QFutureWatcher<QList<TaskList>>::finished, guard, [guard, watcher, remoteLists, pendingDeletedRemoteIds]() {
                    QList<TaskList> localLists = watcher->result();
                    watcher->deleteLater();
                    if (!guard) return;

                    auto localToRemoteMap = std::make_shared<QMap<QString, QString>>();
                    QSet<QString> seenRemoteListIds;
                    QString defaultRemoteId;
                    QList<QPair<QString, QString>> newRemoteListsToCreate;

                    for (const auto &val : remoteLists) {
                        QJsonObject obj = val.toObject();
                        QString rId = obj.value("id").toString();
                        QString name = obj.value("displayName").toString();
                        QString wellKnown = obj.value("wellknownListName").toString();

                        if (rId.isEmpty() || pendingDeletedRemoteIds->contains(rId)) {
                            continue;
                        }
                        seenRemoteListIds.insert(rId);

                        if (wellKnown == QLatin1String("defaultList") || (defaultRemoteId.isEmpty() && name == QLatin1String("Tasks"))) {
                            defaultRemoteId = rId;
                            guard->m_repo->updateListRemoteId(QStringLiteral("default-tasks"), rId);
                            (*localToRemoteMap)[QStringLiteral("default-tasks")] = rId;
                        } else {
                            bool found = false;
                            for (const auto &loc : localLists) {
                                if (loc.isSpecial || loc.id == QLatin1String("default-tasks")) continue;
                                if (loc.remoteId == rId || (loc.remoteId.isEmpty() && loc.displayName == name)) {
                                    (*localToRemoteMap)[loc.id] = rId;
                                    if (loc.remoteId != rId) {
                                        guard->m_repo->updateListRemoteId(loc.id, rId);
                                    }
                                    if (loc.remoteId == rId && loc.displayName != name) {
                                        if (loc.syncedAt.isNull()) {
                                            // Cambios locales pendientes -> subir a Microsoft To Do
                                            guard->m_graph->updateList(rId, loc.displayName, [guard, locId = loc.id](bool okUpdate, const QString &) {
                                                if (okUpdate && guard) {
                                                    guard->m_repo->markListSynced(locId);
                                                }
                                            });
                                        } else {
                                            // Cambios remotos en MS To Do -> actualizar base local
                                            TaskList updated = loc;
                                            updated.displayName = name;
                                            guard->m_repo->updateList(updated);
                                            guard->m_repo->markListSynced(loc.id);
                                        }
                                    }
                                    found = true;
                                    break;
                                }
                            }
                            if (!found) {
                                newRemoteListsToCreate.append({rId, name});
                            }
                        }
                    }

                    // Detectar listas eliminadas remotamente en MS To Do -> eliminar localmente sin reencolar
                    for (const auto &loc : localLists) {
                        if (loc.isSpecial || loc.id == QLatin1String("default-tasks")) continue;
                        if (!loc.remoteId.isEmpty() && loc.syncedAt.isValid() && !seenRemoteListIds.contains(loc.remoteId)) {
                            guard->m_repo->deleteList(loc.id, false);
                        }
                    }

                    // Coordinar creación asíncrona de listas remotas en SQLite y subida de listas locales nuevas a Graph
                    auto pendingListOps = std::make_shared<int>(1);
                    auto startTaskSync = [guard, localToRemoteMap]() {
                        if (!guard) return;
                        if (localToRemoteMap->isEmpty()) {
                            guard->finishSyncCycle(true, QStringLiteral("Sincronizado"));
                            return;
                        }

                        auto remainingCount = std::make_shared<int>(localToRemoteMap->count());
                        for (auto it = localToRemoteMap->begin(); it != localToRemoteMap->end(); ++it) {
                            QString locId = it.key();
                            QString remId = it.value();

                            guard->syncTasksForList(locId, remId, [guard, remainingCount]() {
                                (*remainingCount)--;
                                if (*remainingCount <= 0 && guard) {
                                    qDebug() << "[SyncEngine] Ciclo de sincronización finalizado con éxito";
                                    guard->finishSyncCycle(true, QStringLiteral("Sincronización completada"));
                                }
                            });
                        }
                    };

                    auto onListOpDone = [pendingListOps, startTaskSync]() {
                        (*pendingListOps)--;
                        if (*pendingListOps <= 0) {
                            startTaskSync();
                        }
                    };

                    // Insertar listas remotas nuevas de forma asíncrona (sin bloquear con .result())
                    for (const auto &pair : newRemoteListsToCreate) {
                        (*pendingListOps)++;
                        auto upsertFuture = guard->m_repo->upsertRemoteList(pair.first, pair.second);
                        auto *upWatcher = new QFutureWatcher<TaskList>(guard);
                        connect(upWatcher, &QFutureWatcher<TaskList>::finished, guard, [upWatcher, rId = pair.first, localToRemoteMap, onListOpDone]() {
                            TaskList newLoc = upWatcher->result();
                            upWatcher->deleteLater();
                            if (!newLoc.id.isEmpty()) {
                                (*localToRemoteMap)[newLoc.id] = rId;
                            }
                            onListOpDone();
                        });
                        upWatcher->setFuture(upsertFuture);
                    }

                    // Subir listas locales nuevas sin remoteId y agregarlas al mapa para sincronizar sus tareas en este mismo ciclo
                    for (const auto &loc : localLists) {
                        if (loc.isSpecial || loc.id == QLatin1String("default-tasks")) continue;
                        if (loc.remoteId.isEmpty() && !localToRemoteMap->contains(loc.id)) {
                            (*pendingListOps)++;
                            guard->m_graph->createList(loc.displayName, [guard, loc, localToRemoteMap, onListOpDone](bool okCreate, const QJsonObject &newObj, const QString &) {
                                if (okCreate && guard) {
                                    QString newRemoteId = newObj.value("id").toString();
                                    if (!newRemoteId.isEmpty()) {
                                        guard->m_repo->updateListRemoteId(loc.id, newRemoteId);
                                        (*localToRemoteMap)[loc.id] = newRemoteId;
                                    }
                                }
                                onListOpDone();
                            });
                        }
                    }

                    onListOpDone();
                });
                watcher->setFuture(futureLists);
            });
        };

        auto onDelOpDone = [pendingDelOps, proceedToFetchLists]() {
            (*pendingDelOps)--;
            if (*pendingDelOps <= 0) {
                proceedToFetchLists();
            }
        };

        for (const auto &rec : deletedLists) {
            (*pendingDelOps)++;
            guard->m_graph->deleteList(rec.remoteId, [guard, rec, pendingDeletedRemoteIds, onDelOpDone](bool ok, int statusCode, const QString &err) {
                if (ok || statusCode == 404 || statusCode == 410 || err.contains("404")) {
                    if (guard) guard->m_repo->removeDeletedListRecord(rec.id);
                } else {
                    pendingDeletedRemoteIds->insert(rec.remoteId);
                }
                onDelOpDone();
            });
        }

        onDelOpDone();
    });
    delListsWatcher->setFuture(deletedListsFuture);
}

void SyncEngine::syncTasksForList(const QString &localListId, const QString &remoteListId, std::function<void()> onDone) {
    // 1. Obtener tareas remotas de Graph
    m_graph->fetchTasks(remoteListId, [this, localListId, remoteListId, onDone](bool ok, const QJsonArray &remoteTasks, const QString &err) {
        if (!ok) {
            qWarning() << "[SyncEngine] Error al obtener tareas remotas para lista:" << remoteListId << err;
            if (onDone) onDone();
            return;
        }

        QSet<QString> remoteTaskIds;
        QMap<QString, QJsonArray> remoteChecklistItemsMap;

        // Descargar e insertar/actualizar tareas remotas en SQLite
        for (const auto &val : remoteTasks) {
            QJsonObject obj = val.toObject();
            Task t;
            t.remoteId = obj.value("id").toString();
            remoteTaskIds.insert(t.remoteId);

            t.title = obj.value("title").toString();
            t.isCompleted = (obj.value("status").toString() == "completed");
            t.importance = obj.value("importance").toString("normal");

            QString modStr = obj.value("lastModifiedDateTime").toString();
            if (!modStr.isEmpty()) {
                t.updatedAt = QDateTime::fromString(modStr, Qt::ISODate);
            }

            if (obj.contains("checklistItems")) {
                remoteChecklistItemsMap.insert(t.remoteId, obj.value("checklistItems").toArray());
            }

            QJsonObject bodyObj = obj.value("body").toObject();
            t.body = bodyObj.value("content").toString();

            QJsonObject dueObj = obj.value("dueDateTime").toObject();
            QString dueStr = dueObj.value("dateTime").toString();
            if (!dueStr.isEmpty()) {
                // Microsoft To Do almacena la fecha de vencimiento como un valor de solo-fecha fijado a medianoche UTC.
                // No se debe aplicar conversión de zona horaria para evitar desfasar el día en husos horarios negativos (UTC-X).
                QString datePart = dueStr.split('T').value(0);
                t.dueDate = QDate::fromString(datePart, Qt::ISODate);
            }

            if (obj.value("isReminderOn").toBool()) {
                QJsonObject remObj = obj.value("reminderDateTime").toObject();
                QString remStr = remObj.value("dateTime").toString();
                if (!remStr.isEmpty()) {
                    QString iso = remStr.endsWith('Z') ? remStr : remStr + "Z";
                    QDateTime dt = QDateTime::fromString(iso, Qt::ISODate);
                    t.reminderAt = dt.isValid() ? dt.toLocalTime() : QDateTime::fromString(remStr, Qt::ISODate).toLocalTime();
                }
            }

            if (obj.contains("recurrence") && !obj.value("recurrence").isNull()) {
                QJsonObject recObj = obj.value("recurrence").toObject();
                QJsonObject patObj = recObj.value("pattern").toObject();
                QString type = patObj.value("type").toString();
                if (type == "daily") {
                    t.recurrence = "daily";
                } else if (type == "weekly") {
                    QJsonArray days = patObj.value("daysOfWeek").toArray();
                    if (days.size() == 5 && !days.contains("saturday") && !days.contains("sunday")) {
                        t.recurrence = "workdays";
                    } else {
                        t.recurrence = "weekly";
                    }
                } else if (type == "absoluteMonthly" || type == "relativeMonthly") {
                    t.recurrence = "monthly";
                } else if (type == "absoluteYearly" || type == "relativeYearly") {
                    t.recurrence = "yearly";
                } else {
                    t.recurrence = "none";
                }
            } else {
                t.recurrence = "none";
            }

            m_repo->upsertRemoteTask(localListId, t);
        }

        // 2. Procesar tareas locales
        auto futureTasks = m_repo->fetchTasks(localListId);
        auto *watcher = new QFutureWatcher<QList<Task>>(this);
        connect(watcher, &QFutureWatcher<QList<Task>>::finished, this, [this, watcher, localListId, remoteListId, remoteTaskIds, remoteChecklistItemsMap, onDone]() {
            QList<Task> localTasks = watcher->result();
            watcher->deleteLater();

            auto pendingOps = std::make_shared<int>(1); // Base 1
            auto checkDone = [onDone, pendingOps]() {
                (*pendingOps)--;
                if (*pendingOps <= 0 && onDone) {
                    onDone();
                }
            };

            for (const auto &locTask : localTasks) {
                if (locTask.remoteId.isEmpty()) {
                    // Tarea local nueva sin remoteId -> Subir a Graph
                    (*pendingOps)++;
                    m_graph->createTask(remoteListId, locTask, [this, locTask, remoteListId, pendingOps, checkDone](bool okCreate, const QJsonObject &taskObj, const QString &err) {
                        if (okCreate) {
                            QString newRemoteId = taskObj.value("id").toString();
                            m_repo->updateTaskRemoteId(locTask.id, newRemoteId);

                            // Subir subtareas de la nueva tarea
                            for (const auto &step : locTask.steps) {
                                (*pendingOps)++;
                                m_graph->createStep(remoteListId, newRemoteId, step, [this, step, checkDone](bool okStep, const QJsonObject &stepObj, const QString &) {
                                    if (okStep) {
                                        m_repo->updateStepRemoteId(step.id, stepObj.value("id").toString());
                                    }
                                    checkDone();
                                });
                            }
                        } else {
                            qWarning() << "[SyncEngine] Error creando tarea en Graph:" << locTask.title << err;
                        }
                        checkDone();
                    });
                } else if (!remoteTaskIds.contains(locTask.remoteId) && locTask.syncedAt.isValid()) {
                    // Tarea eliminada remotamente (en celular / Samsung Reminders) -> Eliminar localmente sin reencolar
                    m_repo->deleteTask(locTask.id, false);
                } else {
                    if (locTask.updatedAt.isValid() && locTask.syncedAt.isValid() && (locTask.updatedAt > locTask.syncedAt)) {
                        // Tarea local con modificaciones pendientes (ej. marcada completada) -> Actualizar en Graph
                        (*pendingOps)++;
                        m_graph->updateTask(remoteListId, locTask, [this, locTask, checkDone](bool okUpdate, const QString &err) {
                            if (okUpdate) {
                                m_repo->markTaskSynced(locTask.id);
                            } else {
                                qWarning() << "[SyncEngine] Error actualizando tarea en Graph:" << locTask.title << err;
                            }
                            checkDone();
                        });
                    }
                    // Sincronizar subtareas de la tarea
                    bool hasPrefetched = remoteChecklistItemsMap.contains(locTask.remoteId);
                    QJsonArray prefetched = hasPrefetched ? remoteChecklistItemsMap.value(locTask.remoteId) : QJsonArray();
                    syncStepsForTask(remoteListId, locTask, pendingOps, checkDone, prefetched, hasPrefetched);
                }
            }

            // 3. Procesar eliminaciones locales pendientes de sincronizar
            auto deletedFuture = m_repo->fetchDeletedTasks();
            auto *delWatcher = new QFutureWatcher<QList<LocalRepository::DeletedTaskRecord>>(this);
            connect(delWatcher, &QFutureWatcher<QList<LocalRepository::DeletedTaskRecord>>::finished, this, [this, delWatcher, localListId, remoteListId, pendingOps, checkDone]() {
                QList<LocalRepository::DeletedTaskRecord> deletedRecords = delWatcher->result();
                delWatcher->deleteLater();

                for (const auto &rec : deletedRecords) {
                    bool matchesThisList = (rec.listRemoteId == remoteListId) ||
                                           (rec.listRemoteId.isEmpty() && localListId == QLatin1String("default-tasks"));
                    if (matchesThisList) {
                        (*pendingOps)++;
                        m_graph->deleteTask(remoteListId, rec.remoteId, [this, rec, checkDone](bool ok, int statusCode, const QString &err) {
                            if (ok || statusCode == 404 || statusCode == 410 || err.contains("404") || err.contains("Error 404")) {
                                m_repo->removeDeletedTaskRecord(rec.id);
                            }
                            checkDone();
                        });
                    }
                }

                // 4. Procesar subtareas eliminadas localmente
                auto deletedStepsFuture = m_repo->fetchDeletedSteps();
                auto *delStepsWatcher = new QFutureWatcher<QList<LocalRepository::DeletedStepRecord>>(this);
                connect(delStepsWatcher, &QFutureWatcher<QList<LocalRepository::DeletedStepRecord>>::finished, this, [this, delStepsWatcher, localListId, remoteListId, pendingOps, checkDone]() {
                    QList<LocalRepository::DeletedStepRecord> deletedSteps = delStepsWatcher->result();
                    delStepsWatcher->deleteLater();

                    for (const auto &srec : deletedSteps) {
                        bool matchesThisList = (srec.listRemoteId == remoteListId) ||
                                               (srec.listRemoteId.isEmpty() && localListId == QLatin1String("default-tasks"));
                        if (matchesThisList) {
                            (*pendingOps)++;
                            m_graph->deleteStep(remoteListId, srec.taskRemoteId, srec.remoteId, [this, srec, checkDone](bool ok, int statusCode, const QString &err) {
                                if (ok || statusCode == 404 || statusCode == 410 || err.contains("404") || err.contains("Error 404")) {
                                    m_repo->removeDeletedStepRecord(srec.id);
                                }
                                checkDone();
                            });
                        }
                    }
                    checkDone();
                });
                delStepsWatcher->setFuture(deletedStepsFuture);
            });
            delWatcher->setFuture(deletedFuture);
        });
        watcher->setFuture(futureTasks);
    });
}

void SyncEngine::syncStepsForTask(const QString &remoteListId, const Task &locTask, std::shared_ptr<int> pendingOps, std::function<void()> checkDone, const QJsonArray &prefetchedRemoteSteps, bool hasPrefetchedSteps) {
    if (locTask.remoteId.isEmpty()) {
        return;
    }

    auto processRemoteSteps = [this, remoteListId, locTask, pendingOps, checkDone](const QJsonArray &remoteSteps) {
        QPointer<SyncEngine> guard(this);
        QSet<QString> remoteStepIds;
        QMap<QString, QJsonObject> remoteStepsMap;
        for (const auto &val : remoteSteps) {
            QJsonObject obj = val.toObject();
            QString rId = obj.value("id").toString();
            remoteStepIds.insert(rId);
            remoteStepsMap.insert(rId, obj);
        }

        auto futureSteps = m_repo->fetchStepsForTask(locTask.id);
        auto *stepWatcher = new QFutureWatcher<QList<TaskStep>>(this);
        connect(stepWatcher, &QFutureWatcher<QList<TaskStep>>::finished, this, [guard, stepWatcher, locTask, remoteListId, remoteStepIds, remoteStepsMap, pendingOps, checkDone]() {
            if (!guard) {
                (*pendingOps)--;
                return;
            }
            QList<TaskStep> localSteps = stepWatcher->result();
            stepWatcher->deleteLater();

            QSet<QString> localRemoteStepIds;
            for (const auto &st : localSteps) {
                if (!st.remoteId.isEmpty()) {
                    localRemoteStepIds.insert(st.remoteId);
                }
            }

            // Subtareas remotas que no existen localmente -> insertar localmente
            for (auto it = remoteStepsMap.begin(); it != remoteStepsMap.end(); ++it) {
                QString rId = it.key();
                QJsonObject rObj = it.value();
                if (!localRemoteStepIds.contains(rId)) {
                    TaskStep newStep;
                    newStep.remoteId = rId;
                    newStep.title = rObj.value("displayName").toString();
                    newStep.isCompleted = rObj.value("isChecked").toBool();
                    guard->m_repo->upsertRemoteStep(locTask.id, newStep);
                }
            }

            // Subtareas locales -> crear en remoto, actualizar o eliminar
            for (const auto &st : localSteps) {
                if (st.remoteId.isEmpty()) {
                    // Paso nuevo local sin remoteId -> crear en Graph
                    (*pendingOps)++;
                    guard->m_graph->createStep(remoteListId, locTask.remoteId, st, [guard, st, checkDone](bool okCreate, const QJsonObject &obj, const QString &errStep) {
                        if (!guard) return;
                        if (okCreate) {
                            QString newStepRemoteId = obj.value("id").toString();
                            guard->m_repo->updateStepRemoteId(st.id, newStepRemoteId);
                        } else {
                            qWarning() << "[SyncEngine] Error creando subtarea en Graph:" << st.title << errStep;
                        }
                        checkDone();
                    });
                } else if (remoteStepIds.contains(st.remoteId)) {
                    QJsonObject rObj = remoteStepsMap.value(st.remoteId);
                    QString rTitle = rObj.value("displayName").toString();
                    bool rChecked = rObj.value("isChecked").toBool();
                    if (st.title != rTitle || st.isCompleted != rChecked) {
                        bool isLocallyDirty = !st.updatedAt.isEmpty() && (st.syncedAt.isEmpty() || st.updatedAt > st.syncedAt);
                        if (isLocallyDirty) {
                            (*pendingOps)++;
                            guard->m_graph->updateStep(remoteListId, locTask.remoteId, st.remoteId, st, [guard, st, checkDone](bool okUpd, const QString &errUpd) {
                                if (okUpd && guard) {
                                    guard->m_repo->markStepSynced(st.id);
                                } else if (!okUpd) {
                                    qWarning() << "[SyncEngine] Error actualizando subtarea en Graph:" << st.title << errUpd;
                                }
                                checkDone();
                            });
                        } else {
                            // Cambio remoto en Microsoft To Do -> actualizar SQLite
                            TaskStep updatedRemoteStep = st;
                            updatedRemoteStep.title = rTitle;
                            updatedRemoteStep.isCompleted = rChecked;
                            guard->m_repo->upsertRemoteStep(locTask.id, updatedRemoteStep);
                        }
                    }
                } else {
                    // Subtarea eliminada en remoto en Microsoft To Do -> eliminar localmente sin reencolar
                    guard->m_repo->deleteStep(st.id, false);
                }
            }

            checkDone();
        });
        stepWatcher->setFuture(futureSteps);
    };

    if (hasPrefetchedSteps) {
        (*pendingOps)++;
        processRemoteSteps(prefetchedRemoteSteps);
    } else {
        if (locTask.steps.isEmpty()) {
            return;
        }
        (*pendingOps)++;
        QPointer<SyncEngine> guard(this);
        m_graph->fetchSteps(remoteListId, locTask.remoteId, [guard, processRemoteSteps, locTask, checkDone](bool okSteps, const QJsonArray &remoteSteps, const QString &err) {
            if (!guard) return;
            if (!okSteps) {
                qWarning() << "[SyncEngine] Error al obtener subtareas para tarea:" << locTask.title << err;
                checkDone();
                return;
            }
            processRemoteSteps(remoteSteps);
        });
    }
}
