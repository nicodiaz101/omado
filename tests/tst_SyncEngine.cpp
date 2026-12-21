#include <QtTest>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include "core/Database.h"
#include "core/AuthManager.h"
#include "core/SyncEngine.h"
#include "models/GraphClient.h"
#include "models/LocalRepository.h"

class MockGraphServer : public QObject {
    Q_OBJECT
public:
    explicit MockGraphServer(QObject *parent = nullptr) : QObject(parent) {
        connect(&m_server, &QTcpServer::newConnection, this, &MockGraphServer::onNewConnection);
    }

    bool start() {
        return m_server.listen(QHostAddress::LocalHost, 0);
    }

    QString baseUrl() const {
        return QStringLiteral("http://127.0.0.1:%1/v1.0/me/todo").arg(m_server.serverPort());
    }

    struct RecordedRequest {
        QString method;
        QString path;
        QByteArray body;
    };

    QList<RecordedRequest> requests;
    QMap<QString, QJsonObject> remoteLists;                 // remoteListId -> list json
    QMap<QString, QList<QJsonObject>> remoteTasksByList;    // remoteListId -> tasks
    int nextId = 1;

private slots:
    void onNewConnection() {
        while (m_server.hasPendingConnections()) {
            QTcpSocket *sock = m_server.nextPendingConnection();
            auto buf = std::make_shared<QByteArray>();
            connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            connect(sock, &QTcpSocket::readyRead, this, [this, sock, buf]() {
                buf->append(sock->readAll());
                int headerEnd = buf->indexOf("\r\n\r\n");
                if (headerEnd < 0) return;

                QByteArray headers = buf->left(headerEnd);
                int contentLength = 0;
                for (const QByteArray &line : headers.split('\n')) {
                    if (line.toLower().startsWith("content-length:")) {
                        contentLength = line.mid(15).trimmed().toInt();
                    }
                }
                if (buf->size() < headerEnd + 4 + contentLength) return;

                QByteArray body = buf->mid(headerEnd + 4, contentLength);
                QList<QByteArray> reqLine = headers.split('\r').value(0).split(' ');
                QString method = QString::fromLatin1(reqLine.value(0));
                QString fullPath = QString::fromLatin1(reqLine.value(1));
                QString path = QUrl(QStringLiteral("http://localhost") + fullPath).path();

                requests.append({method, path, body});
                handleRequest(sock, method, path, body);
            });
        }
    }

private:
    void sendJson(QTcpSocket *sock, int status, const QByteArray &json) {
        QByteArray statusText = (status == 200) ? "OK" : (status == 201 ? "Created" : (status == 204 ? "No Content" : "Not Found"));
        QByteArray resp = "HTTP/1.1 " + QByteArray::number(status) + " " + statusText + "\r\n"
                          "Content-Type: application/json\r\n"
                          "Content-Length: " + QByteArray::number(json.size()) + "\r\n"
                          "Connection: close\r\n\r\n" + json;
        sock->write(resp);
        sock->flush();
        sock->disconnectFromHost();
    }

    void handleRequest(QTcpSocket *sock, const QString &method, const QString &path, const QByteArray &body) {
        // /v1.0/me/todo/lists
        if (path == QLatin1String("/v1.0/me/todo/lists")) {
            if (method == QLatin1String("GET")) {
                QJsonArray arr;
                for (const auto &obj : remoteLists) arr.append(obj);
                sendJson(sock, 200, QJsonDocument(QJsonObject{{"value", arr}}).toJson(QJsonDocument::Compact));
                return;
            }
            if (method == QLatin1String("POST")) {
                QJsonObject in = QJsonDocument::fromJson(body).object();
                QString newId = QStringLiteral("remote-list-%1").arg(nextId++);
                QJsonObject created{{"id", newId}, {"displayName", in.value("displayName").toString()}};
                remoteLists.insert(newId, created);
                sendJson(sock, 201, QJsonDocument(created).toJson(QJsonDocument::Compact));
                return;
            }
        }

        // /v1.0/me/todo/lists/{listId}
        QString prefix = QStringLiteral("/v1.0/me/todo/lists/");
        if (path.startsWith(prefix)) {
            QString rest = path.mid(prefix.size());
            QStringList segs = rest.split('/', Qt::SkipEmptyParts);

            if (segs.size() == 1) {
                QString listId = QUrl::fromPercentEncoding(segs[0].toUtf8());
                if (method == QLatin1String("DELETE")) {
                    remoteLists.remove(listId);
                    remoteTasksByList.remove(listId);
                    sendJson(sock, 204, QByteArray());
                    return;
                }
                if (method == QLatin1String("PATCH")) {
                    QJsonObject in = QJsonDocument::fromJson(body).object();
                    if (remoteLists.contains(listId)) {
                        remoteLists[listId]["displayName"] = in.value("displayName").toString();
                    }
                    sendJson(sock, 200, QJsonDocument(remoteLists.value(listId)).toJson(QJsonDocument::Compact));
                    return;
                }
            }

            // /v1.0/me/todo/lists/{listId}/tasks
            if (segs.size() == 2 && segs[1] == QLatin1String("tasks")) {
                QString listId = QUrl::fromPercentEncoding(segs[0].toUtf8());
                if (method == QLatin1String("GET")) {
                    QJsonArray arr;
                    for (const auto &t : remoteTasksByList.value(listId)) arr.append(t);
                    sendJson(sock, 200, QJsonDocument(QJsonObject{{"value", arr}}).toJson(QJsonDocument::Compact));
                    return;
                }
                if (method == QLatin1String("POST")) {
                    QJsonObject in = QJsonDocument::fromJson(body).object();
                    QString newTaskId = QStringLiteral("remote-task-%1").arg(nextId++);
                    in["id"] = newTaskId;
                    remoteTasksByList[listId].append(in);
                    sendJson(sock, 201, QJsonDocument(in).toJson(QJsonDocument::Compact));
                    return;
                }
            }

            // /v1.0/me/todo/lists/{listId}/tasks/{taskId}
            if (segs.size() == 3 && segs[1] == QLatin1String("tasks")) {
                QString listId = QUrl::fromPercentEncoding(segs[0].toUtf8());
                QString taskId = QUrl::fromPercentEncoding(segs[2].toUtf8());
                if (method == QLatin1String("DELETE")) {
                    auto &tasks = remoteTasksByList[listId];
                    for (int i = 0; i < tasks.size(); ++i) {
                        if (tasks[i].value("id").toString() == taskId) {
                            tasks.removeAt(i);
                            break;
                        }
                    }
                    sendJson(sock, 204, QByteArray());
                    return;
                }
                if (method == QLatin1String("PATCH")) {
                    sendJson(sock, 200, body);
                    return;
                }
            }

            // /v1.0/me/todo/lists/{listId}/tasks/{taskId}/checklistItems/{stepId}
            if (segs.size() == 5 && segs[1] == QLatin1String("tasks") && segs[3] == QLatin1String("checklistItems")) {
                if (method == QLatin1String("DELETE")) {
                    sendJson(sock, 204, QByteArray());
                    return;
                }
            }
        }

        sendJson(sock, 404, QByteArrayLiteral("{}"));
    }

    QTcpServer m_server;
};

class tst_SyncEngine : public QObject {
    Q_OBJECT

private:
    Database *m_db = nullptr;
    LocalRepository *m_repo = nullptr;

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
        m_db = new Database(this);
        QVERIFY(m_db->initialize());
        m_repo = new LocalRepository(this);
    }

    void cleanupTestCase() {
        delete m_repo;
        delete m_db;
    }

    void testDeletedItemsNotResurrectedAndNewListTasksUploadInSingleCycle() {
        MockGraphServer mock;
        QVERIFY(mock.start());

        // Preparar estado remoto: lista default + lista remota que borraremos localmente + tarea remota que borraremos localmente
        mock.remoteLists.insert(QStringLiteral("r-default"), QJsonObject{
            {"id", "r-default"}, {"displayName", "Tasks"}, {"wellknownListName", "defaultList"}
        });
        mock.remoteLists.insert(QStringLiteral("r-list-del"), QJsonObject{
            {"id", "r-list-del"}, {"displayName", "Lista Para Borrar"}
        });
        mock.remoteTasksByList[QStringLiteral("r-default")].append(QJsonObject{
            {"id", "r-task-del"},
            {"title", "Tarea borrada localmente"},
            {"status", "notStarted"},
            {"importance", "normal"},
            {"checklistItems", QJsonArray()}
        });
        mock.remoteTasksByList[QStringLiteral("r-default")].append(QJsonObject{
            {"id", "r-task-yearly"},
            {"title", "Aniversario"},
            {"status", "notStarted"},
            {"importance", "normal"},
            {"recurrence", QJsonObject{
                {"pattern", QJsonObject{{"type", "absoluteYearly"}, {"interval", 1}, {"month", 7}, {"dayOfMonth", 15}}},
                {"range", QJsonObject{{"type", "noEnd"}, {"startDate", "2026-07-15"}}}
            }},
            {"checklistItems", QJsonArray()}
        });

        // Crear localmente la lista sincronizada y eliminarla (debe quedar en deleted_lists)
        TaskList localDelList = m_repo->upsertRemoteList(QStringLiteral("r-list-del"), QStringLiteral("Lista Para Borrar")).result();
        QVERIFY(!localDelList.id.isEmpty());
        QVERIFY(m_repo->deleteList(localDelList.id, true).result());

        // Crear localmente la tarea sincronizada y eliminarla (debe quedar en deleted_tasks)
        m_repo->updateListRemoteId(QStringLiteral("default-tasks"), QStringLiteral("r-default")).result();
        Task tDel;
        tDel.remoteId = QStringLiteral("r-task-del");
        tDel.title = QStringLiteral("Tarea borrada localmente");
        Task upsertedDel = m_repo->upsertRemoteTask(QStringLiteral("default-tasks"), tDel).result();
        QVERIFY(!upsertedDel.id.isEmpty());
        QVERIFY(m_repo->deleteTask(upsertedDel.id, true).result());

        // Crear una lista local nueva CON una tarea adentro -> ambos deben subirse en el mismo ciclo de sync
        TaskList newLocalList = m_repo->createList(QStringLiteral("Nueva Lista Local")).result();
        Task newTaskInNewList;
        newTaskInNewList.listId = newLocalList.id;
        newTaskInNewList.title = QStringLiteral("Tarea en lista nueva");
        newTaskInNewList.recurrence = QStringLiteral("yearly");
        newTaskInNewList.dueDate = QDate(2026, 12, 25);
        Task createdNewTask = m_repo->createTask(newTaskInNewList).result();
        QVERIFY(!createdNewTask.id.isEmpty());

        AuthManager auth(nullptr);
        auth.setTokensForTesting(QStringLiteral("mock-access-token"), QStringLiteral("mock-refresh-token"), QDateTime::currentDateTime().addSecs(3600));
        GraphClient graph(&auth);
        graph.setBaseUrlForTesting(mock.baseUrl());
        SyncEngine sync(&auth, &graph, m_repo);

        QSignalSpy finishedSpy(&sync, &SyncEngine::syncFinished);
        sync.syncNow();
        QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 5000);
        QCOMPARE(finishedSpy.first().at(0).toBool(), true);

        // 1. La lista eliminada localmente NO debe haberse resucitado y debe haberse eliminado en Graph
        QVERIFY(!mock.remoteLists.contains(QStringLiteral("r-list-del")));
        QVERIFY(m_repo->fetchListByRemoteId(QStringLiteral("r-list-del")).result().id.isEmpty());
        QVERIFY(m_repo->fetchDeletedLists().result().isEmpty());

        // 2. La tarea eliminada localmente NO debe haberse resucitado y debe haberse eliminado en Graph
        QVERIFY(m_repo->fetchTaskByRemoteId(QStringLiteral("r-task-del")).result().id.isEmpty());
        QVERIFY(m_repo->fetchDeletedTasks().result().isEmpty());

        // 3. La tarea remota con recurrencia absoluteYearly debe haberse descargado como "yearly"
        Task yearlyTask = m_repo->fetchTaskByRemoteId(QStringLiteral("r-task-yearly")).result();
        QCOMPARE(yearlyTask.recurrence, QStringLiteral("yearly"));

        // 4. La lista nueva Y su tarea deben haberse subido en el mismo ciclo de sync
        Task uploadedTask = m_repo->fetchTaskById(createdNewTask.id).result();
        QVERIFY(!uploadedTask.remoteId.isEmpty());

        // Limpieza
        m_repo->deleteTask(yearlyTask.id, false).result();
        m_repo->deleteTask(createdNewTask.id, false).result();
        m_repo->deleteList(newLocalList.id, false).result();
    }

    void testGraphYearlyAndClearedRecurrenceSerialization() {
        Task yearly;
        yearly.title = QStringLiteral("Pago anual");
        yearly.recurrence = QStringLiteral("yearly");
        yearly.dueDate = QDate(2026, 7, 15);
        QJsonObject yJson = GraphClient::taskToJson(yearly);
        QJsonObject pat = yJson.value("recurrence").toObject().value("pattern").toObject();
        QCOMPARE(pat.value("type").toString(), QStringLiteral("absoluteYearly"));
        QCOMPARE(pat.value("month").toInt(), 7);
        QCOMPARE(pat.value("dayOfMonth").toInt(), 15);

        Task cleared;
        cleared.title = QStringLiteral("Sin repeticion");
        cleared.remoteId = QStringLiteral("existing-remote-id");
        cleared.recurrence = QStringLiteral("none");
        QJsonObject cJson = GraphClient::taskToJson(cleared);
        QVERIFY(cJson.contains("recurrence"));
        QVERIFY(cJson.value("recurrence").isNull());
    }

    void testNoLoopOnTasksChangedAfterSyncAndRepeatedAuthSignal() {
        MockGraphServer mock;
        QVERIFY(mock.start());
        mock.remoteLists.insert(QStringLiteral("r-default"), QJsonObject{
            {"id", "r-default"}, {"displayName", "Tasks"}, {"wellknownListName", "defaultList"}
        });

        AuthManager auth(nullptr);
        auth.setTokensForTesting(QStringLiteral("mock-access-token"), QStringLiteral("mock-refresh-token"), QDateTime::currentDateTime().addSecs(3600));
        GraphClient graph(&auth);
        graph.setBaseUrlForTesting(mock.baseUrl());
        SyncEngine sync(&auth, &graph, m_repo);

        QSignalSpy startedSpy(&sync, &SyncEngine::syncStarted);
        QSignalSpy finishedSpy(&sync, &SyncEngine::syncFinished);

        // El primer ciclo viene del cambio false -> true en auth
        QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 5000);
        const int runsAfterFirst = startedSpy.count();

        // Re-emitir authStatusChanged estando ya autenticado NO debe disparar otra sincronización
        emit auth.authStatusChanged();
        QTest::qWait(250);
        QCOMPARE(startedSpy.count(), runsAfterFirst);
    }
};

QTEST_MAIN(tst_SyncEngine)
#include "tst_SyncEngine.moc"
