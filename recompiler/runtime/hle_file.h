/* File backend behind the KERNEL32 file calls (hle_kernel32.c).
 *
 * Paths are the guest's own Windows paths; what they map to is the backend's business:
 *   hle_file_posix.c  native build (and wasm under Node): host folders MBR_GAME_DIR and
 *                     MBR_DRIVE_C, with every write redirected to MBR_OVERLAY;
 *   hle_file_web.c    browser build: web/lib/vfs.js (imported files in OPFS, read-only,
 *                     plus the writable user area).
 * A descriptor is a small non-negative int owned by the backend. Reads and writes are
 * sequential at the descriptor's file pointer, like Win32's. */
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct HfEnt {
    char name[260];
    uint32_t attr;      /* FILE_ATTRIBUTE_DIRECTORY (0x10) or FILE_ATTRIBUTE_ARCHIVE (0x20) */
    uint64_t size;
    int64_t mtime;      /* Unix seconds; 0 if the backend does not know */
} HfEnt;

/* CreateFileA: access = dwDesiredAccess, disp = dwCreationDisposition. Returns a descriptor,
 * or -1 with *err = the Win32 error. `where` receives a description for the call log. */
int hf_open(const char *guest_path, uint32_t access, uint32_t disp, uint32_t *err, char *where, size_t where_n);
uint32_t hf_read(int fd, uint32_t guest_buf, uint32_t n);                 /* bytes read; short at end of file */
int hf_write(int fd, uint32_t guest_buf, uint32_t n, uint32_t *written);  /* 0 on success */
int hf_size(int fd, uint64_t *size);                                      /* 0 on success */
int hf_seek(int fd, int64_t dist, int whence, uint64_t *pos);             /* whence 0/1/2 = FILE_BEGIN/CURRENT/END */
int hf_mtime(int fd, int64_t *unix_seconds);
void hf_close(int fd);
int hf_attributes(const char *guest_path, uint32_t *attr);                /* 0, or -1 if there is no such file */
int hf_delete(const char *guest_path, uint32_t *err);                     /* 0 on success */
/* FindFirstFileA: every entry matching the pattern ("dir\\*.RPD"), in a malloc'd array
 * (*ents, free() it). Returns the count. */
int hf_find(const char *guest_pattern, HfEnt **ents);
int hf_wild_match(const char *mask, const char *name);                    /* DOS wildcards, case-insensitive */
