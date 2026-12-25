/*
** filesystem.cpp
**
** This file is part of mkxp.
**
** Copyright (C) 2013 - 2021 Amaryllis Kulla <ancurio@mapleshrine.eu>
**
** mkxp is free software: you can redistribute it and/or modify
** it under the terms of the GNU General Public License as published by
** the Free Software Foundation, either version 2 of the License, or
** (at your option) any later version.
**
** mkxp is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with mkxp.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "filesystem.h"

#include "util/boost-hash.h"
#include "util/debugwriter.h"
#include "util/exception.h"
#include "util/util.h"
#include "display/font.h"
#include "crypto/rgssad.h"

#include "eventthread.h"
#include "sharedstate.h"

#include <physfs.h>

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <functional>
#include <stack>
#include <string>
#include <utility>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

#ifdef __APPLE__
#include <iconv.h>
#endif

static bool isAscii(const std::string &str) {
  return std::all_of(str.begin(), str.end(),
                     [](unsigned char c) { return c < 0x80; });
}

/* A script spells "é" as one code point (NFC). A file that an Apple app
 * wrote can spell it as "e" and a combining accent (NFD). A name compare
 * needs the same bytes, so each compare uses NFC on both sides. */
struct NFCConverter {
#ifdef __APPLE__
  iconv_t nfd2nfc;
  char buf[512];

  NFCConverter() : nfd2nfc(iconv_open("utf-8", "utf-8-mac")) {}

  ~NFCConverter() {
    if (nfd2nfc != (iconv_t)-1)
      iconv_close(nfd2nfc);
  }

  /* Converts in-place */
  void toNFC(char *inout) {
    if (nfd2nfc == (iconv_t)-1 || isAscii(inout))
      return;

    size_t srcSize = strlen(inout);
    size_t bufSize = sizeof(buf) - 1;
    char *bufPtr = buf;
    char *inoutPtr = inout;

    iconv(nfd2nfc, NULL, NULL, NULL, NULL);
    if (iconv(nfd2nfc, &inoutPtr, &srcSize, &bufPtr, &bufSize) == (size_t)-1)
      return;

    *bufPtr = 0;
    strcpy(inout, buf);
  }

  std::string toNFC(const std::string &name) {
    if (nfd2nfc == (iconv_t)-1 || isAscii(name))
      return name;

    /* NFC is at most three times as long as its source (UAX #15). */
    std::string out(name.size() * 3, '\0');
    char *src = const_cast<char *>(name.data());
    size_t srcSize = name.size();
    char *dst = &out[0];
    size_t dstSize = out.size();

    iconv(nfd2nfc, NULL, NULL, NULL, NULL);
    if (iconv(nfd2nfc, &src, &srcSize, &dst, &dstSize) == (size_t)-1)
      return name;

    out.resize(out.size() - dstSize);
    return out;
  }
#else
  void toNFC(char *) {}
  std::string toNFC(const std::string &name) { return name; }
#endif
};

struct SDLRWIoContext {
  SDL_RWops *ops;
  std::string filename;

  SDLRWIoContext(const char *filename)
      : ops(SDL_RWFromFile(filename, "r")), filename(filename) {
    if (!ops)
      throw Exception(Exception::SDLError, "Failed to open file: %s",
                      SDL_GetError());
  }

  ~SDLRWIoContext() { SDL_RWclose(ops); }
};

static PHYSFS_Io *createSDLRWIo(const char *filename);

static SDL_RWops *getSDLRWops(PHYSFS_Io *io) {
  return static_cast<SDLRWIoContext *>(io->opaque)->ops;
}

static PHYSFS_sint64 SDLRWIoRead(struct PHYSFS_Io *io, void *buf,
                                 PHYSFS_uint64 len) {
  return SDL_RWread(getSDLRWops(io), buf, 1, len);
}

static int SDLRWIoSeek(struct PHYSFS_Io *io, PHYSFS_uint64 offset) {
  return (SDL_RWseek(getSDLRWops(io), offset, RW_SEEK_SET) != -1);
}

static PHYSFS_sint64 SDLRWIoTell(struct PHYSFS_Io *io) {
  return SDL_RWseek(getSDLRWops(io), 0, RW_SEEK_CUR);
}

static PHYSFS_sint64 SDLRWIoLength(struct PHYSFS_Io *io) {
  return SDL_RWsize(getSDLRWops(io));
}

static struct PHYSFS_Io *SDLRWIoDuplicate(struct PHYSFS_Io *io) {
  SDLRWIoContext *ctx = static_cast<SDLRWIoContext *>(io->opaque);
  int64_t offset = io->tell(io);
  PHYSFS_Io *dup = createSDLRWIo(ctx->filename.c_str());

  if (dup)
    SDLRWIoSeek(dup, offset);

  return dup;
}

static void SDLRWIoDestroy(struct PHYSFS_Io *io) {
  delete static_cast<SDLRWIoContext *>(io->opaque);
  delete io;
}

static PHYSFS_Io SDLRWIoTemplate = {0,
                                    0, /* version, opaque */
                                    SDLRWIoRead,
                                    0, /* write */
                                    SDLRWIoSeek,
                                    SDLRWIoTell,
                                    SDLRWIoLength,
                                    SDLRWIoDuplicate,
                                    0, /* flush */
                                    SDLRWIoDestroy};

static PHYSFS_Io *createSDLRWIo(const char *filename) {
  SDLRWIoContext *ctx;

  try {
    ctx = new SDLRWIoContext(filename);
  } catch (const Exception &e) {
    Debug() << "Failed mounting" << filename;
    return 0;
  }

  PHYSFS_Io *io = new PHYSFS_Io;
  *io = SDLRWIoTemplate;
  io->opaque = ctx;

  return io;
}

static inline PHYSFS_File *sdlPHYS(SDL_RWops *ops) {
  return static_cast<PHYSFS_File *>(ops->hidden.unknown.data1);
}

static Sint64 SDL_RWopsSize(SDL_RWops *ops) {
  PHYSFS_File *f = sdlPHYS(ops);

  if (!f)
    return -1;

  return PHYSFS_fileLength(f);
}

static Sint64 SDL_RWopsSeek(SDL_RWops *ops, int64_t offset, int whence) {
  PHYSFS_File *f = sdlPHYS(ops);

  if (!f)
    return -1;

  int64_t base;

  switch (whence) {
  default:
  case RW_SEEK_SET:
    base = 0;
    break;
  case RW_SEEK_CUR:
    base = PHYSFS_tell(f);
    break;
  case RW_SEEK_END:
    base = PHYSFS_fileLength(f);
    break;
  }

  int result = PHYSFS_seek(f, base + offset);

  return (result != 0) ? PHYSFS_tell(f) : -1;
}

static size_t SDL_RWopsRead(SDL_RWops *ops, void *buffer, size_t size,
                            size_t maxnum) {
  PHYSFS_File *f = sdlPHYS(ops);

  if (!f)
    return 0;

  PHYSFS_sint64 result = PHYSFS_readBytes(f, buffer, size * maxnum);

  return (result != -1) ? (result / size) : 0;
}

static size_t SDL_RWopsWrite(SDL_RWops *ops, const void *buffer, size_t size,
                             size_t num) {
  PHYSFS_File *f = sdlPHYS(ops);

  if (!f)
    return 0;

  PHYSFS_sint64 result = PHYSFS_writeBytes(f, buffer, size * num);

  return (result != -1) ? (result / size) : 0;
}

static int SDL_RWopsClose(SDL_RWops *ops) {
  PHYSFS_File *f = sdlPHYS(ops);

  if (!f)
    return -1;

  int result = PHYSFS_close(f);
  ops->hidden.unknown.data1 = 0;

  return (result != 0) ? 0 : -1;
}

static int SDL_RWopsCloseFree(SDL_RWops *ops) {
  int result = SDL_RWopsClose(ops);

  SDL_FreeRW(ops);

  return result;
}

/* Copies the first srcN characters from src into dst,
 * or the full string if srcN == -1. Never writes more
 * than dstMax, and guarantees dst to be null terminated.
 * Returns copied bytes (minus terminating null) */
static size_t strcpySafe(char *dst, const char *src, size_t dstMax, int srcN) {
  if (srcN < 0)
    srcN = strlen(src);

  size_t cpyMax = std::min<size_t>(dstMax - 1, srcN);

  memcpy(dst, src, cpyMax);
  dst[cpyMax] = '\0';

  return cpyMax;
}

/* Attempt to locate an extension string in a filename.
 * Either a pointer into the input string pointing at the
 * extension, or null is returned */
static const char *findExt(const char *filename) {
  size_t len;

  for (len = strlen(filename); len > 0; --len) {
    if (filename[len] == '/')
      return 0;

    if (filename[len] == '.')
      return &filename[len + 1];
  }

  return 0;
}

static void initReadOps(PHYSFS_File *handle, SDL_RWops &ops, bool freeOnClose) {
  /* PhysFS passes each read to the kernel unless the handle has a
   * buffer, and the stb_vorbis of SDL_sound reads one byte at a time. */
  PHYSFS_setBuffer(handle, 16 * 1024);

  ops.size = SDL_RWopsSize;
  ops.seek = SDL_RWopsSeek;
  ops.read = SDL_RWopsRead;
  ops.write = SDL_RWopsWrite;

  if (freeOnClose)
    ops.close = SDL_RWopsCloseFree;
  else
    ops.close = SDL_RWopsClose;

  ops.type = SDL_RWOPS_PHYSFS;
  ops.hidden.unknown.data1 = handle;
}

static void strTolower(std::string &str) {
  for (size_t i = 0; i < str.size(); ++i)
    str[i] = tolower(static_cast<unsigned char>(str[i]));
}

const Uint32 SDL_RWOPS_PHYSFS = SDL_RWOPS_UNKNOWN + 10;

struct FileSystemPrivate {
  /* Maps: lower case full filepath,
   * To:   mixed case full filepath */
  BoostHash<std::string, std::string> pathCache;
  /* Maps: lower case directory path,
   * To:   list of lower case filenames */
  BoostHash<std::string, std::vector<std::string>> fileLists;
  /* Maps: lower case directory path,
   * To:   each mixed case path that PhysFS has for it. An archive can
   *       have "Data" and the game folder "data". */
  BoostHash<std::string, std::vector<std::string>> folderPaths;
  /* Maps: lower case directory path,
   * To:   the stamps of its folderPaths at their last live listing */
  BoostHash<std::string, std::string> listStamps;

  /* PhysFS gives the name of a folder once for each mount that has it */
  void addFolderPath(const std::string &lowerCase, const std::string &path) {
    std::vector<std::string> &paths = folderPaths[lowerCase];
    if (std::find(paths.begin(), paths.end(), path) == paths.end())
      paths.push_back(path);
  }

  /* This is for compatibility with games that take Windows'
   * case insensitivity for granted */
  bool havePathCache;
};

static void throwPhysfsError(const char *desc) {
  PHYSFS_ErrorCode ec = PHYSFS_getLastErrorCode();
  const char *englishStr;
    if (ec == 0) {
        // Sometimes on Windows PHYSFS_init can return null
        // but the error code never changes
        englishStr = "unknown error";
    } else {
        englishStr = PHYSFS_getErrorByCode(ec);
    }

  throw Exception(Exception::PHYSFSError, "%s: %s", desc, englishStr);
}

FileSystem::FileSystem(const char *argv0, bool allowSymlinks) {
  if (PHYSFS_init(argv0) == 0)
    throwPhysfsError("Error initializing PhysFS");

  /* One error (=return 0) turns the whole product to 0 */

  int er = 1;

  er *= PHYSFS_registerArchiver(&RGSS1_Archiver);
  er *= PHYSFS_registerArchiver(&RGSS2_Archiver);
  er *= PHYSFS_registerArchiver(&RGSS3_Archiver);

  if (er == 0)
    throwPhysfsError("Error registering PhysFS RGSS archiver");

  p = new FileSystemPrivate;
  p->havePathCache = false;

  if (allowSymlinks)
    PHYSFS_permitSymbolicLinks(1);
}

FileSystem::~FileSystem() {
  delete p;

  if (PHYSFS_deinit() == 0)
    Debug() << "PhyFS failed to deinit.";
}

void FileSystem::addPath(const char *path, const char *mountpoint, bool reload) {
  /* Try the normal mount first */
    p->listStamps.clear();
    int state = PHYSFS_mount(path, mountpoint, 1);
  if (!state) {
    /* If it didn't work, try mounting via a wrapped
     * SDL_RWops */
    PHYSFS_Io *io = createSDLRWIo(path);

    if (io)
      state = PHYSFS_mountIo(io, path, 0, 1);
  }
    if (!state) {
        PHYSFS_ErrorCode err = PHYSFS_getLastErrorCode();
        throw Exception(Exception::PHYSFSError, "Failed to mount %s (%s)", path, PHYSFS_getErrorByCode(err));
    }
    
    if (reload) reloadPathCache();
}

void FileSystem::removePath(const char *path, bool reload) {
    p->listStamps.clear();
    if (!PHYSFS_unmount(path)) {
        PHYSFS_ErrorCode err = PHYSFS_getLastErrorCode();
        throw Exception(Exception::PHYSFSError, "Failed to unmount %s (%s)", path, PHYSFS_getErrorByCode(err));
    }
    
    if (reload) reloadPathCache();
}

static PHYSFS_EnumerateCallbackResult
listEnumCB(void *d, const char *, const char *filename) {
  static_cast<std::vector<std::string> *>(d)->push_back(filename);
  return PHYSFS_ENUM_OK;
}

static std::string toLower(std::string str) {
  strTolower(str);
  return str;
}

/* Finds the folders on disk that PhysFS lists for `dir`. Returns false
 * when the names and types in `dir` do not depend on those folders and
 * the mounted archives alone. */
static bool
findDiskFolders(const char *dir,
                std::vector<std::pair<std::string, struct stat>> &folders) {
  bool complete = true;

  char **mounts = PHYSFS_getSearchPath();
  for (char **mount = mounts; *mount; ++mount) {
    const char *point = PHYSFS_getMountPoint(*mount);
    if (strcmp(point, "/") != 0) {
      if ((std::string(dir) + "/").compare(0, strlen(point), point) == 0)
        complete = false;
      continue;
    }

    std::string path = std::string(*mount) + "/" + dir;
    struct stat info;
    if (lstat(path.c_str(), &info) != 0)
      continue;
    /* PhysFS does not list a linked folder, but PHYSFS_stat looks in it. */
    if (S_ISLNK(info.st_mode))
      complete = false;
    else if (S_ISDIR(info.st_mode))
      folders.push_back(std::make_pair(path, info));
  }
  PHYSFS_freeList(mounts);

  return complete;
}

/* Finds the folders on disk that PhysFS lists for `dir`. Returns false
 * when a change in `dir` could leave their time stamps as they are. */
static bool
findStampedFolders(const char *dir,
                   std::vector<std::pair<std::string, struct stat>> &folders) {
#ifdef __APPLE__
  if (!findDiskFolders(dir, folders))
    return false;

  /* The root of an exFAT volume always has the same time, and other
   * folders there have steps of 10 ms. APFS has steps of 1 ns. */
  for (const auto &folder : folders)
    if (folder.second.st_ctimespec.tv_nsec % 10000000 == 0)
      return false;
  return true;
#else
  return false;
#endif
}

/* Two equal stamps mean that `dir` did not change between them. Returns
 * an empty string when a change could leave the stamp as it is. */
static std::string stampFolder(const char *dir) {
#ifdef __APPLE__
  std::vector<std::pair<std::string, struct stat>> folders;
  if (!findStampedFolders(dir, folders))
    return std::string();

  std::string stamp = std::string(dir) + '\n';
  for (const auto &folder : folders) {
    const struct stat &info = folder.second;
    const struct timespec &changed = info.st_ctimespec;

    /* The clock behind the stamp can have longer steps than the stamp, so
     * the next change could get the time of the last one. */
    if (time(NULL) - changed.tv_sec < 2)
      return std::string();

    stamp += folder.first + '\n' + std::to_string(info.st_dev) + ' ' +
             std::to_string(info.st_ino) + ' ' +
             std::to_string(changed.tv_sec) + ' ' +
             std::to_string(changed.tv_nsec) + '\n';
  }
  return stamp;
#else
  return std::string();
#endif
}

/* PHYSFS_stat makes two system calls for each file on disk, and readdir
 * gives the type of a file for free. The result counts, for each lower
 * case name in `names`, the mounts that do not list it as a regular file
 * on disk. At 0, PHYSFS_stat cannot find a folder. A name that is not in
 * the result needs PHYSFS_stat too. `names` is what PhysFS lists in
 * `dir`, with one entry for each mount that has the name. */
static std::unordered_map<std::string, int>
countUnsureTypes(const char *dir, const std::vector<std::string> &names) {
  std::unordered_map<std::string, int> unsure;

#ifdef DT_REG
  /* PhysFS skips linked folders when links are not allowed, and opendir
   * does not. */
  std::vector<std::pair<std::string, struct stat>> folders;
  if (!PHYSFS_symbolicLinksPermitted() || !findDiskFolders(dir, folders) ||
      folders.empty())
    return unsure;

  for (const std::string &name : names)
    ++unsure[toLower(name)];

  bool allFiles = true, allAscii = true;
  for (const auto &folder : folders) {
    DIR *listing = opendir(folder.first.c_str());
    if (!listing)
      continue;
    while (struct dirent *entry = readdir(listing)) {
      if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
        continue;
      allAscii = allAscii && isAscii(entry->d_name);
      if (entry->d_type != DT_REG) {
        allFiles = false;
        continue;
      }
      auto found = unsure.find(toLower(entry->d_name));
      if (found != unsure.end())
        --found->second;
    }
    closedir(listing);
  }

  /* A volume that ignores case finds the folder "É" of one mount for the
   * file "é" of another, and toLower only folds ASCII. */
  if (folders.size() > 1 && !allFiles && !allAscii)
    unsure.clear();
#endif

  return unsure;
}

/* Lists `dir`. The second value of an entry is true for a name that is
 * surely not a folder. Returns false when PhysFS did not list it all. */
static bool listFolder(const char *dir,
                       std::vector<std::pair<std::string, bool>> &entries) {
  std::vector<std::string> names;
  std::unordered_map<std::string, int> unsure;
  bool listed = PHYSFS_enumerate(dir, listEnumCB, &names) != 0;
  /* After an error, `names` does not have the entries of the mounts that
   * follow, and a count that includes them would be too low. */
  if (listed)
    unsure = countUnsureTypes(dir, names);

  for (const std::string &name : names) {
    auto found = unsure.find(toLower(name));
    entries.push_back(
        std::make_pair(name, found != unsure.end() && found->second == 0));
  }
  return listed;
}

struct CacheEnumData {
  FileSystemPrivate *p;
  std::stack<std::vector<std::string> *> fileLists;
  NFCConverter nfc;

  CacheEnumData(FileSystemPrivate *p) : p(p) {}
};

static void cacheFolder(CacheEnumData &data, const char *dir);

static void cacheEntry(CacheEnumData &data, const char *origdir,
                       const char *fname, bool isFile) {
  if (shState && shState->rtData().rqTerm)
    throw Exception(Exception::MKXPError, "Game close requested. Aborting path cache enumeration.");

  char fullPath[512];
  char originalPath[512];

  if (!*origdir)
    snprintf(fullPath, sizeof(fullPath), "%s", fname);
  else
    snprintf(fullPath, sizeof(fullPath), "%s/%s", origdir, fname);

  strcpySafe(originalPath, fullPath, sizeof(originalPath), -1);

  /* Deal with OSX' weird UTF-8 standards */
  data.nfc.toNFC(fullPath);

  std::string mixedCase(fullPath);
  std::string lowerCase = mixedCase;
  strTolower(lowerCase);

  PHYSFS_Stat stat;
  if (isFile)
    stat.filetype = PHYSFS_FILETYPE_REGULAR;
  else
    PHYSFS_stat(originalPath, &stat);

  if (stat.filetype == PHYSFS_FILETYPE_DIRECTORY) {
    /* Create a new list for this directory */
    std::vector<std::string> &list = data.p->fileLists[lowerCase];

    data.p->addFolderPath(lowerCase, originalPath);

    /* Iterate over its contents */
    data.fileLists.push(&list);
    cacheFolder(data, originalPath);
    data.fileLists.pop();
  } else {
    /* Get the file list for the directory we're currently
     * traversing and append this filename to it */
    std::vector<std::string> &list = *data.fileLists.top();

    char filename[512];
    strcpySafe(filename, fname, sizeof(filename), -1);
    data.nfc.toNFC(filename);

    std::string lowerFilename(filename);
    strTolower(lowerFilename);
    list.push_back(lowerFilename);

    /* Add the lower -> mixed mapping of the file's full path */
    data.p->pathCache.insert(lowerCase, originalPath);
  }
}

static void cacheFolder(CacheEnumData &data, const char *dir) {
  std::vector<std::pair<std::string, bool>> entries;
  listFolder(dir, entries);
  for (const auto &entry : entries)
    cacheEntry(data, dir, entry.first.c_str(), entry.second);
}

void FileSystem::createPathCache() {
  Debug() << "Loading path cache...";

  CacheEnumData data(p);
  data.fileLists.push(&p->fileLists[""]);
  p->addFolderPath("", "");
  cacheFolder(data, "");

  p->havePathCache = true;

  Debug() << "Path cache completed.";
}

void FileSystem::reloadPathCache() {
    if (!p->havePathCache) return;

    p->fileLists.clear();
    p->pathCache.clear();
    p->folderPaths.clear();
    p->listStamps.clear();
    createPathCache();
}

/* Rebuilds the cached listing of a single directory from a live
 * PhysFS enumeration. Used by openRead's stale-cache fallback: games
 * that write new files at runtime (e.g. Pokemon fangames downloading
 * battler spritesheets on first encounter) create entries the
 * boot-time path cache has never seen, so a cached lookup misses even
 * though the file exists. Non-recursive on purpose: a fileLists entry
 * only ever holds the files of its own directory. */
struct DirRefreshEnumData {
  FileSystemPrivate *p;
  std::vector<std::string> *list;
  /* Path-cache key of the directory being refreshed (NFC, lowercase).
   * Keys are rebuilt from this rather than from the on-disk dirpath so
   * they land exactly where openReadEnumCB's translation looks. */
  std::string lowerDir;
  NFCConverter nfc;

  DirRefreshEnumData(FileSystemPrivate *p, std::vector<std::string> *list,
                     const char *lowerDir)
      : p(p), list(list), lowerDir(lowerDir) {}
};

static void refreshEntry(DirRefreshEnumData &data, const char *origdir,
                         const char *fname, bool isFile) {
  char originalPath[512];

  if (!*origdir)
    snprintf(originalPath, sizeof(originalPath), "%s", fname);
  else
    snprintf(originalPath, sizeof(originalPath), "%s/%s", origdir, fname);

  char filename[512];
  strcpySafe(filename, fname, sizeof(filename), -1);
  data.nfc.toNFC(filename);

  std::string lowerFilename(filename);
  strTolower(lowerFilename);

  std::string lowerFull = data.lowerDir.empty()
      ? lowerFilename
      : data.lowerDir + "/" + lowerFilename;

  if (!isFile) {
    PHYSFS_Stat stat;
    PHYSFS_stat(originalPath, &stat);

    if (stat.filetype == PHYSFS_FILETYPE_DIRECTORY) {
      data.p->addFolderPath(lowerFull, originalPath);
      return;
    }
  }

  data.list->push_back(lowerFilename);
  data.p->pathCache.insert(lowerFull, originalPath);
}

static bool hasStamps(const std::vector<std::string> &paths) {
  for (const std::string &path : paths) {
    std::vector<std::pair<std::string, struct stat>> folders;
    if (!findStampedFolders(path.c_str(), folders))
      return false;
  }
  return true;
}

/* A disk that ignores case finds a folder under each spelling. Returns
 * true when `paths` already have all the folders on disk of `path`. */
static bool hasSameFolders(const std::vector<std::string> &paths,
                           const std::string &path) {
  std::vector<std::pair<std::string, struct stat>> folders, known;
  if (!findDiskFolders(path.c_str(), folders) || folders.empty())
    return false;
  for (const std::string &other : paths)
    findDiskFolders(other.c_str(), known);

  for (const auto &folder : folders) {
    bool found = false;
    for (const auto &other : known)
      found = found || (folder.second.st_dev == other.second.st_dev &&
                        folder.second.st_ino == other.second.st_ino);
    if (!found)
      return false;
  }
  return true;
}

/* Lists `dir` again, and first the folders above it, which can have a new
 * folder with that name. `dir` is a path-cache key, and `odir` has the
 * letter case of the caller. A folder that did not change since its last
 * listing has nothing new, and a large one takes a few frames to list, so
 * it is not listed again. Returns the files, or nothing without a listing. */
static std::vector<std::string> refreshFolder(FileSystemPrivate *p,
                                              const std::string &dir,
                                              const std::string &odir) {
  /* PhysFS does not list the folders in an unreadable one, and a file in
   * one mount can hide a folder with its name in another. */
  if (PHYSFS_exists(odir.c_str()) && !hasSameFolders(p->folderPaths[dir], odir))
    p->addFolderPath(dir, odir);

  if (!dir.empty()) {
    size_t slash = dir.rfind('/');
    size_t length = slash == std::string::npos ? 0 : slash;
    std::string parent = dir.substr(0, length);
    /* Without stamps, each missing file would list the parent again, so
     * only an unknown folder is worth that. */
    if (p->folderPaths[dir].empty() || hasStamps(p->folderPaths[parent]))
      refreshFolder(p, parent, odir.substr(0, length));
  }

  /* From before the listing, so a change during it counts as new. */
  const std::vector<std::string> &paths = p->folderPaths[dir];
  std::string stamp;
  for (const std::string &path : paths) {
    std::string part = stampFolder(path.c_str());
    if (part.empty()) {
      stamp.clear();
      break;
    }
    stamp += part;
  }

  std::vector<std::string> fresh;
  if (!stamp.empty() && p->listStamps[dir] == stamp)
    return fresh;

  DirRefreshEnumData refresh(p, &fresh, dir.c_str());
  bool listed = true;
  for (const std::string &path : paths) {
    std::vector<std::pair<std::string, bool>> entries;
    listed = listFolder(path.c_str(), entries) && listed;
    for (const auto &entry : entries)
      refreshEntry(refresh, path.c_str(), entry.first.c_str(), entry.second);
  }

  /* One of the paths can be unreadable. The cached list has more. */
  p->listStamps[dir] = listed ? stamp : std::string();
  if (listed)
    p->fileLists[dir] = fresh;
  return fresh;
}

struct FontSetsCBData {
  FileSystemPrivate *p;
  SharedFontState *sfs;
};

static PHYSFS_EnumerateCallbackResult fontSetEnumCB(void *data, const char *dir,
                                                    const char *fname) {
  FontSetsCBData *d = static_cast<FontSetsCBData *>(data);

  /* Only consider filenames with font extensions */
  const char *ext = findExt(fname);

  if (!ext)
    return PHYSFS_ENUM_OK;

  char lowExt[8];
  size_t i;

  for (i = 0; i < sizeof(lowExt) - 1 && ext[i]; ++i)
    lowExt[i] = tolower(ext[i]);
  lowExt[i] = '\0';

  if (strcmp(lowExt, "ttf") && strcmp(lowExt, "otf"))
    return PHYSFS_ENUM_OK;

  char filename[512];
  snprintf(filename, sizeof(filename), "%s/%s", dir, fname);

  PHYSFS_File *handle = PHYSFS_openRead(filename);

  if (!handle)
    return PHYSFS_ENUM_ERROR;

  SDL_RWops ops;
  initReadOps(handle, ops, false);

  d->sfs->initFontSetCB(ops, filename);

  SDL_RWclose(&ops);

  return PHYSFS_ENUM_OK;
}

/* Basically just a case-insensitive search
 * for the folder "Fonts"... */
static PHYSFS_EnumerateCallbackResult
findFontsFolderCB(void *data, const char *, const char *fname) {
  size_t i = 0;
  char buffer[512];
  const char *s = fname;

  while (*s && i < sizeof(buffer))
    buffer[i++] = tolower(*s++);

  buffer[i] = '\0';

  if (strcmp(buffer, "fonts") == 0)
    PHYSFS_enumerate(fname, fontSetEnumCB, data);

  return PHYSFS_ENUM_OK;
}

void FileSystem::initFontSets(SharedFontState &sfs) {
  FontSetsCBData d = {p, &sfs};

  PHYSFS_enumerate("", findFontsFolderCB, &d);
}

struct OpenReadEnumData {
  FileSystem::OpenHandler &handler;
  SDL_RWops ops;

  /* The filename (without directory) we're looking for */
  const char *filename;
  size_t filenameN;

  /* Optional hash to translate full filepaths
   * (used with path cache) */
  BoostHash<std::string, std::string> *pathTrans;

  /* Number of files we've attempted to read and parse */
  size_t matchCount;
  bool stopSearching;

  /* In case of a PhysFS error, save it here so it
   * doesn't get changed before we get back into our code */
  const char *physfsError;

  OpenReadEnumData(FileSystem::OpenHandler &handler, const char *filename,
                   size_t filenameN,
                   BoostHash<std::string, std::string> *pathTrans)
      : handler(handler), filename(filename), filenameN(filenameN),
        pathTrans(pathTrans), matchCount(0), stopSearching(false),
        physfsError(0) {}
};

/* `key` is `filename` in NFC, the form that `data.filename` has. */
static PHYSFS_EnumerateCallbackResult
openReadEnumCB(OpenReadEnumData &data, const char *dirpath,
               const char *filename, const char *key) {
  char buffer[512];
  const char *fullPath;

  if (data.stopSearching)
    return PHYSFS_ENUM_STOP;

  /* If there's not even a partial match, continue searching */
  if (strncasecmp(key, data.filename, data.filenameN) != 0)
    return PHYSFS_ENUM_OK;

  if (!*dirpath) {
    fullPath = filename;
  } else {
    snprintf(buffer, sizeof(buffer), "%s/%s", dirpath, filename);
    fullPath = buffer;
  }

  char last = key[data.filenameN];
  /* If fname matches up to a following '.' (meaning the rest is part
   * of the extension), or up to a following '\0' (full match), we've
   * found our file */
  if (last != '.' && last != '\0')
    return PHYSFS_ENUM_OK;

  /* If the path cache is active, translate from lower case
   * to mixed case path */
  if (data.pathTrans)
    fullPath = (*data.pathTrans)[fullPath].c_str();

  /* Without the path cache, the listing has folders too. PhysFS opens a
   * folder on disk as a file, and the image loader then fails it with
   * SDLError, which a game's `rescue` does not catch. A game loads
   * "Graphics/Characters/" for an event with no sprite. */
  PHYSFS_Stat stat;
  if (PHYSFS_stat(fullPath, &stat) &&
      stat.filetype == PHYSFS_FILETYPE_DIRECTORY)
    return PHYSFS_ENUM_OK;

  PHYSFS_File *phys = PHYSFS_openRead(fullPath);

  if (!phys) {
    /* The game can delete a file that the cache still has. */
    PHYSFS_ErrorCode error = PHYSFS_getLastErrorCode();
    if (data.pathTrans && error == PHYSFS_ERR_NOT_FOUND)
      return PHYSFS_ENUM_OK;

    /* Failing to open this file here means there must
     * be a deeper rooted problem somewhere within PhysFS.
     * Just abort alltogether. */
    data.stopSearching = true;
    data.physfsError = PHYSFS_getErrorByCode(error);

    return PHYSFS_ENUM_ERROR;
  }
  initReadOps(phys, data.ops, false);

  const char *ext = findExt(filename);

  if (data.handler.tryRead(data.ops, ext))
    data.stopSearching = true;

  ++data.matchCount;
  return PHYSFS_ENUM_OK;
}

/* Windows lists a folder in name order, so a game that asks for "x"
 * always got "x.png" before "x.xcf". readdir order on iOS is arbitrary,
 * and SDL_image also decodes XCF (as an empty image, for a game's
 * tileset), so try the candidates in name order too. */
static void openReadInOrder(OpenReadEnumData &data, const char *dir,
                            const std::vector<std::string> &fileList,
                            NFCConverter &nfc) {
  /* Each match, as {NFC name, name on disk}. The path cache lists its
   * names in NFC already. */
  std::vector<std::pair<std::string, const char *>> names;
  for (size_t i = 0; i < fileList.size(); ++i) {
    std::string key = data.pathTrans ? fileList[i] : nfc.toNFC(fileList[i]);
    if (strncasecmp(key.c_str(), data.filename, data.filenameN) == 0)
      names.push_back(std::make_pair(key, fileList[i].c_str()));
  }

  /* Without the path cache, "Twin.png" and "twin.png" can both match.
   * The name in the case the game asked for goes first. */
  const char *want = data.filename;
  const size_t wantN = data.filenameN;
  std::stable_sort(names.begin(), names.end(),
                   [want, wantN](const std::pair<std::string, const char *> &x,
                                 const std::pair<std::string, const char *> &y) {
                     const char *a = x.first.c_str();
                     const char *b = y.first.c_str();
                     int c = strcasecmp(a, b);
                     if (c != 0)
                       return c < 0;
                     bool aExact = strncmp(a, want, wantN) == 0;
                     bool bExact = strncmp(b, want, wantN) == 0;
                     if (aExact != bExact)
                       return aExact;
                     return strcmp(a, b) < 0;
                   });

  for (size_t i = 0; i < names.size() && !data.stopSearching; ++i)
    openReadEnumCB(data, dir, names[i].second, names[i].first.c_str());
}

/* PhysFS finds archive entries, and files on an iOS device, only by
 * exact case. Windows games often ask for another case: a game's
 * Game.rgssad holds "Data/map150.rxdata" and the game loads
 * "Data/Map150.rxdata". Without the path cache, match each part
 * of the path against a live listing of its folder. "Data" and "data"
 * can both exist, so each match is tried, the exact case first.
 * `path` is in NFC. `visit` gets each full path that exists and stops
 * the walk when it returns true. */
static bool liveCaseWalk(const std::string &path, size_t start,
                         const std::string &prefix, NFCConverter &nfc,
                         const std::function<bool(const std::string &)> &visit) {
  size_t slash = path.find('/', start);
  std::string part = path.substr(
      start, slash == std::string::npos ? std::string::npos : slash - start);

  std::vector<std::string> names;
  PHYSFS_enumerate(prefix.c_str(), listEnumCB, &names);

  std::vector<std::string> keys;
  for (size_t i = 0; i < names.size(); ++i)
    keys.push_back(nfc.toNFC(names[i]));

  std::vector<const std::string *> matches;
  for (size_t i = 0; i < names.size(); ++i)
    if (keys[i] == part)
      matches.push_back(&names[i]);
  for (size_t i = 0; i < names.size(); ++i)
    if (keys[i] != part && strcasecmp(keys[i].c_str(), part.c_str()) == 0)
      matches.push_back(&names[i]);

  for (size_t i = 0; i < matches.size(); ++i) {
    std::string full = prefix.empty() ? *matches[i] : prefix + '/' + *matches[i];
    if (slash == std::string::npos ? visit(full)
                                   : liveCaseWalk(path, slash + 1, full, nfc,
                                                  visit))
      return true;
  }
  return false;
}

void FileSystem::openRead(OpenHandler &handler, const char *filename) {
  std::string filename_nm = normalize(filename, false, false);
  char buffer[512];
  size_t len = strcpySafe(buffer, filename_nm.c_str(), sizeof(buffer), -1);
  char *delim;

  NFCConverter nfc;
  nfc.toNFC(buffer);
  len = strlen(buffer);

  if (p->havePathCache)
    for (size_t i = 0; i < len; ++i)
      buffer[i] = tolower(static_cast<unsigned char>(buffer[i]));

  /* Find the deliminator separating directory and file name */
  for (delim = buffer + len; delim > buffer; --delim)
    if (*delim == '/')
      break;

  const bool root = (delim == buffer);

  const char *file = buffer;
  const char *dir = "";

  if (!root) {
    /* Cut the buffer in half so we can use it
     * for both filename and directory path */
    *delim = '\0';
    file = delim + 1;
    dir = buffer;
  }
  OpenReadEnumData data(handler, file, len + buffer - delim - !root,
                        p->havePathCache ? &p->pathCache : 0);

  if (p->havePathCache) {
    /* Get the list of files contained in this directory
     * and manually iterate over them */
    openReadInOrder(data, dir, p->fileLists[dir], nfc);
  } else {
    std::vector<std::string> fileList;
    PHYSFS_enumerate(dir, listEnumCB, &fileList);
    openReadInOrder(data, dir, fileList, nfc);

    if (*dir && !data.stopSearching)
      liveCaseWalk(dir, 0, "", nfc, [&](const std::string &liveDir) {
        if (liveDir == dir)
          return false;
        std::vector<std::string> liveList;
        PHYSFS_enumerate(liveDir.c_str(), listEnumCB, &liveList);
        openReadInOrder(data, liveDir.c_str(), liveList, nfc);
        return data.stopSearching;
      });
  }

  if (data.physfsError)
    throw Exception(Exception::PHYSFSError, "PhysFS: %s", data.physfsError);

  /* Stale-path-cache fallback: the cache is built once at boot, so
   * files written afterwards (runtime-downloaded sprites etc.) miss
   * even though PhysFS can see them. Refresh just this directory's
   * cached listing from a live enumeration and retry, so the caller
   * pays one readdir on a miss instead of a full-tree reload. A cached
   * file with the same name and another extension can match and fail to
   * read, so a miss is any search in which no handler took a file. */
  if (p->havePathCache && !data.stopSearching) {
    std::string odir = nfc.toNFC(filename_nm).substr(0, strlen(dir));
    std::vector<std::string> fresh = refreshFolder(p, dir, odir);
    openReadInOrder(data, dir, fresh, nfc);

    if (data.physfsError)
      throw Exception(Exception::PHYSFSError, "PhysFS: %s", data.physfsError);
  }

  if (data.matchCount == 0)
    throw Exception(Exception::NoFileError, "%s", filename);
}

void FileSystem::openReadRaw(SDL_RWops &ops, const char *filename,
                             bool freeOnClose) {

  /* Try the exact-case query first. This preserves the previous
   * behaviour for the overwhelming majority of calls (where the
   * caller's filename case matches the archive / filesystem entry
   * exactly) and also preserves disambiguation for the rare case
   * of two archive entries differing only in case: the
   * exact-match handle is what `PHYSFS_openRead` returns directly
   * from the archive's entry hash, so a caller that wrote
   * `Data/Readme.txt` still gets `Data/Readme.txt` even if
   * `Data/README.txt` also exists. */
  std::string normalized = normalize(filename, 0, 0);
  PHYSFS_File *handle = PHYSFS_openRead(normalized.c_str());

  /* If the exact case missed, fall back to a case-insensitive
   * lookup. `desensitize` returns the entry in its stored case, from
   * the path cache or, with the cache off, from live folder listings;
   * otherwise it returns its input unchanged, in
   * which case the second PHYSFS_openRead simply repeats the
   * first miss and we throw the same ENOENT the caller would have
   * seen without this fix. No behavioural regression for games
   * whose files resolve on the exact case.
   *
   * Concrete motivation: Pokemon Insurgence's `Game.rgssad`
   * contains `Data/map003.rxdata` (lowercase m, 8, 10, ...) while
   * the game's Ruby scripts request `Data/Map003.rxdata`. On
   * Windows the call would hit because NTFS is case-insensitive.
   * On iOS / case-sensitive hosts and through PhysFS's exact
   * hashing, the exact match fails and we take this fallback. */
  if (!handle) {
    const char *resolved = desensitize(normalized.c_str());
    if (resolved != normalized.c_str())
      handle = PHYSFS_openRead(resolved);
  }

  if (!handle)
    throw Exception(Exception::NoFileError, "%s", filename);

  initReadOps(handle, ops, freeOnClose);
    return;
}

namespace {

bool isAbsolutePath(const char *path) {
  if (!path || !path[0])
    return false;
  if (path[0] == '/')
    return true;
  return path[1] == ':';
}

} // namespace

namespace filesystemImpl {

std::string collapseRelativePath(const char *path) {
  if (!path || !path[0])
    return std::string();

  std::string normalized;
  normalized.reserve(strlen(path));
  for (const char *p = path; *p; ++p)
    normalized += (*p == '\\') ? '/' : *p;

  std::vector<std::string> stack;
  size_t i = 0;
  const size_t n = normalized.size();
  while (i < n) {
    while (i < n && normalized[i] == '/')
      ++i;
    if (i >= n)
      break;

    size_t j = i;
    while (j < n && normalized[j] != '/')
      ++j;

    const std::string part = normalized.substr(i, j - i);
    i = j;

    if (part == ".")
      continue;

    if (part == "..") {
      if (!stack.empty() && stack.back() != "..")
        stack.pop_back();
      else
        stack.push_back(part);
      continue;
    }

    stack.push_back(part);
  }

  if (stack.empty())
    return ".";

  std::string result = stack.front();
  for (size_t k = 1; k < stack.size(); ++k) {
    result += '/';
    result += stack[k];
  }
  return result;
}

} // namespace filesystemImpl

std::string FileSystem::normalize(const char *pathname, bool preferred,
                            bool absolute) {
  if (!pathname || !pathname[0])
    return std::string();

  if (!absolute && !isAbsolutePath(pathname))
    return filesystemImpl::collapseRelativePath(pathname);

  return filesystemImpl::normalizePath(pathname, preferred, absolute);
}

// PhysFS reads an empty path as the root of the game folder.
bool FileSystem::exists(const char *filename) {
  std::string normalized = normalize(filename, false, false);
  if (normalized.empty())
    return false;

  if (PHYSFS_exists(normalized.c_str()))
    return true;

  const char *resolved = desensitize(normalized.c_str());
  if (resolved != normalized.c_str())
    return PHYSFS_exists(resolved) != 0;

  return false;
}

bool FileSystem::directoryExists(const char *filename) {
  std::string normalized = normalize(filename, false, false);
  if (normalized.empty())
    return false;

  PHYSFS_Stat stat;

  if (PHYSFS_stat(normalized.c_str(), &stat) &&
      stat.filetype == PHYSFS_FILETYPE_DIRECTORY)
    return true;

  const char *resolved = desensitize(normalized.c_str());
  if (resolved != normalized.c_str() && PHYSFS_stat(resolved, &stat) &&
      stat.filetype == PHYSFS_FILETYPE_DIRECTORY)
    return true;

  return false;
}

std::string FileSystem::resolvePath(const char *filename) {
  std::string normalized = normalize(filename, false, false);

  if (PHYSFS_exists(normalized.c_str()))
    return normalized;

  const char *resolved = desensitize(normalized.c_str());
  if (resolved != normalized.c_str() && PHYSFS_exists(resolved))
    return resolved;

  return std::string();
}

std::string FileSystem::resolvePathOrParent(const char *filename) {
  std::string resolved = resolvePath(filename);
  if (!resolved.empty())
    return resolved;

  std::string normalized = normalize(filename, false, false);
  std::string::size_type slash = normalized.find_last_of('/');
  if (slash == std::string::npos)
    return std::string();

  std::string parent = normalized.substr(0, slash);
  if (parent.empty() || parent == ".")
    return std::string();

  std::string resolvedParent = resolvePath(parent.c_str());
  if (resolvedParent.empty())
    return std::string();

  std::string base = normalized.substr(slash + 1);
  if (base.empty())
    return resolvedParent;

  if (!resolvedParent.empty() && resolvedParent.back() != '/')
    resolvedParent += '/';
  resolvedParent += base;
  return resolvedParent;
}

std::string FileSystem::resolveFeaturePath(const char *filename) {
  std::string feature = normalize(filename, false, false);
  if (feature.empty())
    return std::string();

  std::string resolved = resolvePath(feature.c_str());
  if (!resolved.empty())
    return resolved;

  if (findExt(feature.c_str()))
    return std::string();

  static const char *suffixes[] = {".rb", ".so"};
  for (size_t i = 0; i < ARRAY_SIZE(suffixes); ++i) {
    std::string candidate = feature + suffixes[i];
    resolved = resolvePath(candidate.c_str());
    if (!resolved.empty())
      return resolved;
  }

  return std::string();
}

const char *FileSystem::desensitize(const char *filename) {
  NFCConverter nfc;
  std::string fn_nfc = nfc.toNFC(filename);
  std::string fn_lower(fn_nfc);
  strTolower(fn_lower);
  if (p->havePathCache) {
    if (p->pathCache.contains(fn_lower))
      return p->pathCache[fn_lower].c_str();
    return filename;
  }

  if (PHYSFS_exists(filename))
    return filename;

  static thread_local std::string live;
  if (liveCaseWalk(fn_nfc, 0, "", nfc, [](const std::string &found) {
        live = found;
        return true;
      }))
    return live.c_str();
  return filename;
}
