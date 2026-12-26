// SPDX-License-Identifier: GPL-3.0-only

// Plugins in the status bar -- a few words and a count, pressed to
// show the plugin's panel -- and the links a panel hands on: to another
// plugin's panel, and files into a list.

#include "bench/bench_main_window.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "workspace/plugin_host.hpp"
#include "workspace/workspace.hpp"

#include "bench/animated_panel_dock.hpp"
#include "bench/bench_main_window_helpers.hpp"
#include "bench/file_work_tools.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/musicbrainz_identify_dialog.hpp"
#include "bench/plugin_panel_view.hpp"
#include "bench/plugin_panel_window.hpp"
#include "bench/plugin_status_button.hpp"
#include "bench/post_back.hpp"
#include "trackknife/query/tkq.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/plugins.hpp"

#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QLayout>
#include <QMessageBox>
#include <QPointer>
#include <QTabBar>
#include <QUrl>
#include <QUrlQuery>
#include <QtConcurrent>

#include <algorithm>
#include <memory>

namespace trackknife::bench {

void BenchMainWindow::buildPluginStatuses() {
    qDeleteAll(plugin_statuses_);
    plugin_statuses_.clear();
    plugin_statuses_box_->hide();
    for (const auto& plugin : plugin_host_->enabledPlugins()) {
        for (const auto& status : plugin.statuses) {
            auto* button =
                new PluginStatusButton(*workspace_, plugin, status,
                                       plugin_host_->settingsFor(plugin), plugin_statuses_box_);
            plugin_statuses_.push_back(button);
            plugin_statuses_box_->layout()->addWidget(button);
            connect(button, &QAbstractButton::clicked, this, [this, button, panel = status.panel] {
                if (panel.isEmpty() || !showPluginPanel(button->pluginName(), panel)) {
                    button->refresh();
                }
            });
            connect(button, &PluginStatusButton::visibilityChanged, this, [this] {
                plugin_statuses_box_->setVisible(std::ranges::any_of(
                    plugin_statuses_, [](const auto* each) { return !each->isHidden(); }));
            });
        }
    }
}

bool BenchMainWindow::showPluginPanel(const QString& plugin, const QString& panel,
                                      std::optional<PluginPanelAction> action) {
    const auto found = std::ranges::find_if(plugin_panels_, [&](const auto& slot) {
        return slot->plugin.name == plugin && slot->panel.id == panel;
    });
    if (found == plugin_panels_.end()) {
        return false;
    }
    auto& slot = **found;
    if (slot.window != nullptr) {
        // Its window, in front.
        slot.window->bringForward();
    } else {
        slot.dock->setVisible(true);
        slot.dock->panelToggleAction()->setChecked(true);
        slot.dock->raise();
    }
    if (action) {
        action->inputs = slot.view->inputs();
        slot.view->resetInputs();
        slot.action = std::move(action);
    }
    askPluginPanel(slot);
    return true;
}

bool BenchMainWindow::chooseReleaseForPlugin(const QUrl& url, const bool inside) {
    if (!inside) {
        showMessage(QStringLiteral("A link from outside Melody cannot ask a plugin"), 10'000);
        return true;
    }
    // Said over the plugin's window: the status bar is behind it.
    QWidget* over = this;
    const auto refuse = [&over](const QString& said) {
        auto* box = new QMessageBox(QMessageBox::Warning, QStringLiteral("Choose a release"), said,
                                    QMessageBox::Close, over);
        box->setObjectName(QStringLiteral("bench-release-chooser-refused"));
        box->setAttribute(Qt::WA_DeleteOnClose);
        box->open();
        return true;
    };
    QString why;
    auto asked = parsePluginReleaseChoice(url, &why);
    if (!asked) {
        return refuse(QStringLiteral("Melody cannot choose a release for that link: %1").arg(why));
    }
    for (const auto& slot : plugin_panels_) {
        if (slot->plugin.name == asked->plugin && slot->panel.id == asked->panel &&
            slot->window != nullptr) {
            over = slot->window;
        }
    }
    // Any engine asks MusicBrainz as well as another: this computer's, or
    // the library's where this one is not reached.
    auto work = workspace_->fileWorkOf(EngineKey::local());
    if (work == nullptr) {
        work = workspace_->fileWorkOf(workspace_->libraryKey());
    }
    if (work == nullptr) {
        return refuse(QStringLiteral("No engine is reached to ask MusicBrainz. Settings › Engines "
                                     "says why."));
    }
    DiscForIdentify disc{.artist = asked->artist,
                         .album = asked->album,
                         .release = asked->release,
                         .tracks = {},
                         .labels = {}};
    for (std::size_t index = 0; index < asked->lengths_ms.size(); ++index) {
        const auto title = index < static_cast<std::size_t>(asked->titles.size())
                               ? asked->titles.at(static_cast<qsizetype>(index))
                               : QString{};
        disc.tracks.push_back(
            musicbrainz::LocalTrackDescriptor{.title = title.toStdString(),
                                              .artist = asked->artist.toStdString(),
                                              .album = asked->album.toStdString(),
                                              .track_number = index + 1U,
                                              .disc_number = std::nullopt,
                                              .duration_ms = asked->lengths_ms[index]});
        disc.labels.push_back(title.isEmpty()
                                  ? QStringLiteral("Track %1").arg(index + 1U)
                                  : QStringLiteral("%1 · %2").arg(index + 1U).arg(title));
    }
    auto* dialog = createReleaseChooserDialog(
        engineLookupService(work, this), std::move(disc),
        [this, plugin = asked->plugin, panel = asked->panel,
         action = asked->action](const ChosenRelease& chosen) {
            showPluginPanel(
                plugin, panel,
                PluginPanelAction{.id = action,
                                  .value = chosen.release_id,
                                  .inputs = {},
                                  .more = QJsonObject{{QStringLiteral("medium"),
                                                       static_cast<qint64>(chosen.medium)}}});
        },
        over);
    dialog->show();
    return true;
}

bool BenchMainWindow::openPluginLink(const QUrl& url, const bool inside) {
    // From a browser, a page could have a plugin download or a list filled:
    // these are a panel's to open, within Melody.
    if (!inside) {
        showMessage(QStringLiteral("A link from outside Melody cannot ask a plugin or fill a list"),
                    10'000);
        return true;
    }
    const QUrlQuery query{url};
    if (url.host() == QStringLiteral("panel")) {
        const auto parts = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.size() != 2) {
            showMessage(QStringLiteral("Melody does not know what to do with %1")
                            .arg(url.toDisplayString()),
                        10'000);
            return true;
        }
        std::optional<PluginPanelAction> action;
        if (query.hasQueryItem(QStringLiteral("action"))) {
            action = PluginPanelAction{
                .id = query.queryItemValue(QStringLiteral("action"), QUrl::FullyDecoded),
                .value = query.queryItemValue(QStringLiteral("value"), QUrl::FullyDecoded),
                .inputs = {},
                .more = {}};
        }
        if (!showPluginPanel(parts.at(0), parts.at(1), std::move(action))) {
            showMessage(QStringLiteral("No plugin enabled has the panel %1: enable it under "
                                       "Settings › Plugins")
                            .arg(parts.join(QLatin1Char('/'))),
                        10'000);
        }
        return true;
    }
    if (url.host() == QStringLiteral("library")) {
        QString why;
        const auto parsed = parsePluginLibraryLink(url, &why);
        if (!parsed) {
            showMessage(QStringLiteral("Melody cannot open that library link: %1").arg(why), 8'000);
            return true;
        }
        const auto library_key = workspace_->libraryKey();
        auto* source = workspace_->catalogueOf(library_key);
        if (source == nullptr) {
            if (!parsed->fallback.isEmpty()) {
                QDesktopServices::openUrl(QUrl{parsed->fallback});
            } else {
                showMessage(QStringLiteral("No library engine is connected"), 6'000);
            }
            return true;
        }
        const auto queries = pluginLibraryQueries(*parsed);
        const QString label = !parsed->title.isEmpty()   ? parsed->title
                              : !parsed->album.isEmpty() ? parsed->album
                                                         : parsed->artist;
        auto catalogue = source->openDeferred();
        const QPointer<BenchMainWindow> self{this};
        static_cast<void>(QtConcurrent::run([self, catalogue = std::move(catalogue), library_key,
                                             parsed = *parsed, queries, label] {
            constexpr std::size_t max_rows = 500;
            std::vector<std::string> matched_paths;
            QString matched_query;
            for (const auto& candidate : queries) {
                const auto compiled = query::compile_tkq(candidate.toStdString());
                if (!compiled) {
                    continue;
                }
                auto paths = catalogue->filter_paths(*compiled);
                if (paths && !paths->empty()) {
                    matched_paths = std::move(*paths);
                    matched_query = candidate;
                    break;
                }
            }
            std::vector<LocalTrackRow> rows;
            if (!matched_paths.empty() && parsed.action != PluginLibraryLink::Action::show) {
                if (!parsed.title.isEmpty()) {
                    matched_paths.resize(1U);
                } else if (matched_paths.size() > max_rows) {
                    matched_paths.resize(max_rows);
                }
                if (auto cached = cached_library_rows(*catalogue, matched_paths)) {
                    rows = std::move(*cached);
                }
            }
            std::string first_path = matched_paths.empty() ? std::string{} : matched_paths.front();
            postBack(self, [self, library_key, parsed, label, matched_query,
                            first_path = std::move(first_path), rows = std::move(rows)]() mutable {
                if (first_path.empty()) {
                    if (!parsed.fallback.isEmpty()) {
                        QDesktopServices::openUrl(QUrl{parsed.fallback});
                    } else {
                        self->showMessage(QStringLiteral("Not in library: %1").arg(label), 5'000);
                    }
                    return;
                }
                if (parsed.action == PluginLibraryLink::Action::show) {
                    if (!parsed.title.isEmpty()) {
                        self->locateInLibrary(library_key, std::move(first_path), false);
                    } else if (!parsed.album.isEmpty()) {
                        self->locateInLibrary(library_key, std::move(first_path), true);
                    } else if (auto* panel = self->libraryOf(library_key);
                               panel != nullptr && self->canLocate(library_key)) {
                        int source_tab = 1;
                        for (int index = 0;
                             !library_key.isLocal() && index < self->local_source_tabs_->count();
                             ++index) {
                            if (self->local_source_tabs_->tabData(index).toString() ==
                                library_key.text()) {
                                source_tab = index;
                            }
                        }
                        self->local_source_tabs_->setCurrentIndex(source_tab);
                        self->refreshActiveContext();
                        panel->browser().setQueryMode(true);
                        panel->browser().setSearch(matched_query);
                    } else {
                        self->locateInLibrary(library_key, std::move(first_path), true);
                    }
                    return;
                }
                if (rows.empty()) {
                    self->showMessage(QStringLiteral("Not in library: %1").arg(label), 5'000);
                    return;
                }
                if (parsed.action == PluginLibraryLink::Action::queue) {
                    const auto count = rows.size();
                    self->workspace_->enqueueLocalRequests(std::move(rows), -1, library_key);
                    self->showMessage(count == 1U
                                          ? QStringLiteral("Queued %1 in Up Next").arg(label)
                                          : QStringLiteral("Queued %1 tracks (%2) in Up Next")
                                                .arg(count)
                                                .arg(label),
                                      4'000);
                    return;
                }
                self->workspace_->playFoundRows(std::move(rows), library_key);
            });
        }));
        return true;
    }
    if (url.path() != QStringLiteral("/add")) {
        showMessage(
            QStringLiteral("Melody does not know what to do with %1").arg(url.toDisplayString()),
            10'000);
        return true;
    }
    const auto name = query.queryItemValue(QStringLiteral("name"), QUrl::FullyDecoded).trimmed();
    std::vector<std::string> raw_paths;
    for (const auto& path : query.allQueryItemValues(QStringLiteral("path"), QUrl::FullyDecoded)) {
        // Files on this computer, named whole.
        if (!QDir::isAbsolutePath(path)) {
            continue;
        }
        const auto encoded = QFile::encodeName(path);
        raw_paths.emplace_back(encoded.constData(), static_cast<std::size_t>(encoded.size()));
    }
    if (name.isEmpty() || raw_paths.empty()) {
        showMessage(QStringLiteral("The link names no list, or no files to put in it"), 10'000);
        return true;
    }
    const auto count = raw_paths.size();
    if (!workspace_->openLocalPathsInList(name, std::move(raw_paths))) {
        showMessage(QStringLiteral("The lists are still being opened: try again in a moment"),
                    6'000);
        return true;
    }
    showMessage(count == 1U ? QStringLiteral("Adding to %1…").arg(name)
                            : QStringLiteral("Adding %1 to %2…").arg(count).arg(name),
                4'000);
    return true;
}

} // namespace trackknife::bench
