#include <QApplication>
#include <LayerShellQt/Window>

#include <charconv>
#include <span>
#include <string_view>

#include "common/capsule_protocol.h"
#include <fcitx5-dictation/fd.h>

namespace {

int parseSocketFdArg(std::span<char *> args) {
    for (std::size_t i = 1; i + 1 < args.size(); ++i) {
        if (std::string_view(args[i]) == "--socket-fd") {
            const std::string_view raw(args[i + 1]);
            int val = -1;
            const auto [ptr, ec] =
                std::from_chars(raw.data(), raw.data() + raw.size(), val);
            if (ec == std::errc{} && ptr == raw.data() + raw.size() &&
                val >= 0) {
                return val;
            }
        }
    }
    return -1;
}

} // namespace

int main(int argc, char *argv[]) {
    // Minimal helper skeleton; LayerShellQt capsule UI is not implemented yet.
    const std::span<char *> args(argv, argc > 0 ? static_cast<std::size_t>(argc)
                                                : 0);
    fcitx::dictation::UniqueFd socketFd(parseSocketFdArg(args));
    if (!socketFd.valid()) {
        return 1;
    }

    QApplication app(argc, argv);
    (void)LayerShellQt::Window::get;
    (void)fcitx::dictation::recvCapsuleCommand(socketFd.get());
    return 0;
}
