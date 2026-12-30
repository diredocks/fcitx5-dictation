#include <QApplication>
#include <LayerShellQt/Window>

int main(int argc, char *argv[]) {
    // Step 1 skeleton: full anonymous socketpair IPC and LayerShellQt wave
    // capsule UI will be implemented in Step 4.
    if (argc < 2) {
        return 1;
    }
    QApplication app(argc, argv);
    (void)LayerShellQt::Window::get;
    return 0;
}
