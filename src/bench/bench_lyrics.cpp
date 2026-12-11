// SPDX-License-Identifier: GPL-3.0-only

#include "bench/animated_panel_dock.hpp"
#include "bench/bench_main_window.hpp"
#include "bench/lyrics_panel.hpp"
#include "trackknife/metadata/lyrics.hpp"
#include "workspace/plugins.hpp"
#include "workspace/workspace.hpp"

#include <QClipboard>
#include <QDebug>
#include <QDesktopServices>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QKeySequence>
#include <QMenu>
#include <QScopedValueRollback>
#include <QSettings>
#include <QSlider>
#include <QStringList>
#include <QTimer>
#include <QToolButton>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <functional>
#include <memory>

namespace trackknife::bench {

void BenchMainWindow::buildLyrics() {
    auto* panel = new AnimatedPanelDock(QStringLiteral("Lyrics"), QStringLiteral("lyrics"), this);
    lyrics_dock_ = panel;
    lyrics_dock_->setObjectName(QStringLiteral("bench-lyrics"));
    lyrics_dock_->setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    lyrics_panel_ = new LyricsPanel(lyrics_dock_);
    connect(lyrics_panel_, &LyricsPanel::seekRequested, this, [this](const qint64 position_ms) {
        if (seek_ != nullptr && seek_->isEnabled()) {
            seekToMs(position_ms);
        }
    });
    connect(lyrics_panel_, &LyricsPanel::searchGoogleRequested, this,
            &BenchMainWindow::searchLyricsOnGoogle);
    connect(lyrics_panel_, &LyricsPanel::pasteLyricsRequested, this,
            &BenchMainWindow::pasteLyricsToTagger);
    connect(lyrics_panel_, &LyricsPanel::editInTaggerRequested, this,
            &BenchMainWindow::editLyricsInTagger);
    panel->setPanelContent(lyrics_panel_);
    addDockWidget(Qt::RightDockWidgetArea, lyrics_dock_);
    // The side panels share their room as tabs, not one above
    // another.
    setTabPosition(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea, QTabWidget::North);

    // The side panels show together or not at all -- Panels says
    // which, as it was left; Lyrics' own setting before there was one.
    lyrics_dock_->setVisible(panelsShown());
    panel->panelToggleAction()->setObjectName(QStringLiteral("action-show-lyrics"));
    auto* panels = new QAction(QStringLiteral("Panels"), this);
    panels->setObjectName(QStringLiteral("action-toggle-panels"));
    panels->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+L")));
    connect(panels, &QAction::triggered, this, &BenchMainWindow::togglePanels);
    addAction(panels);
    toggle_panels_action_ = panels;
    watchSidePanel(lyrics_dock_);
    connect(lyrics_dock_, &QDockWidget::visibilityChanged, this, [this](const bool visible) {
        lyrics_shown_ = visible;
        if (visible) {
            if (!restoring_panels_) {
                refreshLyrics(plugin_panel_state_);
            }
        } else if (lyrics_dock_->isHidden()) {
            lyrics_entry_.reset();
        }
    });
    paintPanelIcons();
    rebuildPanelsMenu();
}

void BenchMainWindow::watchSidePanel(QDockWidget* dock) {
    dock->installEventFilter(this);
    connect(dock, &QDockWidget::visibilityChanged, this, [this, dock](const bool visible) {
        if (visible && !restoring_panels_) {
            if (const auto* panel = dynamic_cast<const AnimatedPanelDock*>(dock)) {
                QSettings{}.setValue(QStringLiteral("panels/active"), panel->settingsKey());
            }
        }
        QTimer::singleShot(0, this, &BenchMainWindow::refreshPanelsButton);
    });
    // Moved to the other side by the user: kept for the next window. Not
    // while the window is made or puts its panels back -- each panel is first
    // added on the right.
    connect(dock, &QDockWidget::dockLocationChanged, this,
            [this, dock](const Qt::DockWidgetArea area) {
                const auto* panel = dynamic_cast<const AnimatedPanelDock*>(dock);
                if (panel == nullptr || restoring_panels_ || !initial_panels_restored_ ||
                    (area != Qt::LeftDockWidgetArea && area != Qt::RightDockWidgetArea)) {
                    return;
                }
                QSettings{}.setValue(panel->settingsKey() + QStringLiteral("/area"),
                                     area == Qt::LeftDockWidgetArea ? QStringLiteral("left")
                                                                    : QStringLiteral("right"));
            });
}

std::vector<AnimatedPanelDock*> BenchMainWindow::sidePanels() const {
    std::vector<AnimatedPanelDock*> panels;
    if (auto* lyrics = dynamic_cast<AnimatedPanelDock*>(lyrics_dock_)) {
        panels.push_back(lyrics);
    }
    for (const auto& slot : plugin_panels_) {
        if (slot->dock != nullptr) {
            panels.push_back(slot->dock);
        }
    }
    return panels;
}

void BenchMainWindow::refreshPanelsButton() {
    if (panels_button_ == nullptr) {
        return;
    }
    panels_button_->setChecked(std::ranges::any_of(
        sidePanels(), [](const AnimatedPanelDock* panel) { return panel->isVisible(); }));
}

void BenchMainWindow::rebuildPanelsMenu() {
    if (panels_menu_ == nullptr) {
        return;
    }
    panels_menu_->clear();
    if (auto* lyrics = dynamic_cast<AnimatedPanelDock*>(lyrics_dock_)) {
        panels_menu_->addAction(lyrics->panelToggleAction());
    }
    for (const auto& slot : plugin_panels_) {
        if (slot->dock != nullptr) {
            panels_menu_->addAction(slot->dock->panelToggleAction());
        }
    }
    if (toggle_panels_action_ != nullptr) {
        panels_menu_->addSeparator();
        panels_menu_->addAction(toggle_panels_action_);
    }
}

bool BenchMainWindow::panelsShown() const {
    const QSettings settings;
    return settings.contains(QStringLiteral("panels/shown"))
               ? settings.value(QStringLiteral("panels/shown")).toBool()
               : settings.value(QStringLiteral("lyrics/visible"), false).toBool();
}

void BenchMainWindow::togglePanels() {
    // Lyrics and every enabled plugin's panel, shown together or
    // hidden together.
    auto panels = sidePanels();
    const bool shown = std::ranges::any_of(
        panels, [](const AnimatedPanelDock* panel) { return panel->isVisible(); });
    QSettings{}.setValue(QStringLiteral("panels/shown"), !shown);
    {
        const QScopedValueRollback restore{restoring_panels_, true};
        if (shown) {
            // Hide obscured tabs first so the active panel closes last without
            // flashing or waking hidden tabs.
            std::ranges::stable_partition(
                panels, [](const AnimatedPanelDock* panel) { return !panel->isFront(); });
        }
        for (auto* panel : panels) {
            if (panel->isVisible() == shown) {
                panel->setPanelVisible(!shown, false);
            }
        }
        if (!shown) {
            tabOpenSidePanels();
        }
    }
    if (!shown) {
        QTimer::singleShot(0, this, &BenchMainWindow::tabOpenSidePanels);
        // In sight again: whichever tab is in front asks about what plays now.
        refreshLyrics(plugin_panel_state_);
        refreshPluginPanels(plugin_panel_state_);
    }
    QTimer::singleShot(0, this, &BenchMainWindow::refreshPanelsButton);
}

// Every seek from this window -- the slider, the desktop, a lyric line --
// reaches the Lyrics panel at once, before the engine reports it.
void BenchMainWindow::seekToMs(const qint64 position_ms) {
    workspace_->seekToMs(position_ms);
    if (lyrics_panel_ != nullptr) {
        lyrics_panel_->seekTo(position_ms);
    }
}

void BenchMainWindow::refreshLyrics(const EnginePlayback::State& state) {
    // Hidden or behind another tab, it asks nothing; shown again, it asks for what plays then.
    if (lyrics_panel_ == nullptr || lyrics_dock_ == nullptr || !lyrics_shown_) {
        if (lyrics_dock_ != nullptr && lyrics_dock_->isHidden()) {
            lyrics_entry_.reset();
            current_lyrics_.reset();
            current_lyrics_raw_.reset();
        }
        return;
    }
    const auto stopped = state.status == QStringLiteral("stopped") || state.entry.isEmpty();
    const auto entry = stopped ? QString{} : state.entry;
    if (!entry.isEmpty()) {
        lyrics_state_ = state;
    }
    if (entry != lyrics_entry_) {
        lyrics_entry_ = entry;
        current_lyrics_.reset();
        current_lyrics_raw_.reset();
        // A newer track: what was asked of the providers is not wanted.
        auto* asking = lyrics_provider_run_.data();
        lyrics_provider_run_ = nullptr;
        delete asking;
        if (entry.isEmpty()) {
            lyrics_state_ = {};
            lyrics_panel_->setTrackAvailable(false);
            lyrics_panel_->showMessage(QStringLiteral("Nothing is playing"));
        } else {
            lyrics_panel_->setTrackAvailable(true);
            auto future = workspace_->lyricsOfPlaying(state);
            if (!future) {
                lyrics_panel_->showNoLyrics(QStringLiteral("No lyrics"));
            } else {
                lyrics_panel_->showMessage(QStringLiteral("Looking for lyrics…"));
                auto* watcher = new QFutureWatcher<Workspace::LyricsAnswer>(this);
                connect(watcher, &QFutureWatcher<Workspace::LyricsAnswer>::finished, this,
                        [this, watcher, entry, state] {
                            watcher->deleteLater();
                            // Another track since: its own answer is on the way.
                            if (entry != lyrics_entry_) {
                                return;
                            }
                            const auto answer = watcher->result();
                            // None read -- not there, or not readable
                            // by the engine -- the providers are asked; what
                            // the engine said is said when they find none.
                            if (!answer) {
                                askLyricsProviders(
                                    entry, state,
                                    QStringLiteral("Lyrics could not be read: %1")
                                        .arg(QString::fromStdString(answer.error().message)));
                            } else if (!*answer) {
                                askLyricsProviders(entry, state, QStringLiteral("No lyrics"));
                            } else {
                                current_lyrics_ = **answer;
                                current_lyrics_raw_.reset();
                                lyrics_panel_->showLyrics(**answer);
                            }
                        });
                watcher->setFuture(*future);
            }
        }
    }
    lyrics_panel_->setPosition(state.position_ms, state.status == QStringLiteral("playing"));
}

void BenchMainWindow::askLyricsProviders(const QString& entry, const EnginePlayback::State& state,
                                         const QString& otherwise) {
    auto providers = std::make_shared<std::vector<PluginHost::Provided>>();
    if (plugin_host_ != nullptr) {
        *providers = plugin_host_->providersFor(QStringLiteral("lyrics"));
    } else {
        for (const auto& plugin : enabledPlugins()) {
            for (const auto& provider : plugin.providers) {
                if (provider.provides == QStringLiteral("lyrics")) {
                    providers->push_back({plugin, provider});
                }
            }
        }
    }
    if (providers->empty()) {
        lyrics_panel_->showNoLyrics(otherwise);
        return;
    }
    const auto told = std::make_shared<PluginPlaying>(pluginPlaying(state));
    auto* context = new QObject(this);
    lyrics_provider_run_ = context;
    // Each in turn, the next asked when one finds nothing or fails.
    auto ask = std::make_shared<std::function<void(std::size_t)>>();
    *ask = [this, providers, told, context, entry, otherwise,
            weak = std::weak_ptr{ask}](const std::size_t at) {
        if (lyrics_provider_run_ != context || entry != lyrics_entry_) {
            return;
        }
        if (at >= providers->size()) {
            lyrics_provider_run_ = nullptr;
            context->deleteLater();
            lyrics_panel_->showNoLyrics(otherwise);
            return;
        }
        const auto& asked = (*providers)[at];
        lyrics_panel_->showLoading(QStringLiteral("Asking %1\u2026").arg(asked.plugin.title));
        const auto settings = plugin_host_ != nullptr ? plugin_host_->settingsFor(asked.plugin)
                                                      : pluginSettings(asked.plugin);
        runPluginProvider(
            asked.plugin, asked.provider,
            pluginProviderInput(asked.provider, told->engine, told->track, told->duration_ms,
                                told->music_folders, settings),
            context,
            [this, providers, context, entry, at,
             next = weak.lock()](const PluginOutcome& outcome) {
                if (lyrics_provider_run_ != context || entry != lyrics_entry_ || !next) {
                    return;
                }
                const auto& from = (*providers)[at];
                std::optional<std::optional<PluginLyrics>> found;
                QString problem;
                if (outcome.succeeded) {
                    found = parsePluginLyrics(outcome.text.toUtf8(), &problem);
                } else {
                    problem = outcome.text;
                }
                if (!found) {
                    qWarning().noquote()
                        << QStringLiteral("Lyrics from %1: %2").arg(from.plugin.title, problem);
                }
                if (found && *found) {
                    auto lyrics = metadata::parse_lyrics((*found)->text.toStdString());
                    if (!lyrics.lines.empty()) {
                        lyrics.source = "plugin:" + ((*found)->source.isEmpty() ? from.plugin.title
                                                                                : (*found)->source)
                                                        .toStdString();
                        lyrics_provider_run_ = nullptr;
                        context->deleteLater();
                        current_lyrics_ = lyrics;
                        current_lyrics_raw_ = (*found)->text;
                        lyrics_panel_->showLyrics(lyrics);
                        return;
                    }
                }
                (*next)(at + 1);
            });
    };
    // Held from here by the run on its way, which holds the next turn.
    (*ask)(0);
}

void BenchMainWindow::metadataCommitted(const std::string& raw_path) {
    if (!lyrics_shown_ || !lyrics_entry_ || lyrics_entry_->isEmpty()) {
        return;
    }
    const auto* playing = workspace_->playingRow(lyrics_state_.entry);
    const auto playing_path =
        playing != nullptr ? playing->raw_path : lyrics_state_.path.toLocal8Bit().toStdString();
    if (playing_path != raw_path) {
        return;
    }
    lyrics_entry_.reset();
    refreshLyrics(plugin_panel_state_.entry.isEmpty() ? lyrics_state_ : plugin_panel_state_);
}

void BenchMainWindow::searchLyricsOnGoogle() {
    if (!lyrics_entry_ || lyrics_entry_->isEmpty()) {
        return;
    }
    const auto told = pluginPlaying(lyrics_state_);
    QStringList parts;
    const auto artist = QString::fromStdString(told.track.artist.empty() ? told.track.album_artist
                                                                         : told.track.artist)
                            .trimmed();
    const auto title = QString::fromStdString(told.track.title).trimmed();
    if (!artist.isEmpty()) {
        parts << artist;
    }
    if (!title.isEmpty()) {
        parts << title;
    }
    if (parts.isEmpty() && !told.track.path.empty()) {
        const auto stem = QFileInfo{QString::fromStdString(core::display_raw_path(told.track.path))}
                              .completeBaseName()
                              .trimmed();
        if (!stem.isEmpty()) {
            parts << stem;
        }
    }
    if (parts.isEmpty()) {
        return;
    }
    parts << QStringLiteral("lyrics");
    QUrl url{QStringLiteral("https://www.google.com/search")};
    QUrlQuery query;
    query.addQueryItem(QStringLiteral("q"), parts.join(QLatin1Char(' ')));
    url.setQuery(query);
    QDesktopServices::openUrl(url);
}

void BenchMainWindow::pasteLyricsToTagger() {
    if (!lyrics_entry_ || lyrics_entry_->isEmpty()) {
        return;
    }
    const auto* clipboard = QGuiApplication::clipboard();
    const auto raw = clipboard != nullptr ? clipboard->text() : QString{};
    const auto cleaned = metadata::clean_pasted_lyrics(raw.toStdString());
    if (cleaned.empty()) {
        showMessage(QStringLiteral("Clipboard has no lyrics to paste"), 5'000);
        return;
    }
    openPlayingTrackLyricsInTagger(QStringLiteral("LYRICS"), QString::fromStdString(cleaned));
}

void BenchMainWindow::editLyricsInTagger() {
    if (!lyrics_entry_ || lyrics_entry_->isEmpty()) {
        return;
    }
    if (current_lyrics_ && current_lyrics_->source.starts_with("tag:")) {
        openPlayingTrackLyricsInTagger(QString::fromStdString(current_lyrics_->source.substr(4)),
                                       std::nullopt);
        return;
    }
    if (current_lyrics_raw_) {
        const auto tidied = metadata::clean_pasted_lyrics(current_lyrics_raw_->toStdString());
        openPlayingTrackLyricsInTagger(
            QStringLiteral("LYRICS"),
            tidied.empty() ? std::nullopt : std::optional{QString::fromStdString(tidied)});
        return;
    }
    if (current_lyrics_ && !current_lyrics_->lines.empty()) {
        openPlayingTrackLyricsInTagger(
            QStringLiteral("LYRICS"),
            QString::fromStdString(metadata::format_lyrics(*current_lyrics_)));
        return;
    }
    openPlayingTrackLyricsInTagger(QStringLiteral("LYRICS"), std::nullopt);
}

void BenchMainWindow::openPlayingTrackLyricsInTagger(QString field_name,
                                                     std::optional<QString> prefill) {
    if (!lyrics_entry_ || lyrics_entry_->isEmpty()) {
        return;
    }
    const auto* link = workspace_->linkOf(workspace_->transport_);
    const auto engine_key = link != nullptr ? link->key : EngineKey::local();
    auto work = workspace_->fileWorkOf(engine_key);
    if (!work) {
        showMessage(tr("Editing tags is done by the engine on %1, which is not available right now")
                        .arg(workspace_->engineName(engine_key)),
                    10'000);
        return;
    }
    LocalTrackRow row;
    if (const auto* playing = workspace_->playingRow(lyrics_state_.entry)) {
        row = *playing;
    } else {
        row.raw_path = lyrics_state_.path.toLocal8Bit().toStdString();
        if (lyrics_state_.duration_ms > 0) {
            row.duration_ms = lyrics_state_.duration_ms;
        }
    }
    if (row.raw_path.empty()) {
        showMessage(QStringLiteral("The playing track's file is not known"), 5'000);
        return;
    }
    const bool logical = row.logical_reference.has_value() || row.segment ||
                         row.selection.stream_index || row.selection.subsong_index;
    if (!logical) {
        row.probed = true;
    }
    auto reader =
        workspace_->selectionSourceReader(nullptr, {}, std::vector<LocalTrackRow>{std::move(row)});
    if (auto* properties = openMetadataProperties(1U, std::move(reader), std::move(work))) {
        properties->editLyricsOnceRead(std::move(field_name), std::move(prefill));
    }
}

} // namespace trackknife::bench
