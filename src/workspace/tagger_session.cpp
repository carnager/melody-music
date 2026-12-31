// SPDX-License-Identifier: GPL-3.0-only

#include "workspace/tagger_session.hpp"
#include "trackknife/persistence/saved_encoder_preset.hpp"
#include "workspace/keep_awake.hpp"

#include "workspace/preparation_planning.hpp"

#include "bench/artwork_fitting.hpp"
#include "bench/metadata_dialog_helpers.hpp"
#include "bench/metadata_grid_model.hpp"
#include "bench/settings_keys.hpp"
#include "trackknife/loudness/grouping.hpp"
#include "trackknife/metadata/draft_document.hpp"
#include "trackknife/metadata/field_suggestions.hpp"
#include "trackknife/metadata/local_reader.hpp"
#include "trackknife/musicbrainz/album_groups.hpp"
#include "trackknife/musicbrainz/bandcamp.hpp"
#include "trackknife/musicbrainz/discogs.hpp"
#include "uicommon/track_grouping.hpp"

#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <array>
#include <filesystem>
#include <limits>
#include <numeric>
#include <ranges>
#include <set>
#include <unordered_map>
#include <utility>

namespace trackknife::bench {

namespace {

// What grouping by album needs of a file.
[[nodiscard]] musicbrainz::AlbumGroupInput
album_group_input(const std::string& raw_path, const metadata::MetadataDocument& tags) {
    const auto first = [&tags](std::initializer_list<const char*> names) {
        for (const auto* name : names) {
            if (auto value = tags.first_effective_value(name); value && !value->empty()) {
                return *value;
            }
        }
        return std::string{};
    };
    // Else the Discogs release, as [rN] -- how Identify is told it.
    auto release_id = first({"musicbrainz_albumid", "musicbrainzalbumid"});
    if (release_id.empty()) {
        if (const auto discogs = first({"discogs_release_id"}); !discogs.empty()) {
            release_id = "[r" + discogs + "]";
        }
    }
    return musicbrainz::AlbumGroupInput{
        .raw_path = raw_path,
        .release_id = std::move(release_id),
        .album_artist = first({"albumartist"}),
        .artist = first({"artist"}),
        .album = first({"album"}),
        .date = first({"date", "originaldate"}),
    };
}

// What the Actions popover was last set to, in the group its application keeps.
constexpr auto remembered_save_tags_key = "save-tags";
constexpr auto remembered_rename_key = "rename-files";
constexpr auto remembered_move_key = "move-files";
constexpr auto remembered_layout_key = "naming-layout";
constexpr auto remembered_destination_prefix = "move-destination/";
constexpr auto remembered_move_target_prefix = "move-target/";
constexpr auto remembered_move_folder_prefix = "move-folder/";
constexpr auto remembered_library_folder_prefix = "move-library-folder/";
constexpr auto remembered_replaygain_key = "replaygain";
constexpr auto remembered_skip_existing_gain_key = "replaygain-skip-existing";
constexpr auto remembered_convert_key = "convert";
constexpr auto remembered_convert_preset_key = "convert-preset";
constexpr auto remembered_split_key = "split";
constexpr auto remembered_split_preset_key = "split-preset";

constexpr auto properties_geometry_key = "workspace/metadata-properties-geometry-v1";
constexpr auto properties_metadata_splitter_key =
    "workspace/metadata-properties-metadata-splitter-v1";
constexpr auto properties_field_layouts_key = "workspace/metadata-field-layouts-v1";

constexpr std::size_t maximum_technical_probes = 512U;

[[nodiscard]] std::optional<std::size_t> parse_position_number(const std::string& text) {
    const auto slash = text.find('/');
    const auto digits = slash == std::string::npos ? text : text.substr(0U, slash);
    if (digits.empty() || digits.size() > 6U) {
        return std::nullopt;
    }
    std::size_t value = 0U;
    for (const auto character : digits) {
        if (character < '0' || character > '9') {
            return std::nullopt;
        }
        value = value * 10U + static_cast<std::size_t>(character - '0');
    }
    return value == 0U ? std::nullopt : std::optional{value};
}

} // namespace

TaggerSession::TaggerSession(const std::size_t requested_item_count,
                             MetadataPropertiesSourceReader source_reader,
                             const std::span<const std::string_view> preferred_fields,
                             TaggerServices services, QObject* parent)
    : QObject(parent), source_reader_(std::move(source_reader)), services_(std::move(services)),
      requested_item_count_(requested_item_count) {
    summary_ = QStringLiteral("%1 %2 · preparing")
                   .arg(requested_item_count_)
                   .arg(pluralized(requested_item_count_, QStringLiteral("track"),
                                   QStringLiteral("tracks")));
    // A close that had to wait goes ahead once the work it waited for is done.
    connect(this, &TaggerSession::changed, this, &TaggerSession::closeWhenIdle);
    status_ = QStringLiteral("Read-only metadata preview · preparing selection");
    loading_text_ = QStringLiteral("Preparing metadata grid…");
    output_profile_status_ = QStringLiteral("Loading output profiles…");
    {
        QSettings remembered;
        remembered.beginGroup(services_.choices_group);
        save_tags_ = remembered.value(QLatin1String(remembered_save_tags_key), true).toBool();
        wants_rename_ = remembered.value(QLatin1String(remembered_rename_key), false).toBool();
        wants_move_ = remembered.value(QLatin1String(remembered_move_key), false).toBool();
        replaygain_on_apply_ =
            remembered.value(QLatin1String(remembered_replaygain_key), false).toBool();
        skip_existing_gain_ =
            remembered.value(QLatin1String(remembered_skip_existing_gain_key), true).toBool();
        convert_on_apply_ = remembered.value(QLatin1String(remembered_convert_key), false).toBool();
        encoder_preset_id_ =
            remembered.value(QLatin1String(remembered_convert_preset_key)).toString();
        split_on_apply_ = remembered.value(QLatin1String(remembered_split_key), true).toBool();
        split_preset_id_ =
            remembered.value(QLatin1String(remembered_split_preset_key), QStringLiteral("flac"))
                .toString();
        const auto id_of = [&remembered](const QString& key) -> std::optional<core::StableId> {
            auto id = core::StableId::parse(remembered.value(key).toString().toStdString());
            return id ? std::optional{*id} : std::nullopt;
        };
        editing_output_layout_id_ = id_of(QLatin1String(remembered_layout_key));
        editing_destination_id_ = id_of(QLatin1String(remembered_destination_prefix) +
                                        services_.output_profile_store.destinations_key);
        const auto& engine = services_.output_profile_store.destinations_key;
        const auto folder =
            remembered.value(QLatin1String(remembered_move_folder_prefix) + engine).toByteArray();
        if (!folder.isEmpty()) {
            move_folder_ = std::string{folder.constData(), static_cast<std::size_t>(folder.size())};
        }
        if (const auto library =
                remembered.value(QLatin1String(remembered_library_folder_prefix) + engine)
                    .toByteArray();
            !library.isEmpty()) {
            library_folder_ =
                std::string{library.constData(), static_cast<std::size_t>(library.size())};
        }
        const auto target =
            remembered.value(QLatin1String(remembered_move_target_prefix) + engine).toString();
        move_target_ = target == QLatin1String("library-folder") && library_folder_ &&
                               services_.library_elsewhere
                           ? MoveTarget::library_folder
                       : target == QLatin1String("folder") && move_folder_ ? MoveTarget::folder
                                                                           : MoveTarget::saved;
    }
    preferred_fields_.reserve(preferred_fields.size());
    for (const auto field : preferred_fields) {
        preferred_fields_.emplace_back(field);
    }

    selection_debounce_.setSingleShot(true);
    selection_debounce_.setInterval(40);
    connect(&selection_debounce_, &QTimer::timeout, this,
            &TaggerSession::updateSelectionProjection);
    apply_progress_timer_.setInterval(50);
    connect(&apply_progress_timer_, &QTimer::timeout, this, &TaggerSession::updateApplyProgress);
    replaygain_progress_timer_.setInterval(100);
    connect(&replaygain_progress_timer_, &QTimer::timeout, this, [this] {
        setStatus(QStringLiteral("Measuring loudness · %1 of %2 files · "
                                 "<a href=\"cancel-replaygain\">Stop</a>")
                      .arg(replaygain_completed_ ? replaygain_completed_->load() : 0U)
                      .arg(replaygain_total_),
                  true);
    });
    reading_progress_timer_.setInterval(100);
    connect(&reading_progress_timer_, &QTimer::timeout, this, [this] {
        if (reading_ == nullptr || reading_->total.load() == 0U) {
            return;
        }
        if (provisional_) {
            // The grid is open on cached tags: the status line carries it.
            setStatus(QStringLiteral("Reading tags · %L1 of %L2 files · scripts and Save wait "
                                     "for them · <a href=\"stop-reading\">Stop</a>")
                          .arg(reading_->read.load())
                          .arg(reading_->total.load()),
                      true);
        } else {
            loading_text_ =
                QStringLiteral("Reading tags · %L1 of %L2 files · <a href=\"stop\">Stop</a>")
                    .arg(reading_->read.load())
                    .arg(reading_->total.load());
        }
        emit changed();
    });
    connect(&selection_watcher_, &QFutureWatcherBase::finished, this,
            &TaggerSession::finishSelection);
    connect(&automatic_watcher_, &QFutureWatcherBase::finished, this,
            &TaggerSession::finishAutomaticStage);
    connect(&replaygain_watcher_, &QFutureWatcherBase::finished, this,
            &TaggerSession::finishReplayGainScan);
    // The gains measured for a write staged: the write goes on.
    connect(this, &TaggerSession::proposalsSettled, this, [this](const bool staged) {
        if (measuring_for_write_) {
            measuring_for_write_ = false;
            emit gainsMeasured(staged);
        }
    });
    connect(this, &TaggerSession::gainsMeasured, this, [this](const bool ok) {
        if (std::exchange(apply_after_gains_, false) && ok) {
            gains_measured_ = true;
            startWritePlan();
        }
    });
    connect(&proposal_watcher_, &QFutureWatcherBase::finished, this,
            &TaggerSession::finishProposals);
    connect(&write_plan_watcher_, &QFutureWatcherBase::finished, this,
            &TaggerSession::finishWritePlan);
    connect(&convert_watcher_, &QFutureWatcherBase::finished, this,
            &TaggerSession::finishConversion);
    // The person's saved encoder presets, to convert with.
    if (services_.load_encoder_presets) {
        const QPointer self{this};
        services_.load_encoder_presets(
            [self](std::vector<persistence::SavedEncoderPreset> presets, const QString& error) {
                if (self == nullptr || !error.isEmpty()) {
                    return;
                }
                self->saved_encoder_presets_ = std::move(presets);
                emit self->outputProfilesChanged();
                self->updateApplySummary();
                emit self->changed();
            });
    }
    connect(&apply_watcher_, &QFutureWatcherBase::finished, this, &TaggerSession::finishApply);
    connect(&technical_watcher_, &QFutureWatcherBase::finished, this, [this] {
        auto& file = technical_cache_.at(technical_queue_.front());
        technical_queue_.pop_front();
        file.pending = false;
        if (auto result = technical_watcher_.future().takeResult()) {
            file.info = std::move(*result);
        }
        pumpTechnicalQueue();
        if (!file.selected.empty()) {
            --technical_summary_.pending;
            includeTechnicalFile(file);
            showTechnicalSummary();
        }
        // Whether the tracks are split unasked hangs on it.
        if (splitsTracks()) {
            updateApplySummary();
            emit changed();
        }
    });
}

TaggerSession::~TaggerSession() {
    write_plan_cancellation_.request_cancellation();
    apply_cancellation_.request_cancellation();
    if (write_plan_running_) {
        write_plan_watcher_.waitForFinished();
    }
    if (applyRunning()) {
        apply_watcher_.waitForFinished();
    }
    if (proposal_running_) {
        proposal_watcher_.waitForFinished();
    }
    if (automatic_stage_running_) {
        automatic_watcher_.waitForFinished();
    }
    replaygain_cancellation_.request_cancellation();
    if (replaygain_running_) {
        replaygain_watcher_.waitForFinished();
    }
    technical_cancellation_.request_cancellation();
    selection_watcher_.waitForFinished();
    convert_watcher_.waitForFinished();
    // Closed without closing(), what it kept to undo goes all the
    // same.
    releaseUndoCopies();
}

void TaggerSession::start() {
    loadTransformationCatalog();
    loadOutputProfiles();
    const metadata::StagedMetadataSelectionLimits limits;
    if (requested_item_count_ > limits.items) {
        summary_ = QStringLiteral("Properties unavailable");
        setStatus(QStringLiteral("Read-only metadata preview"));
        loading_text_ =
            QStringLiteral("The selection exceeds the %1-track limit").arg(limits.items);
        source_reader_ = {};
        emit changed();
        return;
    }
    sources_.reserve(requested_item_count_);
    audio_sources_->reserve(requested_item_count_);
    track_labels_.reserve(static_cast<qsizetype>(std::min(
        requested_item_count_, static_cast<std::size_t>(std::numeric_limits<qsizetype>::max()))));
    // Stored field sets are left as they are but not applied; every
    // field is shown.
    QTimer::singleShot(0, this, &TaggerSession::captureSources);
}

void TaggerSession::setArtwork(TaggerArtwork* artwork) {
    artwork_ = artwork;
    if (artwork_ != nullptr && grid_model_ != nullptr) {
        updateArtworkScope(selectedItems());
    }
}

void TaggerSession::setArtworkServices(ArtworkWritePlanApplierFactory applier_factory,
                                       ArtworkApplyObserver observer) {
    artwork_plan_applier_factory_ = std::move(applier_factory);
    artwork_apply_observer_ = std::move(observer);
}

ArtworkApplyObserver TaggerSession::artworkAppliedObserver() {
    const QPointer self{this};
    return [self](const operations::ArtworkApplyResult& result) {
        if (self) {
            self->artworkApplied(result);
        }
    };
}

void TaggerSession::artworkApplied(const operations::ArtworkApplyResult& result) {
    // Kept to undo while this is open, as a tag write is.
    std::vector<operations::UndoRequest> written;
    for (const auto& source : result.sources) {
        if (source.state == operations::MetadataApplySourceState::committed && source.commit &&
            !source.commit->journal_id.is_nil()) {
            written.push_back(
                {.kind = operations::UndoKind::metadata, .journal_id = source.commit->journal_id});
        }
    }
    std::ranges::reverse(written);
    rememberWrite(std::move(written));
    if (grid_model_ != nullptr) {
        for (const auto& source : result.sources) {
            if (source.state != operations::MetadataApplySourceState::committed || !source.commit) {
                continue;
            }
            const auto& commit = *source.commit;
            const auto revised = grid_model_->advanceSourceRevision(
                commit.source_raw_path, commit.previous_revision, commit.published_revision);
            if (!revised) {
                showStickyStatus(display_utf8(revised.error().message));
            }
        }
        invalidateWritePlan();
    }
    if (artwork_apply_observer_) {
        artwork_apply_observer_(result);
    }
}

void TaggerSession::setArtworkOperationRunning(const bool /*running*/) {
    // Asked, not taken from the signal: one operation's end may come while
    // another of the artwork's runs.
    artwork_operation_running_ = artwork_ != nullptr && artwork_->isBusy();
    emit changed();
}

void TaggerSession::closeWhenIdle() {
    if (!close_waiting_ || close_check_queued_) {
        return;
    }
    // Looked at once the change is done: an Apply's next step starts within
    // the call that ended the last.
    close_check_queued_ = true;
    QTimer::singleShot(0, this, [this] {
        close_check_queued_ = false;
        const bool busy = (artwork_ != nullptr && artwork_->isWritingFiles()) ||
                          write_plan_running_ || applyRunning() ||
                          reread_reason_ == metadata::MetadataReread::written || undoing_write_;
        if (close_waiting_ && !busy) {
            close_waiting_ = false;
            // A blocked or partial save needs attention in the editor.
            if (artwork_ == nullptr || !artwork_->hasPendingChanges()) {
                emit closeRequested();
            }
        }
    });
}

void TaggerSession::artworkStateChanged() {
    artwork_operation_running_ = artwork_ != nullptr && artwork_->isBusy();
    updateDraftState(draft_count_, can_undo_, can_redo_);
}

std::optional<ArtworkCoverArtService> TaggerSession::coverArtService() {
    if (!services_.musicbrainz.fetch) {
        return std::nullopt;
    }
    const QPointer self{this};
    return ArtworkCoverArtService{
        .fetch_listing =
            [self](const QString& release_id,
                   std::function<void(core::Result<musicbrainz::CoverArtListing>)> completion) {
                // A Discogs release's images, its primary the front.
                if (const auto discogs =
                        musicbrainz::discogs_release_id_in(release_id.toStdString())) {
                    const auto url = musicbrainz::build_discogs_release_url(*discogs);
                    if (self.isNull() || !url) {
                        completion(
                            std::unexpected(url ? core::Error{.code = core::ErrorCode::cancelled,
                                                              .message = "the tag editor closed",
                                                              .context = {}}
                                                : url.error()));
                        return;
                    }
                    self->services_.musicbrainz.fetch(
                        QString::fromStdString(*url), [completion](core::Result<QByteArray> body) {
                            completion(body ? musicbrainz::parse_discogs_images(std::string_view{
                                                  body->constData(),
                                                  static_cast<std::size_t>(body->size())})
                                            : core::Result<musicbrainz::CoverArtListing>{
                                                  std::unexpected(std::move(body.error()))});
                        });
                    return;
                }
                const auto listing_url =
                    musicbrainz::build_cover_art_listing_url(release_id.toStdString());
                if (self.isNull() || !listing_url) {
                    completion(std::unexpected(listing_url
                                                   ? core::Error{.code = core::ErrorCode::cancelled,
                                                                 .message = "the tag editor closed",
                                                                 .context = {}}
                                                   : listing_url.error()));
                    return;
                }
                self->services_.musicbrainz.fetch(
                    QString::fromStdString(*listing_url),
                    [self, release_id, completion](core::Result<QByteArray> body) {
                        if (!body) {
                            completion(std::unexpected(std::move(body.error())));
                            return;
                        }
                        auto listing = musicbrainz::parse_cover_art_listing(std::string_view{
                            body->constData(), static_cast<std::size_t>(body->size())});
                        // Where the archive has no front
                        // cover for the release, the album's.
                        if (!listing || self.isNull() ||
                            std::ranges::any_of(listing->images,
                                                [](const auto& image) { return image.front; })) {
                            completion(std::move(listing));
                            return;
                        }
                        self->addFallbackCovers(release_id, std::move(*listing), completion);
                    });
            },
        .fetch_bytes =
            [self](const QString& url, std::function<void(core::Result<QByteArray>)> completion) {
                if (self.isNull()) {
                    return;
                }
                self->services_.musicbrainz.fetch(url, std::move(completion));
            },
        .store_image = [self](const QString& identity,
                              const QByteArray& bytes) -> core::Result<QString> {
            if (self.isNull()) {
                return core::fail(core::ErrorCode::cancelled, "the tag editor closed");
            }
            return self->storeCoverArtImage(identity, bytes);
        },
    };
}

// A release without a front cover of its own, given its
// album's, each source asked only while none has been found: the release's
// Bandcamp page among its MusicBrainz links, the archive's cover for its
// release group -- another release of the album -- then the release group's
// Bandcamp page. Bandcamp only when Cover settings allow it. Whatever goes
// wrong leaves the listing as far as it got.
void TaggerSession::addFallbackCovers(
    const QString& release_id, musicbrainz::CoverArtListing listing,
    std::function<void(core::Result<musicbrainz::CoverArtListing>)> completion) {
    auto shared = std::make_shared<musicbrainz::CoverArtListing>(std::move(listing));
    auto done = std::make_shared<std::function<void(core::Result<musicbrainz::CoverArtListing>)>>(
        std::move(completion));
    const auto give = [shared, done] { (*done)(*shared); };
    const auto found = [shared] {
        return std::ranges::any_of(shared->images, [](const auto& image) { return image.front; });
    };
    const bool bandcamp =
        SettingsKeys::artworkPolicy().fetch_source == metadata::artwork_fetch_source_with_bandcamp;
    const QPointer self{this};
    // A body, as text.
    const auto text = [](const QByteArray& body) {
        return std::string_view{body.constData(), static_cast<std::size_t>(body.size())};
    };
    // An album page, fetched, its cover added; then `next`.
    const auto from_page = [self, shared, text](const std::string& page,
                                                std::function<void()> next) {
        if (self.isNull()) {
            next();
            return;
        }
        self->services_.musicbrainz.fetch(
            QString::fromStdString(page),
            [shared, text, next = std::move(next)](core::Result<QByteArray> body) {
                if (body) {
                    if (auto cover = musicbrainz::bandcamp_cover(text(*body))) {
                        shared->images.push_back(std::move(*cover));
                    }
                }
                next();
            });
    };
    // The release group's Bandcamp page.
    const auto group_bandcamp = [self, give, found, bandcamp, from_page,
                                 text](const std::string& group_id) {
        const auto group_url = musicbrainz::build_release_group_links_url(group_id);
        if (found() || !bandcamp || !group_url || self.isNull()) {
            give();
            return;
        }
        self->services_.musicbrainz.fetch(
            QString::fromStdString(*group_url),
            [give, from_page, text](core::Result<QByteArray> group) {
                const auto group_links =
                    group ? musicbrainz::parse_release_links(text(*group))
                          : core::Result<musicbrainz::ReleaseLinks>{std::unexpected(group.error())};
                const auto page = group_links ? musicbrainz::bandcamp_album_page(group_links->urls)
                                              : std::nullopt;
                if (page) {
                    from_page(*page, give);
                } else {
                    give();
                }
            });
    };
    // The archive's cover for the release group, from another release.
    const auto group_archive = [self, shared, found, group_bandcamp,
                                text](const std::string& group_id) {
        const auto listing_url = musicbrainz::build_release_group_cover_art_listing_url(group_id);
        if (found() || !listing_url || self.isNull()) {
            group_bandcamp(group_id);
            return;
        }
        self->services_.musicbrainz.fetch(
            QString::fromStdString(*listing_url),
            [shared, group_bandcamp, group_id, text](core::Result<QByteArray> body) {
                if (auto group = body ? musicbrainz::parse_cover_art_listing(text(*body))
                                      : core::Result<musicbrainz::CoverArtListing>{
                                            std::unexpected(body.error())}) {
                    for (auto& image : group->images) {
                        image.source = "Cover Art Archive · another release";
                        shared->images.push_back(std::move(image));
                    }
                }
                group_bandcamp(group_id);
            });
    };
    const auto links_url = musicbrainz::build_release_links_url(release_id.toStdString());
    if (!links_url) {
        give();
        return;
    }
    services_.musicbrainz.fetch(
        QString::fromStdString(*links_url),
        [self, give, bandcamp, from_page, group_archive, text](core::Result<QByteArray> body) {
            const auto links =
                body ? musicbrainz::parse_release_links(text(*body))
                     : core::Result<musicbrainz::ReleaseLinks>{std::unexpected(body.error())};
            if (!links || self.isNull()) {
                give();
                return;
            }
            const auto group_id = links->release_group_id;
            const auto page =
                bandcamp ? musicbrainz::bandcamp_album_page(links->urls) : std::nullopt;
            if (page) {
                from_page(*page, [group_archive, group_id] { group_archive(group_id); });
            } else {
                group_archive(group_id);
            }
        });
}

// Field sets.

void TaggerSession::persistFieldLayouts() {
    if (!services_.layout_store.save) {
        return;
    }
    QJsonArray layouts;
    for (const auto& layout : field_layouts_) {
        QJsonArray fields;
        for (const auto& field : layout.fields) {
            fields.push_back(field);
        }
        layouts.push_back(QJsonObject{{QStringLiteral("id"), layout.id},
                                      {QStringLiteral("name"), layout.name},
                                      {QStringLiteral("fields"), fields}});
    }
    const QJsonObject root{{QStringLiteral("schema"), 1},
                           {QStringLiteral("active"), active_field_layout_id_},
                           {QStringLiteral("layouts"), layouts}};
    services_.layout_store.save(QString::fromLatin1(properties_field_layouts_key),
                                QJsonDocument(root).toJson(QJsonDocument::Compact), {});
}

QStringList TaggerSession::activeFieldLayoutFields() const {
    const auto found = std::ranges::find(field_layouts_, active_field_layout_id_, &FieldLayout::id);
    return found == field_layouts_.end() ? QStringList{} : found->fields;
}

void TaggerSession::selectFieldLayout(const QString& id) {
    const auto found = std::ranges::find(field_layouts_, id, &FieldLayout::id);
    active_field_layout_id_ = found == field_layouts_.end() ? QString{} : id;
    persistFieldLayouts();
    emit fieldLayoutsChanged();
}

int TaggerSession::saveFieldLayout(const QString& name, QStringList fields) {
    if (field_layouts_.size() >= 64U || name.trimmed().isEmpty()) {
        return -1;
    }
    fields.removeDuplicates();
    if (fields.isEmpty()) {
        return -1;
    }
    field_layouts_.push_back(FieldLayout{.id = QUuid::createUuid().toString(QUuid::WithoutBraces),
                                         .name = name.trimmed(),
                                         .fields = std::move(fields)});
    active_field_layout_id_ = field_layouts_.back().id;
    persistFieldLayouts();
    emit fieldLayoutsChanged();
    return static_cast<int>(field_layouts_.size()) - 1;
}

void TaggerSession::removeFieldLayout() {
    if (active_field_layout_id_.isEmpty()) {
        return;
    }
    std::erase_if(field_layouts_,
                  [this](const auto& layout) { return layout.id == active_field_layout_id_; });
    active_field_layout_id_.clear();
    persistFieldLayouts();
    emit fieldLayoutsChanged();
}

void TaggerSession::loadLayoutState(std::function<void(QByteArray)> geometry,
                                    std::function<void(QByteArray)> splitter) {
    if (!services_.layout_store.load) {
        return;
    }
    const QPointer self{this};
    services_.layout_store.load(
        QString::fromLatin1(properties_geometry_key),
        [self, geometry = std::move(geometry)](QByteArray state, const QString& error) {
            if (self && error.isEmpty() && !state.isEmpty()) {
                geometry(std::move(state));
            }
        });
    services_.layout_store.load(
        QString::fromLatin1(properties_metadata_splitter_key),
        [self, splitter = std::move(splitter)](QByteArray state, const QString& error) {
            if (self && error.isEmpty() && !state.isEmpty()) {
                splitter(std::move(state));
            }
        });
}

void TaggerSession::storeLayoutState(const QByteArray& geometry, const QByteArray& splitter) {
    if (layout_state_saved_ || !services_.layout_store.save) {
        return;
    }
    layout_state_saved_ = true;
    services_.layout_store.save(QString::fromLatin1(properties_geometry_key), geometry, {});
    if (!splitter.isEmpty()) {
        services_.layout_store.save(QString::fromLatin1(properties_metadata_splitter_key), splitter,
                                    {});
    }
}

// The files.

void TaggerSession::captureSources() {
    constexpr auto capture_budget_ms = 4;
    if (capture_index_ >= requested_item_count_) {
        summary_ = QStringLiteral("Properties unavailable");
        setStatus(QStringLiteral("Read-only metadata preview"));
        loading_text_ = QStringLiteral("No tracks were selected");
        emit changed();
        return;
    }
    QElapsedTimer timer;
    timer.start();
    do {
        if (auto snapshot = source_reader_(capture_index_)) {
            snapshot->source.logical_track =
                snapshot->source.logical_track || snapshot->audio.range ||
                snapshot->audio.selection.stream_index || snapshot->audio.selection.subsong_index;
            sources_.push_back(std::move(snapshot->source));
            audio_sources_->push_back(snapshot->audio);
            durations_.push_back(snapshot->duration_ms);
            codecs_.push_back(std::move(snapshot->codec));
            track_labels_.push_back(std::move(snapshot->track_label));
        }
        ++capture_index_;
    } while (capture_index_ < requested_item_count_ && timer.elapsed() < capture_budget_ms);

    if (capture_index_ < requested_item_count_) {
        loading_text_ = QStringLiteral("Preparing metadata grid… %1/%2")
                            .arg(capture_index_)
                            .arg(requested_item_count_);
        emit changed();
        QTimer::singleShot(0, this, &TaggerSession::captureSources);
        return;
    }
    source_reader_ = {};
    if (sources_.empty()) {
        summary_ = QStringLiteral("Properties unavailable");
        setStatus(QStringLiteral("Read-only metadata preview"));
        loading_text_ = QStringLiteral("The selected tracks are no longer available");
        emit changed();
        return;
    }
    startSelection();
}

void TaggerSession::startSelection(RowPaths replacements) {
    reading_ = std::make_shared<Reading>();
    reading_progress_timer_.start();
    auto previous = grid_model_ ? grid_model_->sharedSelection() : nullptr;
    const QPointer<TaggerSession> self{this};
    selection_watcher_.setFuture(QtConcurrent::run(
        [sources = std::move(sources_), preferred = preferred_fields_,
         access = services_.tools.access, token = technical_cancellation_.token(),
         reading = reading_, previous = std::move(previous), replacements = std::move(replacements),
         reason = reread_reason_, self]() mutable -> SelectionResult {
            const std::vector<std::string_view> preferred_views(preferred.begin(), preferred.end());
            if (previous) {
                // A single write can refresh a very large grid. Copy its immutable
                // baselines here and read only the occurrences that changed.
                sources.clear();
                sources.reserve(previous->item_count());
                for (std::size_t item = 0; item < previous->item_count(); ++item) {
                    sources.push_back(previous->source(item));
                }
                reading->rows.assign(sources.size(), metadata::MetadataReread::original);
                for (auto& [item, path] : replacements) {
                    auto& source = sources[item];
                    source.raw_path = std::move(path);
                    source.source_revision.reset();
                    source.needs_metadata_capture = true;
                    if (reason == metadata::MetadataReread::converted) {
                        // A track of a larger file has one of its own now.
                        source.logical_track = false;
                        source.cue_sheet.reset();
                        source.logical_identity.reset();
                    }
                    reading->rows[item] = reason;
                }
            } else if (std::ranges::any_of(sources, &metadata::StagedMetadataSource::needs_read)) {
                // Show the cached tags while the files are read.
                auto cached = metadata::StagedMetadataSelection::create(sources, preferred_views);
                if (cached) {
                    QMetaObject::invokeMethod(
                        self,
                        [self, selection = std::move(*cached)]() mutable {
                            if (self) {
                                self->showProvisional(std::move(selection));
                            }
                        },
                        Qt::QueuedConnection);
                }
            }
            auto captured = metadata::capture_metadata_sources(
                std::move(sources), access, token,
                [&reading](const std::size_t read, const std::size_t total) {
                    reading->total.store(total);
                    reading->read.store(read);
                });
            if (!captured) {
                return std::unexpected(std::move(captured.error()));
            }
            reading->unreadable = std::move(captured->unreadable);
            return metadata::StagedMetadataSelection::create(std::move(captured->sources),
                                                             preferred_views);
        }));
}

void TaggerSession::stopReading() { technical_cancellation_.request_cancellation(); }

void TaggerSession::showProvisional(metadata::StagedMetadataSelection selection) {
    // Already over: the files' own tags came first after all.
    if (grid_model_ != nullptr || selection_watcher_.isFinished()) {
        return;
    }
    provisional_ = true;
    buildGrid(std::move(selection));
    emit changed();
}

void TaggerSession::fetchCovers(std::vector<std::vector<std::size_t>> albums) {
    if (artwork_ == nullptr || grid_model_ == nullptr || albums.empty() || fetchingCovers()) {
        return;
    }
    covers_to_fetch_.assign(albums.begin(), albums.end());
    covers_asked_ = albums.size();
    covers_staged_ = 0U;
    covers_why_.clear();
    fetchNextCover();
}

void TaggerSession::fetchNextCover() {
    if (covers_to_fetch_.empty() || artwork_ == nullptr || grid_model_ == nullptr) {
        const auto asked = std::exchange(covers_asked_, 0U);
        const auto staged = covers_staged_;
        covers_to_fetch_.clear();
        selectAllRows();
        // Said until something else is: the staging said before it is done.
        sticky_status_ =
            staged == asked
                ? QStringLiteral("Covers fetched for %1 %2")
                      .arg(asked)
                      .arg(asked == 1U ? QStringLiteral("album") : QStringLiteral("albums"))
                : QStringLiteral("Covers fetched for %1 of %2 albums%3")
                      .arg(staged)
                      .arg(asked)
                      .arg(covers_why_.isEmpty() ? QString{} : QStringLiteral(" · ") + covers_why_);
        setStatus(sticky_status_);
        emit changed();
        emit coversFetched(staged, asked);
        return;
    }
    auto items = std::move(covers_to_fetch_.front());
    covers_to_fetch_.pop_front();
    selectRows(items);
    setStatus(QStringLiteral("Fetching covers · album %1 of %2…")
                  .arg(covers_asked_ - covers_to_fetch_.size())
                  .arg(covers_asked_));
    emit changed();
    const QPointer self{this};
    artwork_->stageArchiveFront([self](const bool staged, const QString& why) {
        if (self.isNull()) {
            return;
        }
        if (staged) {
            ++self->covers_staged_;
        } else if (self->covers_why_.isEmpty()) {
            self->covers_why_ = why;
        }
        // Not within the artwork's own call.
        QTimer::singleShot(0, self, [self] {
            if (!self.isNull()) {
                self->fetchNextCover();
            }
        });
    });
}

// A reset clears Qt's selection. Inserting a column also leaves the old rows
// only partly selected. Restore whole rows, grouping consecutive tracks.
void TaggerSession::selectRows(const std::span<const std::size_t> items) {
    QItemSelection rows;
    for (std::size_t first = 0; first < items.size();) {
        auto last = first;
        while (last + 1U < items.size() && items[last + 1U] == items[last] + 1U) {
            ++last;
        }
        rows.select(
            grid_model_->index(static_cast<int>(items[first]), 0),
            grid_model_->index(static_cast<int>(items[last]), grid_model_->columnCount() - 1));
        first = last + 1U;
    }
    file_selection_->select(rows, QItemSelectionModel::ClearAndSelect);
    updateSelectionProjection();
}

void TaggerSession::selectAllRows() {
    if (grid_model_ == nullptr || grid_model_->rowCount() == 0) {
        return;
    }
    file_selection_->setCurrentIndex(grid_model_->index(0, 0), QItemSelectionModel::NoUpdate);
    const QItemSelection all{
        grid_model_->index(0, 0),
        grid_model_->index(grid_model_->rowCount() - 1, grid_model_->columnCount() - 1)};
    file_selection_->select(all, QItemSelectionModel::ClearAndSelect);
    updateSelectionProjection();
}

void TaggerSession::finishSelection() {
    reading_progress_timer_.stop();
    const auto reading = std::exchange(reading_, {});
    auto result = selection_watcher_.future().takeResult();
    const auto reason = std::exchange(reread_reason_, metadata::MetadataReread::original);
    if (!result) {
        const auto stopped = result.error().code == core::ErrorCode::cancelled;
        const auto message = display_utf8(result.error().message);
        if (grid_model_) {
            sticky_status_ = QStringLiteral("%1 · the tags shown are cached; scripts and Save need "
                                            "them read -- open the editor again to read them")
                                 .arg(stopped ? QStringLiteral("Reading stopped") : message);
            setStatus(sticky_status_);
        } else {
            summary_ = QStringLiteral("Properties unavailable");
            setStatus(QStringLiteral("Read-only metadata preview"));
            loading_text_ = stopped ? QStringLiteral("Reading stopped. Close this window, or open "
                                                     "it again to read the tags anew.")
                                    : message;
        }
        emit changed();
        return;
    }
    if (!grid_model_) {
        buildGrid(std::move(*result));
        reportUnreadable(*reading);
        return;
    }

    using Reread = metadata::MetadataReread;
    const auto chosen = reason == Reread::written ? selectedItems() : std::vector<std::size_t>{};
    const auto current = file_selection_->currentIndex().row();
    auto adopted = grid_model_->adoptReadSelection(std::move(*result), reading->rows);
    if (!adopted) {
        sticky_status_ = QStringLiteral("The tags read could not replace the cached ones · %1")
                             .arg(display_utf8(adopted.error().message));
        setStatus(sticky_status_);
        emit changed();
        return;
    }
    provisional_ = false;
    if (reason == Reread::converted) {
        audio_sources_ = std::make_shared<std::vector<MetadataPropertiesAudioSource>>(
            grid_model_->selection().item_count());
    }
    if (reason == Reread::written) {
        file_selection_->setCurrentIndex(grid_model_->index(current, 0),
                                         QItemSelectionModel::NoUpdate);
        selectRows(chosen);
        sticky_status_.clear();
        setStatus(std::exchange(written_status_, {}));
    } else {
        selectAllRows();
        const auto [kept, unchanged] = *adopted;
        const auto drafts = pluralized(kept, QStringLiteral("draft"), QStringLiteral("drafts"));
        if (reason == Reread::converted) {
            setStatus(converted_status_);
        } else if (reason == Reread::changed) {
            sticky_status_ =
                QStringLiteral(
                    "Changed since read · read again, %L1 %2 kept · check, then apply again")
                    .arg(kept)
                    .arg(drafts);
            setStatus(sticky_status_);
        } else {
            sticky_status_ =
                kept + unchanged == 0U
                    ? QStringLiteral("Tags read")
                    : QStringLiteral("Tags read · %L1 %2 kept%3")
                          .arg(kept)
                          .arg(drafts)
                          .arg(
                              unchanged == 0U
                                  ? QString{}
                                  : QStringLiteral(", %L1 already so in the files").arg(unchanged));
            setStatus(sticky_status_);
        }
    }
    reportUnreadable(*reading);
    if (reason == Reread::original) {
        stageAutomaticTransformations();
    }
    // Restoring an empty selection emits no selectionChanged after reset.
    if (!file_selection_->hasSelection()) {
        updateTechnicalSummary();
    }
    emit changed();
    if (reason == Reread::converted) {
        startWritePlan();
    }
}

void TaggerSession::reportUnreadable(const Reading& reading) {
    // Shown, but as cached and never written: said, with which and why.
    if (!reading.unreadable.empty()) {
        const auto& unreadable = reading.unreadable;
        QStringList named;
        for (std::size_t index = 0; index < unreadable.size() && index < 20U; ++index) {
            named << QStringLiteral("%1: %2").arg(
                display_utf8(core::display_raw_path(unreadable[index].first)),
                display_utf8(unreadable[index].second.message));
        }
        if (unreadable.size() > 20U) {
            named << QStringLiteral("… and %L1 more").arg(unreadable.size() - 20U);
        }
        sticky_status_ =
            QStringLiteral("%L1 %2 could not be read; shown as cached, and not "
                           "written")
                .arg(unreadable.size())
                .arg(unreadable.size() == 1U ? QStringLiteral("file") : QStringLiteral("files"));
        unreadable_details_ = named.join(QLatin1Char('\n'));
        setStatus(sticky_status_);
        emit changed();
    }
}

void TaggerSession::buildGrid(metadata::StagedMetadataSelection selection) {
    selected_item_count_ = selection.item_count();
    grid_model_ = new MetadataGridModel(std::move(selection), std::move(track_labels_), this);
    aggregate_model_ = new MetadataAggregateModel(grid_model_, this);
    file_selection_ = new QItemSelectionModel(grid_model_, this);
    updateDraftState(0, false, false);

    connect(file_selection_, &QItemSelectionModel::selectionChanged, this, [this] {
        selection_debounce_.start();
        updateTechnicalSummary();
    });
    connect(grid_model_, &MetadataGridModel::draftStateChanged, this,
            [this](const int patch_count, const bool can_undo, const bool can_redo) {
                sticky_status_.clear();
                invalidateWritePlan();
                updateDraftState(patch_count, can_undo, can_redo);
            });
    connect(grid_model_, &MetadataGridModel::editRejected, this, [this](const QString& message) {
        setStatus(QStringLiteral("Draft edit rejected · %1").arg(message));
        emit changed();
    });
    connect(aggregate_model_, &MetadataAggregateModel::editRejected, this,
            [this](const QString& message) {
                setStatus(QStringLiteral("Draft edit rejected · %1").arg(message));
                emit changed();
            });
    connect(aggregate_model_, &MetadataAggregateModel::selectionProjectionChanged, this,
            [this](const bool ready, const int selected_count) {
                if (ready) {
                    updateDraftState(draft_count_, can_undo_, can_redo_);
                    return;
                }
                setStatus(QStringLiteral("Preparing metadata for %1 selected %2…")
                              .arg(selected_count)
                              .arg(selected_count == 1 ? QStringLiteral("file")
                                                       : QStringLiteral("files")));
                emit changed();
            });
    emit gridReady();
    selectAllRows();
    stageAutomaticTransformations();
    emit gridFilled();
    emit changed();
}

std::vector<std::size_t> TaggerSession::selectedItems() const {
    std::vector<std::size_t> selected_items;
    if (file_selection_ == nullptr) {
        return selected_items;
    }
    const auto rows = file_selection_->selectedRows(0);
    selected_items.reserve(static_cast<std::size_t>(rows.size()));
    for (const auto& row : rows) {
        if (row.isValid() && row.row() >= 0) {
            selected_items.push_back(static_cast<std::size_t>(row.row()));
        }
    }
    std::ranges::sort(selected_items);
    return selected_items;
}

QString TaggerSession::commonFolder() const {
    QString common_dir;
    if (grid_model_ == nullptr) {
        return common_dir;
    }
    for (int row = 0; row < grid_model_->rowCount(); ++row) {
        const auto path = grid_model_->index(row, 0).data(Qt::DisplayRole).toString();
        const auto slash = path.lastIndexOf(QLatin1Char('/'));
        auto directory = slash >= 0 ? path.left(slash + 1) : QString{};
        if (row == 0) {
            common_dir = directory;
            continue;
        }
        while (!common_dir.isEmpty() && !directory.startsWith(common_dir)) {
            const auto parent = common_dir.lastIndexOf(QLatin1Char('/'), common_dir.size() - 2);
            common_dir = parent >= 0 ? common_dir.left(parent + 1) : QString{};
        }
    }
    return common_dir;
}

std::vector<std::size_t> TaggerSession::itemsOrAll() const {
    auto items = selectedItems();
    if (items.empty() && grid_model_ != nullptr) {
        items.resize(grid_model_->selection().item_count());
        std::iota(items.begin(), items.end(), std::size_t{0});
    }
    return items;
}

void TaggerSession::updateSelectionProjection() {
    if (aggregate_model_ == nullptr || file_selection_ == nullptr) {
        return;
    }
    selection_debounce_.stop();
    auto selected_items = selectedItems();
    selected_item_count_ = selected_items.size();
    updateDraftState(draft_count_, can_undo_, can_redo_);
    updateArtworkScope(selected_items);
    aggregate_model_->setSelectedItems(std::move(selected_items));
    emit changed();
}

void TaggerSession::updateArtworkScope(const std::span<const std::size_t> selected_items) {
    if (artwork_ == nullptr || grid_model_ == nullptr) {
        return;
    }
    std::vector<MetadataArtworkScopeSource> scope;
    scope.reserve(selected_items.size());
    std::unordered_map<std::string_view, std::size_t> source_positions;
    source_positions.reserve(selected_items.size());
    for (const auto item_index : selected_items) {
        const auto& source = grid_model_->selection().source(item_index);
        const auto [position, inserted] = source_positions.emplace(source.raw_path, scope.size());
        if (!inserted) {
            auto& existing = scope[position->second];
            existing.occurrence_indexes.push_back(item_index);
            ++existing.occurrence_count;
            if (existing.captured_revision != source.source_revision) {
                existing.captured_revision_consistent = false;
            }
            continue;
        }
        const auto row = static_cast<int>(
            std::min(item_index, static_cast<std::size_t>(std::numeric_limits<int>::max())));
        scope.push_back(MetadataArtworkScopeSource{
            .raw_path = source.raw_path,
            .captured_revision = source.source_revision,
            .label = grid_model_->trackLabel(row),
            .occurrence_indexes = {item_index},
            .occurrence_count = 1U,
            .captured_revision_consistent = true,
        });
    }
    artwork_->setScope(std::move(scope));

    // Cover fetching needs one unambiguous release: every selected file must
    // carry the same MUSICBRAINZ_ALBUMID, draft or embedded — so an Identify
    // result enables it before Apply has run. Or, carrying none,
    // the same DISCOGS_RELEASE_ID, as [rN].
    std::optional<QString> release_id;
    auto release_consistent = !selected_items.empty();
    const auto release_column = grid_model_->fieldColumn(QStringLiteral("MUSICBRAINZ_ALBUMID"));
    const auto discogs_column = grid_model_->fieldColumn(QStringLiteral("DISCOGS_RELEASE_ID"));
    const auto cell = [this](const std::optional<int> column, const int row) {
        if (!column) {
            return QString{};
        }
        const auto values =
            grid_model_->index(row, *column).data(metadata_cell_values_role).toStringList();
        return values.isEmpty() ? QString{} : values.front().trimmed();
    };
    if (release_consistent && (release_column || discogs_column)) {
        for (const auto item_index : selected_items) {
            const auto row = static_cast<int>(
                std::min(item_index, static_cast<std::size_t>(std::numeric_limits<int>::max())));
            auto value = cell(release_column, row);
            if (value.isEmpty()) {
                const auto discogs = cell(discogs_column, row);
                if (!discogs.isEmpty()) {
                    value = QStringLiteral("[r%1]").arg(discogs);
                }
            }
            if (value.isEmpty() || (release_id && *release_id != value)) {
                release_consistent = false;
                break;
            }
            release_id = value;
        }
    }
    artwork_->setCoverArtRelease(release_consistent && (release_column || discogs_column)
                                     ? std::move(release_id)
                                     : std::nullopt);
}

core::Result<QString> TaggerSession::storeCoverArtImage(const QString& release_id,
                                                        const QByteArray& bytes) {
    const auto png = bytes.size() > 8 && bytes.startsWith(QByteArray::fromHex("89504e470d0a1a0a"));
    const auto jpeg = bytes.size() > 3 && static_cast<unsigned char>(bytes.at(0)) == 0xFFU &&
                      static_cast<unsigned char>(bytes.at(1)) == 0xD8U;
    if (!png && !jpeg) {
        return core::fail(core::ErrorCode::backend,
                          "the Cover Art Archive image is neither PNG nor JPEG");
    }
    if (!cover_art_directory_) {
        auto directory = std::make_unique<QTemporaryDir>();
        if (!directory->isValid()) {
            return core::fail(core::ErrorCode::io,
                              "no temporary directory holds the downloaded cover");
        }
        cover_art_directory_ = std::move(directory);
    }
    // A name of the release's id, kept to what any file system takes: a
    // Discogs release is [rN].
    auto name = release_id;
    name.replace(QRegularExpression{QStringLiteral("[^A-Za-z0-9._-]")}, QStringLiteral("_"));
    const auto path = cover_art_directory_->filePath(
        name + (png ? QStringLiteral("-front.png") : QStringLiteral("-front.jpg")));
    QFile file{path};
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(bytes) != bytes.size()) {
        return core::fail(core::ErrorCode::io, "the downloaded cover could not be stored");
    }
    file.close();
    return path;
}

// The status line.

void TaggerSession::setStatus(const QString& text, const bool rich) {
    status_ = text;
    status_rich_ = rich;
}

// Event outcomes (staged results, unavailable Apply) must survive the
// asynchronous selection-projection refreshes that rewrite the footer; they
// stay until the next real draft change clears them.
void TaggerSession::showStickyStatus(const QString& text) {
    sticky_status_ = text;
    setStatus(text, text.contains(QStringLiteral("<a href")));
    emit changed();
}

void TaggerSession::updateDraftState(const int patch_count, const bool can_undo,
                                     const bool can_redo) {
    draft_count_ = patch_count;
    can_undo_ = can_undo;
    can_redo_ = can_redo;
    if (grid_model_) {
        const auto& selection = grid_model_->selection();
        const auto sources = selection.distinct_source_count();
        summary_ =
            QStringLiteral("%1 of %2 files selected · %3 %4 · %5 fields")
                .arg(selected_item_count_)
                .arg(selection.item_count())
                .arg(sources)
                .arg(pluralized(sources, QStringLiteral("source"), QStringLiteral("sources")))
                .arg(selection.field_count());
        if (patch_count != 0) {
            summary_ +=
                QStringLiteral(" · %1 staged %2")
                    .arg(patch_count)
                    .arg(patch_count == 1 ? QStringLiteral("change") : QStringLiteral("changes"));
        }
    }
    if (fetchingCovers()) {
        // Apply waits for them: fetchNextCover says so.
    } else if (!sticky_status_.isEmpty()) {
        setStatus(sticky_status_, sticky_status_.contains(QStringLiteral("<a href")));
    } else if (artwork_ != nullptr && artwork_->hasPendingChanges()) {
        setStatus(QStringLiteral("Artwork changes pending · Apply saves tags and covers together"));
    } else {
        setStatus(!save_tags_
                      ? QStringLiteral("Save tags is off · tag edits stay in the draft and "
                                       "Rename/Move uses the file's current tags")
                      : (patch_count == 0
                             ? QStringLiteral("No pending edits")
                             : QStringLiteral("Draft only · nothing is written until you apply")));
    }
    updateApplySummary();
    emit changed();
}

void TaggerSession::updateApplySummary() {
    QStringList parts;
    if (convertOnApply()) {
        parts << (splitsTracks() ? QStringLiteral("split") : QStringLiteral("convert"));
    }
    if (save_tags_ && draft_count_ > 0) {
        parts << QStringLiteral("tags");
    }
    if (artwork_ != nullptr && artwork_->hasPendingChanges()) {
        parts << QStringLiteral("covers");
    }
    if (rename_files_) {
        parts << QStringLiteral("rename");
    }
    if (move_files_) {
        parts << QStringLiteral("move");
    } else if (!unplacedHomes().empty()) {
        parts << QStringLiteral("put beside the originals");
    }
    apply_summary_ = parts.isEmpty()
                         ? QString{}
                         : QStringLiteral("Apply: %1").arg(parts.join(QStringLiteral(" · ")));
}

// Enablement.

bool TaggerSession::selectionReady() const {
    return aggregate_model_ != nullptr && aggregate_model_->summaryReady() &&
           aggregate_model_->selectedItemCount() > 0U;
}

bool TaggerSession::canAddField() const { return selectionReady() && !field_name_dialog_open_; }

bool TaggerSession::canRemoveFields() const { return selectionReady() && has_selected_fields_; }

bool TaggerSession::canEditValues() const {
    return !exact_values_dialog_open_ && selectionReady() && has_current_field_;
}

bool TaggerSession::canTransform() const {
    return !provisional_ && !transformation_dialog_open_ && grid_model_ != nullptr &&
           selectionReady() && !exact_values_dialog_open_ && !field_name_dialog_open_ &&
           !write_plan_running_ && !applyRunning() && !artwork_operation_running_;
}

bool TaggerSession::canIdentify() const {
    return canSuggest() && static_cast<bool>(services_.musicbrainz.fetch) && !identify_dialog_open_;
}

bool TaggerSession::canScanReplayGain() const { return canSuggest() && !replaygain_running_; }

bool TaggerSession::canApply() const {
    const auto has_metadata_effect = save_tags_ && draft_count_ > 0;
    const auto has_path_effect = rename_files_ || move_files_;
    return grid_model_ != nullptr && !provisional_ && !replaygain_running_ && !fetchingCovers() &&
           (has_metadata_effect || has_path_effect || replaygain_on_apply_ || convertOnApply() ||
            !unplacedHomes().empty() || (artwork_ != nullptr && artwork_->hasPendingChanges())) &&
           !transformation_catalog_loading_ && !write_plan_running_ && !applyRunning() &&
           !artwork_operation_running_;
}

bool TaggerSession::fileListEnabled() const {
    return !artwork_operation_running_ && (artwork_ == nullptr || !artwork_->hasPendingChanges());
}

void TaggerSession::setFieldSelection(const bool has_selected_fields,
                                      const bool has_current_field) {
    if (has_selected_fields_ == has_selected_fields && has_current_field_ == has_current_field) {
        return;
    }
    has_selected_fields_ = has_selected_fields;
    has_current_field_ = has_current_field;
    emit changed();
}

void TaggerSession::setFieldNameDialogOpen(const bool open) {
    field_name_dialog_open_ = open;
    emit changed();
}

void TaggerSession::setExactValuesDialogOpen(const bool open) {
    exact_values_dialog_open_ = open;
    emit changed();
}

void TaggerSession::setTransformationDialogOpen(const bool open) {
    transformation_dialog_open_ = open;
    emit changed();
}

void TaggerSession::setIdentifyDialogOpen(const bool open) {
    identify_dialog_open_ = open;
    emit changed();
}

// The draft.

void TaggerSession::undo() {
    if (grid_model_ != nullptr) {
        static_cast<void>(grid_model_->undo());
    }
}

void TaggerSession::redo() {
    if (grid_model_ != nullptr) {
        static_cast<void>(grid_model_->redo());
    }
}

void TaggerSession::discardAll() {
    if (grid_model_ != nullptr) {
        static_cast<void>(grid_model_->discardAll());
    }
}

void TaggerSession::statusLinkActivated(const QString& link) {
    if (link == QStringLiteral("undo-automatic")) {
        undo();
    }
    if (link == QStringLiteral("cancel-replaygain")) {
        replaygain_cancellation_.request_cancellation();
    }
    if (link == QStringLiteral("stop-reading")) {
        stopReading();
    }
    if (link == QStringLiteral("retry-replaygain") && !replaygain_retry_items_.empty()) {
        startReplayGainScan(replaygain_retry_items_);
    }
}

int TaggerSession::addField(const QString& name) {
    if (aggregate_model_ == nullptr) {
        return -1;
    }
    const auto selected = selectedItems();
    const auto result = aggregate_model_->ensureField(name);
    if (!result) {
        setStatus(QStringLiteral("Field could not be added · %1")
                      .arg(display_utf8(result.error().message)));
        emit changed();
        return -1;
    }
    const auto trimmed_name = name.trimmed();
    const auto encoded_name = trimmed_name.toUtf8();
    const auto canonical_name = metadata::canonicalize_field_name(
        std::string_view{encoded_name.constData(), static_cast<std::size_t>(encoded_name.size())});
    std::erase_if(recent_field_names_, [&canonical_name](const std::string& recent) {
        return metadata::canonicalize_field_name(recent) == canonical_name;
    });
    recent_field_names_.insert(
        recent_field_names_.begin(),
        std::string{encoded_name.constData(), static_cast<std::size_t>(encoded_name.size())});
    constexpr auto maximum_recent_field_names = std::size_t{20U};
    if (recent_field_names_.size() > maximum_recent_field_names) {
        recent_field_names_.resize(maximum_recent_field_names);
    }
    selectRows(selected);
    return *result;
}

QStringList TaggerSession::fieldNameSuggestions(const QString& query) const {
    using metadata::MetadataFieldSuggestionCandidate;
    using metadata::MetadataFieldSuggestionKind;

    std::vector<MetadataFieldSuggestionCandidate> candidates;
    const auto catalog = metadata::metadata_field_suggestion_catalog();
    const auto present_count = grid_model_ == nullptr ? 0U : grid_model_->selection().field_count();
    candidates.reserve(present_count + recent_field_names_.size() + catalog.size());
    if (grid_model_ != nullptr) {
        const auto& selection = grid_model_->selection();
        for (std::size_t index = 0U; index < selection.field_count(); ++index) {
            const auto& field = selection.field(index);
            if (field.present_item_count > 0U) {
                candidates.push_back(MetadataFieldSuggestionCandidate{
                    .display_name = field.display_name,
                    .kind = MetadataFieldSuggestionKind::present,
                });
            }
        }
    }
    for (const auto& recent : recent_field_names_) {
        candidates.push_back(MetadataFieldSuggestionCandidate{
            .display_name = recent,
            .kind = MetadataFieldSuggestionKind::recent,
        });
    }
    candidates.insert(candidates.end(), catalog.begin(), catalog.end());

    const auto encoded = query.toUtf8();
    const auto suggestions = metadata::suggest_metadata_field_names(
        std::string_view{encoded.constData(), static_cast<std::size_t>(encoded.size())},
        candidates);
    QStringList display_names;
    display_names.reserve(static_cast<qsizetype>(suggestions.size()));
    for (const auto& suggestion : suggestions) {
        display_names.push_back(display_utf8(suggestion.display_name));
    }
    return display_names;
}

std::optional<TaggerSession::ExactValues> TaggerSession::exactValues(const int row) const {
    if (grid_model_ == nullptr || !selectionReady() || row < 0 ||
        row >= aggregate_model_->rowCount()) {
        return std::nullopt;
    }
    const auto& field = grid_model_->selection().field(static_cast<std::size_t>(row));
    auto values = aggregate_model_->index(row, 2).data(metadata_cell_values_role).toStringList();
    ExactValues exact{
        .row = row,
        .heading =
            QStringLiteral("%1 — %2 selected %3")
                .arg(display_utf8(field.display_name))
                .arg(selected_item_count_)
                .arg(selected_item_count_ == 1U ? QStringLiteral("file") : QStringLiteral("files")),
        .context = values.isEmpty()
                       ? QStringLiteral("The selected files do not currently share one exact "
                                        "value list. Values entered here replace this field on "
                                        "those files.")
                       : QStringLiteral("Edit the exact ordered value list applied to the "
                                        "selected files. Duplicates and empty values remain "
                                        "distinct."),
        .values = {},
    };
    exact.values = std::move(values);
    return exact;
}

void TaggerSession::replaceValues(const int row, std::vector<std::string> values) {
    if (aggregate_model_ != nullptr) {
        static_cast<void>(aggregate_model_->replaceRowValues(row, std::move(values)));
    }
}

std::optional<TaggerSession::MultilineField> TaggerSession::multilineField(const int row) const {
    if (grid_model_ == nullptr || aggregate_model_ == nullptr || !selectionReady() || row < 0 ||
        row >= aggregate_model_->rowCount()) {
        return std::nullopt;
    }
    const auto& field = grid_model_->selection().field(static_cast<std::size_t>(row));
    const auto field_name = display_utf8(field.display_name);
    const auto canonical = display_utf8(field.canonical_name);
    const bool is_lyrics = canonical == QStringLiteral("lyrics") ||
                           canonical == QStringLiteral("unsyncedlyrics") ||
                           canonical.startsWith(QStringLiteral("lyrics:"));

    const auto draft_index = aggregate_model_->index(row, 2);
    const auto draft_values = draft_index.data(metadata_cell_values_role).toStringList();
    const auto baseline_values =
        draft_index.data(metadata_cell_baseline_values_role).toStringList();
    const auto state = static_cast<metadata::MetadataSelectionFieldState>(
        aggregate_model_->index(row, 0).data(metadata_field_state_role).toInt());

    const auto selected = selectedItems();
    QString context;
    if (selected.size() == 1U) {
        const auto item = selected.front();
        const auto path =
            display_utf8(core::display_raw_path(grid_model_->selection().source(item).raw_path));
        context = QFileInfo{path}.fileName();
        if (context.isEmpty()) {
            context = path;
        }
    } else {
        context = QStringLiteral("%1 selected files").arg(selected.size());
    }

    QString draft_text;
    QString notice;
    if (draft_values.size() == 1) {
        draft_text = draft_values.front();
    } else if (draft_values.size() > 1) {
        notice = QStringLiteral("This field holds %1 separate values — keeping a draft replaces "
                                "them with this text (use Edit values\u2026 to keep separate "
                                "entries).")
                     .arg(draft_values.size());
    } else if (selected.size() > 1U &&
               (state == metadata::MetadataSelectionFieldState::mixed ||
                draft_index.data(Qt::DisplayRole)
                    .toString()
                    .contains(QStringLiteral("various"), Qt::CaseInsensitive))) {
        notice = QStringLiteral("%1 selected files have different values — keeping a draft "
                                "replaces %2 on all %1 files.")
                     .arg(selected.size())
                     .arg(field_name);
    }

    const bool original_uniform =
        baseline_values.size() <= 1 &&
        (selected.size() <= 1U || state != metadata::MetadataSelectionFieldState::mixed);
    const QString original_text =
        original_uniform && baseline_values.size() == 1 ? baseline_values.front() : QString{};

    QString google_query;
    if (is_lyrics && selected.size() == 1U) {
        const auto item = selected.front();
        const auto item_row = static_cast<int>(item);
        const auto first_value = [&](const QString& key) -> QString {
            const auto col = grid_model_->fieldColumn(key);
            if (!col) {
                return {};
            }
            const auto values =
                grid_model_->index(item_row, *col).data(metadata_cell_values_role).toStringList();
            return values.isEmpty() ? QString{} : values.front().trimmed();
        };
        QStringList parts;
        auto artist = first_value(QStringLiteral("ARTIST"));
        if (artist.isEmpty()) {
            artist = first_value(QStringLiteral("ALBUMARTIST"));
        }
        const auto title = first_value(QStringLiteral("TITLE"));
        if (!artist.isEmpty()) {
            parts << artist;
        }
        if (!title.isEmpty()) {
            parts << title;
        }
        if (parts.isEmpty()) {
            const auto path = display_utf8(
                core::display_raw_path(grid_model_->selection().source(item).raw_path));
            const auto stem = QFileInfo{path}.completeBaseName().trimmed();
            if (!stem.isEmpty()) {
                parts << stem;
            }
        }
        if (!parts.isEmpty()) {
            parts << QStringLiteral("lyrics");
            google_query = parts.join(QLatin1Char(' '));
        }
    }

    return MultilineField{
        .row = row,
        .field_name = field_name,
        .canonical_name = canonical,
        .is_lyrics = is_lyrics,
        .context = std::move(context),
        .draft_text = std::move(draft_text),
        .original_text = original_text,
        .original_uniform = original_uniform,
        .notice = std::move(notice),
        .google_query = std::move(google_query),
    };
}

void TaggerSession::setMultilineValue(const int row, const QString& text) {
    if (aggregate_model_ == nullptr || row < 0 || row >= aggregate_model_->rowCount()) {
        return;
    }
    static_cast<void>(
        aggregate_model_->setData(aggregate_model_->index(row, 2), text, Qt::EditRole));
}

bool TaggerSession::stageTransformation(const metadata::MetadataTransformationPreview& preview,
                                        const QStringList& step_sources) {
    if (grid_model_ == nullptr) {
        return false;
    }
    const auto selected = selectedItems();
    const auto columns_before = grid_model_->columnCount();
    if (!grid_model_->stageTransformation(preview, step_sources)) {
        return false;
    }
    if (grid_model_->columnCount() != columns_before) {
        selectRows(selected);
    } else {
        updateSelectionProjection();
    }
    return true;
}

// Scripts.

std::vector<TaggerSession::Script> TaggerSession::scripts() const {
    std::vector<Script> scripts;
    scripts.reserve(transformation_catalog_.size());
    for (const auto& entry : transformation_catalog_) {
        scripts.push_back(Script{.id = QString::fromStdString(entry.id.to_string()),
                                 .name = display_utf8(entry.chain.name),
                                 .automatic = entry.automatic});
    }
    return scripts;
}

QString TaggerSession::scriptStatus() const {
    if (transformation_catalog_loading_ && transformation_catalog_.empty()) {
        return QStringLiteral("Loading saved scripts…");
    }
    if (transformation_catalog_.empty()) {
        return {};
    }
    const auto automatic_count = std::ranges::count_if(
        transformation_catalog_, [](const auto& entry) { return entry.automatic; });
    return QStringLiteral("%1 of %2 checked · run in the order shown")
        .arg(automatic_count)
        .arg(transformation_catalog_.size());
}

void TaggerSession::reloadScripts(const std::optional<core::StableId> selected) {
    loadTransformationCatalog(selected);
}

void TaggerSession::loadTransformationCatalog(const std::optional<core::StableId> selected) {
    const auto rebuilt = [this](const std::optional<core::StableId>& selected_id) {
        std::ranges::sort(transformation_catalog_, [](const auto& left, const auto& right) {
            if (left.chain.name != right.chain.name) {
                return left.chain.name < right.chain.name;
            }
            return left.id.to_string() < right.id.to_string();
        });
        emit scriptsChanged(selected_id ? QString::fromStdString(selected_id->to_string())
                                        : QString{});
        emit changed();
    };
    if (!services_.transformation_store.load) {
        transformation_catalog_.clear();
        transformation_catalog_loading_ = false;
        rebuilt(std::nullopt);
        return;
    }
    transformation_catalog_loading_ = true;
    emit changed();
    const QPointer self{this};
    services_.transformation_store.load(
        [self, selected, rebuilt](std::vector<persistence::SavedMetadataTransformationChain> chains,
                                  QString error) mutable {
            if (!self) {
                return;
            }
            self->transformation_catalog_loading_ = false;
            if (!error.isEmpty()) {
                self->transformation_catalog_.clear();
                self->setStatus(
                    QStringLiteral("Could not load saved transformations · %1").arg(error));
                rebuilt(std::nullopt);
                return;
            }
            self->transformation_catalog_ = std::move(chains);
            rebuilt(selected);
            self->stageAutomaticTransformations();
        });
}

void TaggerSession::toggleAutomaticScript(const QString& script_id, const bool enabled) {
    const auto id = core::StableId::parse(script_id.toStdString());
    if (!id) {
        return;
    }
    if (transformation_catalog_loading_ || !services_.transformation_store.save) {
        emit scriptsChanged(script_id);
        return;
    }
    const auto found = std::ranges::find(transformation_catalog_, *id,
                                         &persistence::SavedMetadataTransformationChain::id);
    if (found == transformation_catalog_.end() || found->automatic == enabled) {
        return;
    }
    auto updated = *found;
    updated.automatic = enabled;
    auto retained_update = updated;
    transformation_catalog_loading_ = true;
    emit changed();
    const QPointer self{this};
    services_.transformation_store.save(
        std::move(updated), [self, updated = std::move(retained_update)](QString error) mutable {
            if (!self) {
                return;
            }
            self->transformation_catalog_loading_ = false;
            const auto updated_id = QString::fromStdString(updated.id.to_string());
            if (!error.isEmpty()) {
                self->setStatus(
                    QStringLiteral("Could not update automatic transformation · %1").arg(error));
                emit self->scriptsChanged(updated_id);
                emit self->changed();
                return;
            }
            const auto retained =
                std::ranges::find(self->transformation_catalog_, updated.id,
                                  &persistence::SavedMetadataTransformationChain::id);
            if (retained != self->transformation_catalog_.end()) {
                *retained = updated;
            }
            self->setStatus(QStringLiteral("%1 will %2stage its edits automatically.")
                                .arg(display_utf8(updated.chain.name),
                                     updated.automatic ? QString{} : QStringLiteral("no longer ")));
            emit self->scriptsChanged(updated_id);
            emit self->changed();
            if (updated.automatic) {
                self->stageAutomaticTransformations();
            }
        });
}

// Picard runs tagging scripts the moment new metadata arrives and saves
// exactly what it displays. Trackknife goes one step further per the
// user's model: automatic scripts also stage over plain local baselines,
// so every write is what the grid shows — never a hidden apply-time pass.
void TaggerSession::stageAutomaticTransformations() {
    // Scripts read the files' own tags; with cached ones shown they
    // run once those are in.
    if (grid_model_ == nullptr || provisional_ || automatic_stage_running_ || proposal_running_ ||
        write_plan_running_ || applyRunning()) {
        return;
    }
    auto combined = combinedAutomaticChain();
    if (!combined || combined->chain.actions.empty()) {
        return;
    }
    automatic_step_sources_ = combined->step_sources;
    std::vector<std::size_t> items(grid_model_->selection().item_count());
    std::iota(items.begin(), items.end(), std::size_t{0});
    if (items.empty()) {
        return;
    }
    automatic_stage_running_ = true;
    auto selection = grid_model_->sharedSelection();
    auto draft = grid_model_->patches();
    automatic_watcher_.setFuture(QtConcurrent::run(
        [selection = std::move(selection), draft = std::move(draft), items = std::move(items),
         combined = std::move(combined->chain)]() mutable {
            using PreviewResult = core::Result<metadata::MetadataTransformationPreview>;
            return std::make_shared<PreviewResult>(metadata::plan_metadata_transformation(
                *selection, draft, items, std::move(combined)));
        }));
}

void TaggerSession::finishAutomaticStage() {
    automatic_stage_running_ = false;
    // Proposals that waited for the scripts: staged now, whatever they did.
    struct Then {
        TaggerSession* session;
        ~Then() {
            if (session->waiting_proposals_ && !session->proposal_running_) {
                auto waiting = std::move(*session->waiting_proposals_);
                session->waiting_proposals_.reset();
                session->applyMusicBrainzProposals(std::move(waiting));
            }
            emit session->changed();
        }
    } then{this};
    const auto result = automatic_watcher_.result();
    if (!result || !*result) {
        const auto message = result ? display_utf8(result->error().message)
                                    : QStringLiteral("The script task returned no result");
        setStatus(QStringLiteral("Automatic scripts staged nothing · %1").arg(message));
        emit changed();
        return;
    }
    const auto& preview = **result;
    if (preview.cells.empty()) {
        return;
    }
    if (grid_model_ == nullptr || !stageTransformation(preview, automatic_step_sources_)) {
        return;
    }
    QStringList contributing;
    for (const auto& cell : preview.cells) {
        const auto step = static_cast<qsizetype>(cell.last_action_index);
        if (step < automatic_step_sources_.size()) {
            const auto name =
                automatic_step_sources_.at(step).section(QStringLiteral(" · step "), 0, 0);
            if (!contributing.contains(name)) {
                contributing.push_back(name);
            }
        }
    }
    const auto source_name =
        contributing.size() == 1 ? contributing.constFirst() : QStringLiteral("Automatic scripts");
    showStickyStatus(
        QStringLiteral("%1 staged %2 %3 across %4 %5 · <a href=\"undo-automatic\">Undo</a>")
            .arg(source_name.toHtmlEscaped())
            .arg(preview.cells.size())
            .arg(pluralized(preview.cells.size(), QStringLiteral("edit"), QStringLiteral("edits")))
            .arg(preview.changed_item_count)
            .arg(pluralized(preview.changed_item_count, QStringLiteral("file"),
                            QStringLiteral("files"))));
}

std::optional<TaggerSession::AutomaticChainPlan> TaggerSession::combinedAutomaticChain() {
    AutomaticChainPlan plan{
        .chain =
            metadata::MetadataTransformationChain{
                .schema_version = 1U,
                .name = "Automatic saved scripts",
                .actions = {},
            },
        .step_sources = {},
    };
    const metadata::MetadataTransformationLimits limits;
    for (const auto& saved : transformation_catalog_) {
        if (!saved.automatic) {
            continue;
        }
        if (saved.chain.actions.size() > limits.actions - plan.chain.actions.size()) {
            setStatus(QStringLiteral("Automatic scripts exceed the %1-step combined limit; "
                                     "disable or shorten a script.")
                          .arg(limits.actions));
            emit changed();
            return std::nullopt;
        }
        const auto name = display_utf8(saved.chain.name);
        for (std::size_t step = 0U; step < saved.chain.actions.size(); ++step) {
            plan.step_sources.push_back(QStringLiteral("%1 · step %2").arg(name).arg(step + 1U));
        }
        plan.chain.actions.insert(plan.chain.actions.end(), saved.chain.actions.begin(),
                                  saved.chain.actions.end());
    }
    return plan;
}

// Suggestions and MusicBrainz.

void TaggerSession::startProposals() {
    if (grid_model_ == nullptr || provisional_ || proposal_running_ || write_plan_running_ ||
        applyRunning()) {
        return;
    }
    auto items = itemsOrAll();
    if (items.size() < 2U) {
        setStatus(QStringLiteral("Suggestions need at least two files that share an album"));
        emit changed();
        return;
    }
    proposal_running_ = true;
    setStatus(QStringLiteral("Looking for suggestions across %1 files…").arg(items.size()));
    emit changed();
    auto selection = grid_model_->sharedSelection();
    auto draft = grid_model_->patches();
    proposal_watcher_.setFuture(QtConcurrent::run(
        [selection = std::move(selection), draft = std::move(draft), items = std::move(items)] {
            using PreviewResult = core::Result<metadata::MetadataTransformationPreview>;
            auto proposals = metadata::propose_selection_consistency(*selection, draft, items);
            if (!proposals) {
                return std::make_shared<PreviewResult>(
                    std::unexpected(std::move(proposals.error())));
            }
            return std::make_shared<PreviewResult>(
                metadata::metadata_proposal_preview(*selection, draft, *proposals, 0.75));
        }));
}

void TaggerSession::finishProposals() {
    proposal_running_ = false;
    // None where these are suggestions.
    auto proposals = std::exchange(staging_proposals_, std::nullopt);
    const auto result = proposal_watcher_.result();
    if (!result || !*result) {
        const auto message = result ? display_utf8(result->error().message)
                                    : QStringLiteral("The suggestion task returned no result");
        setStatus(QStringLiteral("No suggestions · %1").arg(message));
        emit changed();
        emit proposalsSettled(false);
        return;
    }
    const auto& preview = **result;
    if (preview.cells.empty()) {
        setStatus(QStringLiteral("No suggestions · the selected files already agree"));
        emit changed();
        // Nothing to change is as good as staged.
        emit proposalsSettled(true);
        return;
    }
    if (grid_model_ == nullptr) {
        emit proposalsSettled(false);
        return;
    }
    // A draft that moved under the preview -- an edit, a script -- is no
    // reason to give up: previewed again against it, twice at most.
    if (!grid_model_->previewStillApplies(preview) && proposals && proposal_attempts_ < 3) {
        previewProposals(std::move(*proposals));
        return;
    }
    if (!stageTransformation(preview, QStringList{display_utf8(preview.chain.name)})) {
        emit changed();
        emit proposalsSettled(false);
        return;
    }
    auto staged_status =
        QStringLiteral("Staged %1 %2 across %3 %4 from %5 · review the colored values, "
                       "then Apply")
            .arg(preview.cells.size())
            .arg(pluralized(preview.cells.size(), QStringLiteral("suggestion"),
                            QStringLiteral("suggestions")))
            .arg(preview.changed_item_count)
            .arg(pluralized(preview.changed_item_count, QStringLiteral("file"),
                            QStringLiteral("files")))
            .arg(display_utf8(preview.chain.name));
    staged_status += replayGainStatusLinks();
    showStickyStatus(staged_status);
    stageAutomaticTransformations();
    emit proposalsSettled(true);
}

const metadata::StagedMetadataSource* TaggerSession::itemSource(const std::size_t item) const {
    if (grid_model_ == nullptr || item >= grid_model_->selection().item_count()) {
        return nullptr;
    }
    return &grid_model_->selection().source(item);
}

std::optional<std::int64_t> TaggerSession::durationOf(const std::size_t item) const {
    if (item < durations_.size() && durations_[item]) {
        return durations_[item];
    }
    if (const auto* source = itemSource(item)) {
        if (const auto known = technical_cache_.find(source->raw_path);
            known != technical_cache_.end() && known->second.info &&
            known->second.info->duration_ms >= 0) {
            return known->second.info->duration_ms;
        }
    }
    return std::nullopt;
}

bool TaggerSession::canStageProposals() const {
    return grid_model_ != nullptr && !proposal_running_ && !provisional_ &&
           !automatic_stage_running_ && !waiting_proposals_;
}

bool TaggerSession::readAgain(metadata::MetadataReread reason, const RereadPaths& paths) {
    if (paths.empty() || grid_model_ == nullptr) {
        return false;
    }
    const auto& selection = grid_model_->selection();
    RowPaths rows;
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        const auto path = paths.find(selection.source(item).raw_path);
        if (path != paths.end()) {
            rows.emplace_back(item, path->second);
        }
    }
    return readAgain(reason, std::move(rows));
}

bool TaggerSession::readAgain(metadata::MetadataReread reason, RowPaths rows) {
    const auto count = rows.size();
    if (count == 0U) {
        return false;
    }
    reread_reason_ = reason;
    provisional_ = true;
    if (reason == metadata::MetadataReread::converted) {
        updateApplySummary();
        setStatus(converted_status_ + QStringLiteral(" · reading them…"));
    } else if (reason == metadata::MetadataReread::changed) {
        setStatus(QStringLiteral("%L1 %2 changed since read · reading again, the draft kept…")
                      .arg(count)
                      .arg(count == 1U ? QStringLiteral("file") : QStringLiteral("files")));
    } else {
        setStatus(QStringLiteral("Reading the files written…"));
    }
    emit changed();
    startSelection(std::move(rows));
    return true;
}

std::vector<TaggerSession::Identify> TaggerSession::identifyAlbums() const {
    if (grid_model_ == nullptr || proposal_running_ || identify_dialog_open_ ||
        !services_.musicbrainz.fetch) {
        return {};
    }
    const auto items = itemsOrAll();
    if (items.empty()) {
        return {};
    }
    const auto& selection = grid_model_->selection();
    std::vector<musicbrainz::LocalTrackDescriptor> descriptors;
    std::vector<QString> paths;
    std::vector<musicbrainz::AlbumGroupInput> inputs;
    descriptors.reserve(items.size());
    paths.reserve(items.size());
    inputs.reserve(items.size());
    for (const auto item_index : items) {
        const auto& source = selection.source(item_index);
        const auto& baseline = source.baseline;
        paths.push_back(QFile::decodeName(
            QByteArray{source.raw_path.data(), static_cast<qsizetype>(source.raw_path.size())}));
        musicbrainz::LocalTrackDescriptor descriptor{
            .title = baseline.first_effective_value("title").value_or(std::string{}),
            .artist = baseline.first_effective_value("artist").value_or(std::string{}),
            .album = baseline.first_effective_value("album").value_or(std::string{}),
            .track_number = {},
            .disc_number = {},
            .duration_ms = {},
        };
        descriptor.duration_ms = durationOf(item_index);
        if (const auto number = baseline.first_effective_value("tracknumber")) {
            descriptor.track_number = parse_position_number(*number);
        }
        if (const auto disc = baseline.first_effective_value("discnumber")) {
            descriptor.disc_number = parse_position_number(*disc);
        }
        inputs.push_back(album_group_input(source.raw_path, baseline));
        descriptors.push_back(std::move(descriptor));
    }
    std::vector<Identify> albums;
    for (const auto& group : musicbrainz::group_albums(inputs)) {
        Identify album;
        std::optional<std::string> release_id;
        for (const auto at : group.items) {
            const auto& descriptor = descriptors[at];
            if (album.release.isEmpty() && !descriptor.album.empty()) {
                album.release = display_utf8(descriptor.album);
            }
            if (album.artist.isEmpty()) {
                const auto& input = inputs[at];
                album.artist = display_utf8(!input.album_artist.empty() ? input.album_artist
                                                                        : descriptor.artist);
            }
            // The release every file of it is tagged with; none where they
            // differ or one has none.
            if (!release_id) {
                release_id = inputs[at].release_id;
            } else if (*release_id != inputs[at].release_id) {
                release_id = std::string{};
            }
            album.descriptors.push_back(descriptor);
            album.local_paths.push_back(paths[at]);
            album.items.push_back(items[at]);
        }
        album.release_id = display_utf8(release_id.value_or(std::string{}));
        albums.push_back(std::move(album));
    }
    return albums;
}

std::vector<TaggerSession::FileAlbum> TaggerSession::fileAlbums() const {
    if (grid_model_ == nullptr) {
        return {};
    }
    const auto& selection = grid_model_->selection();
    const auto count =
        std::min(selection.item_count(), static_cast<std::size_t>(grid_model_->rowCount()));
    std::vector<musicbrainz::AlbumGroupInput> inputs;
    inputs.reserve(count);
    for (std::size_t item = 0U; item < count; ++item) {
        const auto& source = selection.source(item);
        inputs.push_back(album_group_input(source.raw_path, source.baseline));
    }
    std::vector<FileAlbum> albums;
    for (const auto& group : musicbrainz::group_albums(inputs)) {
        FileAlbum album{.title = {}, .items = group.items};
        const auto& input = inputs[group.items.front()];
        if (!input.album.empty()) {
            const auto& by = !input.album_artist.empty() ? input.album_artist : input.artist;
            album.title = display_utf8(input.album) +
                          (by.empty() ? QString{} : QStringLiteral(" · ") + display_utf8(by));
        } else {
            // Untagged: its folder.
            const auto folder = group.folders.empty() ? std::string{} : group.folders.front();
            album.title = QFileInfo{QFile::decodeName(QByteArray{
                                        folder.data(), static_cast<qsizetype>(folder.size())})}
                              .fileName();
        }
        albums.push_back(std::move(album));
    }
    return albums;
}

void TaggerSession::applyMusicBrainzProposals(metadata::MetadataProposalSet proposals) {
    if (grid_model_ == nullptr || proposal_running_) {
        return;
    }
    // The automatic scripts are staging: a preview now would be of a draft
    // about to change. Staged once they are done.
    if (automatic_stage_running_) {
        waiting_proposals_ = std::move(proposals);
        return;
    }
    proposal_attempts_ = 0;
    previewProposals(std::move(proposals));
}

void TaggerSession::previewProposals(metadata::MetadataProposalSet proposals) {
    staging_proposals_ = proposals;
    ++proposal_attempts_;
    proposal_running_ = true;
    setStatus(QStringLiteral("Matching the MusicBrainz release to the draft…"));
    emit changed();
    auto selection = grid_model_->sharedSelection();
    auto draft = grid_model_->patches();
    proposal_watcher_.setFuture(QtConcurrent::run(
        [selection = std::move(selection), draft = std::move(draft), set = std::move(proposals)] {
            using PreviewResult = core::Result<metadata::MetadataTransformationPreview>;
            return std::make_shared<PreviewResult>(
                metadata::metadata_proposal_preview(*selection, draft, set, 0.5));
        }));
}

// ReplayGain.

void TaggerSession::setReplayGainGrouping(const int index) {
    replaygain_grouping_ = std::clamp(index, 0, 4);
    emit changed();
}

void TaggerSession::setReplayGainExpression(const QString& expression) {
    replaygain_expression_ = expression;
}

// The M7 scan: measure the selection on the bounded parallel
// graph and stage REPLAYGAIN_* values as ordinary colored draft edits — the
// grid is the write, exactly like every provider.
void TaggerSession::startReplayGainScan(std::vector<std::size_t> forced_items) {
    if (grid_model_ == nullptr || replaygain_running_ || proposal_running_ || applyRunning() ||
        write_plan_running_) {
        return;
    }
    auto items = std::move(forced_items);
    if (items.empty()) {
        items = itemsOrAll();
    }
    if (items.empty()) {
        return;
    }
    auto choice = replayGainGroupingChoice();
    if (!choice) {
        setStatus(QStringLiteral("Enter a tkfmt-1 grouping expression, e.g. %album%"));
        emit changed();
        return;
    }
    auto grouping = std::move(*choice);
    replaygain_retry_items_.clear();

    replaygain_running_ = true;
    replaygain_cancellation_ = core::CancellationSource{};
    const auto cancellation = replaygain_cancellation_.token();
    replaygain_completed_ = std::make_shared<std::atomic_size_t>(0U);
    replaygain_total_ = items.size();
    replaygain_progress_timer_.start();
    setStatus(QStringLiteral("Measuring loudness · 0 of %1 files · "
                             "<a href=\"cancel-replaygain\">Stop</a>")
                  .arg(replaygain_total_),
              true);
    emit changed();

    auto selection = grid_model_->sharedSelection();
    auto draft = grid_model_->patches();
    const std::shared_ptr<const std::vector<MetadataPropertiesAudioSource>> audio_sources{
        audio_sources_};
    // Captured before the worker starts.
    const QSettings stored;
    ReplayGainScanSettings settings;
    settings.grouping = std::move(grouping);
    settings.true_peak =
        stored.value(QLatin1String(SettingsKeys::replaygain_true_peak_key), false).toBool();
    settings.sidecar_only =
        stored.value(QLatin1String(SettingsKeys::replaygain_sidecar_only_key), false).toBool();
    replaygain_watcher_.setFuture(QtConcurrent::run(
        [selection = std::move(selection), draft = std::move(draft), items = std::move(items),
         audio_sources, settings = std::move(settings), completed = replaygain_completed_,
         cancellation, scanner = services_.tools.scanner] {
            return run_replaygain_scan(selection, draft, items, audio_sources, settings, completed,
                                       cancellation, scanner);
        }));
}

std::optional<loudness::LoudnessGrouping> TaggerSession::replayGainGroupingChoice() const {
    loudness::LoudnessGrouping grouping;
    switch (replaygain_grouping_) {
    case 0:
        grouping.mode = loudness::LoudnessGroupingMode::release;
        break;
    case 1:
        grouping.mode = loudness::LoudnessGroupingMode::release_merged_discs;
        break;
    case 2:
        grouping.mode = loudness::LoudnessGroupingMode::selection_album;
        break;
    case 3:
        grouping.mode = loudness::LoudnessGroupingMode::track;
        break;
    default:
        grouping.mode = loudness::LoudnessGroupingMode::format_expression;
        grouping.expression = replaygain_expression_.trimmed().toStdString();
        if (grouping.expression.empty()) {
            return std::nullopt;
        }
        break;
    }
    return grouping;
}

void TaggerSession::chooseReplayGain(const bool on) {
    replaygain_on_apply_ = on;
    rememberActionChoices();
    invalidateWritePlan();
}

void TaggerSession::chooseSkipExistingGain(const bool on) {
    skip_existing_gain_ = on;
    rememberActionChoices();
    emit changed();
}

std::vector<std::size_t> TaggerSession::itemsNeedingGain(std::vector<std::size_t> items) const {
    const auto grouping = replayGainGroupingChoice();
    if (!skip_existing_gain_ || grid_model_ == nullptr || !grouping) {
        return items;
    }
    const auto& selection = grid_model_->selection();
    const auto* field = grouping->mode == loudness::LoudnessGroupingMode::track
                            ? "replaygaintrackgain"
                            : "replaygainalbumgain";
    const auto has_gain = [&](const std::size_t item) {
        const auto gain = selection.source(item).baseline.first_effective_value(field);
        return gain.has_value() && !gain->empty();
    };
    std::vector<const metadata::MetadataDocument*> documents;
    documents.reserve(items.size());
    for (const auto item : items) {
        documents.push_back(&selection.source(item).baseline);
    }
    const auto keys = loudness::assign_loudness_groups(*grouping, documents);
    if (!keys) {
        return items;
    }
    // A group lacks the gain when any of its files does.
    std::set<std::string> lacking;
    for (std::size_t position = 0U; position < items.size(); ++position) {
        if ((*keys)[position] && !has_gain(items[position])) {
            lacking.insert(*(*keys)[position]);
        }
    }
    std::vector<std::size_t> needing;
    for (std::size_t position = 0U; position < items.size(); ++position) {
        const auto& key = (*keys)[position];
        if (key ? lacking.contains(*key) : !has_gain(items[position])) {
            needing.push_back(items[position]);
        }
    }
    return needing;
}

bool TaggerSession::measureBeforeWrite(std::vector<std::size_t> items) {
    if (items.empty() || measuring_for_write_) {
        return false;
    }
    measuring_for_write_ = true;
    startReplayGainScan(std::move(items));
    if (!replaygain_running_) {
        measuring_for_write_ = false;
        return false;
    }
    return true;
}

void TaggerSession::finishReplayGainScan() {
    replaygain_running_ = false;
    replaygain_progress_timer_.stop();
    const auto outcome = replaygain_watcher_.result();
    const auto for_write = measuring_for_write_;
    if (!outcome || !outcome->proposals) {
        const auto message = outcome ? display_utf8(outcome->proposals.error().message)
                                     : QStringLiteral("The loudness scan returned no result");
        setStatus(QStringLiteral("No ReplayGain values staged · %1").arg(message));
        emit changed();
        if (for_write) {
            measuring_for_write_ = false;
            emit gainsMeasured(false);
        }
        return;
    }
    replaygain_retry_items_ = outcome->retry_items;
    replaygain_export_rows_ = outcome->export_rows;
    if (!outcome->problems.empty()) {
        showFeedback(
            QStringLiteral("ReplayGain scan problems"),
            QStringLiteral("%1 %2 measured no usable loudness; every other file is staged.")
                .arg(outcome->problems.size())
                .arg(pluralized(outcome->problems.size(), QStringLiteral("file"),
                                QStringLiteral("files"))),
            std::vector<PreparationFeedbackRow>{outcome->problems});
    }
    if (outcome->proposals->items.empty()) {
        showStickyStatus(QStringLiteral("No ReplayGain values staged · nothing measurable in "
                                        "the selection%1")
                             .arg(replayGainStatusLinks()));
        if (for_write) {
            measuring_for_write_ = false;
            emit gainsMeasured(true);
        }
        return;
    }
    setStatus(status_);
    emit changed();
    applyMusicBrainzProposals(std::move(*outcome->proposals));
}

QString TaggerSession::replayGainStatusLinks() const {
    QString links;
    if (!replaygain_retry_items_.empty()) {
        links += QStringLiteral(" · <a href=\"retry-replaygain\">Retry %1 failed</a>")
                     .arg(replaygain_retry_items_.size());
    }
    if (!replaygain_export_rows_.isEmpty()) {
        links += QStringLiteral(" · <a href=\"export-replaygain\">Export results</a>");
    }
    return links;
}

void TaggerSession::exportReplayGainResults(const QString& path) {
    if (replaygain_export_rows_.isEmpty() || path.isEmpty()) {
        return;
    }
    QSaveFile output{path};
    if (!output.open(QIODevice::WriteOnly)) {
        showStickyStatus(QStringLiteral("Export failed · %1").arg(output.errorString()));
        return;
    }
    QString body = QStringLiteral(
        "track,file,integrated_lufs,track_gain_db,track_peak,album_key,album_gain_db,"
        "album_peak,status,peak_kind\n");
    body += replaygain_export_rows_.join(QLatin1Char('\n'));
    body += QLatin1Char('\n');
    const auto bytes = body.toUtf8();
    if (output.write(bytes) != bytes.size() || !output.commit()) {
        showStickyStatus(QStringLiteral("Export failed · %1").arg(output.errorString()));
        return;
    }
    const auto row_count = static_cast<std::size_t>(replaygain_export_rows_.size());
    showStickyStatus(QStringLiteral("Exported %1 %2 to %3%4")
                         .arg(row_count)
                         .arg(pluralized(row_count, QStringLiteral("row"), QStringLiteral("rows")))
                         .arg(path.toHtmlEscaped())
                         .arg(replayGainStatusLinks()));
}

// Per track, where each effective loudness value comes from —
// draft, sidecar, CUE segment, or embedded tags.
TaggerSession::Provenance TaggerSession::loudnessProvenance() const {
    Provenance provenance;
    if (grid_model_ == nullptr) {
        return provenance;
    }
    const auto items = itemsOrAll();
    const auto& selection = grid_model_->selection();
    const auto& patches = grid_model_->patches();
    constexpr std::array<std::pair<std::string_view, std::string_view>, 6> loudness_fields{{
        {"replaygaintrackgain", "Track gain"},
        {"replaygaintrackpeak", "Track peak"},
        {"replaygainalbumgain", "Album gain"},
        {"replaygainalbumpeak", "Album peak"},
        {"r128trackgain", "R128 track"},
        {"r128albumgain", "R128 album"},
    }};
    provenance.headers << QStringLiteral("Track");
    for (const auto& [canonical, header] : loudness_fields) {
        provenance.headers << QString::fromUtf8(header.data(),
                                                static_cast<qsizetype>(header.size()));
    }
    for (const auto item_index : items) {
        QStringList row{grid_model_->trackLabel(static_cast<int>(item_index))};
        for (const auto& [canonical, header] : loudness_fields) {
            QString cell_text = QStringLiteral("—");
            if (const auto field_index = selection.field_index(canonical)) {
                if (const auto* patch = patches.patch(item_index, *field_index)) {
                    cell_text =
                        patch->kind == metadata::StagedMetadataPatchKind::remove_field
                            ? QStringLiteral("removed · draft")
                            : QStringLiteral("%1 · draft")
                                  .arg(display_utf8(patch->values.empty() ? std::string{}
                                                                          : patch->values.front()));
                } else if (const auto* cell = selection.cell(item_index, *field_index);
                           cell != nullptr && !cell->values.empty()) {
                    cell_text = QStringLiteral("%1 · %2").arg(
                        display_utf8(cell->values.front()),
                        display_utf8(
                            std::string{metadata::field_provenance_name(cell->provenance)}));
                }
            }
            row << cell_text;
        }
        provenance.rows.push_back(std::move(row));
    }
    return provenance;
}

// What Apply does.

bool TaggerSession::layoutsAvailable() const {
    return !output_profiles_loading_ && !output_layout_catalog_.empty();
}

bool TaggerSession::destinationsAvailable() const {
    // A folder can always be chosen.
    return !output_profiles_loading_;
}

bool TaggerSession::layoutReady() const {
    return editing_output_layout_id_.has_value() &&
           std::ranges::any_of(output_layout_catalog_, [this](const auto& entry) {
               return entry.id == *editing_output_layout_id_;
           });
}

bool TaggerSession::destinationReady() const {
    if (move_target_ == MoveTarget::folder) {
        return move_folder_.has_value();
    }
    if (move_target_ == MoveTarget::library_folder) {
        const auto folder = chosenLibraryFolder();
        return folder && folder->here;
    }
    return editing_destination_id_.has_value() &&
           std::ranges::any_of(destination_catalog_, [this](const auto& entry) {
               return entry.id == *editing_destination_id_;
           });
}

bool TaggerSession::renameAvailable() const {
    return !output_profiles_loading_ && layoutReady() &&
           static_cast<bool>(services_.file_plan_applier_factory);
}

bool TaggerSession::moveAvailable() const { return renameAvailable() && destinationReady(); }

QString TaggerSession::renameTooltip() const {
    if (!services_.file_plan_applier_factory) {
        return QStringLiteral("File publication is unavailable");
    }
    return layoutReady() ? QStringLiteral("Generate a new basename with the saved layout")
                         : QStringLiteral("Select a saved naming layout first");
}

QString TaggerSession::moveTooltip() const {
    if (!services_.file_plan_applier_factory) {
        return QStringLiteral("File publication is unavailable");
    }
    if (move_target_ == MoveTarget::library_folder && layoutReady() && !destinationReady()) {
        const auto folder = chosenLibraryFolder();
        return folder ? QStringLiteral(
                            "This computer's engine has not answered yet, to send files to %1")
                            .arg(folder->engine)
                      : QStringLiteral("That library folder is gone; choose another");
    }
    return layoutReady() && destinationReady()
               ? QStringLiteral("Move below the saved destination using the saved layout")
               : QStringLiteral("Select a saved layout and destination first");
}

void TaggerSession::setSaveTags(const bool on) {
    if (save_tags_ == on) {
        return;
    }
    save_tags_ = on;
    invalidateWritePlan();
    updateDraftState(draft_count_, can_undo_, can_redo_);
}

void TaggerSession::chooseRename(const bool on) {
    wants_rename_ = on;
    setRenameFiles(on);
    rememberActionChoices();
}

void TaggerSession::chooseMove(const bool on) {
    wants_move_ = on;
    setMoveFiles(on);
    rememberActionChoices();
}

void TaggerSession::setRenameFiles(const bool on) {
    if (rename_files_ == on) {
        return;
    }
    rename_files_ = on;
    invalidateWritePlan();
}

void TaggerSession::setMoveFiles(const bool on) {
    if (move_files_ == on) {
        return;
    }
    move_files_ = on;
    invalidateWritePlan();
}

std::vector<TaggerSession::Choice> TaggerSession::layouts() const {
    std::vector<Choice> choices;
    choices.reserve(output_layout_catalog_.size());
    for (const auto& saved : output_layout_catalog_) {
        choices.push_back(Choice{.id = QString::fromStdString(saved.id.to_string()),
                                 .name = display_utf8(saved.profile.name)});
    }
    return choices;
}

std::vector<TaggerSession::DestinationRow> TaggerSession::destinationRows() const {
    std::vector<DestinationRow> rows;
    rows.reserve(destination_catalog_.size() + 1U);
    for (std::size_t index = 0U; index < destination_catalog_.size(); ++index) {
        rows.push_back({.target = MoveTarget::saved, .index = index});
    }
    if (services_.library_elsewhere) {
        const auto folders = services_.library_elsewhere();
        for (std::size_t index = 0U; index < folders.size(); ++index) {
            rows.push_back({.target = MoveTarget::library_folder, .index = index});
        }
    }
    if (move_folder_) {
        rows.push_back({.target = MoveTarget::folder});
    }
    return rows;
}

std::optional<TaggerServices::LibraryFolder> TaggerSession::chosenLibraryFolder() const {
    if (!library_folder_ || !services_.library_elsewhere) {
        return std::nullopt;
    }
    for (auto& folder : services_.library_elsewhere()) {
        if (folder.root == *library_folder_) {
            return std::move(folder);
        }
    }
    return std::nullopt;
}

std::vector<TaggerSession::Choice> TaggerSession::destinations() const {
    std::vector<Choice> choices;
    const auto folders = services_.library_elsewhere ? services_.library_elsewhere()
                                                     : std::vector<TaggerServices::LibraryFolder>{};
    for (const auto& row : destinationRows()) {
        switch (row.target) {
        case MoveTarget::saved: {
            const auto& saved = destination_catalog_[row.index];
            choices.push_back(Choice{.id = QString::fromStdString(saved.id.to_string()),
                                     .name = display_utf8(saved.profile.name)});
            break;
        }
        case MoveTarget::library_folder: {
            // Adding them to the library, on the engine holding it.
            const auto& folder = folders[row.index];
            auto name = QStringLiteral("Library on %1 · %2")
                            .arg(folder.engine,
                                 QString::fromStdString(core::display_raw_path(folder.root)));
            if (!folder.here) {
                name += QStringLiteral(" (not reachable here)");
            }
            choices.push_back(
                Choice{.id = QStringLiteral("library-folder:%1").arg(row.index), .name = name});
            break;
        }
        case MoveTarget::folder:
            choices.push_back(
                Choice{.id = QStringLiteral("folder"),
                       .name = QString::fromStdString(core::display_raw_path(*move_folder_))});
            break;
        }
    }
    return choices;
}

int TaggerSession::layoutIndex() const {
    if (!editing_output_layout_id_) {
        return -1;
    }
    const auto found = std::ranges::find(output_layout_catalog_, *editing_output_layout_id_,
                                         &persistence::SavedOutputLayoutProfile::id);
    return found == output_layout_catalog_.end()
               ? -1
               : static_cast<int>(std::distance(output_layout_catalog_.begin(), found));
}

int TaggerSession::destinationIndex() const {
    const auto rows = destinationRows();
    const auto folder =
        move_target_ == MoveTarget::library_folder ? chosenLibraryFolder() : std::nullopt;
    const auto folders =
        folder ? services_.library_elsewhere() : std::vector<TaggerServices::LibraryFolder>{};
    for (std::size_t row = 0U; row < rows.size(); ++row) {
        const auto& candidate = rows[row];
        if (candidate.target != move_target_) {
            continue;
        }
        const bool matches =
            candidate.target == MoveTarget::saved
                ? editing_destination_id_ &&
                      destination_catalog_[candidate.index].id == *editing_destination_id_
            : candidate.target == MoveTarget::library_folder
                ? folder && candidate.index < folders.size() &&
                      folders[candidate.index].root == folder->root
                : true;
        if (matches) {
            return static_cast<int>(row);
        }
    }
    return -1;
}

void TaggerSession::selectLayout(const int index) {
    if (index < 0 || static_cast<std::size_t>(index) >= output_layout_catalog_.size()) {
        editing_output_layout_id_.reset();
    } else {
        editing_output_layout_id_ = output_layout_catalog_[static_cast<std::size_t>(index)].id;
    }
    reconcileOutputProfileChoices();
    invalidateWritePlan();
}

void TaggerSession::selectDestination(const int index) {
    const auto rows = destinationRows();
    if (index < 0 || static_cast<std::size_t>(index) >= rows.size()) {
        move_target_ = MoveTarget::saved;
        editing_destination_id_.reset();
    } else {
        const auto& row = rows[static_cast<std::size_t>(index)];
        move_target_ = row.target;
        if (row.target == MoveTarget::saved) {
            editing_destination_id_ = destination_catalog_[row.index].id;
        } else if (row.target == MoveTarget::library_folder) {
            const auto folders = services_.library_elsewhere();
            library_folder_ =
                row.index < folders.size() ? std::optional{folders[row.index].root} : std::nullopt;
        }
    }
    reconcileOutputProfileChoices();
    invalidateWritePlan();
}

void TaggerSession::chooseMoveFolder(std::string raw_path) {
    if (raw_path.empty()) {
        return;
    }
    move_folder_ = std::move(raw_path);
    move_target_ = MoveTarget::folder;
    rememberActionChoices();
    reconcileOutputProfileChoices();
    invalidateWritePlan();
    emit outputProfilesChanged();
}

EngineFolderLister TaggerSession::moveFolderLister() const {
    const auto& store = services_.output_profile_store;
    const auto place =
        std::ranges::find(store.places, store.destinations_key, &DestinationPlace::key);
    return place == store.places.end() ? EngineFolderLister{} : place->folders;
}

std::string TaggerSession::moveFolderStart() const {
    if (move_folder_) {
        return *move_folder_;
    }
    const auto index = destinationIndex();
    return index >= 0 && static_cast<std::size_t>(index) < destination_catalog_.size()
               ? destination_catalog_[static_cast<std::size_t>(index)].profile.root_raw_path
               : std::string{};
}

void TaggerSession::readFolderTops() {
    if (!services_.folder_tops || grid_model_ == nullptr) {
        return;
    }
    std::set<std::string> folders;
    const auto& selection = grid_model_->selection();
    for (std::size_t item = 0U; item < selection.item_count(); ++item) {
        folders.insert(
            std::filesystem::path{selection.source(item).raw_path}.parent_path().native());
    }
    std::vector<std::string> left{folders.begin(), folders.end()};
    if (left != left_folders_) {
        folder_tops_.clear();
        left_folders_ = left;
    }
    if (left.empty()) {
        return;
    }
    const QPointer self{this};
    services_.folder_tops(left,
                          [self, left](core::Result<std::vector<std::optional<std::string>>> tops) {
                              if (self && tops && left == self->left_folders_) {
                                  self->folder_tops_ = std::move(*tops);
                                  emit self->changed();
                              }
                          });
}

QString TaggerSession::emptyFoldersText() const {
    if (folder_tops_.empty()) {
        return {};
    }
    const bool one = left_folders_.size() == 1U;
    const auto own =
        display_raw_path(std::filesystem::path{left_folders_.front()}.filename().native());
    if (std::ranges::equal(left_folders_, folder_tops_)) {
        return one ? QStringLiteral("None removed, “%1” is kept").arg(own)
                   : QStringLiteral("None removed");
    }
    const auto& top = folder_tops_.front();
    if (std::ranges::any_of(folder_tops_, [&top](const auto& other) { return other != top; })) {
        return QStringLiteral("Removed, not as far up for all files");
    }
    if (top) {
        return QStringLiteral("Removed up to %1").arg(display_raw_path(*top));
    }
    return one ? QStringLiteral("Only “%1” is removed").arg(own)
               : QStringLiteral("Only the folders the files are in are removed");
}

bool TaggerSession::leavesFolders() const {
    // What is converted leaves the originals where they are.
    return move_files_ && !convertOnApply() && unplacedHomes().empty();
}

std::optional<operations::DestinationProfile> TaggerSession::moveDestination() const {
    if (move_target_ == MoveTarget::folder && move_folder_) {
        return folderDestination(*move_folder_);
    }
    if (move_target_ == MoveTarget::library_folder) {
        if (auto folder = chosenLibraryFolder(); folder && folder->here) {
            return folderDestination(std::move(*folder->here));
        }
        return std::nullopt;
    }
    if (move_target_ == MoveTarget::saved && editing_destination_id_) {
        const auto found = std::ranges::find(destination_catalog_, *editing_destination_id_,
                                             &persistence::SavedDestinationProfile::id);
        if (found != destination_catalog_.end()) {
            return found->profile;
        }
    }
    return std::nullopt;
}

void TaggerSession::reloadOutputProfiles() { loadOutputProfiles(); }

void TaggerSession::loadOutputProfiles() {
    output_profiles_loading_ = true;
    reconcileOutputProfileChoices();
    if (!services_.output_profile_store.load) {
        output_profiles_loading_ = false;
        output_profile_status_ = QStringLiteral("Output-profile persistence is unavailable");
        reconcileOutputProfileChoices();
        emit outputProfilesChanged();
        emit changed();
        return;
    }
    const QPointer self{this};
    services_.output_profile_store.load(
        [self](std::vector<persistence::SavedOutputLayoutProfile> layouts,
               std::vector<persistence::SavedDestinationProfile> destinations,
               QString error) mutable {
            if (!self) {
                return;
            }
            self->output_profiles_loading_ = false;
            if (!error.isEmpty()) {
                self->output_profile_status_ =
                    QStringLiteral("Could not load output profiles · %1").arg(error);
                self->reconcileOutputProfileChoices();
                emit self->outputProfilesChanged();
                emit self->changed();
                return;
            }
            self->output_layout_catalog_ = std::move(layouts);
            self->destination_catalog_ = std::move(destinations);
            // The one asked for, else the first: a layout or destination that
            // has gone is not a reason to have none.
            if (self->layoutIndex() < 0) {
                self->editing_output_layout_id_ =
                    self->output_layout_catalog_.empty()
                        ? std::nullopt
                        : std::optional{self->output_layout_catalog_.front().id};
            }
            if (self->destinationIndex() < 0) {
                self->editing_destination_id_ =
                    self->destination_catalog_.empty()
                        ? std::nullopt
                        : std::optional{self->destination_catalog_.front().id};
            }
            self->output_profile_status_ =
                QStringLiteral("%1 naming %2 · %3 move %4")
                    .arg(self->output_layout_catalog_.size())
                    .arg(self->output_layout_catalog_.size() == 1U ? QStringLiteral("layout")
                                                                   : QStringLiteral("layouts"))
                    .arg(self->destination_catalog_.size())
                    .arg(self->destination_catalog_.size() == 1U ? QStringLiteral("destination")
                                                                 : QStringLiteral("destinations"));
            self->reconcileOutputProfileChoices();
            emit self->outputProfilesChanged();
            emit self->changed();
        });
}

void TaggerSession::reconcileOutputProfileChoices() {
    if (!renameAvailable() && rename_files_) {
        setRenameFiles(false);
    }
    if (!moveAvailable() && move_files_) {
        setMoveFiles(false);
    }
    // Chosen before, and possible now.
    if (wants_rename_ && renameAvailable() && !rename_files_) {
        setRenameFiles(true);
    }
    if (wants_move_ && moveAvailable() && !move_files_) {
        setMoveFiles(true);
    }
    emit changed();
}

void TaggerSession::rememberActionChoices() const {
    QSettings settings;
    settings.beginGroup(services_.choices_group);
    settings.setValue(QLatin1String(remembered_save_tags_key), save_tags_);
    settings.setValue(QLatin1String(remembered_rename_key), wants_rename_);
    settings.setValue(QLatin1String(remembered_move_key), wants_move_);
    settings.setValue(QLatin1String(remembered_replaygain_key), replaygain_on_apply_);
    settings.setValue(QLatin1String(remembered_skip_existing_gain_key), skip_existing_gain_);
    settings.setValue(QLatin1String(remembered_convert_key), convert_on_apply_);
    if (!encoder_preset_id_.isEmpty()) {
        settings.setValue(QLatin1String(remembered_convert_preset_key), encoder_preset_id_);
    }
    settings.setValue(QLatin1String(remembered_split_key), split_on_apply_);
    settings.setValue(QLatin1String(remembered_split_preset_key), split_preset_id_);
    if (editing_output_layout_id_) {
        settings.setValue(QLatin1String(remembered_layout_key),
                          QString::fromStdString(editing_output_layout_id_->to_string()));
    }
    // Destinations are the engine's: one remembered for each.
    const auto& engine = services_.output_profile_store.destinations_key;
    settings.setValue(QLatin1String(remembered_move_target_prefix) + engine,
                      move_target_ == MoveTarget::library_folder ? QStringLiteral("library-folder")
                      : move_target_ == MoveTarget::folder       ? QStringLiteral("folder")
                                                                 : QStringLiteral("saved"));
    if (library_folder_) {
        settings.setValue(
            QLatin1String(remembered_library_folder_prefix) + engine,
            QByteArray{library_folder_->data(), static_cast<qsizetype>(library_folder_->size())});
    }
    if (move_folder_) {
        settings.setValue(
            QLatin1String(remembered_move_folder_prefix) + engine,
            QByteArray{move_folder_->data(), static_cast<qsizetype>(move_folder_->size())});
    }
    if (editing_destination_id_) {
        settings.setValue(QLatin1String(remembered_destination_prefix) +
                              services_.output_profile_store.destinations_key,
                          QString::fromStdString(editing_destination_id_->to_string()));
    }
}

// Closing.

TaggerSession::CloseAnswer TaggerSession::requestClose() {
    if (reread_reason_ == metadata::MetadataReread::written ||
        (artwork_ != nullptr && artwork_->hasPendingChanges() &&
         (write_plan_running_ || (applyRunning() && apply_kind_ != ApplyKind::convert)))) {
        close_waiting_ = true;
        emit changed();
        return CloseAnswer::wait;
    }
    if (artwork_ != nullptr && artwork_->hasPendingChanges() && !artwork_->isWritingFiles()) {
        return CloseAnswer::confirm_artwork;
    }
    // Waiting, the window closes itself once the work is done (closeWhenIdle).
    if (artwork_ != nullptr && artwork_->isWritingFiles()) {
        artwork_->requestOperationCancellation();
        close_waiting_ = true;
        setStatus(QStringLiteral("Stopping the artwork work · closing once files are safe…"));
        emit changed();
        return CloseAnswer::wait;
    }
    if (applyRunning()) {
        apply_cancellation_.request_cancellation();
        close_waiting_ = true;
        setStatus(QStringLiteral("Stopping Apply · closing once files are safe…"));
        emit changed();
        return CloseAnswer::wait;
    }
    if (undoing_write_) {
        close_waiting_ = true;
        setStatus(QStringLiteral("Undoing the write · closing when it is done…"));
        emit changed();
        return CloseAnswer::wait;
    }
    close_waiting_ = false;
    if (draft_count_ == 0 || grid_model_ == nullptr) {
        return CloseAnswer::close;
    }
    return CloseAnswer::confirm_drafts;
}

void TaggerSession::closing(const bool discard) {
    write_plan_cancellation_.request_cancellation();
    if (discard && grid_model_ != nullptr) {
        static_cast<void>(grid_model_->discardAll());
    }
    releaseUndoCopies();
}

// Undo, while the tagger is open.

void TaggerSession::rememberWrite(std::vector<operations::UndoRequest> requests) {
    if (requests.empty()) {
        return;
    }
    writes_.push_back(std::move(requests));
    emit changed();
}

void TaggerSession::releaseUndoCopies() {
    std::vector<operations::UndoRequest> kept;
    for (auto& write : std::exchange(writes_, {})) {
        kept.insert(kept.end(), write.begin(), write.end());
    }
    auto held = std::exchange(held_conversions_, {});
    if ((!kept.empty() || !held.empty()) && services_.release_undo) {
        services_.release_undo(std::move(kept), std::move(held));
    }
}

void TaggerSession::readWrittenAgain() {
    if (!readAgain(metadata::MetadataReread::written, std::exchange(written_paths_, {}))) {
        emit changed();
    }
}

bool TaggerSession::canUndoWrite() const {
    return !writes_.empty() && static_cast<bool>(services_.undo) && grid_model_ != nullptr &&
           !undoing_write_ && !applyRunning() && !write_plan_running_ && !provisional_ &&
           !artwork_operation_running_;
}

void TaggerSession::undoWrite() {
    if (!canUndoWrite()) {
        return;
    }
    undoing_write_ = true;
    setStatus(QStringLiteral("Undoing the write…"));
    emit changed();
    const QPointer self{this};
    static_cast<void>(QtConcurrent::run([requests = writes_.back(), undo = services_.undo, self] {
        auto outcome = std::make_shared<core::Result<std::vector<operations::UndoOutcome>>>(
            undo(requests, {}));
        QMetaObject::invokeMethod(
            self,
            [self, outcome] {
                if (self) {
                    self->writeUndone(outcome);
                }
            },
            Qt::QueuedConnection);
    }));
}

void TaggerSession::writeUndone(
    std::shared_ptr<core::Result<std::vector<operations::UndoOutcome>>> outcome) {
    undoing_write_ = false;
    if (!*outcome) {
        setStatus(
            QStringLiteral("Nothing undone · %1").arg(display_utf8(outcome->error().message)));
        emit changed();
        return;
    }
    // Undone or refused, it is not offered again: a refused one changed
    // since, and is the person's now.
    writes_.pop_back();
    // Followed as a write is: the lists, the library, Up Next.
    operations::MetadataApplyResult restored;
    operations::FilePublicationApplyResult moved_back;
    std::size_t refused = 0U;
    RereadPaths rewritten;
    for (const auto& undone : **outcome) {
        if (undone.issue) {
            ++refused;
            continue;
        }
        if (undone.restored) {
            restored.sources.push_back(operations::MetadataApplySourceResult{
                .source_index = restored.sources.size(),
                .raw_path = undone.restored->source_raw_path,
                .state = operations::MetadataApplySourceState::committed,
                .commit = undone.restored,
                .issue = std::nullopt});
        }
        if (undone.moved_back) {
            moved_back.sources.push_back(operations::FilePublicationApplySourceResult{
                .source_index = moved_back.sources.size(),
                .source_raw_path = undone.from_raw_path,
                .target_raw_path = undone.to_raw_path,
                .publication = {},
                .state = operations::FilePublicationApplySourceState::committed,
                .commit = undone.moved_back,
                .metadata_commit = std::nullopt,
                .folder_image_commit = std::nullopt,
                .published_metadata = undone.published_metadata,
                .issue = std::nullopt});
        }
        // A file can have several undo records. The first names its restored path.
        rewritten.try_emplace(undone.from_raw_path, undone.to_raw_path);
    }
    if (!restored.sources.empty() && services_.apply_observer) {
        services_.apply_observer(restored);
    }
    if (!moved_back.sources.empty() && services_.file_apply_observer) {
        services_.file_apply_observer(moved_back);
    }
    written_status_ =
        refused == 0U
            ? QStringLiteral("Write undone · the files are as they were")
            : QStringLiteral("Undone in part · %1 %2 changed since, and kept")
                  .arg(refused)
                  .arg(pluralized(refused, QStringLiteral("file"), QStringLiteral("files")));
    setStatus(written_status_);
    emit changed();
    written_paths_ = std::move(rewritten);
    readWrittenAgain();
}

// The front stays queued until its reply, so there is only one probe in flight.
// The worker owns its inputs and can finish safely after the editor closes.
void TaggerSession::pumpTechnicalQueue() {
    if (!technical_queue_.empty()) {
        const auto& probe = services_.tools.probe;
        technical_watcher_.setFuture(
            QtConcurrent::run(probe ? probe : engine::probe_local_technicals,
                              technical_queue_.front(), technical_cancellation_.token()));
    }
}

void TaggerSession::updateTechnicalSummary() {
    // Group occurrences only when the selection changes. A late reply can
    // populate the file cache without contributing to the current selection.
    for (auto& [path, file] : technical_cache_) {
        file.selected.clear();
    }
    const auto items = itemsOrAll();
    const auto idle = technical_queue_.empty();
    technical_summary_ = {};
    technical_summary_.tracks = items.size();
    for (const auto item : items) {
        const auto& path = grid_model_->selection().source(item).raw_path;
        if (technical_cache_.size() == maximum_technical_probes &&
            !technical_cache_.contains(path)) {
            technical_summary_.truncated = true;
            continue;
        }
        auto [entry, added] = technical_cache_.try_emplace(path);
        if (added) {
            technical_queue_.push_back(path);
        }
        entry->second.selected.push_back(item);
    }
    for (const auto& [path, file] : technical_cache_) {
        if (file.selected.empty()) {
            continue;
        }
        if (file.pending) {
            ++technical_summary_.pending;
        } else {
            includeTechnicalFile(file);
        }
    }
    if (idle) {
        pumpTechnicalQueue();
    }
    showTechnicalSummary();
}

void TaggerSession::includeTechnicalFile(const TechnicalFile& file) {
    auto& summary = technical_summary_;
    if (!file.info) {
        ++summary.failed;
        return;
    }
    const auto& info = *file.info;
    if (!info.codec.empty()) {
        summary.codecs.insert(info.codec);
    }
    const auto include = [](auto& values, auto value) {
        if (value > 0) {
            values.insert(value);
        }
    };
    include(summary.rates, info.sample_rate);
    include(summary.depths, info.bits);
    include(summary.channels, info.channels);
    include(summary.bitrates, info.bit_rate);

    // Probe a physical file once, but count the length of every occurrence,
    // including CUE ranges ending at the next track or at the end of the file.
    if (!summary.total_ms) {
        return;
    }
    const auto millis = [rate = info.sample_rate](std::int64_t samples) {
        return (samples / rate) * 1'000 + (samples % rate) * 1'000 / rate;
    };
    for (const auto item : file.selected) {
        const auto& range = (*audio_sources_)[item].range;
        if (range && info.sample_rate > 0 && range->end_sample) {
            *summary.total_ms += millis(*range->end_sample - range->start_sample);
        } else if (info.duration_ms >= 0) {
            const auto start = range && info.sample_rate > 0 ? millis(range->start_sample) : 0;
            *summary.total_ms += std::max<std::int64_t>(info.duration_ms - start, 0);
        } else {
            summary.total_ms.reset();
            break;
        }
    }
}

void TaggerSession::showTechnicalSummary() {
    const auto& summary = technical_summary_;
    QStringList parts;
    if (summary.tracks > 1U) {
        parts << tr("%1 tracks").arg(summary.tracks);
    }
    const auto describe = [&](const auto& values, const QString& mixed, auto format) {
        if (values.size() > 1U) {
            parts << mixed;
        } else if (!values.empty()) {
            parts << format(*values.begin());
        }
    };
    describe(summary.codecs, tr("mixed codecs"),
             [](const auto& codec) { return QString::fromStdString(codec).toUpper(); });
    describe(summary.rates, tr("mixed rates"), [](int rate) { return tr("%1 Hz").arg(rate); });
    describe(summary.depths, tr("mixed depths"), [](int bits) { return tr("%1 bit").arg(bits); });
    describe(summary.channels, tr("mixed channels"),
             [](int count) { return tr("%1 ch").arg(count); });
    describe(summary.bitrates, tr("mixed bitrates"),
             [](std::int64_t rate) { return tr("%1 kbit/s").arg((rate + 500) / 1'000); });
    if (summary.pending) {
        parts << tr("analyzing %1…").arg(summary.pending);
    }
    if (summary.failed) {
        parts << tr("%1 unreadable").arg(summary.failed);
    }
    if (summary.truncated) {
        parts << tr("first %1 files").arg(maximum_technical_probes);
    }
    if (!summary.pending && !summary.failed && !summary.truncated && summary.total_ms &&
        summary.tracks) {
        const auto text = ui::formatTrackDuration(*summary.total_ms);
        parts << (summary.tracks > 1U ? tr("total %1").arg(text) : text);
    }
    const auto text = parts.join(QStringLiteral(" · "));
    if (technical_ != text) {
        technical_ = text;
        emit technicalChanged(text);
    }
}

} // namespace trackknife::bench
