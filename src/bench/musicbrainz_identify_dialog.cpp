// SPDX-License-Identifier: GPL-3.0-only

#include "bench/musicbrainz_identify_dialog.hpp"
#include "bench/musicbrainz_track_match_widget.hpp"
#include "bench/two_line_delegate.hpp"
#include "uicommon/queue_item_delegate.hpp"
#include "workspace/identify_session.hpp"

#include "trackknife/musicbrainz/acoustid.hpp"
#include "trackknife/musicbrainz/proposal_bridge.hpp"
#include "trackknife/musicbrainz/web_service.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <cstddef>
#include <functional>
#include <map>
#include <numeric>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace trackknife::bench {
namespace {

// A list of two-line rows, one column, no header.
void twoLines(QTreeWidget* list) {
    list->setColumnCount(1);
    list->setHeaderHidden(true);
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->setSelectionMode(QAbstractItemView::SingleSelection);
    list->setEditTriggers(QAbstractItemView::NoEditTriggers);
    list->setItemDelegate(new TwoLineDelegate(list));
}

// One album's page over its IdentifySession: its search and
// release versions above, and below them how its files pair with the version
// chosen -- previewed as it is chosen, changed by dragging files.
class IdentifyAlbumPage final : public QWidget {
  public:
    // `fingerprints`: Fingerprint files offered -- not where there are no files.
    IdentifyAlbumPage(IdentifySession* session, QWidget* parent, const bool fingerprints = true)
        : QWidget(parent), session_(session) {
        setObjectName(QStringLiteral("bench-musicbrainz-identify-album"));
        auto* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        auto* form = new QFormLayout;
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        artist_ = new QLineEdit(session_->initialArtist(), this);
        artist_->setObjectName(QStringLiteral("bench-musicbrainz-identify-artist"));
        artist_->setPlaceholderText(QStringLiteral("Artist name (optional if you enter an album)"));
        form->addRow(QStringLiteral("Artist:"), artist_);
        release_ = new QLineEdit(session_->initialRelease(), this);
        release_->setObjectName(QStringLiteral("bench-musicbrainz-identify-release"));
        release_->setPlaceholderText(
            QStringLiteral("An album title, or a release's or album's link"));
        release_->setToolTip(QStringLiteral(
            "A release's link or id — musicbrainz.org/release/… — looks up that release "
            "instead of searching, with its album's other versions; an album's link — "
            "musicbrainz.org/release-group/… — lists every version of it. With a Discogs "
            "token, Discogs' links do the same: discogs.com/release/… or [r…], "
            "discogs.com/master/…"));
        form->addRow(QStringLiteral("Album:"), release_);
        auto* form_row = new QHBoxLayout;
        form_row->addLayout(form, 1);
        search_ = new QPushButton(QStringLiteral("Search"), this);
        search_->setObjectName(QStringLiteral("bench-musicbrainz-identify-search"));
        search_->setAutoDefault(false);
        form_row->addWidget(search_, 0, Qt::AlignBottom);
        scan_ = new QPushButton(QStringLiteral("Fingerprint files"), this);
        scan_->setObjectName(QStringLiteral("bench-musicbrainz-identify-scan"));
        scan_->setAutoDefault(false);
        scan_->setToolTip(
            QStringLiteral("Identify by audio fingerprint (AcoustID) — works with no usable "
                           "tags at all; candidates are ranked by how many selected files "
                           "match each release"));
        form_row->addWidget(scan_, 0, Qt::AlignBottom);
        scan_->setVisible(fingerprints);
        layout->addLayout(form_row);

        status_ = new QLabel(this);
        status_->setObjectName(QStringLiteral("bench-musicbrainz-identify-status"));
        status_->setWordWrap(true);
        layout->addWidget(status_);

        auto* splitter = new QSplitter(Qt::Vertical, this);
        splitter->setChildrenCollapsible(false);
        results_ = new QTreeWidget(splitter);
        results_->setObjectName(QStringLiteral("bench-musicbrainz-identify-results"));
        results_->setAccessibleName(QStringLiteral("Release versions"));
        // Two lines each: artist and album, as the albums are named, then
        // what tells this version from the others.
        twoLines(results_);
        results_->setAlternatingRowColors(true);
        match_holder_ = new QWidget(splitter);
        match_holder_->setObjectName(QStringLiteral("bench-musicbrainz-identify-matching"));
        auto* holder_layout = new QVBoxLayout(match_holder_);
        holder_layout->setContentsMargins(0, 0, 0, 0);
        match_heading_ = new QLabel(match_holder_);
        match_heading_->setObjectName(QStringLiteral("bench-musicbrainz-identify-match-heading"));
        match_heading_->setTextFormat(Qt::PlainText);
        match_heading_->setWordWrap(true);
        holder_layout->addWidget(match_heading_);
        splitter->addWidget(results_);
        splitter->addWidget(match_holder_);
        // The versions a few rows high -- they are seldom many -- and the
        // pairing the rest: it is what is checked, file by file.
        splitter->setStretchFactor(0, 0);
        splitter->setStretchFactor(1, 1);
        const auto row = results_->fontMetrics().height() * 2 + 10;
        splitter->setSizes({row * 6, row * 20});
        layout->addWidget(splitter, 1);

        // Enter in a search field searches.
        for (auto* field : {artist_, release_}) {
            connect(field, &QLineEdit::returnPressed, search_, &QPushButton::click);
        }
        connect(search_, &QPushButton::clicked, this,
                [this] { session_->search(artist_->text(), release_->text()); });
        connect(scan_, &QPushButton::clicked, session_, &IdentifySession::scan);
        // A version chosen: its pairing previewed beneath.
        connect(results_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
            if (item != nullptr) {
                session_->preview(results_->indexOfTopLevelItem(item));
            }
        });
        connect(session_, &IdentifySession::changed, this, &IdentifyAlbumPage::sync);
        connect(session_, &IdentifySession::matchOpened, this, [this](TrackMatchSession* match) {
            delete panes_.data();
            panes_ = createMusicBrainzTrackMatchPanes(match, match_holder_);
            match_holder_->layout()->addWidget(panes_);
            // And how its files fit, as they are paired.
            const auto heading = [this, match] {
                const auto fit = match->fitSummary();
                match_heading_->setText(fit.isEmpty()
                                            ? match->heading()
                                            : match->heading() + QStringLiteral(" — ") + fit);
            };
            connect(match, &TrackMatchSession::changed, panes_, heading);
            heading();
        });
        connect(session_, &IdentifySession::matchClosed, this, [this] {
            delete panes_.data();
            match_heading_->clear();
        });
        sync();
    }

  private:
    void sync() {
        const auto& rows = session_->candidates();
        // Rows come a search at a time, or one candidate after another.
        if (results_->topLevelItemCount() > static_cast<int>(rows.size())) {
            const QSignalBlocker blocker{results_};
            results_->clear();
        }
        for (auto row = static_cast<std::size_t>(results_->topLevelItemCount()); row < rows.size();
             ++row) {
            const auto& candidate = rows[row];
            auto* item = new QTreeWidgetItem(results_);
            // Another version of the same album says nothing the list does
            // not; how a release was found, or its track count, does.
            auto match = candidate.match;
            if (match.startsWith(QStringLiteral("Same album"))) {
                match = match.section(QStringLiteral(" · "), 1);
            }
            item->setText(0, candidate.artist.isEmpty() ? candidate.album
                                                        : QStringLiteral("%1 — %2").arg(
                                                              candidate.artist, candidate.album));
            QStringList details;
            if (!match.isEmpty()) {
                details << match;
            }
            // A Discogs release's count is not known until it
            // is previewed: none said.
            if (!candidate.tracks.isEmpty()) {
                details << (candidate.tracks == QStringLiteral("1")
                                ? QStringLiteral("1 track")
                                : QStringLiteral("%1 tracks").arg(candidate.tracks));
            }
            for (const auto& part : {candidate.media, candidate.version}) {
                if (!part.isEmpty()) {
                    details << part;
                }
            }
            item->setData(0, second_line_role, details.join(QStringLiteral(" · ")));
            item->setToolTip(0, QStringLiteral("%1\n%2\n%3")
                                    .arg(item->text(0), details.join(QStringLiteral(" · ")),
                                         candidate.match_tool_tip.isEmpty()
                                             ? candidate.match
                                             : candidate.match + QStringLiteral(" — ") +
                                                   candidate.match_tool_tip));
        }
        // The best one previewed by itself once the versions are all there.
        if (results_->currentItem() == nullptr && !session_->busy() && session_->suggested() >= 0 &&
            session_->suggested() < results_->topLevelItemCount()) {
            results_->setCurrentItem(results_->topLevelItem(session_->suggested()));
        }
        status_->setText(session_->status());
        search_->setEnabled(session_->canSearch());
        scan_->setEnabled(session_->canScan());
        if (session_->match() == nullptr) {
            match_heading_->setText(results_->topLevelItemCount() > 0 && session_->busy()
                                        ? QStringLiteral("Loading its track list…")
                                        : QString{});
        }
    }

    IdentifySession* session_;
    QLineEdit* artist_{nullptr};
    QLineEdit* release_{nullptr};
    QPushButton* search_{nullptr};
    QPushButton* scan_{nullptr};
    QLabel* status_{nullptr};
    QTreeWidget* results_{nullptr};
    QWidget* match_holder_{nullptr};
    QLabel* match_heading_{nullptr};
    QPointer<QWidget> panes_;
};

// The albums, one page at a time: a list of them beside the page
// shown, where there is more than one. Embedded directly in the tag editor
// window instead of spawning a second modal window on top of it.
class MusicBrainzIdentifyView final : public QWidget {
    static constexpr auto fetch_covers_key = "identify/fetch-covers";

  public:
    MusicBrainzIdentifyView(MultiIdentifySession* session, std::function<void()> on_done,
                            QWidget* parent)
        : QWidget(parent), session_(session), on_done_(std::move(on_done)) {
        setObjectName(QStringLiteral("bench-musicbrainz-identify"));
        const auto many = session_->count() > 1U;

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(12, 10, 12, 10);
        root->setSpacing(10);

        auto* header = new QHBoxLayout;
        header->setContentsMargins(0, 0, 0, 0);
        header->setSpacing(10);
        auto* back_btn = new QPushButton(QStringLiteral("\u2190 Back to fields"), this);
        back_btn->setObjectName(QStringLiteral("bench-musicbrainz-identify-back"));
        back_btn->setToolTip(QStringLiteral("Return to the fields editor without applying (Esc)"));
        back_btn->setAutoDefault(false);
        connect(back_btn, &QPushButton::clicked, this, &MusicBrainzIdentifyView::finish);
        header->addWidget(back_btn);
        auto* heading = new QLabel(QStringLiteral("Identify"), this);
        auto heading_font = heading->font();
        heading_font.setBold(true);
        heading->setFont(heading_font);
        header->addWidget(heading);
        header->addStretch(1);
        root->addLayout(header);

        auto* splitter = new QSplitter(this);
        splitter->setChildrenCollapsible(false);
        auto* side = new QWidget(splitter);
        auto* side_layout = new QVBoxLayout(side);
        side_layout->setContentsMargins(0, 0, 0, 0);
        albums_ = new QTreeWidget(side);
        albums_->setObjectName(QStringLiteral("bench-musicbrainz-identify-albums"));
        albums_->setAccessibleName(QStringLiteral("Albums to identify"));
        // Two lines each: the album, and how far it is.
        twoLines(albums_);
        albums_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        listAlbums();
        side_layout->addWidget(albums_, 1);
        join_ = new QPushButton(side);
        join_->setObjectName(QStringLiteral("bench-musicbrainz-identify-join"));
        join_->setAutoDefault(false);
        side_layout->addWidget(join_);
        side->setVisible(many);
        pages_ = new QStackedWidget(splitter);
        splitter->addWidget(side);
        splitter->addWidget(pages_);
        splitter->setStretchFactor(1, 1);
        splitter->setSizes({260, 1000});
        root->addWidget(splitter, 1);

        auto* bottom = new QHBoxLayout;
        place_ = new QLabel(this);
        place_->setObjectName(QStringLiteral("bench-musicbrainz-identify-place"));
        place_->setWordWrap(true);
        bottom->addWidget(place_, 1);
        previous_ = new QPushButton(QStringLiteral("Previous"), this);
        previous_->setObjectName(QStringLiteral("bench-musicbrainz-identify-previous"));
        previous_->setToolTip(QStringLiteral("The album before (Alt+Page Up)"));
        next_ = new QPushButton(QStringLiteral("Next"), this);
        next_->setObjectName(QStringLiteral("bench-musicbrainz-identify-next"));
        next_->setToolTip(QStringLiteral("The album after (Alt+Page Down)"));
        skip_ = new QPushButton(QStringLiteral("Skip"), this);
        skip_->setObjectName(QStringLiteral("bench-musicbrainz-identify-skip"));
        skip_->setToolTip(QStringLiteral("Leave this album as it is, and go on to the next"));
        for (auto* button : {previous_, next_, skip_}) {
            button->setAutoDefault(false);
            button->setVisible(many);
            bottom->addWidget(button);
        }
        // The covers of the albums applied, fetched with them.
        fetch_covers_ = new QCheckBox(QStringLiteral("Fetch covers"), this);
        fetch_covers_->setObjectName(QStringLiteral("bench-musicbrainz-identify-fetch-covers"));
        fetch_covers_->setToolTip(QStringLiteral(
            "Stage each album's front cover from the Cover Art Archive -- or, for a Discogs "
            "release, Discogs -- with its tags, as Fetch cover… does -- where Cover settings "
            "keep covers"));
        fetch_covers_->setChecked(
            QSettings{}.value(QLatin1String{fetch_covers_key}, true).toBool());
        session_->setFetchCovers(fetch_covers_->isChecked());
        connect(fetch_covers_, &QCheckBox::toggled, this, [this](const bool on) {
            QSettings{}.setValue(QLatin1String{fetch_covers_key}, on);
            session_->setFetchCovers(on);
        });
        bottom->addWidget(fetch_covers_);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
        buttons->setObjectName(QStringLiteral("bench-musicbrainz-identify-buttons"));
        apply_ = buttons->addButton(QStringLiteral("Apply"), QDialogButtonBox::AcceptRole);
        apply_->setObjectName(QStringLiteral("bench-musicbrainz-identify-apply"));
        apply_->setAutoDefault(false);
        buttons->button(QDialogButtonBox::Cancel)
            ->setToolTip(QStringLiteral("Return to fields without applying"));
        bottom->addWidget(buttons);
        root->addLayout(bottom);

        connect(buttons, &QDialogButtonBox::rejected, this, &MusicBrainzIdentifyView::finish);
        connect(apply_, &QPushButton::clicked, session_, &MultiIdentifySession::apply);
        connect(previous_, &QPushButton::clicked, this, [this] { step(-1); });
        connect(next_, &QPushButton::clicked, this, [this] { step(1); });
        connect(skip_, &QPushButton::clicked, this, [this] {
            const auto at = session_->current();
            const auto skipping = session_->state(at) != MultiIdentifySession::State::skipped;
            session_->setSkipped(at, skipping);
            if (skipping) {
                step(1);
            }
        });
        if (many) {
            auto* back = new QShortcut(QKeySequence{Qt::ALT | Qt::Key_PageUp}, this);
            back->setContext(Qt::WidgetWithChildrenShortcut);
            auto* on = new QShortcut(QKeySequence{Qt::ALT | Qt::Key_PageDown}, this);
            on->setContext(Qt::WidgetWithChildrenShortcut);
            connect(back, &QShortcut::activated, this, [this] { step(-1); });
            connect(on, &QShortcut::activated, this, [this] { step(1); });
        }
        connect(albums_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
            if (item != nullptr && !showing_) {
                showAlbum(static_cast<std::size_t>(albums_->indexOfTopLevelItem(item)));
            }
        });
        connect(albums_, &QTreeWidget::itemSelectionChanged, this, [this] {
            if (!showing_) {
                syncJoin();
            }
        });
        connect(join_, &QPushButton::clicked, this, [this] {
            if (const auto chosen = chosenAlbums();
                chosen.size() == 1U && session_->canSplit(chosen.front())) {
                session_->split(chosen.front());
            } else {
                session_->join(toJoin());
            }
        });
        connect(session_, &MultiIdentifySession::albumsChanged, this, [this] {
            // The pages of the albums gone, before their sessions.
            std::erase_if(pages_by_album_, [this](const auto& shown) {
                for (std::size_t index = 0; index < session_->count(); ++index) {
                    if (session_->album(index) == shown.first) {
                        return false;
                    }
                }
                delete shown.second;
                return true;
            });
            showing_ = true;
            listAlbums();
            showing_ = false;
            showAlbum(session_->current());
        });
        connect(session_, &MultiIdentifySession::changed, this, &MusicBrainzIdentifyView::sync);
        // Every album applied staged: done.
        connect(session_, &MultiIdentifySession::finished, this, &MusicBrainzIdentifyView::finish);
        showAlbum(0U);
    }

    ~MusicBrainzIdentifyView() override {
        // Albums applied and not yet taken by the tagger are still staged --
        // unless the tagger went first, closed with its window, and the
        // session with it.
        if (!session_.isNull()) {
            session_->release();
        }
    }

    MusicBrainzIdentifyView(const MusicBrainzIdentifyView&) = delete;
    MusicBrainzIdentifyView& operator=(const MusicBrainzIdentifyView&) = delete;

  private:
    void finish() {
        if (finished_) {
            return;
        }
        finished_ = true;
        if (on_done_) {
            on_done_();
        }
    }

    void listAlbums() {
        albums_->clear();
        for (std::size_t index = 0; index < session_->count(); ++index) {
            auto* item = new QTreeWidgetItem(albums_);
            item->setText(0, session_->name(index));
            item->setToolTip(0, session_->name(index));
        }
    }

    [[nodiscard]] std::vector<std::size_t> chosenAlbums() const {
        std::vector<std::size_t> chosen;
        for (auto* item : albums_->selectedItems()) {
            chosen.push_back(static_cast<std::size_t>(albums_->indexOfTopLevelItem(item)));
        }
        return chosen;
    }

    // The albums chosen; all of them where no more than the one shown is.
    [[nodiscard]] std::vector<std::size_t> toJoin() const {
        auto chosen = chosenAlbums();
        if (chosen.size() < 2U) {
            chosen.resize(session_->count());
            std::iota(chosen.begin(), chosen.end(), std::size_t{0U});
        }
        return chosen;
    }

    // One joined album chosen is taken apart; any others are joined.
    void syncJoin() {
        const auto chosen = chosenAlbums();
        const auto splits = chosen.size() == 1U && session_->canSplit(chosen.front());
        const auto joined = toJoin();
        join_->setText(splits ? QStringLiteral("Split into its albums")
                       : joined.size() == session_->count()
                           ? QStringLiteral("Identify all as one album")
                           : QStringLiteral("Identify %1 as one album").arg(joined.size()));
        join_->setToolTip(
            splits ? QStringLiteral("Identify each of the albums joined here by itself again")
                   : QStringLiteral("Look these albums up as one release, each on the disc it "
                                    "fits — the CDs of a box. Only some of them: select those "
                                    "with Ctrl or Shift"));
        join_->setEnabled(splits || session_->canJoin(joined));
    }

    void step(const int direction) {
        const auto count = static_cast<int>(session_->count());
        const auto at = static_cast<int>(session_->current()) + direction;
        if (at >= 0 && at < count) {
            showAlbum(static_cast<std::size_t>(at));
        }
    }

    void showAlbum(const std::size_t index) {
        if (index >= session_->count()) {
            return;
        }
        auto*& page = pages_by_album_[session_->album(index)];
        if (page == nullptr) {
            page = new IdentifyAlbumPage(session_->album(index), pages_);
            pages_->addWidget(page);
        }
        pages_->setCurrentWidget(page);
        session_->setCurrent(index);
        // Chosen in the list, the list keeps its selection and the focus: more
        // may be added to it.
        if (auto* item = albums_->topLevelItem(static_cast<int>(index));
            albums_->currentItem() != item || albums_->selectedItems().isEmpty()) {
            showing_ = true;
            albums_->setCurrentItem(item);
            showing_ = false;
        }
        if (albums_->hasFocus()) {
            sync();
            return;
        }
        if (auto* field =
                page->findChild<QLineEdit*>(QStringLiteral("bench-musicbrainz-identify-release"))) {
            field->setFocus();
        }
        sync();
    }

    void sync() {
        for (std::size_t index = 0; index < session_->count(); ++index) {
            if (auto* item = albums_->topLevelItem(static_cast<int>(index))) {
                item->setData(0, second_line_role, session_->stateText(index));
            }
        }
        syncJoin();
        const auto at = session_->current();
        place_->setText(session_->count() > 1U ? QStringLiteral("Album %1 of %2 · %3")
                                                     .arg(at + 1U)
                                                     .arg(session_->count())
                                                     .arg(session_->name(at))
                                               : session_->refusal(at));
        previous_->setEnabled(at > 0U);
        next_->setEnabled(at + 1U < session_->count());
        const auto ready = session_->readyCount();
        apply_->setText(session_->count() < 2U ? QStringLiteral("Apply")
                        : ready == 1U          ? QStringLiteral("Apply 1 album")
                                               : QStringLiteral("Apply %1 albums").arg(ready));
        apply_->setToolTip(QStringLiteral(
            "Stage the version chosen for every album not skipped into the tag editor's draft"));
        apply_->setEnabled(ready > 0U && !session_->staging());
        skip_->setText(session_->state(at) == MultiIdentifySession::State::skipped
                           ? QStringLiteral("Don't skip")
                           : QStringLiteral("Skip"));
        skip_->setEnabled(!session_->staging());
    }

    QPointer<MultiIdentifySession> session_;
    std::function<void()> on_done_;
    bool finished_{false};
    QTreeWidget* albums_{nullptr};
    QPushButton* join_{nullptr};
    QStackedWidget* pages_{nullptr};
    std::map<const IdentifySession*, IdentifyAlbumPage*> pages_by_album_;
    QLabel* place_{nullptr};
    QPushButton* previous_{nullptr};
    QPushButton* next_{nullptr};
    QPushButton* skip_{nullptr};
    QPushButton* apply_{nullptr};
    QCheckBox* fetch_covers_{nullptr};
    bool showing_{false};
};

// A release for tracks that are no files yet -- a CD's, for a plugin
// to rip -- chosen as Identify chooses one: searched for, every version a
// candidate, the tracks paired with the version's to see how it fits.
// Choose gives the release and the disc of it the tracks are on.
class ReleaseChooserDialog final : public QDialog {
  public:
    ReleaseChooserDialog(MusicBrainzLookupService service, DiscForIdentify disc,
                         std::function<void(ChosenRelease)> chosen, QWidget* parent)
        : QDialog(parent), chosen_(std::move(chosen)) {
        setObjectName(QStringLiteral("bench-release-chooser"));
        setWindowTitle(QStringLiteral("Choose a release"));
        setAttribute(Qt::WA_DeleteOnClose);
        setMinimumSize(720, 480);
        resize(1000, 700);
        std::vector<std::size_t> items(disc.tracks.size());
        for (std::size_t index = 0; index < items.size(); ++index) {
            items[index] = index;
        }
        const auto searching =
            disc.release.isEmpty() && (!disc.artist.isEmpty() || !disc.album.isEmpty());
        // Fingerprints need files: none asked for.
        service.fingerprint = nullptr;
        service.acoustid_lookup = nullptr;
        // A Discogs release cannot be ripped with: MusicBrainz's only.
        service.discogs = false;
        session_ =
            new IdentifySession(std::move(service), std::move(disc.tracks), std::move(disc.labels),
                                std::move(items), disc.artist, disc.album, disc.release, this);
        auto* root = new QVBoxLayout(this);
        root->addWidget(new IdentifyAlbumPage(session_, this, false), 1);
        auto* bottom = new QHBoxLayout;
        note_ = new QLabel(this);
        note_->setObjectName(QStringLiteral("bench-release-chooser-note"));
        note_->setWordWrap(true);
        bottom->addWidget(note_, 1);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
        choose_ = buttons->addButton(QStringLiteral("Choose"), QDialogButtonBox::AcceptRole);
        choose_->setObjectName(QStringLiteral("bench-release-chooser-choose"));
        choose_->setAutoDefault(false);
        bottom->addWidget(buttons);
        root->addLayout(bottom);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);
        connect(choose_, &QPushButton::clicked, this, &ReleaseChooserDialog::choose);
        connect(session_, &IdentifySession::changed, this, &ReleaseChooserDialog::sync);
        connect(session_, &IdentifySession::matchOpened, this, [this](TrackMatchSession* match) {
            connect(match, &TrackMatchSession::changed, this, &ReleaseChooserDialog::sync);
            sync();
        });
        connect(session_, &IdentifySession::matchClosed, this, &ReleaseChooserDialog::sync);
        sync();
        if (!disc.release.isEmpty()) {
            session_->start();
        } else if (searching) {
            session_->search(disc.artist, disc.album);
        }
    }

  protected:
    // Enter in a search field searches, and is not also Choose.
    void keyPressEvent(QKeyEvent* event) override {
        if ((event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) &&
            qobject_cast<QLineEdit*>(focusWidget()) != nullptr) {
            event->accept();
            return;
        }
        QDialog::keyPressEvent(event);
    }

  private:
    // The release and disc the tracks are paired with, where it is one
    // MusicBrainz release and one disc of it.
    [[nodiscard]] std::optional<ChosenRelease> choice(QString* why) const {
        const auto* match = session_->match();
        if (match == nullptr || !match->ready()) {
            *why = QStringLiteral("Choose a version to see how the disc's tracks fit it.");
            return std::nullopt;
        }
        const auto id = musicbrainz::release_id_in(match->releaseId());
        if (!id) {
            *why = QStringLiteral("Only a MusicBrainz release can be ripped with.");
            return std::nullopt;
        }
        const auto discs = match->discsWithFiles();
        if (discs.size() != 1U) {
            *why = discs.empty() ? QStringLiteral("No track of the disc is paired.")
                                 : QStringLiteral("The disc's tracks are on several discs of "
                                                  "this release: take them onto one.");
            return std::nullopt;
        }
        return ChosenRelease{.release_id = QString::fromStdString(*id), .medium = discs.front()};
    }

    void sync() {
        QString why;
        const auto chosen = choice(&why);
        choose_->setEnabled(chosen.has_value());
        note_->setText(
            chosen ? QStringLiteral("The disc is disc %1 of this release").arg(chosen->medium)
                   : why);
    }

    void choose() {
        QString why;
        if (const auto chosen = choice(&why)) {
            if (chosen_) {
                chosen_(*chosen);
            }
            close();
        }
    }

    IdentifySession* session_{nullptr};
    QLabel* note_{nullptr};
    QPushButton* choose_{nullptr};
    std::function<void(ChosenRelease)> chosen_;
};

} // namespace

QDialog* createReleaseChooserDialog(MusicBrainzLookupService service, DiscForIdentify disc,
                                    std::function<void(ChosenRelease)> chosen, QWidget* parent) {
    return new ReleaseChooserDialog(std::move(service), std::move(disc), std::move(chosen), parent);
}

QWidget* createMusicBrainzIdentifyView(TaggerSession& tagger, MusicBrainzLookupService service,
                                       std::vector<TaggerSession::Identify> albums,
                                       std::function<void()> on_done, QWidget* parent) {
    // The tagger's, not the view's: accepted albums are still staged when
    // the view closes first.
    auto* session =
        new MultiIdentifySession(tagger, std::move(service), std::move(albums), &tagger);
    return new MusicBrainzIdentifyView(session, std::move(on_done), parent);
}

} // namespace trackknife::bench
