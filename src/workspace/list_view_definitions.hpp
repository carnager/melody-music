// SPDX-License-Identifier: GPL-3.0-only

#pragma once

#include "trackknife/core/result.hpp"
#include "trackknife/lists/list_view.hpp"

#include <QObject>
#include <QString>

#include <memory>
#include <vector>

namespace trackknife::bench {

// The list views Trackknife knows -- the shipped ones, which cannot
// be changed, then the user's, kept in Settings (`lists/views`).

inline const QString default_list_view_id =
    QString::fromLatin1(lists::albums_beside_view_id.data(),
                        static_cast<qsizetype>(lists::albums_beside_view_id.size()));

[[nodiscard]] std::vector<lists::ListView> listViews();
// The user's own; an error when the saved ones cannot be read -- a newer
// Trackknife's, say -- and then they are not written over either.
[[nodiscard]] core::Result<std::vector<lists::ListView>> customListViews();
// Replaces the user's views; each must be valid.
[[nodiscard]] core::Result<void> saveCustomListViews(const std::vector<lists::ListView>& views);
// The view a new list starts in: the one chosen with List layout ›
// New lists start in this layout, while it exists, else the default.
[[nodiscard]] QString newListsViewId();
// Chooses it; an empty id goes back to the default.
void setNewListsViewId(const QString& id);
// A view by id, shipped or the user's.
[[nodiscard]] std::optional<lists::ListView> findListView(const QString& id);
// Compiled, and kept while it is unchanged: every tab of one view shares it.
[[nodiscard]] std::shared_ptr<const lists::CompiledListView> compiledListView(const QString& id);
// An id no view has.
[[nodiscard]] QString newListViewId();
// Whether one of `views` other than `except` has the name, case and spaces
// around it aside; and `wanted`, numbered when it is taken.
[[nodiscard]] bool listViewNameTaken(const std::vector<lists::ListView>& views, const QString& name,
                                     const std::string& except = {});
[[nodiscard]] QString freeListViewName(const std::vector<lists::ListView>& views,
                                       const QString& wanted);

// Says when the user's views changed, so every list drawn by one redraws.
class ListViewCatalog final : public QObject {
    Q_OBJECT

  public:
    static ListViewCatalog& instance();

  signals:
    void changed();
};

} // namespace trackknife::bench
