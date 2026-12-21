// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "workspace/plugins.hpp"

#include <QTimer>

#include <memory>
#include <vector>

namespace trackknife::bench {

struct AlbumArrival;
class PluginHost;
class Workspace;

// Library events belong to the engine holding the library, whatever plays.
class PluginTriggers final : public QObject {
  public:
    explicit PluginTriggers(Workspace& workspace);
    ~PluginTriggers() override;

    void reload(const PluginHost& host);
    void libraryChanged();
    void albumsAdded(const std::vector<AlbumArrival>& albums);
    void runByHand(const QString& plugin, const QString& id);

  private:
    struct Run;
    using When = PluginTrigger::When;
    void dispatch(When when, const std::vector<AlbumArrival>& albums);

    Workspace& workspace_;
    QTimer settle_;
    bool started_{false};
    std::vector<std::unique_ptr<Run>> runs_;
};

} // namespace trackknife::bench
