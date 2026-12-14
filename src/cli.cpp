#include "cli.h"

#include <QCoreApplication>
#include <cstdio>

namespace {

const char *usage =
    "Usage:\n"
    "  kin                                 open the window\n"
    "  kin --help | --version\n";

} // namespace

bool wantsWindow(const QStringList &args) {
    if (!args.isEmpty() && args.first() != "open")
        return false;
    return qEnvironmentVariableIsSet("WAYLAND_DISPLAY") || qEnvironmentVariableIsSet("DISPLAY")
        || qEnvironmentVariableIsSet("QT_QPA_PLATFORM");
}

int runCli(const QStringList &args) {
    if (args.value(0) == "--version") {
        printf("kin %s\n", KIN_VERSION);
        return 0;
    }
    if (args.value(0) == "--help" || args.value(0) == "help") {
        fputs(usage, stdout);
        return 0;
    }
    fputs(usage, stderr);
    return 1;
}
