#include "MainWindow.hpp"

#include <filesystem>

#include <QApplication>
#include <QSurfaceFormat>

namespace {

std::filesystem::path ResolveInitialConfig(int argc, char** argv) {
    if (argc >= 2) {
        return std::filesystem::u8path(argv[1]);
    }
    // Автопоиск config/resources.json рядом с рабочим каталогом или выше по дереву сборки
    std::filesystem::path probe = std::filesystem::current_path();
    for (int depth = 0; depth < 5; ++depth) {
        const auto candidate = probe / "config" / "resources.json";
        if (std::filesystem::exists(candidate)) {
            return candidate;
        }
        if (!probe.has_parent_path() || probe.parent_path() == probe) {
            break;
        }
        probe = probe.parent_path();
    }
    return {};
}

} // namespace

int main(int argc, char** argv) {
    QSurfaceFormat fmt;
    fmt.setRenderableType(QSurfaceFormat::OpenGL);
    fmt.setVersion(4, 5);
    fmt.setProfile(QSurfaceFormat::CoreProfile);
    fmt.setDepthBufferSize(24);
    fmt.setSamples(4);
    QSurfaceFormat::setDefaultFormat(fmt);

    QApplication app(argc, argv);
    app.setApplicationName("Dequake Studio");

    dequake::app::MainWindow window(ResolveInitialConfig(argc, argv));
    window.show();

    return app.exec();
}