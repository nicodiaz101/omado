#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>

class LocalRepository;
class SyncEngine;

class McpServer : public QObject {
    Q_OBJECT
public:
    static constexpr const char *kProtocolVersion = "2025-03-26";

    explicit McpServer(LocalRepository *repo, SyncEngine *sync = nullptr, QObject *parent = nullptr);

    // Ejecuta bucle JSON-RPC 2.0 sobre stdin/stdout (stdout 100% limpio para JSON-RPC)
    int runStdio();

    // Procesa un único mensaje JSON-RPC (directamente testeable sin pipes)
    QJsonObject handleMessage(const QJsonObject &request, bool *shouldReply = nullptr);

    // Hook opcional para tests (se invoca tras cada mutación exitosa)
    void setMutationHook(std::function<void(const QString &toolName)> hook);

    // Instala SKILL.md y fusiona "omado" en mcp_config.json de forma atómica (QSaveFile)
    static bool installSkill(const QString &geminiConfigRootOverride = QString(), QString *errorOut = nullptr);

private:
    QJsonObject handleInitialize(const QJsonValue &id);
    QJsonObject handleToolsList(const QJsonValue &id) const;
    QJsonObject handleToolCall(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleResourcesList(const QJsonValue &id) const;
    QJsonObject handleResourceRead(const QJsonValue &id, const QJsonObject &params) const;
    QJsonObject handlePromptsList(const QJsonValue &id) const;
    QJsonObject handlePromptGet(const QJsonValue &id, const QJsonObject &params) const;

    QJsonObject executeTool(const QString &name, const QJsonObject &args, bool &isError);
    void notifyLocalMutation(const QString &toolName, const QString &listId = QString(), bool isToday = true);

    static QJsonObject makeResult(const QJsonValue &id, const QJsonObject &result);
    static QJsonObject makeError(const QJsonValue &id, int code, const QString &message);
    static QJsonObject taskToJson(const struct Task &t);

    LocalRepository *m_repo = nullptr;
    SyncEngine      *m_sync = nullptr;
    std::function<void(const QString &)> m_mutationHook;
};
