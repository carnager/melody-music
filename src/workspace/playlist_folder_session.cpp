// SPDX-License-Identifier: GPL-3.0-only
#include "workspace/playlist_folder_session.hpp"

#include "bench/metadata_dialog_helpers.hpp"
#include "trackknife/engine/remote_file_work.hpp"

#include <QtConcurrent/QtConcurrentRun>

#include <utility>

namespace trackknife::bench {
PlaylistFolderSession::PlaylistFolderSession(std::shared_ptr<engine::RemoteFileWork> work,
                                             EngineFolderLister folders, QObject* parent)
    : QObject(parent), work_(std::move(work)), folders_(std::move(folders)) {}

QString PlaylistFolderSession::chosenText() const { return display_raw_path(chosen_); }

QString PlaylistFolderSession::defaultText() const { return display_raw_path(default_); }

void PlaylistFolderSession::load() { request({}, {}); }

void PlaylistFolderSession::choose(std::optional<std::string> folder,
                                   std::optional<std::string> style) {
    if (folder || style) {
        request(std::move(folder), std::move(style));
    }
}

void PlaylistFolderSession::request(std::optional<std::string> folder,
                                    std::optional<std::string> style) {
    if (!work_ || busy_) {
        return;
    }
    const bool changing = folder || style;
    const bool moving = folder.has_value();
    busy_ = true;
    status_ = !changing ? tr("Asking the engine…")
              : moving  ? tr("Writing the playlists there…")
                        : QString{};
    emit changed();
    QtConcurrent::run([work = work_, folder = std::move(folder), style = std::move(style)] {
        return folder || style ? work->set_playlist_folder(folder, style) : work->playlist_folder();
    })
        .then(this, [this, changing,
                     moving](core::Result<engine::RemoteFileWork::PlaylistFolder> answer) {
            busy_ = false;
            if (!answer) {
                status_ = (changing ? tr("Not changed · %1") : tr("Could not ask the engine · %1"))
                              .arg(QString::fromStdString(answer.error().message));
            } else {
                default_ = std::move(answer->default_folder);
                chosen_ = std::move(answer->chosen);
                style_ = std::move(answer->style);
                loaded_ = true;
                status_ = moving ? tr("The playlists are there now") : QString{};
            }
            emit changed();
        });
}

} // namespace trackknife::bench
