// Linux: opens a web page in the person's browser (xdg-open). The shell starts it in the background and ends at once, so no child process is left to the host; the address is an argument, never part of the command.
#pragma once
#include "gui_view.hpp"
#include <cerrno>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace sw::gui {
bool openUrl(const std::string& url) {
    std::string sh = "sh", c = "-c", cmd = "command -v xdg-open >/dev/null 2>&1 || exit 1; xdg-open \"$1\" >/dev/null 2>&1 &", self = "sw", arg = url;
    char* argv[] = {&sh[0], &c[0], &cmd[0], &self[0], &arg[0], nullptr};
    pid_t pid = 0; int st = 0;
    if (posix_spawn(&pid, "/bin/sh", nullptr, nullptr, argv, environ) != 0) return false;
    while (waitpid(pid, &st, 0) < 0) if (errno != EINTR) return true;   // (a host that collects its children itself: the result is not known)
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}
}  // namespace sw::gui
