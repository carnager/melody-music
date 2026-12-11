// SPDX-License-Identifier: GPL-3.0-only

// Plugins in the status bar -- a few words and a count, pressed to
// show the plugin's panel -- and the links a panel hands on: to another
// plugin's panel, and files into a list.

#include "bench/bench_main_window.hpp"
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
#include <QDir>
#include <QFile>
#include <QLayout>
#include <QPointer>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <QtConcurrent>

#include <algorithm>
#include <memory>

namespace trackknife::bench {

void BenchMainWindow::buildPluginStatuses() {
    for (auto& slot : plugin_statuses_) {
        // Stopped first, so nothing answers into what goes.
        auto* run = slot->run.data();
        slot->run = nullptr;
        delete run;
        delete slot->button;
    }
    plugin_statuses_.clear();
    plugin_statuses_box_->hide();
    const auto plugins =
        plugin_host_ != nullptr ? plugin_host_->enabledPlugins() : enabledPlugins();
    for (const auto& plugin : plugins) {
        for (const auto& status : plugin.statuses) {
            auto slot = std::make_unique<PluginStatusSlot>();
            slot->plugin = plugin;
            slot->status = status;
            const auto id = QStringLiteral("%1-%2").arg(plugin.name, status.id);
            auto* button = new PluginStatusButton(plugin_statuses_box_);
            button->setObjectName(QStringLiteral("bench-plugin-status-%1").arg(id));
            button->setToolTip(plugin.title);
            // Hidden until it has something to say.
            button->hide();
            // The plugins' in the order found.
            plugin_statuses_box_->layout()->addWidget(button);
            slot->button = button;
            auto* raw = slot.get();
            connect(button, &QAbstractButton::clicked, this, [this, raw] {
                if (raw->status.panel.isEmpty() ||
                    !showPluginPanel(raw->plugin.name, raw->status.panel)) {
                    askPluginStatus(*raw);
                }
            });
            if (const auto minutes = pluginStatusMinutes(plugin, status); minutes > 0) {
                slot->every = new QTimer(button);
                slot->every->setInterval(minutes * 60'000);
                connect(slot->every, &QTimer::timeout, this,
                        [this, raw] { askPluginStatus(*raw); });
                slot->every->start();
            }
            plugin_statuses_.push_back(std::move(slot));
        }
    }
    // Asked once the window is up, not while it is being made.
    QTimer::singleShot(0, this, [this] {
        for (auto& slot : plugin_statuses_) {
            if (slot->run.isNull()) {
                askPluginStatus(*slot);
            }
        }
    });
}

void BenchMainWindow::askPluginStatus(PluginStatusSlot& slot) {
    // One run at a time; asked meanwhile, once more after.
    if (!slot.run.isNull()) {
        slot.again = true;
        return;
    }
    auto* context = new QObject(this);
    slot.run = context;
    auto* raw = &slot;
    const auto told = pluginPlaying(plugin_panel_state_);
    const auto settings = plugin_host_ != nullptr ? plugin_host_->settingsFor(slot.plugin)
                                                  : pluginSettings(slot.plugin);
    runPluginStatus(
        slot.plugin, slot.status, pluginStatusInput(slot.status, told.engine, settings), context,
        [this, raw, context](const PluginOutcome& outcome) {
            if (raw->run != context) {
                return;
            }
            raw->run = nullptr;
            context->deleteLater();
            QString problem;
            const auto content = outcome.succeeded
                                     ? parsePluginStatus(outcome.text.toUtf8(), &problem)
                                     : std::nullopt;
            if (!content) {
                // What it showed stays, saying why it is not current; it
                // never answered, it stays away.
                const auto why = outcome.succeeded ? problem : outcome.text;
                raw->button->setToolTip(
                    QStringLiteral("%1 failed: %2").arg(raw->plugin.title, why));
            } else {
                raw->button->setContent(content->text, content->count);
                raw->button->setToolTip(content->detail.isEmpty() ? raw->plugin.title
                                                                  : content->detail);
                raw->button->setVisible(content->shown());
                // None with anything to say: no gap where they would be.
                plugin_statuses_box_->setVisible(std::ranges::any_of(
                    plugin_statuses_, [](const auto& each) { return !each->button->isHidden(); }));
            }
            if (std::exchange(raw->again, false)) {
                askPluginStatus(*raw);
            }
        });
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
    QString why;
    auto asked = parsePluginReleaseChoice(url, &why);
    if (!asked) {
        showMessage(QStringLiteral("Melody cannot choose a release for that link: %1").arg(why),
                    10'000);
        return true;
    }
    // Any engine asks MusicBrainz as well as another: this computer's.
    auto work = workspace_->fileWorkOf(EngineKey::local());
    if (work == nullptr) {
        showMessage(QStringLiteral("This computer's engine is not reached: MusicBrainz cannot be "
                                   "asked"),
                    10'000);
        return true;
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
    // Over the plugin's window, where it has one.
    QWidget* over = this;
    for (const auto& slot : plugin_panels_) {
        if (slot->plugin.name == asked->plugin && slot->panel.id == asked->panel &&
            slot->window != nullptr) {
            over = slot->window;
        }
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
        std::shared_ptr<engine::Catalogue> catalogue{source->openDeferred()};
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
                if (auto cached = catalogue->cached_tracks(matched_paths)) {
                    rows.reserve(cached->size());
                    for (auto& track : *cached) {
                        rows.push_back(cached_library_row(std::move(track)));
                    }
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
                    self->refreshUpNext();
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
