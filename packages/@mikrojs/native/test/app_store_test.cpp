#include <cerrno>
#include <cstdio>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

#include <mikrojs/app_store.h>

#include <doctest.h>

#include "temp_dir.h"

/* Helper: create a temporary directory and return its path */
static std::string make_temp_dir() {
    return mik_test_temp_dir("mik_app_store_test");
}

/* Helper: create a directory (and ignore if it exists) */
static void make_dir(const std::string& path) {
    (void)mik__mkdirs(path.c_str());
}

/* Helper: write a string to a file */
static void write_file(const std::string& path, const char* content) {
    FILE* f = fopen(path.c_str(), "w");
    fputs(content, f);
    fclose(f);
}

/* Helper: read a file into a string, or "" if it can't be opened */
static std::string read_file(const std::string& path) {
    FILE* f = fopen(path.c_str(), "r");
    if (!f) return "";
    std::string out;
    char buf[256];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
    }
    fclose(f);
    return out;
}

/* Helper: true if a path exists */
static bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

TEST_CASE("mik__app_commit promotes the staged app and removes temp/old" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    make_dir(base + MIK_APP_DIR);
    write_file(base + MIK_APP_DIR "/old.txt", "v1");
    make_dir(base + MIK_STAGING_DIR);
    write_file(base + MIK_STAGING_DIR "/new.txt", "v2");

    CHECK_EQ(MIK_APP_COMMIT_OK, mik__app_commit(base.c_str(), false));

    CHECK_EQ(std::string("v2"), read_file(base + MIK_APP_DIR "/new.txt"));
    CHECK_FALSE(exists(base + MIK_APP_DIR "/old.txt"));
    CHECK_FALSE(exists(base + MIK_STAGING_DIR));
    CHECK_FALSE(exists(base + MIK_ROLLBACK_DIR));
}

TEST_CASE("mik__app_recover restores after an interrupted swap" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    make_dir(base + MIK_ROLLBACK_DIR);
    write_file(base + MIK_ROLLBACK_DIR "/keep.txt", "v1");

    mik__app_recover(base.c_str());

    CHECK_EQ(std::string("v1"), read_file(base + MIK_APP_DIR "/keep.txt"));
    CHECK_FALSE(exists(base + MIK_ROLLBACK_DIR));
}

TEST_CASE("mik__app_recover cleans up a leftover old dir when app is present" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    make_dir(base + MIK_APP_DIR);
    write_file(base + MIK_APP_DIR "/keep.txt", "live");
    make_dir(base + MIK_ROLLBACK_DIR);
    write_file(base + MIK_ROLLBACK_DIR "/stale.txt", "stale");

    mik__app_recover(base.c_str());

    CHECK_EQ(std::string("live"), read_file(base + MIK_APP_DIR "/keep.txt"));
    CHECK_FALSE(exists(base + MIK_ROLLBACK_DIR));
}

TEST_CASE("mik__app_commit with no staged app is a no-op" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    make_dir(base + MIK_APP_DIR);
    write_file(base + MIK_APP_DIR "/keep.txt", "v1");

    CHECK_EQ(MIK_APP_COMMIT_OK, mik__app_commit(base.c_str(), false));

    CHECK_EQ(std::string("v1"), read_file(base + MIK_APP_DIR "/keep.txt"));
}

/* A regular file at the rollback dir blocks the stash rename (POSIX: renaming a
 * directory onto a file fails with ENOTDIR) without needing directory
 * permissions, which a root test runner would ignore. */
TEST_CASE("mik__app_commit reports STASH_FAILED and leaves the live app" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    make_dir(base + MIK_APP_DIR);
    write_file(base + MIK_APP_DIR "/live.txt", "v1");
    make_dir(base + MIK_STAGING_DIR);
    write_file(base + MIK_STAGING_DIR "/new.txt", "v2");
    write_file(base + MIK_ROLLBACK_DIR, "not a directory");

    CHECK_EQ(MIK_APP_COMMIT_STASH_FAILED, mik__app_commit(base.c_str(), false));

    CHECK_EQ(std::string("v1"), read_file(base + MIK_APP_DIR "/live.txt"));
    CHECK_FALSE(exists(base + MIK_APP_DIR "/new.txt"));
    CHECK(exists(base + MIK_STAGING_DIR "/new.txt"));

    unlink((base + MIK_ROLLBACK_DIR).c_str());
}

/* With `erased` there is no stash step, so a regular file sitting at the live
 * app path makes the swap rename itself fail. */
TEST_CASE("mik__app_commit reports SWAP_FAILED when the swap rename fails" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    write_file(base + MIK_APP_DIR, "not a directory");
    make_dir(base + MIK_STAGING_DIR);
    write_file(base + MIK_STAGING_DIR "/new.txt", "v2");

    CHECK_EQ(MIK_APP_COMMIT_SWAP_FAILED, mik__app_commit(base.c_str(), true));

    CHECK_EQ(std::string("not a directory"), read_file(base + MIK_APP_DIR));
    CHECK(exists(base + MIK_STAGING_DIR "/new.txt"));
}

TEST_CASE("mik__app_commit rolls back the stashed app when the swap fails" *
          doctest::test_suite("app_store")) {
    if (geteuid() == 0) {
        MESSAGE("running as root: chmod cannot block the swap rename, skipping");
        return;
    }
    auto base = make_temp_dir();
    make_dir(base + MIK_APP_DIR);
    write_file(base + MIK_APP_DIR "/live.txt", "v1");
    make_dir(base + MIK_STAGING_DIR);
    write_file(base + MIK_STAGING_DIR "/new.txt", "v2");
    /* Moving a directory to another parent rewrites its "..", which needs write
     * access to it: the stash rename succeeds, the swap rename fails. */
    chmod((base + MIK_STAGING_DIR).c_str(), 0555);

    CHECK_EQ(MIK_APP_COMMIT_SWAP_FAILED, mik__app_commit(base.c_str(), false));

    chmod((base + MIK_STAGING_DIR).c_str(), 0755);
    CHECK_EQ(std::string("v1"), read_file(base + MIK_APP_DIR "/live.txt"));
    CHECK_FALSE(exists(base + MIK_ROLLBACK_DIR));
}

TEST_CASE("mik__app_recover covers every leftover-state combination" *
          doctest::test_suite("app_store")) {
    /* stale tmp only */
    {
        auto base = make_temp_dir();
        make_dir(base + MIK_APP_DIR);
        write_file(base + MIK_APP_DIR "/live.txt", "v1");
        make_dir(base + MIK_STAGING_DIR);
        write_file(base + MIK_STAGING_DIR "/half.txt", "partial");
        mik__app_recover(base.c_str());
        CHECK_EQ(std::string("v1"), read_file(base + MIK_APP_DIR "/live.txt"));
        CHECK_FALSE(exists(base + MIK_STAGING_DIR));
    }
    /* everything present: keep app, drop old and tmp */
    {
        auto base = make_temp_dir();
        make_dir(base + MIK_APP_DIR);
        write_file(base + MIK_APP_DIR "/live.txt", "v2");
        make_dir(base + MIK_ROLLBACK_DIR);
        write_file(base + MIK_ROLLBACK_DIR "/live.txt", "v1");
        make_dir(base + MIK_STAGING_DIR);
        mik__app_recover(base.c_str());
        CHECK_EQ(std::string("v2"), read_file(base + MIK_APP_DIR "/live.txt"));
        CHECK_FALSE(exists(base + MIK_ROLLBACK_DIR));
        CHECK_FALSE(exists(base + MIK_STAGING_DIR));
    }
    /* nothing present: recovery is a no-op */
    {
        auto base = make_temp_dir();
        mik__app_recover(base.c_str());
        CHECK_FALSE(exists(base + MIK_APP_DIR));
    }
}

TEST_CASE("recursive delete respects the depth cap and skips overlong names" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    make_dir(base + MIK_APP_DIR);
    write_file(base + MIK_APP_DIR "/live.txt", "keep");

    /* A rollback dir nested deeper than kMaxDepth (32): the walk must stop at
     * the cap without recursing forever; leftovers past the cap are fine. */
    std::string deep = base + MIK_ROLLBACK_DIR;
    make_dir(deep);
    for (int i = 0; i < 40; i++) {
        deep += "/d";
        make_dir(deep);
    }
    /* a child whose joined path would overflow the internal buffer gets
     * skipped rather than deleted under a truncated (wrong) path */
    std::string wide = base + MIK_STAGING_DIR;
    make_dir(wide);
    std::string long_name(200, 'x');
    for (int i = 0; i < 3; i++) {
        wide += "/" + long_name;
        make_dir(wide);
    }

    mik__app_recover(base.c_str());
    CHECK_EQ(std::string("keep"), read_file(base + MIK_APP_DIR "/live.txt"));
    /* no assertion on full removal: the guards deliberately leave the
     * unreachable tails in place instead of misbehaving */
}

TEST_CASE("mik__rmdir_recursive removes a tree and reports it gone" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    std::string tmp = base + MIK_STAGING_DIR;
    CHECK(mik__mkdirs((tmp + MIK_APP_DIR "/node_modules/@repo/uptime").c_str()));
    make_dir(tmp + MIK_APP_DIR "/node_modules/@repo/empty");
    /* Entries are removed while readdir() walks the same directory. */
    for (int i = 0; i < 200; i++) {
        write_file(tmp + MIK_APP_DIR "/node_modules/@repo/uptime/f" + std::to_string(i), "x");
    }
    write_file(tmp + MIK_APP_DIR "/index.bjs", "x");

    CHECK(mik__rmdir_recursive(tmp.c_str()));
    CHECK_FALSE(exists(tmp));

    /* Nothing there counts as removed. */
    CHECK(mik__rmdir_recursive(tmp.c_str()));
}

TEST_CASE("mik__rmdir_recursive reports what it could not remove" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    std::string locked = base + "/tree/locked";
    CHECK(mik__mkdirs(locked.c_str()));
    write_file(locked + "/file", "x");
    write_file(base + "/tree/other", "x");
    /* root ignores directory modes, so the failure can't be staged */
    if (geteuid() == 0) return;
    chmod(locked.c_str(), 0555);

    errno = 0;
    CHECK_FALSE(mik__rmdir_recursive((base + "/tree").c_str()));
    CHECK_EQ(EACCES, errno);
    /* one failure does not stop it from removing the rest */
    CHECK(exists(locked + "/file"));
    CHECK_FALSE(exists(base + "/tree/other"));

    chmod(locked.c_str(), 0755);
}

TEST_CASE("mik__mkdirs creates missing parents and accepts existing ones" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();
    std::string dir = base + MIK_STAGING_DIR "/node_modules/@repo/uptime";

    CHECK(mik__mkdirs(dir.c_str()));
    CHECK(exists(dir));
    CHECK(mik__mkdirs(dir.c_str()));
}

TEST_CASE("mik__mkdirs keeps the errno of the first mkdir that failed" *
          doctest::test_suite("app_store")) {
    auto base = make_temp_dir();

    /* A file where a parent should be. The old helper ignored this, and the
     * caller then reported the ENOENT of the open that followed. */
    write_file(base + "/blocker", "x");
    errno = 0;
    CHECK_FALSE(mik__mkdirs((base + "/blocker/a/b").c_str()));
    CHECK_EQ(ENOTDIR, errno);

    /* The last component exists but is a file: mkdir says EEXIST, which is
     * not a success here. */
    errno = 0;
    CHECK_FALSE(mik__mkdirs((base + "/blocker").c_str()));
    CHECK_EQ(ENOTDIR, errno);

    if (geteuid() == 0) return;
    make_dir(base + "/readonly");
    chmod((base + "/readonly").c_str(), 0555);
    errno = 0;
    CHECK_FALSE(mik__mkdirs((base + "/readonly/a/b").c_str()));
    /* EACCES from creating `a`, not ENOENT from creating `a/b` after it */
    CHECK_EQ(EACCES, errno);
    chmod((base + "/readonly").c_str(), 0755);
}
