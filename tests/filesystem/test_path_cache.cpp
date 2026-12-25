// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

/*
** The path cache takes the type of a file from its folder listing. Each
** path_cache case compares the cache with the types that PHYSFS_stat
** gives, name by name, for folders where the two could differ.
**
** A lookup that fails lists the folder again only when the folder
** changed. Each missing_file case makes a file after such a lookup, and
** the next lookup must find it.
*/

#include "harness.h"

#include "display/font.h"
#include "filesystem/filesystem.h"
#include "sharedstate.h"
#include "util/exception.h"

#include <physfs.h>

#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace stdfs = std::filesystem;

namespace {

int typeChecks = 0;
int listedNames = 0;
bool listingHasTypes = true;

/* Seconds that the clock of the engine is ahead, so that a new folder
 * counts as one that has been quiet for that long. */
int clockAhead = 0;

/* Changes the time stamp of each folder, to stand for another volume. */
std::function<void(struct timespec &)> volumeStamp;

struct Volume
{
    Volume(int ahead, std::function<void(struct timespec &)> stamp = nullptr)
    {
        clockAhead = ahead;
        volumeStamp = stamp;
    }
    ~Volume()
    {
        clockAhead = 0;
        volumeStamp = nullptr;
    }
};

/* Three asset folders, "first", "second" and "third", like a patch
 * folder, the game folder and an RTP. */
struct Folders
{
    stdfs::path root;

    Folders()
    {
        std::string name = (stdfs::temp_directory_path() / "mkxp-path-cache.XXXXXX").string();
        root = mkdtemp(&name[0]);
        stdfs::create_directory(root / "first");
        stdfs::create_directory(root / "second");
        stdfs::create_directory(root / "third");
    }

    ~Folders() { stdfs::remove_all(root); }

    void file(const std::string &path)
    {
        stdfs::create_directories((root / path).parent_path());
        std::ofstream(root / path) << "x";
    }

    void link(const std::string &path, const std::string &target)
    {
        stdfs::create_directories((root / path).parent_path());
        stdfs::create_symlink(target, root / path);
    }

    void mount(FileSystem &fs)
    {
        fs.addPath((root / "first").c_str());
        fs.addPath((root / "second").c_str());
        fs.addPath((root / "third").c_str());
    }
};

std::string lower(std::string path)
{
    for (char &c : path)
        c = tolower(static_cast<unsigned char>(c));
    return path;
}

PHYSFS_EnumerateCallbackResult addName(void *names, const char *, const char *name)
{
    static_cast<std::vector<std::string> *>(names)->push_back(name);
    return PHYSFS_ENUM_OK;
}

void walk(const std::string &dir, std::map<std::string, std::string> &files,
          std::vector<std::string> &folders)
{
    std::vector<std::string> names;
    PHYSFS_enumerate(dir.c_str(), addName, &names);
    for (const std::string &name : names) {
        std::string path = dir.empty() ? name : dir + "/" + name;
        PHYSFS_Stat info;
        PHYSFS_stat(path.c_str(), &info);
        if (info.filetype == PHYSFS_FILETYPE_DIRECTORY) {
            folders.push_back(path);
            walk(path, files, folders);
        } else {
            files[lower(path)] = path;
        }
    }
}

/* desensitize gives the cached path of a file, and its argument for a
 * name that the cache does not have as a file. */
void checkCache(FileSystem &fs)
{
    fs.createPathCache();

    std::map<std::string, std::string> files;
    std::vector<std::string> folders;
    walk("", files, folders);

    for (const auto &file : files)
        CHECK_EQ(file.second, std::string(fs.desensitize(file.first.c_str())));
    for (const std::string &folder : folders)
        if (!files.count(lower(folder)))
            CHECK_EQ(lower(folder), std::string(fs.desensitize(lower(folder).c_str())));
}

int typeChecksFor(int fileCount)
{
    Folders folders;
    for (int i = 0; i < fileCount; ++i)
        folders.file("first/Graphics/Pic" + std::to_string(i) + ".png");

    FileSystem fs("test", true);
    folders.mount(fs);
    typeChecks = 0;
    fs.createPathCache();
    int checks = typeChecks;
    CHECK_EQ(std::string("Graphics/Pic0.png"), std::string(fs.desensitize("graphics/pic0.png")));
    return checks;
}

struct Reader : FileSystem::OpenHandler
{
    std::string text;
    bool tryRead(SDL_RWops &ops, const char *) override
    {
        char buffer[64];
        text.assign(buffer, SDL_RWread(&ops, buffer, 1, sizeof(buffer)));
        SDL_RWclose(&ops);
        return text != "unreadable";
    }
};

/* What the engine reads for a name without an extension, as for a
 * sprite. Empty when it finds no file. */
std::string load(FileSystem &fs, const std::string &path)
{
    Reader reader;
    try {
        fs.openRead(reader, path.c_str());
    } catch (const Exception &e) {
        CHECK_EQ((int) Exception::NoFileError, (int) e.type);
        return "";
    }
    return reader.text;
}

struct Counts
{
    int types, names;
    bool operator==(const Counts &other) const { return types == other.types && names == other.names; }
};

Counts countsForMiss(FileSystem &fs, const std::string &path)
{
    typeChecks = listedNames = 0;
    CHECK_EQ(std::string(), load(fs, path));
    return {typeChecks, listedNames};
}

} // namespace

/* --- The system calls under test. PhysFS uses them too. --- */

extern "C" int lstat(const char *path, struct stat *info)
{
    static auto real = (int (*)(const char *, struct stat *)) dlsym(RTLD_NEXT, "lstat");
    ++typeChecks;
    int result = real(path, info);
    if (result == 0 && S_ISDIR(info->st_mode) && volumeStamp) {
        volumeStamp(info->st_ctimespec);
        volumeStamp(info->st_mtimespec);
    }
    return result;
}

extern "C" time_t time(time_t *out)
{
    static auto real = (time_t(*)(time_t *)) dlsym(RTLD_NEXT, "time");
    time_t now = real(nullptr) + clockAhead;
    if (out)
        *out = now;
    return now;
}

extern "C" struct dirent *readdir(DIR *dir)
{
    static auto real = (struct dirent * (*) (DIR *) ) dlsym(RTLD_NEXT, "readdir");
    struct dirent *entry = real(dir);
    listedNames += entry != nullptr;
    if (entry && !listingHasTypes)
        entry->d_type = DT_UNKNOWN;
    return entry;
}

/* --- Engine objects that filesystem.cpp names --- */

SharedState *SharedState::instance = nullptr;
RGSSThreadData &SharedState::rtData() const { abort(); }
void SharedFontState::initFontSetCB(SDL_RWops &, const std::string &) {}
namespace filesystemImpl {
std::string normalizePath(const char *path, bool, bool) { return path; }
}

/* --- Cases --- */

TEST(path_cache_type_checks_do_not_grow_with_the_files)
{
    int few = typeChecksFor(5);
    CHECK(few > 0);
    CHECK_EQ(few, typeChecksFor(300));
}

TEST(path_cache_asks_for_the_type_when_the_listing_has_none)
{
    Folders folders;
    folders.file("first/Graphics/Characters/Hero.png");
    FileSystem fs("test", true);
    folders.mount(fs);
    listingHasTypes = false;
    fs.createPathCache();
    listingHasTypes = true;
    CHECK_EQ(std::string("Graphics/Characters/Hero.png"),
             std::string(fs.desensitize("graphics/characters/hero.png")));
}

TEST(path_cache_first_mount_decides_the_type)
{
    Folders folders;
    folders.file("first/Data/Hidden/Inner.txt");
    folders.file("second/Data/Hidden");
    folders.file("first/Data/Plain");
    folders.file("second/Data/Plain/Inner.txt");
    folders.file("first/Data/Cased/Inner.txt");
    folders.file("second/Data/CASED");
    FileSystem fs("test", true);
    folders.mount(fs);
    checkCache(fs);
    CHECK_EQ(std::string("Data/Hidden/Inner.txt"), std::string(fs.desensitize("data/hidden/inner.txt")));
    CHECK_EQ(std::string("data/hidden"), std::string(fs.desensitize("data/hidden")));
}

TEST(path_cache_accented_names_of_two_mounts)
{
    Folders folders;
    folders.file("first/Data/\u00c9t\u00e9/Inner.txt");
    folders.file("second/Data/e\u0301te\u0301");
    folders.file("first/Data/\u212a/Inner.txt");
    folders.file("second/Data/K");
    folders.file("second/Data/Caf\u00e9.png");
    FileSystem fs("test", true);
    folders.mount(fs);
    checkCache(fs);
}

TEST(path_cache_links)
{
    for (bool allowed : {true, false}) {
        Folders folders;
        folders.file("target/Deep/Inner.txt");
        folders.file("target/Sub/Name");
        folders.file("first/Data/Linked/Hero.png");
        folders.link("second/Data/Linked", "../../target");
        folders.file("third/Data/Linked/Deep");
        folders.file("first/Data/Linked/Sub/Name/Inner.txt");
        folders.link("first/Data/Broken", "nowhere");
        folders.link("first/Data/File.txt", "../../target/Deep/Inner.txt");
        folders.file("first/Data/Real.txt");
        FileSystem fs("test", allowed);
        folders.mount(fs);
        checkCache(fs);
    }
}

TEST(path_cache_archive_and_folder_with_the_same_names)
{
    Folders folders;
    folders.file("first/branch/Hero.png/Inner.txt");
    folders.file("first/Data/Archcase.rxdata/Inner.txt");
    folders.file("first/Branch/one.png");
    folders.file("second/Data");
    FileSystem fs("test", true);
    fs.addPath(TEST_ARCHIVE);
    folders.mount(fs);
    checkCache(fs);
    CHECK_EQ(std::string("Data/archcase.rxdata"), std::string(fs.desensitize("data/ARCHCASE.rxdata")));
}

TEST(path_cache_unreadable_folder)
{
    for (const char *mount : {"first", "second"})
        for (mode_t mode : {0000, 0111, 0444}) {
            Folders folders;
            folders.file("first/Data/Locked/Sub/Inner.txt");
            folders.file("first/Data/Open.txt");
            folders.file("second/Data/Locked/Other.txt");
            stdfs::path locked = folders.root / mount / "Data/Locked";
            chmod(locked.c_str(), mode);
            {
                FileSystem fs("test", true);
                folders.mount(fs);
                checkCache(fs);
            }
            chmod(locked.c_str(), 0755);
        }
}

/* PhysFS stops at the unreadable folder and does not list the third mount. */
TEST(path_cache_unreadable_folder_between_two_mounts)
{
    Folders folders;
    folders.file("first/Data/Name/Inner.txt");
    folders.file("second/Data/Other.txt");
    folders.file("third/Data/Name");
    stdfs::path locked = folders.root / "second/Data";
    chmod(locked.c_str(), 0111);
    {
        FileSystem fs("test", true);
        folders.mount(fs);
        checkCache(fs);
        CHECK_EQ(std::string("Data/Name/Inner.txt"), std::string(fs.desensitize("data/name/inner.txt")));
    }
    chmod(locked.c_str(), 0755);
}

TEST(path_cache_folder_with_a_mount_of_its_own)
{
    Folders folders;
    folders.file("first/Fonts/\u00e9");
    folders.file("shared/\u00c9/Inner.txt");
    folders.file("shared/Shared.ttf");
    FileSystem fs("test", true);
    fs.addPath((folders.root / "shared").c_str(), "Fonts");
    folders.mount(fs);
    checkCache(fs);
    CHECK_EQ(std::string("Fonts/Shared.ttf"), std::string(fs.desensitize("fonts/shared.ttf")));
}

TEST(missing_file_costs_the_same_in_a_large_folder)
{
    Volume quiet(60);
    Counts first[2], again[2];
    for (int large : {0, 1}) {
        Folders folders;
        for (int i = 0; i < (large ? 300 : 5); ++i)
            folders.file("first/Graphics/Pic" + std::to_string(i) + ".png");
        FileSystem fs("test", true);
        folders.mount(fs);
        fs.createPathCache();
        first[large] = countsForMiss(fs, "Graphics/None");
        again[large] = countsForMiss(fs, "Graphics/Other");
        CHECK_EQ(std::string("x"), load(fs, "graphics/PIC4"));
    }
    CHECK_EQ(first[0].types, first[1].types);
    CHECK(first[1].names > 300);
    CHECK_EQ(0, again[0].names);
    CHECK(again[0] == again[1]);
}

TEST(missing_file_made_after_the_lookup)
{
    for (int ahead : {0, 60}) {
        Volume quiet(ahead);
        Folders folders;
        folders.file("first/Data/Old.txt");
        folders.file("second/Graphics/Characters/Hero.png");
        folders.file("second/Graphics/Characters/Sub/Inner.png");
        folders.file("third/Graphics/Characters/Other.png");
        FileSystem fs("test", true);
        fs.addPath(TEST_ARCHIVE);
        folders.mount(fs);
        fs.createPathCache();

        const std::string dir = "Graphics/Characters/";
        auto made = [&](const std::string &file, const std::string &ask) {
            CHECK_EQ(std::string(), load(fs, ask));
            CHECK_EQ(std::string(), load(fs, ask));
            folders.file(file);
            CHECK_EQ(std::string("x"), load(fs, ask));
        };
        for (int i = 0; i < 50; ++i)
            made("second/" + dir + "New" + std::to_string(i) + ".png", dir + "New" + std::to_string(i));
        made("second/" + dir + "Case.PNG", dir + "cASE");
        made("second/" + dir + "Cafe\u0301.png", dir + "Caf\u00e9");
        made("third/" + dir + "Third.png", dir + "Third");
        made("first/" + dir + "First.png", dir + "First");
        made("second/" + dir + "Sub/New.png", dir + "Sub/New");
        made("second/Graphics/Made/New.png", "Graphics/Made/New");
        made("second/Root.png", "Root");
        made("second/Data/New.txt", "Data/New");

        stdfs::remove_all(folders.root / "second/Graphics/Made");
        fs.reloadPathCache();
        made("second/Graphics/Made/New.png", "Graphics/Made/New");
        CHECK_EQ(std::string("x"), load(fs, dir + "Hero"));
    }
}

TEST(missing_file_on_a_volume_with_coarse_time_stamps)
{
    const std::function<void(struct timespec &)> volumes[] = {
        /* The root of an exFAT volume. */
        [](struct timespec &t) { t = {0, 0}; },
        /* Other folders on exFAT, then HFS+, then FAT32. */
        [](struct timespec &t) { t.tv_nsec -= t.tv_nsec % 10000000; },
        [](struct timespec &t) { t.tv_nsec = 0; },
        [](struct timespec &t) { t = {t.tv_sec - t.tv_sec % 2, 0}; },
    };
    for (const auto &stamp : volumes) {
        Volume volume(60, stamp);
        Folders folders;
        folders.file("first/Data/Old.txt");
        FileSystem fs("test", true);
        folders.mount(fs);
        fs.createPathCache();
        for (int i = 0; i < 20; ++i) {
            std::string name = "Data/New" + std::to_string(i);
            CHECK_EQ(std::string(), load(fs, name));
            folders.file("first/" + name + ".txt");
            CHECK_EQ(std::string("x"), load(fs, name));
        }
    }
}

/* Without time stamps, a folder that the cache knows is listed again for
 * each missing file, and the folders above it are not. */
TEST(missing_file_does_not_list_the_folders_above_on_a_coarse_volume)
{
    Volume volume(60, [](struct timespec &t) { t.tv_nsec = 0; });
    int names[2];
    for (int large : {0, 1}) {
        Folders folders;
        for (int i = 0; i < (large ? 300 : 5); ++i)
            folders.file("first/Graphics/Pic" + std::to_string(i) + ".png");
        folders.file("first/Graphics/Characters/Hero.png");
        FileSystem fs("test", true);
        folders.mount(fs);
        fs.createPathCache();
        countsForMiss(fs, "Graphics/Characters/None");
        names[large] = countsForMiss(fs, "Graphics/Characters/None").names;
    }
    CHECK_EQ(names[0], names[1]);
}

/* A disk that ignores case has the folder under each spelling. */
TEST(missing_file_with_other_spellings_of_a_folder)
{
    Volume quiet(60);
    Folders folders;
    folders.file("first/Graphics/Hero.png");
    if (!stdfs::exists(folders.root / "first/graphics"))
        return;
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();
    countsForMiss(fs, "Graphics/None");
    CHECK_EQ(0, countsForMiss(fs, "graphics/None").names);
    CHECK_EQ(0, countsForMiss(fs, "GRAPHICS/None").names);
    folders.file("first/Graphics/New.png");
    CHECK_EQ(std::string("x"), load(fs, "gRaphics/New"));
}

TEST(missing_file_when_links_are_not_allowed)
{
    Volume quiet(60);
    Folders folders;
    folders.file("first/Graphics/Hero.png");
    folders.file("target/Linked.png");
    folders.link("first/Graphics/Linked.png", "../../target/Linked.png");
    PHYSFS_permitSymbolicLinks(0);
    FileSystem fs("test", false);
    folders.mount(fs);
    fs.createPathCache();
    CHECK_EQ(std::string(), load(fs, "Graphics/Linked"));
    CHECK_EQ(0, countsForMiss(fs, "Graphics/Linked").names);
    stdfs::remove(folders.root / "first/Graphics/Linked.png");
    folders.file("first/Graphics/Linked.png");
    CHECK_EQ(std::string("x"), load(fs, "Graphics/Linked"));
}

/* The change is in the target, and the folder of the link stays as it is. */
TEST(missing_file_behind_a_link_to_a_folder)
{
    Volume quiet(60);
    Folders folders;
    folders.file("target/Asset.png/Inner.txt");
    folders.file("first/Data/Old.txt");
    folders.link("first/Data/Asset.png", "../../target/Asset.png");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();
    CHECK_EQ(std::string(), load(fs, "Data/Asset"));
    stdfs::remove_all(folders.root / "target/Asset.png");
    folders.file("target/Asset.png");
    CHECK_EQ(std::string("x"), load(fs, "Data/Asset"));
}

/* A link that moves to a folder with the same time stamp. */
TEST(missing_file_in_a_folder_made_in_the_same_clock_step)
{
    Volume volume(60, [](struct timespec &t) { t = {1000, 123456789}; });
    Folders folders;
    folders.file("old/Characters/Hero.png");
    folders.file("new/Characters/Hero.png");
    folders.file("new/Characters/Later.png");
    folders.link("first/Graphics", "../old");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();
    CHECK_EQ(std::string(), load(fs, "Graphics/Characters/Later"));
    stdfs::remove(folders.root / "first/Graphics");
    folders.link("first/Graphics", "../new");
    CHECK_EQ(std::string("x"), load(fs, "Graphics/Characters/Later"));
}

/* The stamp has steps of 1 ns, and the clock that sets it has longer
 * steps. */
TEST(missing_file_made_in_the_clock_step_of_the_listing)
{
    Volume volume(0, [](struct timespec &t) { t.tv_nsec = 123456789; });
    Folders folders;
    folders.file("first/Data/Old.txt");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();
    for (int i = 0; i < 20; ++i) {
        std::string name = "Data/New" + std::to_string(i);
        CHECK_EQ(std::string(), load(fs, name));
        folders.file("first/" + name + ".txt");
        CHECK_EQ(std::string("x"), load(fs, name));
    }
}

TEST(missing_file_in_a_linked_folder)
{
    Volume quiet(60);
    Folders folders;
    folders.file("target/Characters/Hero.png");
    folders.link("first/Graphics", "../target");
    folders.link("first/Data", "../target/Characters");
    folders.file("second/Data/Old.txt");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();

    /* Data is a folder of the second mount too, so its names count. */
    CHECK_EQ(std::string(), load(fs, "Data/Name"));
    folders.file("second/Data/Name.png");
    CHECK_EQ(std::string("x"), load(fs, "Data/Name"));
    folders.file("target/Characters/Later.png/Inner.txt");
    folders.file("second/Data/Later.png");
    CHECK_EQ(std::string(), load(fs, "Data/Later"));
    stdfs::remove_all(folders.root / "target/Characters/Later.png");
    CHECK_EQ(std::string("x"), load(fs, "Data/Later"));

    CHECK_EQ(std::string(), load(fs, "Graphics/Characters/New"));
    folders.file("target/Characters/New.png");
    CHECK_EQ(std::string("x"), load(fs, "Graphics/Characters/New"));

    CHECK_EQ(std::string(), load(fs, "Graphics/Characters/Moved"));
    folders.file("other/Characters/Moved.png");
    stdfs::remove(folders.root / "first/Graphics");
    folders.link("first/Graphics", "../other");
    CHECK_EQ(std::string("x"), load(fs, "Graphics/Characters/Moved"));
}

TEST(missing_file_in_a_folder_mounted_later)
{
    Volume quiet(60);
    Folders folders;
    folders.file("first/Data/Old.txt");
    folders.file("later/Data/New.txt");
    folders.file("fonts/Old.ttf");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.addPath((folders.root / "fonts").c_str(), "Fonts");
    fs.createPathCache();

    CHECK_EQ(std::string(), load(fs, "Data/New"));
    fs.addPath((folders.root / "later").c_str());
    CHECK_EQ(std::string("x"), load(fs, "Data/New"));

    CHECK_EQ(std::string(), load(fs, "Fonts/New"));
    folders.file("fonts/New.ttf");
    CHECK_EQ(std::string("x"), load(fs, "Fonts/New"));

    CHECK_EQ(std::string(), load(fs, "Data/Archcase"));
    fs.addPath(TEST_ARCHIVE);
    CHECK(load(fs, "Data/Archcase") != "");

    CHECK_EQ(std::string(), load(fs, "Data/None"));
    fs.removePath(TEST_ARCHIVE);
    CHECK_EQ(std::string(), load(fs, "Data/None"));
    CHECK_EQ(std::string(), load(fs, "Data/Archcase"));
}

/* PhysFS finds the folder "Data" of the archive only by its exact case. */
TEST(missing_file_in_an_archive_folder_with_another_letter_case)
{
    for (bool onDisk : {false, true}) {
        Volume quiet(60);
        Folders folders;
        folders.file(onDisk ? "first/data/Disk.txt" : "first/Other.txt");
        FileSystem fs("test", true);
        fs.addPath(TEST_ARCHIVE);
        folders.mount(fs);
        fs.createPathCache();
        for (const char *dir : {"data/", "DATA/", "Data/", "data/"}) {
            CHECK_EQ(std::string(), load(fs, std::string(dir) + "None"));
            for (const char *ask : {"data/", "DATA/", "Data/"}) {
                CHECK(load(fs, std::string(ask) + "Archcase") != "");
                CHECK_EQ(std::string(onDisk ? "x" : ""), load(fs, std::string(ask) + "Disk"));
            }
        }
        CHECK_EQ(0, countsForMiss(fs, "data/None").names);
    }
}

TEST(missing_file_in_a_folder_made_later_with_another_letter_case)
{
    Volume quiet(60);
    Folders folders;
    folders.file("first/Data/Old.txt");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();
    CHECK_EQ(std::string(), load(fs, "data/new/sub/hero"));
    folders.file("first/Data/New/Sub/Hero.txt");
    CHECK_EQ(std::string("x"), load(fs, "data/new/sub/hero"));
    CHECK_EQ(0, countsForMiss(fs, "data/new/sub/none").names);
}

TEST(missing_file_that_the_game_deleted)
{
    Volume quiet(60);
    Folders folders;
    folders.file("first/Data/Hero.txt");
    FileSystem fs("test", true);
    folders.mount(fs);
    fs.createPathCache();
    CHECK_EQ(std::string("x"), load(fs, "Data/Hero"));
    stdfs::remove(folders.root / "first/Data/Hero.txt");
    CHECK_EQ(std::string(), load(fs, "Data/Hero"));
    folders.file("first/Data/Hero.png");
    CHECK_EQ(std::string("x"), load(fs, "Data/Hero"));
}

/* PhysFS stops at the unreadable folder and does not list the third mount. */
TEST(missing_file_with_an_unreadable_folder_between_two_mounts)
{
    Volume quiet(60);
    Folders folders;
    folders.file("first/Data/Old.txt");
    folders.file("second/Data/Second.txt");
    folders.file("third/Data/Third.txt");
    stdfs::path locked = folders.root / "second/Data";
    chmod(locked.c_str(), 0111);
    {
        FileSystem fs("test", true);
        folders.mount(fs);
        fs.createPathCache();
        CHECK_EQ(std::string(), load(fs, "Data/Third"));
        CHECK(countsForMiss(fs, "Data/Third").names > 0);
        folders.file("first/Data/New.txt");
        CHECK_EQ(std::string(), load(fs, "Data/Third"));
        CHECK_EQ(std::string("x"), load(fs, "Data/New"));
        chmod(locked.c_str(), 0755);
        CHECK_EQ(std::string("x"), load(fs, "Data/Third"));
        CHECK_EQ(std::string("x"), load(fs, "Data/Second"));
        CHECK_EQ(std::string("x"), load(fs, "Data/New"));
    }
    chmod(locked.c_str(), 0755);
}
