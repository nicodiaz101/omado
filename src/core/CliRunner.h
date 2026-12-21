#pragma once

#include <QStringList>

class LocalRepository;
class DaemonService;
class UpdateService;

class CliRunner {
public:
    static int run(const QStringList &args, LocalRepository *repo, UpdateService *updater = nullptr);
};
