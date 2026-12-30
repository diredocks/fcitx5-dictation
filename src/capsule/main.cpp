#include <QApplication>
#include <LayerShellQt/Window>

#include <cstdlib>
#include <cstring>

#include "common/capsule_protocol.h"
#include "common/fd.h"

namespace {

int parseSocketFdArg(int argc, char *argv[]) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (std::strcmp(argv[i], "--socket-fd") == 0) {
            char *end = nullptr;
            const long val = std::strtol(argv[i + 1], &end, 10);
            if (end != argv[i + 1] && *end == '\0' && val >= 0) {
                return static_cast<int>(val);
            }
        }
    }
    return -1;
}

} // namespace

int main(int argc, char *argv[]) {
    // Step 1 skeleton: full LayerShellQt wave capsule UI is Step 4.
    fcitx::dictation::UniqueFd socketFd(parseSocketFdArg(argc, argv));
    if (!socketFd.valid()) {
        return 1;
    }

    QApplication app(argc, argv);
    (void)LayerShellQt::Window::get;
    (void)fcitx::dictation::recvCapsuleCommand(socketFd.get());
    return 0;
}
