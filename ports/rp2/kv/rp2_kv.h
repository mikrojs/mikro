/* Small persistent values as files, standing in for NVS namespaces on ESP32. */
#pragma once

#include <stddef.h>
#include <stdint.h>

/* Values live in flat files named <ns>~<key> on the kv LittleFS region (rp2_fs.h),
 * which no POSIX path reaches. Flat, because a LittleFS directory costs two blocks. */

/* ns: 1-64 chars, no leading '.', no '/' or '~'. key: 1-64 chars, no leading '.', no '/'.
 * On failure errno says why. */
bool mik__rp2_kv_set(const char* ns, const char* key, const uint8_t* data, size_t len);
/* Length of the value, or -1 when absent or unreadable. buf may be NULL to query the size;
 * otherwise copies at most cap bytes and still returns the full length.
 * errno is ENOENT when absent. */
int mik__rp2_kv_get(const char* ns, const char* key, uint8_t* buf, size_t cap);
/* 1 existed and was removed, 0 absent, -1 failed. */
int mik__rp2_kv_delete(const char* ns, const char* key);
typedef void (*MIKRp2KvEachFn)(const char* key, void* ud);
/* Calls fn for every key in ns. false when the store cannot be read (none counts as
 * empty = true). fn must not change the store. */
bool mik__rp2_kv_each(const char* ns, MIKRp2KvEachFn fn, void* ud);
/* Removes every key in ns. */
bool mik__rp2_kv_clear(const char* ns);
/* Region size and bytes in use, in whole blocks. False when not mounted. */
bool mik__rp2_kv_usage(size_t* total, size_t* used);
