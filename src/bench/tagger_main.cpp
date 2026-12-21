// SPDX-License-Identifier: GPL-3.0-only
#include "bench/engine_launcher.hpp"
#include "bench/tagger_launcher.hpp"
#include "bench/widget_color_scheme.hpp"
#include "trackknife/core/engine_state.hpp"
#include "workspace/interface_scale.hpp"
#include "workspace/preset_service.hpp"

#include <QApplication>
#include <QIcon>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string_view>

int main(int argc, char** argv) {
    try {
        using namespace trackknife::bench;
        // Preserve the original bytes, including names Qt cannot decode.
        std::vector<std::string> paths;
        bool options = true;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg{argv[i]};
            if (options && arg == "--") {
                options = false;
            } else if (options && (arg == "--help" || arg == "-h")) {
                std::cout
                    << "Usage: melody-tagger [--] [FILE OR FOLDER]...\n"
                       "Open a selection in Melody's tag editor. Without files, show the picker.\n";
                return EXIT_SUCCESS;
            } else {
                paths.push_back(std::filesystem::absolute(arg).native());
            }
        }
        // File names, including those starting with a dash, are never Qt options.
        argc = 1;
        argv[argc] = nullptr;
        applyInterfaceScale(argc, argv);
        QApplication application(argc, argv);
        QApplication::setOrganizationName(QStringLiteral("melody"));
        QApplication::setApplicationName(QStringLiteral("melody"));
        QApplication::setApplicationDisplayName(QStringLiteral("Melody Tagger"));
        QApplication::setDesktopFileName(QStringLiteral("melody-tagger"));
        QApplication::setWindowIcon(QIcon(QStringLiteral(":/melody/melody.svg")));
        followColorSchemes();
        allowLocalEngine(true);
        PresetService presets{trackknife::core::presets_database_path()};
        TaggerLauncher launcher{presets};
        launcher.openFiles(std::move(paths));
        return QApplication::exec();
    } catch (const std::exception& error) {
        std::cerr << "melody-tagger: " << error.what() << "\n";
    } catch (...) {
        std::cerr << "melody-tagger: an unknown error\n";
    }
    return EXIT_FAILURE;
}
