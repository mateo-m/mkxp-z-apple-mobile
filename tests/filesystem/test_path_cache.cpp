// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Mateo M. Additional terms apply: see ADDITIONAL-TERMS.md.

/*
** The path cache takes the type of a file from its folder listing. Each
** case compares the cache with the types that PHYSFS_stat gives, name by
** name, for folders where the two could differ.
*/

#include "harness.h"

#include "display/font.h"
#include "filesystem/filesystem.h"
#include "sharedstate.h"

#include <physfs.h>

#include <dirent.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace stdfs = std::filesystem;

namespace {

int typeChecks = 0;
bool listingHasTypes = true;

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

} // namespace

/* --- The system calls under test. PhysFS uses them too. --- */

extern "C" int lstat(const char *path, struct stat *info)
{
    static auto real = (int (*)(const char *, struct stat *)) dlsym(RTLD_NEXT, "lstat");
    ++typeChecks;
    return real(path, info);
}

extern "C" struct dirent *readdir(DIR *dir)
{
    static auto real = (struct dirent * (*) (DIR *) ) dlsym(RTLD_NEXT, "readdir");
    struct dirent *entry = real(dir);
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
