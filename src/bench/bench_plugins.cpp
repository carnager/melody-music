// SPDX-License-Identifier: GPL-3.0-only

// Plugin actions in the context menus -- the tracks chosen handed
// to a plugin's program, its result a notification or the clipboard.

#include "bench/bench_main_window.hpp"
#include "workspace/workspace.hpp"

#include "bench/animated_panel_dock.hpp"
#include "bench/local_library_panel.hpp"
#include "bench/output_icons.hpp"
#include "bench/panel_image_cache.hpp"
#include "bench/plugin_list_window.hpp"
#include "bench/plugin_panel_view.hpp"
#include "bench/plugin_panel_window.hpp"
#include "bench/settings_keys.hpp"
#include "trackknife/query/tkq.hpp"
#include "workspace/library_browser.hpp"
#include "workspace/plugins.hpp"
#include "workspace/sources.hpp"

#include <QClipboard>
#include <QDebug>
#include <QDesktopServices>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QLayout>
#include <QMenu>
#include <QMenuBar>
#include <QMetaObject>
#include <QPointer>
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

void BenchMainWindow::addPluginActions(
    QMenu* menu, std::function<void(const Plugin&, const PluginAction&)> run) {
    // Only plugins with actions: one that only fills a panel or finds
    // lyrics has nothing to offer here.
    auto plugins = plugin_host_ != nullptr ? plugin_host_->enabledPlugins() : enabledPlugins();
    std::erase_if(plugins, [](const Plugin& plugin) { return plugin.actions.empty(); });
    if (plugins.empty()) {
        return;
    }
    menu->addSeparator();
    // A few entries stand in the menu itself; more go in a submenu for each
    // plugin, under its name, so many plugins still leave a short menu.
    std::size_t count = 0U;
    for (const auto& plugin : plugins) {
        count += plugin.actions.size();
    }
    const bool grouped = count > flat_plugin_actions;
    for (const auto& plugin : plugins) {
        auto* into = menu;
        if (grouped) {
            into = menu->addMenu(plugin.title);
            into->setObjectName(QStringLiteral("menu-plugin-%1").arg(plugin.name));
        }
        for (const auto& action : plugin.actions) {
            auto* entry = into->addAction(action.label);
            entry->setObjectName(QStringLiteral("action-plugin-%1-%2").arg(plugin.name, action.id));
            entry->setToolTip(plugin.description.isEmpty() ? plugin.title : plugin.description);
            connect(entry, &QAction::triggered, this,
                    [run, plugin, action] { run(plugin, action); });
        }
    }
}

void BenchMainWindow::runPlugin(const Plugin& plugin, const PluginAction& action,
                                std::vector<PluginTrack> tracks, const EngineKey& engine) {
    if (tracks.empty()) {
        return;
    }
    std::vector<std::string> music_folders;
    PluginEngine told{.name = workspace_->engineName(engine), .address = {}, .here = true};
    if (const auto* link = workspace_->link(engine)) {
        if (link->browser) {
            music_folders = link->browser->rootPaths();
        }
        told.here = engine.isLocal();
        told.address = engine.isLocal() ? QString{} : link->setting.address;
        if (link->catalogue != nullptr) {
            told.name = link->catalogue->name();
        }
    }
    auto albums = pluginAlbums(std::move(tracks), music_folders);
    const auto settings =
        plugin_host_ != nullptr ? plugin_host_->settingsFor(plugin) : pluginSettings(plugin);
    // One run per album, or one with them all.
    std::vector<QByteArray> inputs;
    if (action.scope == PluginAction::Scope::albums) {
        for (const auto& album : albums) {
            inputs.push_back(pluginInput(action, told, {album}, music_folders, settings));
        }
    } else {
        inputs.push_back(pluginInput(action, told, albums, music_folders, settings));
    }
    for (auto& input : inputs) {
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
        if (plugin_host_ != nullptr) {
            plugin_host_->enqueueAction(plugin, action, std::move(input), this, std::move(on_done));
        } else {
            runPluginAction(plugin, action, std::move(input), this, std::move(on_done));
        }
    }
}

void BenchMainWindow::addLibraryPluginActions(LocalLibraryPanel* panel, const EngineKey& engine) {
    const QPointer<LocalLibraryPanel> guard{panel};
    panel->setMenuExtras([this, guard, engine](QMenu* menu,
                                               std::vector<persistence::LibraryEntry> entries) {
        addPluginActions(menu, [this, guard, engine, entries](const Plugin& plugin,
                                                              const PluginAction& action) {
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
                        const auto artist_name = entry.artist.empty() ? entry.label : entry.artist;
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
            std::shared_ptr<engine::Catalogue> catalogue{source->openDeferred()};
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
        std::shared_ptr<engine::RemoteFileWork> work;
        const auto library_work = [&]() -> std::shared_ptr<engine::RemoteFileWork> {
            const auto library = bench::libraryEngine();
            for (const auto& engine : self->workspace_->engines_) {
                if (engine->does_file_work && engine->file_work &&
                    (library == QLatin1String(SettingsKeys::library_engine_local)
                         ? engine->key.isLocal()
                         : engine->setting.address == library)) {
                    return engine->file_work;
                }
            }
            return {};
        };
        const auto transport_work = [&]() -> std::shared_ptr<engine::RemoteFileWork> {
            if (const auto* link = self->workspace_->linkOf(self->workspace_->transport_);
                link != nullptr) {
                return self->workspace_->fileWorkOf(link->key);
            }
            return {};
        };
        // A track path belongs to the playing engine; an artist name alone
        // (e.g. from stats or top lists) belongs to the library engine first.
        if (!path.isEmpty()) {
            work = transport_work();
            if (!work) {
                work = library_work();
            }
        } else {
            work = library_work();
            if (!work) {
                work = transport_work();
            }
        }
        if (!work) {
            work = self->workspace_->fileWorkOf(EngineKey::local());
        }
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
    const auto plugins =
        plugin_host_ != nullptr ? plugin_host_->enabledPlugins() : enabledPlugins();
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

void BenchMainWindow::tabOpenSidePanels() {
    {
        const QScopedValueRollback restore{restoring_panels_, true};
        const QSettings settings;
        const auto active_key = settings.value(QStringLiteral("panels/active")).toString();
        // In the order the user dragged them to; those never ordered after,
        // as they come.
        const auto order = settings.value(QStringLiteral("panels/order")).toStringList();
        auto panels = sidePanels();
        std::ranges::stable_sort(panels, {}, [&order](const AnimatedPanelDock* panel) {
            const auto at = order.indexOf(panel->objectName());
            return at < 0 ? order.size() : at;
        });
        // On the side each was last moved to.
        for (auto* panel : panels) {
            const auto side =
                settings.value(panel->settingsKey() + QStringLiteral("/area")).toString();
            const auto area = side == QStringLiteral("left")    ? Qt::LeftDockWidgetArea
                              : side == QStringLiteral("right") ? Qt::RightDockWidgetArea
                                                                : Qt::NoDockWidgetArea;
            if (area != Qt::NoDockWidgetArea && !panel->isFloating() &&
                dockWidgetArea(panel) != area) {
                addDockWidget(area, panel);
            }
        }
        for (const auto area : {Qt::LeftDockWidgetArea, Qt::RightDockWidgetArea}) {
            AnimatedPanelDock* first = nullptr;
            AnimatedPanelDock* active = nullptr;
            int open_count = 0;
            for (auto* panel : panels) {
                if (panel->isHidden() || dockWidgetArea(panel) != area) {
                    continue;
                }
                ++open_count;
                if (first == nullptr) {
                    first = panel;
                } else if (!tabifiedDockWidgets(first).contains(panel)) {
                    tabifyDockWidget(first, panel);
                }
                if (!active_key.isEmpty() && panel->settingsKey() == active_key) {
                    active = panel;
                }
            }
            if (open_count > 1) {
                if (auto* window_layout = layout(); window_layout != nullptr) {
                    window_layout->activate();
                }
                (active != nullptr ? active : first)->raise();
            }
        }
        // Tabbed together before, a group keeps its tabs' order: put right.
        arrangeSidePanelTabs();
    }
    if (!restoring_panels_) {
        refreshLyrics(plugin_panel_state_);
        refreshPluginPanels(plugin_panel_state_);
    }
}

namespace {

// The side panels a tab bar of the window shows, in its order. Qt keeps a tab
// bar for each group of docks tabbed together, each tab's data the dock it
// stands for. Empty for any other tab bar, and for one left over.
QList<AnimatedPanelDock*> sidePanelTabs(const QMainWindow* window, const QTabBar* bar) {
    QList<AnimatedPanelDock*> tabs;
    // AnimatedPanelDock has no Q_OBJECT of its own: found as a dock.
    const auto docks = window->findChildren<QDockWidget*>(Qt::FindDirectChildrenOnly);
    for (int index = 0; index < bar->count(); ++index) {
        const auto id = bar->tabData(index).value<quintptr>();
        const auto dock = std::ranges::find_if(docks, [id](const QDockWidget* dock) {
            return reinterpret_cast<quintptr>(dock) == id;
        });
        auto* panel = dock == docks.end() ? nullptr : dynamic_cast<AnimatedPanelDock*>(*dock);
        if (panel == nullptr) {
            return {};
        }
        tabs.push_back(panel);
    }
    return tabs;
}

} // namespace

void BenchMainWindow::arrangeSidePanelTabs() {
    // The tab bars are made when the window is next laid out.
    if (auto* window_layout = layout(); window_layout != nullptr) {
        window_layout->activate();
    }
    const QScopedValueRollback restore{restoring_panels_, true};
    const auto order = QSettings{}.value(QStringLiteral("panels/order")).toStringList();
    const auto rank = [&order](const AnimatedPanelDock* dock) {
        const auto at = order.indexOf(dock->objectName());
        return at < 0 ? order.size() : at;
    };
    for (auto* bar : findChildren<QTabBar*>(Qt::FindDirectChildrenOnly)) {
        auto tabs = sidePanelTabs(this, bar);
        if (tabs.isEmpty()) {
            continue;
        }
        if (!bar->property("bench-side-panels").toBool()) {
            bar->setProperty("bench-side-panels", true);
            bar->setMovable(true);
            connect(bar, &QTabBar::tabMoved, this, [this, bar] {
                if (!restoring_panels_) {
                    keepSidePanelOrder(bar);
                }
            });
        }
        // Moved on the bar one place at a time, as a drag moves them: Qt's
        // dock layout follows a tab moved one place, but not reliably one
        // moved further at once.
        auto wanted = tabs;
        std::ranges::stable_sort(wanted, {}, rank);
        for (qsizetype index = 0; index < wanted.size(); ++index) {
            for (auto at = sidePanelTabs(this, bar).indexOf(wanted[index]); at > index; --at) {
                bar->moveTab(static_cast<int>(at), static_cast<int>(at - 1));
            }
        }
    }
}

void BenchMainWindow::keepSidePanelOrder(const QTabBar* bar) {
    QStringList shown;
    for (const auto* dock : sidePanelTabs(this, bar)) {
        shown << dock->objectName();
    }
    if (shown.isEmpty()) {
        return;
    }
    // The tabs on this bar take the places they had among every panel ever
    // ordered, in their new order; the others -- closed, on the other side,
    // a plugin switched off -- keep theirs.
    QSettings settings;
    QStringList order;
    qsizetype next = 0;
    for (const auto& name : settings.value(QStringLiteral("panels/order")).toStringList()) {
        order << (shown.contains(name) ? shown.at(next++) : name);
    }
    for (; next < shown.size(); ++next) {
        order << shown.at(next);
    }
    settings.setValue(QStringLiteral("panels/order"), order);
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
        const auto settings = plugin_host_ != nullptr ? plugin_host_->settingsFor(slot.plugin)
                                                      : pluginSettings(slot.plugin);
        runPluginPanel(slot.plugin, slot.panel,
                       pluginPanelInput(slot.panel, told.engine, std::nullopt, std::nullopt,
                                        told.music_folders, settings, {}, action),
                       context, [this, raw, context](const PluginOutcome& outcome) {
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
            auto providers = std::make_shared<std::vector<PluginHost::Provided>>();
            if (plugin_host_ != nullptr) {
                *providers = plugin_host_->providersFor(QStringLiteral("discography"));
            } else {
                for (const auto& plugin : enabledPlugins()) {
                    for (const auto& provider : plugin.providers) {
                        if (provider.provides == QStringLiteral("discography")) {
                            providers->push_back({plugin, provider});
                        }
                    }
                }
            }
            if (!providers->empty()) {
                auto ask = std::make_shared<std::function<void(std::size_t)>>();
                *ask = [this, raw, guard = QPointer<QObject>{context}, providers, entry,
                        told = std::make_shared<PluginPlaying>(std::move(told)),
                        library = std::make_shared<PluginPanelLibrary>(std::move(library)),
                        weak = std::weak_ptr{ask}](const std::size_t at) {
                    if (guard.isNull() || raw->run != guard.data()) {
                        return;
                    }
                    if (at >= providers->size()) {
                        raw->discography_entry = entry;
                        raw->discography.reset();
                        runPluginPanelWith(*raw, guard.data(), *told, *library);
                        return;
                    }
                    const auto& asked = (*providers)[at];
                    const auto settings = plugin_host_ != nullptr
                                              ? plugin_host_->settingsFor(asked.plugin)
                                              : pluginSettings(asked.plugin);
                    runPluginProvider(
                        asked.plugin, asked.provider,
                        pluginProviderInput(asked.provider, told->engine, told->track,
                                            told->duration_ms, told->music_folders, settings,
                                            library->tags),
                        guard.data(),
                        [this, raw, guard, providers, entry, told, library, at,
                         next = weak.lock()](const PluginOutcome& outcome) {
                            if (guard.isNull() || raw->run != guard.data() || !next) {
                                return;
                            }
                            QString problem;
                            const auto found =
                                outcome.succeeded
                                    ? parsePluginDiscography(outcome.text.toUtf8(), &problem)
                                    : std::nullopt;
                            if (!outcome.succeeded) {
                                problem = outcome.text;
                            }
                            if (!found) {
                                qWarning().noquote()
                                    << QStringLiteral("The artist's albums from %1: %2")
                                           .arg((*providers)[at].plugin.title, problem);
                            }
                            if (found && *found) {
                                raw->discography_entry = entry;
                                raw->discography = *found;
                                runPluginPanelWith(*raw, guard.data(), *told, *library);
                                return;
                            }
                            (*next)(at + 1);
                        });
                };
                (*ask)(0);
                return;
            }
        }
    }
    const auto action = std::exchange(slot.action, std::nullopt);
    slot.pressed = slot.pressed || action.has_value();
    const auto settings = plugin_host_ != nullptr ? plugin_host_->settingsFor(slot.plugin)
                                                  : pluginSettings(slot.plugin);
    runPluginPanel(slot.plugin, slot.panel,
                   pluginPanelInput(slot.panel, told.engine, told.track, told.duration_ms,
                                    told.music_folders, settings, library, action),
                   context, [this, raw, context](const PluginOutcome& outcome) {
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
        for (auto& status : plugin_statuses_) {
            if (status->plugin.name == slot.plugin.name) {
                askPluginStatus(*status);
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
        told.engine.name = workspace_->engineName(link->key);
        told.engine.here = link->key.isLocal();
        told.engine.address = told.engine.here ? QString{} : link->setting.address;
        if (link->browser) {
            told.music_folders = link->browser->rootPaths();
        }
    }
    return told;
}

} // namespace trackknife::bench
