// SPDX-License-Identifier: GPL-3.0-only

// Plugin actions in the context menus -- the tracks chosen handed
// to a plugin's program, its result a notification or the clipboard.

#include "bench/bench_main_window.hpp"
#include "bench/desktop_notifier.hpp"
#include "trackknife/engine/catalogue.hpp"
#include "trackknife/engine/remote_file_work.hpp"
#include "workspace/plugin_host.hpp"
#include "workspace/plugin_triggers.hpp"
#include "workspace/workspace.hpp"

#include "bench/animated_panel_dock.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/output_icons.hpp"
#include "bench/panel_image_cache.hpp"
#include "bench/plugin_list_window.hpp"
#include "bench/plugin_panel_view.hpp"
#include "bench/plugin_panel_window.hpp"
#include "bench/plugin_status_button.hpp"
#include "trackknife/engine/artist_images.hpp"
#include "trackknife/query/tkq.hpp"
#include "uicommon/queue_table_view.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/plugins.hpp"
#include "workspace/sources.hpp"

#include <QClipboard>
#include <QDebug>
#include <QDesktopServices>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QInputDialog>
#include <QLayout>
#include <QMenu>
#include <QMenuBar>
#include <QMetaObject>
#include <QNetworkReply>
#include <QPointer>
#include <QProgressDialog>
#include <QScopedValueRollback>
#include <QSettings>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QUrlQuery>
#include <QtConcurrent>

#include <algorithm>
#include <functional>
#include <memory>

namespace trackknife::bench {

void BenchMainWindow::buildPluginTriggers() {
    workspace_->triggers_->reload(*plugin_host_);
    auto* menu = workspace_menu_->findChild<QMenu*>(QStringLiteral("menu-run-plugins"));
    if (menu == nullptr) {
        workspace_menu_->addSeparator();
        menu = workspace_menu_->addMenu(tr("Run"));
        menu->setObjectName(QStringLiteral("menu-run-plugins"));
    }
    menu->clear();
    for (const auto& plugin : plugin_host_->enabledPlugins()) {
        for (const auto& trigger : plugin.triggers) {
            if (!std::ranges::contains(trigger.on, PluginTrigger::When::hand)) {
                continue;
            }
            auto* action = menu->addAction(trigger.label);
            action->setObjectName(
                QStringLiteral("action-run-plugin-%1-%2").arg(plugin.name, trigger.id));
            action->setToolTip(plugin.description.isEmpty() ? plugin.title : plugin.description);
            connect(action, &QAction::triggered, this, [this, name = plugin.name, id = trigger.id] {
                workspace_->triggers_->runByHand(name, id);
            });
        }
    }
    menu->menuAction()->setVisible(!menu->isEmpty());
}

void BenchMainWindow::addPluginAction(QMenu* menu, const Plugin& plugin, const PluginAction& action,
                                      const RunPluginAction& run) {
    auto* entry = menu->addAction(action.label);
    entry->setObjectName(QStringLiteral("action-plugin-%1-%2").arg(plugin.name, action.id));
    entry->setToolTip(plugin.description.isEmpty() ? plugin.title : plugin.description);
    connect(entry, &QAction::triggered, this, [run, plugin, action] { run(plugin, action); });
}

void BenchMainWindow::addPluginActions(QMenu* menu, std::vector<Plugin> plugins,
                                       const RunPluginAction& run) {
    // Only plugins with actions: one that only fills a panel or finds
    // lyrics has nothing to offer here.
    std::erase_if(plugins, [](const Plugin& plugin) { return plugin.actions.empty(); });
    // A few entries stand in the menu itself; more go in a submenu for each
    // plugin, under its name, so many plugins still leave a short menu.
    std::size_t count = 0U;
    for (const auto& plugin : plugins) {
        count += plugin.actions.size();
    }
    for (const auto& plugin : plugins) {
        auto* into = menu;
        if (count > flat_plugin_actions) {
            into = menu->addMenu(plugin.title);
            into->setObjectName(QStringLiteral("menu-plugin-%1").arg(plugin.name));
        }
        for (const auto& action : plugin.actions) {
            addPluginAction(into, plugin, action, run);
        }
    }
}

void BenchMainWindow::addTrackPluginActions(QMenu& menu, const std::function<QMenu*()>& submenu,
                                            const ListTab& tab) {
    auto plugins = plugin_host_->enabledPlugins();
    std::vector<PluginTrack> chosen;
    for (const int index : ui::selectedTrackRows(*tab.view)) {
        const auto& row = tab.model->rows().at(static_cast<std::size_t>(index));
        chosen.push_back(PluginTrack{.path = row.raw_path,
                                     .title = row.title,
                                     .artist = row.artist,
                                     .album = row.album,
                                     .album_artist = row.album_artist,
                                     .date = row.date,
                                     .track_number = row.track_number});
    }
    const RunPluginAction run = [this, chosen = std::move(chosen),
                                 engine = EngineKey::of(tab.document)](const Plugin& plugin,
                                                                       const PluginAction& action) {
        runPlugin(plugin, action, chosen, engine);
    };
    bool grouped = false;
    for (auto& plugin : plugins) {
        std::erase_if(plugin.actions, [&](const PluginAction& action) {
            const auto place = pluginActionPlace(plugin.name, action.id);
            if (place == TrackMenuPlace::menu) {
                addPluginAction(&menu, plugin, action, run);
            }
            return place != TrackMenuPlace::submenu;
        });
        grouped = grouped || !plugin.actions.empty();
    }
    if (grouped) {
        addPluginActions(submenu(), std::move(plugins), run);
    }
}

void BenchMainWindow::runPlugin(const Plugin& plugin, const PluginAction& action,
                                std::vector<PluginTrack> tracks, const EngineKey& engine) {
    if (tracks.empty()) {
        return;
    }
    const auto [told, music_folders] = workspace_->pluginLibrary(engine);
    auto albums = pluginAlbums(std::move(tracks), music_folders);
    const auto settings = plugin_host_->settingsFor(plugin);
    // One run per album, or one with them all.
    const auto enqueue = [&](QByteArray input) {
        showMessage(QStringLiteral("%1…").arg(action.label), 0);
        auto on_done = [this, title = plugin.title, label = action.label,
                        result = action.result](const PluginOutcome& outcome) {
            if (!outcome.succeeded) {
                showMessage(QStringLiteral("%1 failed: %2").arg(label, outcome.text), 10'000);
                return;
            }
            // Rows in a window of their own.
            if (result == PluginAction::Result::list) {
                QString problem;
                const auto list = parsePluginList(outcome.text.toUtf8(), &problem);
                if (!list) {
                    showMessage(QStringLiteral("%1: %2").arg(label, problem), 10'000);
                    return;
                }
                auto* window = new PluginListWindow(title, *list, this);
                window->setAttribute(Qt::WA_DeleteOnClose);
                window->show();
                showMessage(QStringLiteral("%1: done").arg(label), 4'000);
                return;
            }
            // One or more http, https or melody links to open, one per line.
            if (result == PluginAction::Result::url) {
                int opened = 0;
                for (const auto& raw : outcome.text.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
                    const auto trimmed = raw.trimmed();
                    if (trimmed.isEmpty()) {
                        continue;
                    }
                    const QUrl url{trimmed};
                    const auto scheme = url.scheme();
                    if (!url.isValid() ||
                        (scheme != QStringLiteral("http") && scheme != QStringLiteral("https") &&
                         scheme != QStringLiteral("melody"))) {
                        showMessage(QStringLiteral("%1: cannot open %2").arg(label, trimmed),
                                    10'000);
                        return;
                    }
                    if (scheme == QStringLiteral("melody")) {
                        openLinkUrl(url);
                    } else {
                        QDesktopServices::openUrl(url);
                    }
                    ++opened;
                }
                if (opened > 0) {
                    showMessage(QStringLiteral("%1: done").arg(label), 4'000);
                }
                return;
            }
            const bool notify = result == PluginAction::Result::notify ||
                                result == PluginAction::Result::notify_and_copy;
            const bool copy = result == PluginAction::Result::copy ||
                              result == PluginAction::Result::notify_and_copy;
            if (copy && !outcome.text.isEmpty()) {
                QGuiApplication::clipboard()->setText(outcome.text);
            }
            if (notify && workspace_->notifier_ != nullptr && !outcome.text.isEmpty()) {
                workspace_->notifier_->announce(title, outcome.text);
            }
            showMessage(outcome.text.isEmpty() ? QStringLiteral("%1: done").arg(label)
                        : copy ? QStringLiteral("%1: %2 (copied)").arg(label, outcome.text)
                               : QStringLiteral("%1: %2").arg(label, outcome.text),
                        10'000);
        };
        plugin_host_->enqueueAction(plugin, action, std::move(input), *this, std::move(on_done));
    };
    if (action.scope == PluginAction::Scope::albums) {
        for (const auto& album : albums) {
            enqueue(pluginInput(action, told, {album}, music_folders, settings));
        }
    } else {
        enqueue(pluginInput(action, told, albums, music_folders, settings));
    }
}

void BenchMainWindow::addLibraryPluginActions(LocalLibraryPanel* panel, const EngineKey& engine) {
    const QPointer<LocalLibraryPanel> guard{panel};
    panel->setMenuExtras([this, guard, engine](QMenu* menu,
                                               std::vector<persistence::LibraryEntry> entries) {
        menu->addSeparator();
        addPluginActions(
            menu, plugin_host_->enabledPlugins(),
            [this, guard, engine, entries](const Plugin& plugin, const PluginAction& action) {
                if (!guard || entries.empty()) {
                    return;
                }
                // Each entry on its own, so an album's tracks keep what its
                // entry says of it; the plugin runs once all are known.
                struct Gathered {
                    std::size_t waiting{0};
                    std::vector<PluginTrack> tracks;
                };
                auto gathered = std::make_shared<Gathered>();
                gathered->waiting = entries.size();
                for (const auto& entry : entries) {
                    guard->browser().resolveEntries(
                        {entry}, [this, gathered, entry, plugin, action,
                                  engine](const std::vector<std::string>& paths) {
                            const bool album = entry.kind == persistence::LibraryEntryKind::album;
                            const bool track = entry.kind == persistence::LibraryEntryKind::track;
                            const bool artist = entry.kind == persistence::LibraryEntryKind::artist;
                            // What the entry says of its tracks: an artist its
                            // name, an album its own, a track all of it.
                            const auto artist_name =
                                entry.artist.empty() ? entry.label : entry.artist;
                            const auto album_name =
                                album && entry.album.empty() ? entry.label : entry.album;
                            for (const auto& path : paths) {
                                gathered->tracks.push_back(PluginTrack{
                                    .path = path,
                                    .title = track ? entry.title : std::string{},
                                    .artist = track    ? entry.artist
                                              : artist ? artist_name
                                                       : std::string{},
                                    .album = album || track ? album_name : std::string{},
                                    .album_artist = album || artist ? artist_name : std::string{},
                                    .date = album || track ? entry.date : std::string{},
                                    .track_number = {}});
                            }
                            if (--gathered->waiting == 0U) {
                                runPlugin(plugin, action, std::move(gathered->tracks), engine);
                            }
                        });
                }
            });
    });
}

QWidget* BenchMainWindow::PluginPanelDock::holder() const {
    return dock != nullptr ? static_cast<QWidget*>(dock) : window;
}

bool BenchMainWindow::PluginPanelDock::active() const {
    return window != nullptr ? !window->isHidden() : shown;
}

namespace {

// A path belongs to the playing engine. Artist lists without a track
// normally belong to the library.
EngineKey artistImageEngine(const Workspace& workspace, const QUrl& url) {
    const auto* playing = workspace.linkOf(workspace.transport_);
    const auto library = workspace.libraryKey();
    if (playing && (!QUrlQuery{url}.queryItemValue(QStringLiteral("path")).isEmpty() ||
                    !workspace.fileWorkOf(library))) {
        return playing->key;
    }
    return library;
}

void changeArtistImage(BenchMainWindow* window, const std::shared_ptr<engine::RemoteFileWork>& work,
                       const QString& artist, const QUrl& source) {
    auto* progress = new QProgressDialog(QObject::tr("Updating image for %1…").arg(artist),
                                         QObject::tr("Cancel"), 0, 0, window);
    progress->setWindowModality(Qt::WindowModal);
    progress->setMinimumDuration(500);
    progress->setValue(0);
    core::CancellationSource cancel;
    QObject::connect(progress, &QProgressDialog::canceled, progress,
                     [cancel]() mutable { cancel.request_cancellation(); });
    const auto finish = [window, progress, artist](const QString& problem) {
        progress->hide();
        progress->deleteLater();
        if (problem.isEmpty()) {
            PanelImageCache::instance().invalidateArtist(artist);
            window->statusBar()->showMessage(QObject::tr("Updated image for %1.").arg(artist),
                                             4000);
        } else if (!progress->wasCanceled()) {
            window->statusBar()->showMessage(problem, 10000);
        }
    };
    const auto upload = [progress, work, artist, source, finish,
                         token = cancel.token()](QByteArray data) {
        auto* watcher = new QFutureWatcher<core::Result<void>>(progress);
        QObject::connect(watcher, &QFutureWatcherBase::finished, progress, [watcher, finish] {
            auto result = watcher->result();
            finish(result ? QString{} : QString::fromStdString(result.error().message));
        });
        watcher->setFuture(QtConcurrent::run([work, name = artist.toStdString(), source, token,
                                              data = std::move(data)]() -> core::Result<void> {
            if (source.isEmpty()) {
                return work->set_artist_image(name, std::nullopt, token);
            }
            if (source.isLocalFile()) {
                auto bytes = engine::read_picked_artist_image(
                    QFile::encodeName(source.toLocalFile()).toStdString());
                if (!bytes) {
                    return std::unexpected(bytes.error());
                }
                return work->set_artist_image(name, *bytes, token);
            }
            return work->set_artist_image(
                name,
                std::span{reinterpret_cast<const std::uint8_t*>(data.constData()),
                          static_cast<std::size_t>(data.size())},
                token);
        }));
    };
    if (source.isEmpty() || source.isLocalFile()) {
        upload({});
        return;
    }
    // A pasted link is fetched on this client. The engine receives the
    // same bounded upload as it would for a file, never a URL to fetch.
    auto* network = new QNetworkAccessManager(progress);
    QNetworkRequest request{source};
    request.setTransferTimeout(15000);
    auto* reply = network->get(request);
    QObject::connect(progress, &QProgressDialog::canceled, reply, &QNetworkReply::abort);
    constexpr qint64 limit = engine::maximum_artist_image_bytes;
    reply->setReadBufferSize(limit + 1);
    QObject::connect(reply, &QNetworkReply::readyRead, reply, [reply] {
        if (reply->bytesAvailable() > limit) {
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, progress, [reply, upload, finish] {
        const auto status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() != QNetworkReply::NoError || status != 200 ||
            reply->bytesAvailable() == 0 || reply->bytesAvailable() > limit) {
            finish(
                QObject::tr("Could not download the image. Use a direct image link up to 16 MiB."));
            return;
        }
        upload(reply->readAll());
    });
}

void artistImageMenu(BenchMainWindow* window, const QUrl& source, const QPoint& position) {
    const auto artist =
        QUrlQuery{source}.queryItemValue(QStringLiteral("artist"), QUrl::FullyDecoded);
    const auto work =
        window->workspace().fileWorkOf(EngineKey::fromText(source.fragment(QUrl::FullyDecoded)));
    if (!work) {
        window->statusBar()->showMessage(QObject::tr("The artist’s engine is unavailable."), 6000);
        return;
    }
    auto* menu = new QMenu(window);
    menu->setAttribute(Qt::WA_DeleteOnClose);
    menu->addSection(artist);
    auto* file =
        menu->addAction(QObject::tr("Choose image from file…"), window, [window, artist, work] {
            auto* dialog = new QFileDialog(window, QObject::tr("Artist image for %1").arg(artist));
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setFileMode(QFileDialog::ExistingFile);
            dialog->setNameFilter(QObject::tr(
                "Images (*.jpg *.jpeg *.png *.webp *.gif *.bmp *.tif *.tiff);;All files (*)"));
            QObject::connect(dialog, &QFileDialog::fileSelected, window,
                             [window, artist, work](const QString& path) {
                                 if (!path.isEmpty()) {
                                     changeArtistImage(window, work, artist,
                                                       QUrl::fromLocalFile(path));
                                 }
                             });
            dialog->open();
        });
    file->setObjectName(QStringLiteral("action-artist-image-file"));
    auto* link =
        menu->addAction(QObject::tr("Use image from link…"), window, [window, artist, work] {
            auto* dialog = new QInputDialog(window);
            dialog->setAttribute(Qt::WA_DeleteOnClose);
            dialog->setWindowTitle(QObject::tr("Artist image for %1").arg(artist));
            dialog->setLabelText(QObject::tr("Direct image link (http or https)"));
            QObject::connect(dialog, &QInputDialog::textValueSelected, window,
                             [window, artist, work](const QString& text) {
                                 const QUrl url{text.trimmed()};
                                 if (!url.isValid() || url.host().isEmpty() ||
                                     (url.scheme() != QStringLiteral("http") &&
                                      url.scheme() != QStringLiteral("https"))) {
                                     window->statusBar()->showMessage(
                                         QObject::tr("Enter an HTTP or HTTPS image link."), 6000);
                                     return;
                                 }
                                 changeArtistImage(window, work, artist, url);
                             });
            dialog->open();
        });
    link->setObjectName(QStringLiteral("action-artist-image-link"));
    menu->addSeparator();
    menu->addAction(QObject::tr("Use automatic image"), window,
                    [window, artist, work] { changeArtistImage(window, work, artist, {}); });
    menu->popup(position);
}

} // namespace

void BenchMainWindow::buildPluginPanels() {
    // Wire engine-served panel image URLs (`melody://artist-image?...` and
    // `melody://album-cover?...`) so panels can ask the engine asynchronously
    // without blocking or local paths.
    PanelImageCache::instance().setEngineImageFetcher([self = QPointer{this}](
                                                          const QUrl& url, const int max_edge,
                                                          QObject* receiver,
                                                          std::function<void(QByteArray)> done) {
        if (self.isNull() || self->workspace_ == nullptr) {
            done({});
            return;
        }
        if (url.host() == QStringLiteral("album-cover")) {
            const QUrlQuery query{url};
            PluginLibraryLink target{
                .action = PluginLibraryLink::Action::show,
                .artist =
                    query.queryItemValue(QStringLiteral("artist"), QUrl::FullyDecoded).trimmed(),
                .album =
                    query.queryItemValue(QStringLiteral("album"), QUrl::FullyDecoded).trimmed(),
                .title = {},
                .artist_mbid =
                    query.queryItemValue(QStringLiteral("mbid"), QUrl::FullyDecoded).trimmed(),
                .fallback = {}};
            const auto queries = pluginLibraryQueries(target);
            auto* source = self->workspace_->catalogueOf(self->workspace_->libraryKey());
            if (target.album.isEmpty() || queries.isEmpty() || source == nullptr) {
                done({});
                return;
            }
            auto catalogue = source->openDeferred();
            const QPointer<QObject> guard{receiver};
            static_cast<void>(QtConcurrent::run([catalogue = std::move(catalogue), queries, guard,
                                                 done = std::move(done)]() mutable {
                QByteArray bytes;
                for (const auto& candidate : queries) {
                    const auto compiled = query::compile_tkq(candidate.toStdString());
                    if (!compiled) {
                        continue;
                    }
                    auto paths = catalogue->filter_paths(*compiled);
                    if (paths && !paths->empty()) {
                        if (auto art = catalogue->artwork(paths->front()); art && !art->empty()) {
                            bytes = QByteArray(reinterpret_cast<const char*>(art->data()),
                                               static_cast<qsizetype>(art->size()));
                        }
                        break;
                    }
                }
                if (!guard.isNull()) {
                    QMetaObject::invokeMethod(
                        guard.data(),
                        [guard, bytes = std::move(bytes), done = std::move(done)]() mutable {
                            if (!guard.isNull()) {
                                done(bytes);
                            }
                        },
                        Qt::QueuedConnection);
                }
            }));
            return;
        }
        if (url.host() != QStringLiteral("artist-image")) {
            done({});
            return;
        }
        const QUrlQuery query{url};
        const auto path = query.queryItemValue(QStringLiteral("path"), QUrl::FullyDecoded);
        const auto artist = query.queryItemValue(QStringLiteral("artist"), QUrl::FullyDecoded);
        const auto mbid = query.queryItemValue(QStringLiteral("mbid"), QUrl::FullyDecoded);
        const auto key = url.hasFragment() ? EngineKey::fromText(url.fragment(QUrl::FullyDecoded))
                                           : artistImageEngine(*self->workspace_, url);
        auto work = self->workspace_->fileWorkOf(key);
        if (!work) {
            done({});
            return;
        }
        const QPointer<QObject> guard{receiver};
        static_cast<void>(
            QtConcurrent::run([work = std::move(work), raw_path = path.toLocal8Bit().toStdString(),
                               artist = artist.toStdString(), mbid = mbid.toStdString(), max_edge,
                               guard, done = std::move(done)]() mutable {
                QByteArray bytes;
                if (auto found = work->artist_image(raw_path, artist, mbid, max_edge);
                    found && !found->empty()) {
                    bytes = QByteArray(reinterpret_cast<const char*>(found->data()),
                                       static_cast<qsizetype>(found->size()));
                }
                if (!guard.isNull()) {
                    QMetaObject::invokeMethod(
                        guard.data(),
                        [guard, bytes = std::move(bytes), done = std::move(done)]() mutable {
                            if (!guard.isNull()) {
                                done(bytes);
                            }
                        },
                        Qt::QueuedConnection);
                }
            }));
    });
    auto existing = std::move(plugin_panels_);
    plugin_panels_.clear();
    delete plugin_window_entries_.data();
    plugin_window_entries_ = new QObject(this);
    // The windows' entries in Workspace, after its own.
    QMenu* workspace = workspace_menu_;
    bool entries = false;
    const auto add_window_entry = [&](const Plugin& plugin, const PluginPanel& panel,
                                      const QString& id) {
        if (workspace == nullptr) {
            return;
        }
        if (!entries) {
            auto* line = new QAction(plugin_window_entries_.data());
            line->setSeparator(true);
            workspace->addAction(line);
            entries = true;
        }
        auto* entry =
            new QAction(panel.label + QStringLiteral("\u2026"), plugin_window_entries_.data());
        entry->setObjectName(QStringLiteral("action-show-plugin-panel-%1").arg(id));
        entry->setToolTip(plugin.description.isEmpty() ? plugin.title : plugin.description);
        connect(entry, &QAction::triggered, this, [this, name = plugin.name, panel_id = panel.id] {
            showPluginPanel(name, panel_id, std::nullopt);
        });
        workspace->addAction(entry);
    };
    const auto plugins = plugin_host_->enabledPlugins();
    std::vector<PluginPanelDock*> kept_active;
    {
        const QScopedValueRollback restore{restoring_panels_, true};
        for (const auto& plugin : plugins) {
            for (const auto& panel : plugin.panels) {
                const auto id = QStringLiteral("%1-%2").arg(plugin.name, panel.id);
                const auto found = std::ranges::find_if(existing, [&](const auto& slot) {
                    return slot != nullptr && slot->plugin.name == plugin.name &&
                           slot->panel.id == panel.id && slot->panel.window == panel.window;
                });
                if (found != existing.end()) {
                    auto slot = std::move(*found);
                    slot->plugin = plugin;
                    slot->panel = panel;
                    slot->view->setLabel(panel.label);
                    if (slot->window != nullptr) {
                        slot->window->setWindowTitle(panel.label);
                        add_window_entry(plugin, panel, id);
                    } else if (slot->dock != nullptr) {
                        slot->dock->setTitle(panel.label);
                        slot->dock->panelToggleAction()->setToolTip(
                            plugin.description.isEmpty() ? plugin.title : plugin.description);
                    }
                    if (slot->active()) {
                        kept_active.push_back(slot.get());
                    } else {
                        slot->asked.reset();
                    }
                    plugin_panels_.push_back(std::move(slot));
                    continue;
                }

                auto slot = std::make_unique<PluginPanelDock>();
                slot->plugin = plugin;
                slot->panel = panel;
                PluginPanelView* view = nullptr;
                auto* raw = slot.get();
                if (panel.window) {
                    // A window of its own, opened from Workspace, its
                    // status or a link -- never with the side panels.
                    auto* window = new PluginPanelWindow(
                        panel.label, QStringLiteral("plugin-panels/%1").arg(id), this);
                    window->setObjectName(QStringLiteral("bench-plugin-panel-%1").arg(id));
                    view = new PluginPanelView(panel.label, window);
                    window->setContent(view);
                    slot->window = window;
                    connect(window, &PluginPanelWindow::closed, this, [raw] {
                        raw->asked.reset();
                        if (!raw->again.isNull()) {
                            raw->again->stop();
                        }
                    });
                    add_window_entry(plugin, panel, id);
                } else {
                    auto* dock = new AnimatedPanelDock(
                        panel.label, QStringLiteral("plugin-panels/%1").arg(id), this);
                    dock->setObjectName(QStringLiteral("bench-plugin-panel-%1").arg(id));
                    dock->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
                    view = new PluginPanelView(panel.label, dock);
                    dock->setPanelContent(view);
                    addDockWidget(Qt::RightDockWidgetArea, dock);
                    slot->dock = dock;
                    watchSidePanel(dock);
                    connect(dock, &QDockWidget::visibilityChanged, this,
                            [this, raw](const bool visible) {
                                raw->shown = visible;
                                if (!visible) {
                                    if (!raw->again.isNull() && raw->again->isActive()) {
                                        raw->again->stop();
                                        raw->asked.reset();
                                    }
                                    if (raw->dock->isHidden()) {
                                        raw->asked.reset();
                                    }
                                    return;
                                }
                                if (restoring_panels_) {
                                    return;
                                }
                                const auto stopped =
                                    plugin_panel_state_.status == QStringLiteral("stopped") ||
                                    plugin_panel_state_.entry.isEmpty();
                                const auto entry = stopped ? QString{} : plugin_panel_state_.entry;
                                if (!raw->asked.has_value() || *raw->asked != entry) {
                                    askPluginPanel(*raw);
                                }
                            });
                }
                slot->view = view;
                // Asked again about the same when its answer asked,
                // if it still shows and nothing else is being asked.
                slot->again = new QTimer(view);
                slot->again->setSingleShot(true);
                connect(slot->again, &QTimer::timeout, this, [this, raw] {
                    if (!raw->active() || !raw->run.isNull()) {
                        return;
                    }
                    ++raw->agains;
                    askPluginPanel(*raw);
                });
                // Pressed, asked again -- told what was pressed.
                connect(view, &PluginPanelView::actionRequested, this,
                        [this, raw](const QString& action, const QString& value) {
                            raw->action = PluginPanelAction{.id = action,
                                                            .value = value,
                                                            .inputs = raw->view->inputs(),
                                                            .more = {}};
                            askPluginPanel(*raw);
                        });
                connect(view, &PluginPanelView::artistImageMenuRequested, this,
                        [this](const QUrl& source, const QPoint& position) {
                            artistImageMenu(this, source, position);
                        });
                connect(view, &PluginPanelView::refreshRequested, this,
                        [this, raw] { askPluginPanel(*raw); });
                if (slot->window != nullptr) {
                    plugin_panels_.push_back(std::move(slot));
                    continue;
                }
                auto* dock = slot->dock;
                auto* toggle = dock->panelToggleAction();
                toggle->setObjectName(QStringLiteral("action-show-plugin-panel-%1").arg(id));
                toggle->setToolTip(plugin.description.isEmpty() ? plugin.title
                                                                : plugin.description);
                // Opened, it asks about what plays now.
                connect(toggle, &QAction::triggered, this, [this, raw](const bool shown) {
                    if (shown) {
                        raw->dock->raise();
                        askPluginPanel(*raw);
                    } else {
                        raw->asked.reset();
                    }
                });
                // Enabled, its panel is there -- shown with the rest.
                dock->setPanelVisible(panelsShown(), false);
                plugin_panels_.push_back(std::move(slot));
            }
        }
        // Tear down panels that were disabled, removed, or changed window mode.
        for (auto& slot : existing) {
            if (!slot) {
                continue;
            }
            auto* run = slot->run.data();
            slot->run = nullptr;
            delete run;
            if (!slot->again.isNull()) {
                slot->again->stop();
            }
            if (slot->dock != nullptr) {
                slot->dock->hideWithoutSaving();
            }
            delete slot->holder();
        }
        paintPanelIcons();
        styleSidebars();
        rebuildPanelsMenu();
        tabOpenSidePanels();
    }
    // Refresh kept active panels in place so updated settings take effect
    // without losing scroll position or input focus.
    for (auto* slot : kept_active) {
        askPluginPanel(*slot);
    }
    refreshLyrics(plugin_panel_state_);
    refreshPluginPanels(plugin_panel_state_);
    QTimer::singleShot(0, this, &BenchMainWindow::tabOpenSidePanels);
}

void BenchMainWindow::paintPanelIcons() {
    if (lyrics_dock_ != nullptr) {
        lyrics_dock_->setWindowIcon(
            svgIcon(QStringLiteral(":/melody/panels/lyrics.svg"), palette()));
    }
    for (const auto& slot : plugin_panels_) {
        // An icon that is not there, or no SVG, leaves the label -- and a
        // window, Melody's.
        slot->holder()->setWindowIcon(
            slot->panel.icon.isEmpty() ? QIcon{} : svgIcon(slot->panel.icon, palette()));
    }
}

namespace {

[[nodiscard]] AnimatedPanelDock* panelForDockTab(const QTabBar* bar, const int index,
                                                 const std::vector<AnimatedPanelDock*>& panels) {
    if (bar == nullptr || index < 0 || index >= bar->count()) {
        return nullptr;
    }
    // Qt's QMainWindowLayout stores the QDockWidget* pointer in each dock
    // tab's tabData; match by pointer first, falling back to title order.
    if (const auto raw = bar->tabData(index).value<quintptr>(); raw != 0U) {
        for (auto* panel : panels) {
            if (reinterpret_cast<quintptr>(static_cast<QDockWidget*>(panel)) == raw) {
                return panel;
            }
        }
    }
    const auto title = bar->tabText(index);
    int occurrence = 0;
    for (int i = 0; i < index; ++i) {
        if (bar->tabText(i) == title) {
            ++occurrence;
        }
    }
    AnimatedPanelDock* fallback = nullptr;
    int seen = 0;
    for (auto* panel : panels) {
        if (panel->isHidden() || panel->windowTitle() != title) {
            continue;
        }
        fallback = panel;
        if (seen++ == occurrence) {
            return panel;
        }
    }
    return fallback;
}

} // namespace

void BenchMainWindow::watchSidePanelTabBars() {
    for (auto* bar : findChildren<QTabBar*>(QString{}, Qt::FindDirectChildrenOnly)) {
        if (bar->property("bench-order-watched").toBool()) {
            continue;
        }
        bar->setProperty("bench-order-watched", true);
        connect(bar, &QTabBar::tabMoved, this, [this](int, int) {
            if (!restoring_panels_) {
                saveSidePanelOrder();
            }
        });
    }
}

void BenchMainWindow::saveSidePanelOrder() {
    const auto panels = sidePanels();
    QStringList ordered;
    for (const auto* bar : findChildren<QTabBar*>(QString{}, Qt::FindDirectChildrenOnly)) {
        for (int index = 0; index < bar->count(); ++index) {
            if (const auto* panel = panelForDockTab(bar, index, panels); panel != nullptr) {
                const auto key = panel->settingsKey();
                if (!key.isEmpty() && !ordered.contains(key)) {
                    ordered.push_back(key);
                }
            }
        }
    }
    if (ordered.isEmpty()) {
        return;
    }
    // Keep any hidden or currently disabled panels' remembered slots after the
    // visible tabs so temporarily hiding a panel does not forget its order.
    const auto previous = QSettings{}.value(QStringLiteral("panels/order")).toStringList();
    for (const auto& key : previous) {
        if (!key.isEmpty() && !ordered.contains(key)) {
            ordered.push_back(key);
        }
    }
    QSettings{}.setValue(QStringLiteral("panels/order"), ordered);
    rebuildPanelsMenu();
}

void BenchMainWindow::arrangeSidePanelTabs() {
    const QScopedValueRollback restore{restoring_panels_, true};
    const auto active_key = QSettings{}.value(QStringLiteral("panels/active")).toString();
    const auto panels = sidePanels();
    for (const auto area : {Qt::LeftDockWidgetArea, Qt::RightDockWidgetArea}) {
        AnimatedPanelDock* first = nullptr;
        AnimatedPanelDock* previous = nullptr;
        AnimatedPanelDock* active = nullptr;
        std::vector<AnimatedPanelDock*> open_panels;
        for (auto* panel : panels) {
            if (panel->isHidden() || dockWidgetArea(panel) != area) {
                continue;
            }
            open_panels.push_back(panel);
            if (first == nullptr) {
                first = panel;
            } else if (!tabifiedDockWidgets(first).contains(panel)) {
                tabifyDockWidget(previous, panel);
            }
            previous = panel;
            if (!active_key.isEmpty() && panel->settingsKey() == active_key) {
                active = panel;
            }
        }
        if (open_panels.size() > 1U) {
            if (auto* window_layout = layout(); window_layout != nullptr) {
                window_layout->activate();
            }
            // Reorder Qt's dock tab bar to match the saved panel order when
            // docks were already tabified in a different sequence.
            for (auto* bar : findChildren<QTabBar*>(QString{}, Qt::FindDirectChildrenOnly)) {
                std::vector<AnimatedPanelDock*> expected;
                for (auto* panel : open_panels) {
                    for (int i = 0; i < bar->count(); ++i) {
                        if (panelForDockTab(bar, i, panels) == panel) {
                            expected.push_back(panel);
                            break;
                        }
                    }
                }
                if (expected.size() < 2U) {
                    continue;
                }
                for (int target = 0; target < static_cast<int>(expected.size()); ++target) {
                    int current = -1;
                    for (int i = target; i < bar->count(); ++i) {
                        if (panelForDockTab(bar, i, panels) ==
                            expected[static_cast<std::size_t>(target)]) {
                            current = i;
                            break;
                        }
                    }
                    if (current > target) {
                        bar->moveTab(current, target);
                    }
                }
            }
            auto* front = active != nullptr ? active : first;
            if (!front->isFront()) {
                front->raise();
            }
        }
    }
    watchSidePanelTabBars();
}

void BenchMainWindow::tabOpenSidePanels() {
    arrangeSidePanelTabs();
    if (!restoring_panels_) {
        refreshLyrics(plugin_panel_state_);
        refreshPluginPanels(plugin_panel_state_);
    }
}

void BenchMainWindow::refreshPluginPanels(const EnginePlayback::State& state) {
    plugin_panel_state_ = state;
    const auto stopped = state.status == QStringLiteral("stopped") || state.entry.isEmpty();
    const auto entry = stopped ? QString{} : state.entry;
    for (auto& slot : plugin_panels_) {
        // Hidden or obscured behind another tab, it asks nothing; shown again,
        // it asks for what plays then.
        if (!slot->active()) {
            if (slot->holder()->isHidden()) {
                slot->asked.reset();
            }
            continue;
        }
        if (slot->asked != entry) {
            askPluginPanel(*slot);
        }
    }
}

void BenchMainWindow::askPluginPanel(PluginPanelDock& slot) {
    const auto& state = plugin_panel_state_;
    const auto stopped = state.status == QStringLiteral("stopped") || state.entry.isEmpty();
    const auto entry = stopped ? QString{} : state.entry;
    // Asked again about the same -- the room changed, a button pressed -- it
    // keeps what it shows until the answer comes, rather than flickering,
    // and where it was scrolled to.
    const bool again = slot.asked == entry && slot.view->hasContent();
    slot.asked = entry;
    slot.keep_place = again;
    if (!slot.again.isNull()) {
        slot.again->stop();
    }
    if (!again) {
        slot.agains = 0;
    }
    // A newer question: the one on its way is stopped.
    auto* previous = slot.run.data();
    slot.run = nullptr;
    delete previous;
    auto* raw = &slot;
    if (entry.isEmpty()) {
        slot.subject.clear();
        if (!slot.panel.always) {
            slot.view->setSubject({});
            slot.view->showMessage(QStringLiteral("Nothing is playing"));
            return;
        }
        // A panel of controls is asked with nothing playing too.
        auto* context = new QObject(this);
        slot.run = context;
        auto told = pluginPlaying(state);
        const auto action = std::exchange(slot.action, std::nullopt);
        slot.pressed = slot.pressed || action.has_value();
        const auto settings = plugin_host_->settingsFor(slot.plugin);
        pluginProgram(slot.plugin, slot.panel)
            .start(pluginPanelInput(slot.panel, told.engine, std::nullopt, std::nullopt,
                                    told.music_folders, settings, {}, action),
                   *context, [this, raw, context](const PluginOutcome& outcome) {
                       showPluginPanelOutcome(*raw, context, outcome);
                   });
        return;
    }
    auto told = pluginPlaying(state);
    notePluginPanelSubject(slot, told.track);
    auto* context = new QObject(this);
    slot.run = context;
    // Another track: what the panel shows stays until the answer comes --
    // most come at once -- and fades into it; a slow one dims it meanwhile.
    if (!again) {
        if (slot.view->hasContent()) {
            constexpr int patience_ms = 500;
            QTimer::singleShot(patience_ms, context, [raw, context] {
                // Answered meanwhile.
                if (raw->run == context) {
                    raw->view->showWaiting();
                }
            });
        } else {
            slot.view->setSubject(slot.subject);
            slot.view->showMessage(QStringLiteral("Asking %1\u2026").arg(slot.plugin.title));
        }
    }
    // What plays is the engine's to say: the window's lists may not hold it
    // yet -- an album another client started is in none until its queue has
    // come -- and told no tags, the plugin would say the track has none.
    // Where the engine does not answer, the list's row is what there is.
    if (workspace_->transport_ == nullptr || !workspace_->transport_->active()) {
        runPluginPanelWith(*raw, context, std::move(told));
        return;
    }
    workspace_->transport_->nowPlaying(
        [this, raw, guard = QPointer<QObject>{context}, entry,
         told = std::move(told)](std::optional<LocalTrackRow> engine) mutable {
            // Asked again since, or gone: this answer is not wanted.
            if (guard.isNull() || raw->run != guard.data()) {
                return;
            }
            if (engine && QString::fromStdString(engine->entry_id.to_string()) == entry) {
                told.track = PluginTrack{.path = std::move(engine->raw_path),
                                         .title = std::move(engine->title),
                                         .artist = std::move(engine->artist),
                                         .album = std::move(engine->album),
                                         .album_artist = std::move(engine->album_artist),
                                         .date = std::move(engine->date),
                                         .track_number = std::move(engine->track_number)};
                if (engine->duration_ms) {
                    told.duration_ms = engine->duration_ms;
                }
                notePluginPanelSubject(*raw, told.track);
            }
            // And what the library says of it -- its tags, and the
            // artist's albums for a panel that asks.
            auto library = workspace_->pluginLibraryOf(
                told.track.path,
                told.track.album_artist.empty() ? told.track.artist : told.track.album_artist,
                raw->panel.artist_albums);
            if (!library) {
                runPluginPanelWith(*raw, guard.data(), std::move(told));
                return;
            }
            auto* watcher = new QFutureWatcher<PluginPanelLibrary>(guard.data());
            connect(watcher, &QFutureWatcher<PluginPanelLibrary>::finished, guard.data(),
                    [this, raw, guard, watcher, told = std::move(told)]() mutable {
                        watcher->deleteLater();
                        if (guard.isNull() || raw->run != guard.data()) {
                            return;
                        }
                        runPluginPanelWith(*raw, guard.data(), std::move(told), watcher->result());
                    });
            watcher->setFuture(*library);
        });
}

void BenchMainWindow::notePluginPanelSubject(PluginPanelDock& slot, const PluginTrack& playing) {
    // A panel asked with nothing playing too -- a listening room
    // -- is not about the track, and does not say it.
    if (slot.panel.always) {
        slot.subject.clear();
        return;
    }
    const auto artist = QString::fromStdString(playing.album_artist.empty() ? playing.artist
                                                                            : playing.album_artist);
    slot.subject =
        artist.isEmpty()
            ? QString::fromStdString(playing.title)
            : QStringLiteral("%1 \u2014 %2").arg(artist, QString::fromStdString(playing.title));
}

void BenchMainWindow::runPluginPanelWith(PluginPanelDock& slot, QObject* context,
                                         PluginPlaying told, PluginPanelLibrary library) {
    auto* raw = &slot;
    // A panel told the artist's albums a provider lists -- asked
    // first, each in turn until one knows the artist; once for what plays.
    if (slot.panel.discography) {
        const auto entry = slot.asked.value_or(QString{});
        if (slot.discography_entry == entry) {
            library.discography = slot.discography;
        } else {
            auto providers = plugin_host_->providersFor(QStringLiteral("discography"));
            if (!providers.empty()) {
                auto playing = std::make_shared<PluginPlaying>(std::move(told));
                auto panel_library = std::make_shared<PluginPanelLibrary>(std::move(library));
                const auto finish = [this, raw, context, entry, playing,
                                     panel_library](std::optional<QJsonObject> albums) {
                    raw->discography_entry = entry;
                    raw->discography = std::move(albums);
                    runPluginPanelWith(*raw, context, std::move(*playing),
                                       std::move(*panel_library));
                };
                PluginHost::ProviderQuery query;
                query.input = [playing, panel_library](const PluginHost::Provided& asked,
                                                       const QJsonObject& settings) {
                    return pluginProviderInput(asked.provider, playing->engine, playing->track,
                                               playing->duration_ms, playing->music_folders,
                                               settings, panel_library->tags);
                };
                query.accept = [finish](const QString& title, const PluginOutcome& outcome) {
                    QString problem;
                    const auto found = outcome.succeeded
                                           ? parsePluginDiscography(outcome.text.toUtf8(), &problem)
                                           : std::nullopt;
                    if (!found) {
                        qWarning().noquote()
                            << QStringLiteral("The artist's albums from %1: %2")
                                   .arg(title, outcome.succeeded ? problem : outcome.text);
                    }
                    if (!found || !*found) {
                        return false;
                    }
                    finish(*found);
                    return true;
                };
                query.exhausted = [finish] { finish(std::nullopt); };
                plugin_host_->askProviders(std::move(providers), *context, std::move(query));
                return;
            }
        }
    }
    const auto action = std::exchange(slot.action, std::nullopt);
    slot.pressed = slot.pressed || action.has_value();
    const auto settings = plugin_host_->settingsFor(slot.plugin);
    pluginProgram(slot.plugin, slot.panel)
        .start(pluginPanelInput(slot.panel, told.engine, told.track, told.duration_ms,
                                told.music_folders, settings, library, action),
               *context, [this, raw, context](const PluginOutcome& outcome) {
                   showPluginPanelOutcome(*raw, context, outcome);
               });
}

void BenchMainWindow::showPluginPanelOutcome(PluginPanelDock& slot, QObject* context,
                                             const PluginOutcome& outcome) {
    // Asked again since, or gone: this answer is not wanted.
    if (slot.run != context) {
        return;
    }
    slot.run = nullptr;
    context->deleteLater();
    slot.view->setSubject(slot.subject);
    // A press answered -- what the plugin keeps in the status bar
    // may have changed with it: releases read, a download started.
    if (std::exchange(slot.pressed, false)) {
        for (auto* status : plugin_statuses_) {
            if (status->pluginName() == slot.plugin.name) {
                status->refresh();
            }
        }
    }
    if (!outcome.succeeded) {
        slot.view->showMessage(
            QStringLiteral("%1 failed: %2").arg(slot.plugin.title, outcome.text));
        return;
    }
    QString problem;
    auto content = parsePluginPanel(outcome.text.toUtf8(), &problem);
    if (!content) {
        slot.view->showMessage(
            QStringLiteral("%1 answered what cannot be shown: %2").arg(slot.plugin.title, problem));
        return;
    }
    // A button to a panel not there -- its plugin not enabled --
    // is not shown.
    leaveOutPanelsNotThere(*content, [this](const QString& plugin, const QString& panel) {
        return std::ranges::any_of(plugin_panels_, [&](const auto& other) {
            return other->plugin.name == plugin && other->panel.id == panel;
        });
    });
    // Keep the engine with the picture through track changes, both for
    // the cache key and for a menu opened while a new panel is loading.
    for (auto& part : content->parts) {
        if (auto* image = std::get_if<PluginPanelContent::Image>(&part);
            image && image->source.startsWith(QStringLiteral("melody://artist-image?"))) {
            QUrl url{image->source};
            url.setFragment(artistImageEngine(*workspace_, url).text(), QUrl::DecodedMode);
            image->source = url.toString(QUrl::FullyEncoded);
        }
    }
    slot.view->showContent(*content, slot.keep_place);
    // Asked again about the same, while it shows, as it asked -- a side
    // panel a few times running at most, so a plugin cannot keep it asking;
    // a window, opened to follow what it shows, as long as it is open.
    constexpr int most_agains = 10;
    if (content->again_after && (slot.window != nullptr || slot.agains < most_agains) &&
        !slot.again.isNull()) {
        slot.again->start(*content->again_after * 1000);
    }
}

BenchMainWindow::PluginPlaying BenchMainWindow::pluginPlaying(const EnginePlayback::State& state) {
    PluginPlaying told{.track = PluginTrack{.path = state.path.toStdString(),
                                            .title = {},
                                            .artist = {},
                                            .album = {},
                                            .album_artist = {},
                                            .date = {},
                                            .track_number = {}},
                       .duration_ms = {},
                       .engine = PluginEngine{.name = {}, .address = {}, .here = true},
                       .music_folders = {}};
    if (state.duration_ms > 0) {
        told.duration_ms = state.duration_ms;
    }
    if (const auto* row = state.entry.isEmpty() ? nullptr : workspace_->playingRow(state.entry)) {
        told.track.path = row->raw_path;
        told.track.title = row->title;
        told.track.artist = row->artist;
        told.track.album = row->album;
        told.track.album_artist = row->album_artist;
        told.track.date = row->date;
        told.track.track_number = row->track_number;
        if (row->duration_ms) {
            told.duration_ms = row->duration_ms;
        }
    }
    if (const auto* link = workspace_->linkOf(workspace_->transport_)) {
        told.engine = workspace_->pluginEngine(*link);
        if (link->browser) {
            told.music_folders = link->browser->rootPaths();
        }
    }
    return told;
}

} // namespace trackknife::bench
