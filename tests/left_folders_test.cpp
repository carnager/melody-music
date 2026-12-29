// SPDX-License-Identifier: GPL-3.0-only

#include "test_checks.hpp"
#include "trackknife/core/stable_id.hpp"
#include "trackknife/operations/left_folders.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

using checks::failures;
using namespace trackknife::operations;
using std::filesystem::exists;
using Path = std::filesystem::path;

// A folder of its own, gone with it, under no home.
struct Tree {
    Path root{std::filesystem::canonical(std::filesystem::temp_directory_path()) /
              ("trackknife-left-folders-" + trackknife::core::StableId::random().to_string())};

    explicit Tree(const std::initializer_list<const char*> folders) {
        for (const auto* folder : folders) {
            std::filesystem::create_directories(root / folder);
        }
    }
    Tree(const Tree&) = delete;
    Tree& operator=(const Tree&) = delete;
    ~Tree() {
        std::error_code ignored;
        std::filesystem::remove_all(root, ignored);
    }

    void write(const char* name, const char* text = "") const {
        std::ofstream{root / name} << text;
    }
    [[nodiscard]] std::string path(const char* name) const { return (root / name).native(); }
    [[nodiscard]] bool has(const char* name) const { return exists(root / name); }
    // A plan that moves a track out of each of `folders`.
    [[nodiscard]] OutputPathPlan moving(const std::initializer_list<const char*> folders,
                                        const std::string& top) const {
        OutputPathPlan plan{.layout = {},
                            .destination = {},
                            .operations = {.rename_files = false, .move_files = true},
                            .sources = {},
                            .issues = {},
                            .folder_top = FolderTopChoice{.raw_path = top}};
        for (const auto* folder : folders) {
            auto& source = plan.sources.emplace_back();
            source.source_raw_path = (root / folder / "01.flac").native();
            source.target_raw_path = (root / "sorted" / "01.flac").native();
        }
        return plan;
    }
};

void onlyTheFoldersOwnWithoutATop() {
    const Tree tree{"Music/Artist/Album"};
    const auto removed = remove_left_folders({tree.path("Music/Artist/Album")}, {});
    CHECK(removed == std::vector{tree.path("Music/Artist/Album")});
    CHECK(tree.has("Music/Artist"));
}

void everythingEmptyBelowATop() {
    const Tree tree{"Music/Artist/Album/CD1", "Music/Artist/Album/CD2", "Music/Other"};
    tree.write("Music/.nodelete");
    const auto removed = remove_left_folders(
        {tree.path("Music/Artist/Album/CD1"), tree.path("Music/Artist/Album/CD2")}, {});
    CHECK(removed.size() == 4U);
    CHECK(!tree.has("Music/Artist"));
    CHECK(tree.has("Music") && tree.has("Music/Other"));
    // The top itself, emptied of the tracks that lay in it, stays.
    CHECK(remove_left_folders({tree.path("Music")}, {}).empty());
    CHECK(tree.has("Music/.nodelete"));
}

void aFolderWithSomethingInItStays() {
    const Tree tree{"Music/Artist/Album", "Music/Artist/Scans", "Music/Mac"};
    tree.write("Music/.nodelete");
    tree.write("Music/Artist/Album/Thumbs.db", "x");
    tree.write("Music/Mac/.DS_Store", "x");
    tree.write("Music/Mac/booklet.pdf", "x");
    const auto removed =
        remove_left_folders({tree.path("Music/Artist/Album"), tree.path("Music/Mac")}, {});
    CHECK(removed == std::vector{tree.path("Music/Artist/Album")});
    CHECK(tree.has("Music/Artist/Scans"));
    // Nothing is deleted from a folder that is not removed.
    CHECK(tree.has("Music/Mac/.DS_Store") && tree.has("Music/Mac/booklet.pdf"));
}

void theEnginesOwnFoldersAreTops() {
    const Tree tree{"library/Artist/Album"};
    KeptFolders kept;
    keep_folder(kept, tree.path("library/"));
    CHECK(remove_left_folders({tree.path("library/Artist/Album")}, kept).size() == 2U);
    CHECK(remove_left_folders({tree.path("library")}, kept).empty());
    CHECK(tree.has("library"));
}

// A destination that is the home folder says nothing of the folders in it.
void homeIsNoTopOfItsOwn() {
    const Tree tree{"home/Downloads/Music/Album"};
    const auto* before = std::getenv("HOME");
    const std::string home = before != nullptr ? before : "";
    ::setenv("HOME", tree.path("home").c_str(), 1);
    KeptFolders kept;
    keep_folder(kept, tree.path("home"));
    const auto album = tree.path("home/Downloads/Music/Album");
    const std::vector folders{album};
    const auto tops = folder_tops(folders, kept);
    CHECK(!tops.top && tops.none_possible);
    CHECK((tops.choices ==
           std::vector{album, tree.path("home/Downloads/Music"), tree.path("home/Downloads")}));
    CHECK(remove_left_folders({album}, kept) == folders);
    CHECK(tree.has("home/Downloads/Music"));
    ::setenv("HOME", home.c_str(), 1);
}

void whatCanBeChosen() {
    const Tree tree{"library/In/A/CD1", "library/In/B", "library/Other/C"};
    KeptFolders kept;
    keep_folder(kept, tree.path("library"));
    const std::vector two{tree.path("library/In/A/CD1"), tree.path("library/In/B")};
    auto tops = folder_tops(two, kept);
    CHECK((tops.choices == std::vector{tree.path("library/In"), tree.path("library")}));
    CHECK(tops.top == tree.path("library") && !tops.none_possible && !tops.differing);
    tree.write("library/In/.nodelete");
    CHECK(folder_tops(two, kept).top == tree.path("library/In"));
    const std::vector apart{tree.path("library/In/B"), tree.path("library/Other/C")};
    tops = folder_tops(apart, kept);
    CHECK(tops.differing && !tops.top);
}

void aTopIsMarkedAndNearerMarksGo() {
    const Tree tree{"Music/Artist/Album"};
    tree.write("Music/Artist/.nodelete");
    const auto up = tree.moving({"Music/Artist/Album"}, tree.path("Music"));
    CHECK(check_folder_top(up, {}).empty());
    CHECK(mark_folder_top(up, {}).has_value());
    CHECK(tree.has("Music/.nodelete") && !tree.has("Music/Artist/.nodelete"));
    // Nearer again: the one above stays.
    CHECK(mark_folder_top(tree.moving({"Music/Artist/Album"}, tree.path("Music/Artist")), {})
              .has_value());
    CHECK(tree.has("Music/.nodelete") && tree.has("Music/Artist/.nodelete"));
    // None: both go.
    CHECK(mark_folder_top(tree.moving({"Music/Artist/Album"}, {}), {}).has_value());
    CHECK(!tree.has("Music/.nodelete") && !tree.has("Music/Artist/.nodelete"));
}

void aTopThatCannotBeIsRefused() {
    const Tree tree{"Music/Artist/Album", "Elsewhere"};
    // Somebody's note is not deleted, and nothing else is done either.
    tree.write("Music/Artist/.nodelete", "do not touch");
    const auto noted = tree.moving({"Music/Artist/Album"}, tree.path("Music"));
    CHECK(check_folder_top(noted, {}).size() == 1U);
    CHECK(!mark_folder_top(noted, {}).has_value());
    CHECK(tree.has("Music/Artist/.nodelete") && !tree.has("Music/.nodelete"));
    // Nor is a folder the files are not in.
    CHECK(!mark_folder_top(tree.moving({"Music/Artist/Album"}, tree.path("Elsewhere")), {})
               .has_value());
    CHECK(!tree.has("Elsewhere/.nodelete"));
}

} // namespace

int main() {
    onlyTheFoldersOwnWithoutATop();
    everythingEmptyBelowATop();
    aFolderWithSomethingInItStays();
    theEnginesOwnFoldersAreTops();
    homeIsNoTopOfItsOwn();
    whatCanBeChosen();
    aTopIsMarkedAndNearerMarksGo();
    aTopThatCannotBeIsRefused();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
