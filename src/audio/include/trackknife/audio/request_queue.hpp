// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <optional>
#include <utility>
#include <vector>

namespace trackknife::audio {
enum class RequestEdit { remove, move_up, move_down, drop };

// Occurrence-based FIFO shared by local progression and request presentation.
// Sources are deliberately opaque: local paths and server URIs never mix.
template <class Source> class RequestQueue {
  public:
    struct Entry {
        std::uint64_t id;
        Source source;
    };
    static constexpr std::size_t limit = 500;
    [[nodiscard]] std::uint64_t revision() const { return revision_; }
    [[nodiscard]] const std::vector<Entry>& pending() const { return pending_; }
    [[nodiscard]] const std::optional<Entry>& active() const { return active_; }
    bool insert(std::vector<Source> sources, std::size_t position) {
        if (sources.size() + pending_.size() > limit)
            return false;
        ++revision_;
        undo_ = pending_;
        position = std::min(position, pending_.size());
        std::vector<Entry> entries;
        entries.reserve(sources.size());
        for (auto& source : sources)
            entries.push_back({++serial_, std::move(source)});
        pending_.insert(pending_.begin() + static_cast<std::ptrdiff_t>(position),
                        std::make_move_iterator(entries.begin()),
                        std::make_move_iterator(entries.end()));
        return true;
    }
    bool move(std::uint64_t id, std::size_t position) {
        const auto it = std::find_if(pending_.begin(), pending_.end(),
                                     [id](const Entry& item) { return item.id == id; });
        if (it == pending_.end() || position >= pending_.size())
            return false;
        ++revision_;
        undo_ = pending_;
        Entry item = std::move(*it);
        pending_.erase(it);
        pending_.insert(pending_.begin() + static_cast<std::ptrdiff_t>(position), std::move(item));
        return true;
    }
    // Taken from elsewhere -- the engine's Up Next: one revision,
    // and no undo to step back across what another client did.
    void replace(std::vector<Source> sources) {
        ++revision_;
        undo_.reset();
        pending_.clear();
        for (auto& source : sources)
            pending_.push_back({++serial_, std::move(source)});
    }
    // The selection describes the displayed revision. A different client
    // can replace the queue without changing its length.
    bool edit(std::uint64_t displayed, RequestEdit action, const std::vector<bool>& selected,
              int destination = -1) {
        if (displayed != revision_ || selected.size() != pending_.size() ||
            std::ranges::find(selected, true) == selected.end())
            return false;
        std::vector<std::size_t> order(pending_.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        const auto chosen = [&](std::size_t i) { return selected[i]; };
        switch (action) {
        case RequestEdit::remove:
            std::erase_if(order, chosen);
            break;
        case RequestEdit::move_up:
            if (selected.front())
                return false;
            for (std::size_t i = 1; i < order.size(); ++i)
                if (selected[i])
                    std::swap(order[i], order[i - 1]);
            break;
        case RequestEdit::move_down:
            if (selected.back())
                return false;
            for (auto i = order.size() - 1; i > 0; --i)
                if (selected[i - 1])
                    std::swap(order[i - 1], order[i]);
            break;
        case RequestEdit::drop: {
            // Bring the chosen rows on each side up to the drop boundary.
            const auto at =
                order.begin() + std::clamp(destination, 0, static_cast<int>(order.size()));
            std::stable_partition(order.begin(), at, [&](auto i) { return !chosen(i); });
            std::stable_partition(at, order.end(), chosen);
            if (std::ranges::is_sorted(order))
                return false;
            break;
        }
        }
        std::vector<Entry> next;
        next.reserve(order.size());
        for (auto i : order)
            next.push_back(pending_[i]);
        undo_ = std::move(pending_);
        pending_ = std::move(next);
        ++revision_;
        return true;
    }
    // A committed preload may finish after its pending entry was removed. Retain
    // that exact occurrence as active rather than consuming a different request.
    void started(Entry entry) {
        std::erase_if(pending_, [&entry](const Entry& item) { return item.id == entry.id; });
        ++revision_;
        active_ = std::move(entry);
        undo_.reset();
    }
    void finished() {
        if (active_)
            ++revision_;
        active_.reset();
        undo_.reset();
    }
    void clear() {
        ++revision_;
        undo_ = std::move(pending_);
        pending_.clear();
    }
    [[nodiscard]] bool canUndo() const { return undo_.has_value(); }
    bool undo() {
        if (!undo_)
            return false;
        ++revision_;
        pending_ = std::move(*undo_);
        undo_.reset();
        return true;
    }
    template <class Function> void updateSources(Function function) {
        ++revision_;
        for (auto& entry : pending_)
            function(entry.source);
        if (active_)
            function(active_->source);
        if (undo_)
            for (auto& entry : *undo_)
                function(entry.source);
    }

  private:
    std::uint64_t serial_{0};
    std::uint64_t revision_{1};
    std::vector<Entry> pending_;
    std::optional<Entry> active_;
    std::optional<std::vector<Entry>> undo_;
};
} // namespace trackknife::audio
