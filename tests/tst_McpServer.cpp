#include <QtTest>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimeZone>

#include "core/Database.h"
#include "core/McpServer.h"
#include "models/LocalRepository.h"
#include "models/TaskList.h"

namespace {
QJsonObject callTool(McpServer &srv, int id, const QString &name, const QJsonObject &args = {}) {
    bool shouldReply = false;
    const QJsonObject resp = srv.handleMessage(QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("method"), QStringLiteral("tools/call")},
        {QStringLiteral("params"), QJsonObject{
            {QStringLiteral("name"), name},
            {QStringLiteral("arguments"), args}
        }}
    }, &shouldReply);
    if (!shouldReply) return QJsonObject();
    return resp;
}

QJsonObject extractToolJson(const QJsonObject &resp) {
    const QJsonArray content = resp.value(QStringLiteral("result")).toObject().value(QStringLiteral("content")).toArray();
    if (content.isEmpty()) return QJsonObject();
    return QJsonDocument::fromJson(content.first().toObject().value(QStringLiteral("text")).toString().toUtf8()).object();
}
} // namespace

class tst_McpServer : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QStandardPaths::setTestModeEnabled(true);
    }

    void testInitializeListResourcesPromptsAndTools() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("omado.db"));
        Database db(dbPath);
        QVERIFY(db.initialize());
        LocalRepository repo(dbPath);

        McpServer server(&repo);
        QStringList mutatedTools;
        server.setMutationHook([&mutatedTools](const QString &t) { mutatedTools.append(t); });

        // initialize
        bool reply = false;
        const QJsonObject initResp = server.handleMessage(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 1},
            {QStringLiteral("method"), QStringLiteral("initialize")}
        }, &reply);
        QVERIFY(reply);
        QCOMPARE(initResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("protocolVersion")).toString(),
                 QStringLiteral("2025-03-26"));

        // notification produces no reply
        server.handleMessage(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("method"), QStringLiteral("notifications/initialized")}
        }, &reply);
        QVERIFY(!reply);

        // tools/list -> 14 tools
        const QJsonObject listResp = server.handleMessage(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 2},
            {QStringLiteral("method"), QStringLiteral("tools/list")}
        }, &reply);
        QVERIFY(reply);
        QCOMPARE(listResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("tools")).toArray().size(), 14);

        // resources/list -> 3, prompts/list -> 2
        const QJsonObject resList = server.handleMessage(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 3},
            {QStringLiteral("method"), QStringLiteral("resources/list")}
        }, &reply);
        QCOMPARE(resList.value(QStringLiteral("result")).toObject().value(QStringLiteral("resources")).toArray().size(), 3);

        const QJsonObject prmList = server.handleMessage(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), 4},
            {QStringLiteral("method"), QStringLiteral("prompts/list")}
        }, &reply);
        QCOMPARE(prmList.value(QStringLiteral("result")).toObject().value(QStringLiteral("prompts")).toArray().size(), 2);

        // Create task with dueAt + reminder + step
        const QDate today = QDate::currentDate();
        const QString dueIso = QDateTime(today, QTime(18, 0), QTimeZone::LocalTime).toUTC().toString(Qt::ISODateWithMs);
        const QJsonObject createResp = callTool(server, 5, QStringLiteral("omado_create_task"), QJsonObject{
            {QStringLiteral("title"), QStringLiteral("Ship v3")},
            {QStringLiteral("isMyDay"), true},
            {QStringLiteral("dueAt"), dueIso},
            {QStringLiteral("dueHasTime"), true},
            {QStringLiteral("steps"), QJsonArray{QStringLiteral("Run tests")}},
            {QStringLiteral("reminders"), QJsonArray{QJsonObject{{QStringLiteral("reminderType"), QStringLiteral("offset")}, {QStringLiteral("offsetMinutes"), 15}}}}
        });
        QVERIFY(!createResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("isError")).toBool());
        const QJsonObject createdTask = extractToolJson(createResp).value(QStringLiteral("task")).toObject();
        const QString taskId = createdTask.value(QStringLiteral("id")).toString();
        const QString hlc1 = createdTask.value(QStringLiteral("hlc")).toString();
        const qint64 seq1 = createdTask.value(QStringLiteral("localSeq")).toInteger();
        QVERIFY(!taskId.isEmpty());
        QVERIFY(!hlc1.isEmpty());
        QVERIFY(seq1 > 0);
        QCOMPARE(createdTask.value(QStringLiteral("dueAt")).toString(), dueIso);
        QVERIFY(mutatedTools.contains(QStringLiteral("omado_create_task")));

        // Snooze task -> snoozedUntil updated, dueAt MUST remain identical, HLC/seq advance
        const QJsonObject snoozeResp = callTool(server, 6, QStringLiteral("omado_snooze_task"), QJsonObject{
            {QStringLiteral("taskId"), taskId},
            {QStringLiteral("minutes"), 20}
        });
        const QJsonObject snoozedTask = extractToolJson(snoozeResp).value(QStringLiteral("task")).toObject();
        QCOMPARE(snoozedTask.value(QStringLiteral("dueAt")).toString(), dueIso);
        QVERIFY(!snoozedTask.value(QStringLiteral("snoozedUntil")).toString().isEmpty());
        QVERIFY(snoozedTask.value(QStringLiteral("hlc")).toString() > hlc1);
        QVERIFY(snoozedTask.value(QStringLiteral("localSeq")).toInteger() > seq1);
        QVERIFY(mutatedTools.contains(QStringLiteral("omado_snooze_task")));

        // omado_get_my_day contains created task
        const QJsonObject myDay = extractToolJson(callTool(server, 7, QStringLiteral("omado_get_my_day")));
        QCOMPARE(myDay.value(QStringLiteral("todayTasks")).toArray().size(), 1);

        // omado_get_mesh_status MUST never expose secrets
        const QString meshRaw = QString::fromUtf8(QJsonDocument(extractToolJson(callTool(server, 8, QStringLiteral("omado_get_mesh_status")))).toJson(QJsonDocument::Compact));
        QVERIFY(!meshRaw.contains(QStringLiteral("K_group")));
        QVERIFY(!meshRaw.contains(QStringLiteral("groupMasterKey")));
        QVERIFY(!meshRaw.contains(QStringLiteral("identityPrivKey")));
        QVERIFY(!meshRaw.contains(QStringLiteral("privateKey")));

        // omado_delete_task soft-deletes task (disappears from My Day)
        const QJsonObject delResp = callTool(server, 9, QStringLiteral("omado_delete_task"), QJsonObject{
            {QStringLiteral("taskId"), taskId}
        });
        QVERIFY(extractToolJson(delResp).value(QStringLiteral("ok")).toBool());
        const QJsonObject myDayAfter = extractToolJson(callTool(server, 10, QStringLiteral("omado_get_my_day")));
        QCOMPARE(myDayAfter.value(QStringLiteral("todayTasks")).toArray().size(), 0);
        QVERIFY(mutatedTools.contains(QStringLiteral("omado_delete_task")));
    }

    void testSkillInstallMergesMcpConfigAtomically() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgPath = dir.filePath(QStringLiteral("mcp_config.json"));
        {
            QFile f(cfgPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(R"({"mcpServers":{"other":{"command":"echo","args":["hi"]}}})");
        }

        QString err;
        QVERIFY2(McpServer::installSkill(dir.path(), &err), qPrintable(err));

        QVERIFY(QFile::exists(dir.filePath(QStringLiteral("skills/omado/SKILL.md"))));
        QFile f(cfgPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject servers = root.value(QStringLiteral("mcpServers")).toObject();
        QVERIFY(servers.contains(QStringLiteral("other")));
        QCOMPARE(servers.value(QStringLiteral("omado")).toObject().value(QStringLiteral("command")).toString(),
                 QStringLiteral("omado"));
        QCOMPARE(servers.value(QStringLiteral("omado")).toObject().value(QStringLiteral("args")).toArray().first().toString(),
                 QStringLiteral("mcp"));
    }
};

QTEST_MAIN(tst_McpServer)
#include "tst_McpServer.moc"
