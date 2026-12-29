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
    CHECK(top_folder(album, kept) == std::nullopt);
    CHECK(remove_left_folders({album}, kept) == std::vector{album});
    CHECK(tree.has("home/Downloads/Music"));
    ::setenv("HOME", home.c_str(), 1);
}

void theNearestTopCounts() {
    const Tree tree{"library/In/Artist/Album"};
    KeptFolders kept;
    keep_folder(kept, tree.path("library"));
    const auto album = tree.path("library/In/Artist/Album");
    CHECK(top_folder(album, {}) == std::nullopt);
    CHECK(top_folder(album, kept) == tree.path("library"));
    tree.write("library/In/.nodelete");
    CHECK(top_folder(album, kept) == tree.path("library/In"));
    tree.write("library/In/Artist/.nodelete", "a note");
    CHECK(top_folder(album, kept) == tree.path("library/In/Artist"));
    CHECK(top_folder(tree.path("library/In"), kept) == tree.path("library/In"));
    // A marked folder stays when only its mark is left in it.
    CHECK(remove_left_folders({album}, kept) == std::vector{album});
    CHECK(tree.has("library/In/Artist/.nodelete"));
}

} // namespace

int main() {
    onlyTheFoldersOwnWithoutATop();
    everythingEmptyBelowATop();
    aFolderWithSomethingInItStays();
    theEnginesOwnFoldersAreTops();
    homeIsNoTopOfItsOwn();
    theNearestTopCounts();
    return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
