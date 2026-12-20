// SPDX-License-Identifier: GPL-3.0-only
#include "workspace/undo_location_session.hpp"

#include "bench/metadata_dialog_helpers.hpp"
#include "trackknife/engine/remote_file_work.hpp"

#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace trackknife::bench {
namespace {

[[nodiscard]] UndoLocationSession::Place place_named(const std::string& name) {
    if (name == "folder") {
        return UndoLocationSession::Place::folder;
    }
    return name == "beside" ? UndoLocationSession::Place::beside
                            : UndoLocationSession::Place::engine;
}

[[nodiscard]] std::string name_of(const UndoLocationSession::Place place) {
    switch (place) {
    case UndoLocationSession::Place::folder:
        return "folder";
    case UndoLocationSession::Place::beside:
        return "beside";
    case UndoLocationSession::Place::engine:
        break;
    }
    return "engine";
}

} // namespace

UndoLocationSession::UndoLocationSession(std::shared_ptr<engine::RemoteFileWork> work,
                                         EngineFolderLister folders, QObject* parent)
    : QObject(parent), work_(std::move(work)), folders_(std::move(folders)) {}

QString UndoLocationSession::folderText() const { return display_raw_path(folder_); }

QString UndoLocationSession::keptIn() const { return display_raw_path(kept_in_); }

void UndoLocationSession::load() { request({}, {}); }

void UndoLocationSession::choose(const Place place, std::string folder) {
    if (place != Place::folder || !folder.empty()) {
        request(place, std::move(folder));
    }
}

void UndoLocationSession::request(std::optional<Place> place, std::string folder) {
    if (!work_ || busy_) {
        return;
    }
    busy_ = true;
    status_ = place ? tr("Moving the undo copies there…") : tr("Asking the engine…");
    emit changed();
    QtConcurrent::run([work = work_, place, folder = std::move(folder)] {
        return place ? work->set_backup_location(name_of(*place), folder) : work->backup_location();
    }).then(this, [this, place](core::Result<engine::RemoteFileWork::BackupLocation> answer) {
        busy_ = false;
        if (!answer) {
            status_ = (place ? tr("Not changed · %1") : tr("Could not ask the engine · %1"))
                          .arg(QString::fromStdString(answer.error().message));
        } else {
            place_ = place_named(answer->place);
            folder_ = std::move(answer->folder);
            kept_in_ = std::move(answer->kept_in);
            loaded_ = true;
            status_ = place ? tr("Undo copies are kept there now") : QString{};
        }
        emit changed();
    });
}

} // namespace trackknife::bench
