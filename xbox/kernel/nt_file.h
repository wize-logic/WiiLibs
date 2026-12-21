// SPDX-License-Identifier: MIT
// The file layer's internals (path.c, nt_file.c, io.c): mounts, resolved names, file objects.
#pragma once

#include "wl/platform/fs.h"
#include "xbox/kernel/kernel_internal.h"

typedef struct {
    char device[64];  // "\Device\Harddisk0\Partition1"
    char host[192];   // "sd:/xbox/<title>/hdd/E"
    bool writable;
    bool sparse;
    bool folds_case;  // the volume finds a name in another case itself (FAT): no listing for a miss
} XkMount;

typedef enum {
    XK_RES_HOST = 0,  // a file or folder under a mount
    XK_RES_CDROM,     // the DVD drive itself
    XK_RES_PARTITION, // a disk partition (or the whole disk, 0) itself
} XkResKind;

typedef struct {
    XkResKind kind;
    XkMount mount;          // XK_RES_HOST
    char host[320];         // the platform path
    uint32_t root_len;      // the mount root's length in `host`
    uint32_t partition;     // XK_RES_PARTITION
    char device_path[400];  // the name as a device path (for FileNameInformation)
} XkResolved;

void xk_paths_init(const WlXkConfig *cfg);
bool xk_resolve(const char *name, XkResolved *out);
bool xk_resolve_case(XkResolved *r, WlPlatformStat *st);
// For tests: every mount as on a volume that folds the case (`folds`) or tells the cases apart.
void xk_paths_set_folds_case(bool folds);
bool xk_link_delete(const char *link);

int xk_stricmp(const char *a, const char *b);
int xk_strnicmp(const char *a, const char *b, size_t n);
#define strcasecmp xk_stricmp
#define strncasecmp xk_strnicmp

typedef enum { XK_FILE_REGULAR = 0, XK_FILE_DIRECTORY, XK_FILE_CDROM, XK_FILE_PARTITION } XkFileKind;

// What every handle on one host file or folder shares (nt_file.c), as NT's file control block.
typedef struct XkFcb XkFcb;
// A directory's entries in name order (nt_file.c).
typedef struct XkListing XkListing;

struct XkFile {
    XkFileKind kind;
    WlPlatformFile *pf;     // regular files
    char host[320];
    char name[400];         // the device path it was opened by
    bool writable;          // the mount can be written
    bool can_write;         // ...and the handle asked for it (FILE_WRITE_DATA and the like)
    bool sparse;
    bool delete_on_close;   // FILE_DELETE_ON_CLOSE: the file is deleted after its last handle
    bool synchronous;       // FILE_SYNCHRONOUS_IO_*: no APC, the position moves
    bool resized;           // this handle changed a sparse file's size: it writes the sidecar
    XkFcb *fcb;             // files and folders under a mount
    XkFile *fcb_next;       // the other handles on the same file
    uint64_t pos;
    uint32_t partition;     // XK_FILE_PARTITION
    WlPlatformDir *dir;     // a directory being listed in the device's order (dirorderold, or no memory for a list)
    XkListing *list;        // ...or its entries, in name order (nt_file.c, k_NtQueryDirectoryFile)
    char pattern[128];
    bool listing;
    uint32_t listed;        // entries returned since the restart
    bool held;              // an entry found that did not fit the caller's buffer: returned next
    char held_name[256];
    WlPlatformStat held_st;
    // what this handle moved (a map's load is mostly this): logged every XK_IO_LOG_BYTES and at close
    uint32_t io_reads, io_writes;
    uint32_t io_jumps;       // requests that did not start where the last one ended
    uint64_t io_read_bytes, io_write_bytes;
    uint64_t io_us;          // the time spent in the card's reads and writes
    uint64_t io_held_us;     // the card's time (reads, writes, flushes) with the guest lock kept
    uint64_t io_held_max_us; // its longest piece: every other thread and the interrupts waited
    uint64_t io_end;         // where the last request ended
    uint64_t io_logged;      // the bytes at the last log line
    uint64_t unflushed;      // bytes written since the file was last flushed (XK_FLUSH_BYTES)
    uint64_t io_ahead_bytes; // read bytes the read-ahead had ready (read_ahead.c)
    // the card's read commands its reads made, by size (wl_fs_cmd_class; the host: its fake card's)
    uint32_t io_cmds[WL_FS_CMD_CLASSES];
    uint64_t io_follow_bytes; // read bytes the follow-on window had (nt_file.c, "Follow-on reads")
    uint32_t io_follows;      // requests in a row that began where the one before ended
    bool flush_failed;       // a flush of it failed (logged once)
    bool io_busy;            // a synchronous handle's read or write is under way (they take turns)
};

// Read-ahead (read_ahead.c): one window at a time, for the handle `owner`, read by a host thread
// through its own handle on `host` from `from` to `size`. xk_ahead_peek gives the window's bytes at
// `off` (waiting for a read in flight; *avail of them, to the end of a slot) or NULL when `off` is
// outside it: they stay valid until the owner's next peek or close, and while the caller keeps the
// guest lock (a peek that waits gives it up meanwhile). A close does not wait for the thread's read
// in flight (its handle on the file closes when that is over); `owner` NULL closes any window and
// waits, as xk_ahead_settle does: before the file is renamed or removed, and before the card goes.
bool xk_ahead_open(const void *owner, const char *host, uint64_t from, uint64_t size);
bool xk_ahead_owned(const void *owner);
const uint8_t *xk_ahead_peek(const void *owner, uint64_t off, uint32_t *avail);
void xk_ahead_close(const void *owner);
void xk_ahead_settle(void);
// What the read-ahead holds of the host's heap now (its thread's stack, a window's buffer), for the
// census (read without the lock: a figure, not a promise).
size_t xk_ahead_host_bytes(void);
// "aheadold": the window's buffer one 512 KB block from memalign at each open and asked for at every open, as
// before 2026-11-05 (else a block a slot, at least two of them, and a back-off after a refusal: read_ahead.c).
void xk_ahead_set_old(bool old);
// The windows opened (of them, with fewer slots than four), refused for want of memory, and not asked for
// while backing off, since the start (figures, read without the lock; logged at each refusal and at the end).
void xk_ahead_counts(uint32_t *opened, uint32_t *shorter, uint32_t *refused, uint32_t *skipped);
// Tests: a heap that gives the read-ahead at most `slots` slot blocks (0: as many as it has), the window closed
// and the back-off forgotten.
void xk_ahead_test_limit(uint32_t slots);
// The host files open for the title, counted in its stats (the read-ahead's own handle too).
void xk_files_open_add(int delta);

// Raw partition sectors (the partition table on Partition0; what the title wrote to a partition's
// first 64 KB, kept in data_dir).
void xk_raw_read(uint32_t partition, uint64_t offset, uint8_t *dst, uint32_t n);
void xk_raw_write(uint32_t partition, uint64_t offset, const uint8_t *src, uint32_t n);
uint64_t xk_raw_size(uint32_t partition);
