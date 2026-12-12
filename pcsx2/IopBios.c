/*  PCSX2 - PS2 Emulator for PCs
 *  Copyright (C) 2002-2022  PCSX2 Dev Team
 *
 *  PCSX2 is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU Lesser General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 *
 *  PCSX2 is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY;
 *  without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR
 *  PURPOSE.  See the GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License along with PCSX2.
 *  If not, see <http://www.gnu.org/licenses/>.
 */

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h> /* localtime */
#include <sys/stat.h>

#include "common/Pcsx2Defs.h"
#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#ifdef _WIN32
#include <encodings/utf.h>
#endif

#include "HostFS.h"
#include "Common.h"
#include "R3000A.h"
#include "R5900.h" /* for g_GameStarted */
#include "IopMem.h"
#include "IopBios.h"
#include "IopHw.h"
#include "../patch_manager/ttt/fast_io_expansion.h"
#include "../patch_manager/ttt/fast_io_profile.h"
#include "../patch_manager/ttt/fast_io_korea_profile.h"
#include "../patch_manager/ttt/fast_io_builds.h"
#include "../patch_manager/ttt/fast_io_early_jp.h"

#if !defined(S_ISREG) && defined(S_IFMT) && defined(S_IFREG)
#define S_ISREG(m) (((m)&S_IFMT) == S_IFREG)
#endif
#if !defined(S_ISDIR) && defined(S_IFMT) && defined(S_IFDIR)
#define S_ISDIR(m) (((m)&S_IFMT) == S_IFDIR)
#endif

typedef struct
{
	uint32_t mode;
	uint32_t attr;
	uint32_t size;
	uint8_t ctime[8];
	uint8_t atime[8];
	uint8_t mtime[8];
	uint32_t hisize;
} fio_stat_t;
typedef struct
{
	fio_stat_t _fioStat;
	/** Number of subs (main) / subpart number (sub) */
	uint32_t private_0;
	uint32_t private_1;
	uint32_t private_2;
	uint32_t private_3;
	uint32_t private_4;
	/** Sector start.  */
	uint32_t private_5;
} fxio_stat_t;

typedef struct
{
	fio_stat_t stat;
	char name[256];
	uint32_t unknown;
} fio_dirent_t;

typedef struct
{
	fxio_stat_t stat;
	char name[256];
	uint32_t unknown;
} fxio_dirent_t;

static char hostRoot[PCSX2_PATH_MAX];

/* Lexical canonicalise: a port of the since-removed Path::Canonicalize,
 * checked against it in tests/path/canon_test.c over that table and
 * 200,000 generated paths before the original was deleted. */
static void iop_canonicalize(char *s)
{
	char       *comps[128];
	int         ncomp   = 0;
	int         total   = 0;
	char       *w;
	int         i;
	char       *starts[128];
	int         nstart  = 0;

	/* Split on the native separator, including the empty leading
	 * component for an absolute path (the rule the since-removed
	 * Path::SplitNativePath followed). */
	{
		size_t start = 0, pos = 0;
		const size_t len = strlen(s);

		while (pos < len)
		{
			if (s[pos] != '/')
			{
				pos++;
				continue;
			}
			if (pos != start || pos == 0)
			{
				s[pos] = '\0';
				if (nstart < 128)
					starts[nstart++] = s + start;
			}
			pos++;
			start = pos;
		}
		if (start != pos && nstart < 128)
			starts[nstart++] = s + start;
	}
	total = nstart;

	for (i = 0; i < total; i++)
	{
		char *c = starts[i];

		if (!strcmp(c, "."))
		{
			if (total == 1)
				comps[ncomp++] = c;
			continue;
		}
		if (!strcmp(c, ".."))
		{
			if (ncomp > 0)
				ncomp--;
			else if (ncomp < 128)
				comps[ncomp++] = c;
			continue;
		}
		if (ncomp < 128)
			comps[ncomp++] = c;
	}

	w = s;
	for (i = 0; i < ncomp; i++)
	{
		const size_t len = strlen(comps[i]);

		if (i)
			*w++ = '/';
		memmove(w, comps[i], len);
		w += len;
	}
	*w = '\0';
}



void Hle_SetElfPath(const char* elfFileName)
{
	strlcpy(hostRoot, elfFileName, sizeof(hostRoot));
	path_basedir(hostRoot);
	/* path_basedir leaves a trailing separator; the sandbox comparison
	 * below expects the root without one. */
	{
		const size_t n = strlen(hostRoot);
		if (n > 1 && hostRoot[n - 1] == FS_OSPATH_SEPARATOR_CHARACTER)
			hostRoot[n - 1] = '\0';
	}
	log_cb(RETRO_LOG_INFO, "HLE Host: Set 'host:' root path to: %s\n\n", hostRoot);
}

void Hle_ClearElfPath(void)
{
	hostRoot[0] = '\0';
}

#define v0 (psxRegs.GPR.n.v0)
#define a0 (psxRegs.GPR.n.a0)
#define a1 (psxRegs.GPR.n.a1)
#define a2 (psxRegs.GPR.n.a2)
#define a3 (psxRegs.GPR.n.a3)
#define sp (psxRegs.GPR.n.sp)
#define ra (psxRegs.GPR.n.ra)
#define pc (psxRegs.pc)

/* Guest strings into caller buffers. */
#define Ra0_BUF(buf) iopMemReadStringBuf((buf), (int)sizeof(buf), a0, 65536)
#define Ra1_BUF(buf) iopMemReadStringBuf((buf), (int)sizeof(buf), a1, 65536)

/* Stat values differ between iomanX and ioman. These values have been
 * taken from the PS2SDK, specifically iox_stat.h. */
typedef struct fio_stat_flags
{
	/* Access flags: execute, write, read */
	int IXOTH;
	int IWOTH;
	int IROTH;

	/* File mode flags: symlink, regular file, directory */
	int IFLNK;
	int IFREG;
	int IFDIR;
} fio_stat_flags;

static const fio_stat_flags ioman_stat = {
	0x01,
	0x02,
	0x04,
	0x08,
	0x10,
	0x20,
};

static const fio_stat_flags iomanx_stat = {
	0x01,
	0x02,
	0x04,
	0x4000,
	0x2000,
	0x1000,
};

/* Resolve a guest path under hostRoot, or yield an empty string if it
 * escapes. Writes into the caller's buffer; no allocation.
 *
 * The HLE calls run on the IOP's thread, one at a time and never
 * nested, so their path buffers here and below are static rather than
 * several KB of stack each. */
static void host_path(char* out, size_t out_size, const char* path, int allow_open_host_root)
{
	static char   native[PCSX2_PATH_MAX];
	static char   canonical[PCSX2_PATH_MAX];
	size_t root_len;

	out[0] = '\0';
	strlcpy(native, path, sizeof(native));
	iop_canonicalize(native);

	root_len = strlen(hostRoot);
	if (root_len == 0)
		return;

	if (!strncmp(native, hostRoot, root_len))
		strlcpy(out, native, out_size);
	else
		pcsx2_path_join(out, out_size, hostRoot, native);

	/* Double-check that it falls within the directory of the elf.
	 * Not a real sandbox, but emulators shouldn't be treated as such.
	 * Don't run untrusted code! */
	strlcpy(canonical, out, sizeof(canonical));
	iop_canonicalize(canonical);

	/* Opening the root of host (`host:.` or `host:`) is allowed as a
	 * directory open but not as a file open. */
	if (!allow_open_host_root || strcmp(canonical, hostRoot))
	{
		if (   strlen(canonical) <= root_len
		    || strncmp(canonical, hostRoot, root_len)
		    || canonical[root_len] != FS_OSPATH_SEPARATOR_CHARACTER)
		{
			log_cb(RETRO_LOG_ERROR, "IopHLE: Denying access to path outside of ELF directory. Requested path: '{%s}', Resolved path: '{%s}', ELF directory: '{%s}'\n",
				path, out, hostRoot);
			out[0] = '\0';
		}
	}
}

/* This is a workaround for GHS on *NIX platforms
 * Whenever a program splits directories with a backslash (ulaunchelf)
 * the directory is considered non-existant */
static __fi void clean_path(char* out, size_t out_size, const char* path)
{
	char* p;

	strlcpy(out, path, out_size);
	for (p = out; *p; p++)
	{
		if (*p == '\\')
			*p = '/';
	}
}

/* What the fio stat HLE needs of a host file: libretro's VFS stat (size
 * and a directory flag) cannot carry the mode bits and the three times. */
typedef struct host_file_stat
{
	unsigned mode;    /* the host's st_mode */
	u32      size;    /* st_size as the guest's 32-bit field takes it */
	time_t   ctime_;
	time_t   atime_;
	time_t   mtime_;
} host_file_stat;

#ifdef _WIN32
static bool host_stat_file(const char* path, host_file_stat* st)
{
	struct _stat64 st64;
	wchar_t* wpath;
	if (path[0] == '\0')
		return false;
	wpath = utf8_to_utf16_string_alloc(path);
	if (!wpath)
		return false;
	if (_wstat64(wpath, &st64) != 0)
	{
		free(wpath);
		return false;
	}
	free(wpath);
	st->mode = st64.st_mode;
	/* The 64-bit size saturates at the 32-bit signed size struct stat
	 * carries on Windows, which this went through before. */
	st->size = (st64.st_size > 0x7fffffff) ? 0x7fffffffu : (u32)st64.st_size;
	st->ctime_ = (time_t)st64.st_ctime;
	st->atime_ = (time_t)st64.st_atime;
	st->mtime_ = (time_t)st64.st_mtime;
	return true;
}
#else
static bool host_stat_file(const char* path, host_file_stat* st)
{
	struct stat s;
	if (path[0] == '\0')
		return false;
	if (stat(path, &s) != 0)
		return false;
	st->mode = (unsigned)s.st_mode;
	st->size = (u32)s.st_size;
	st->ctime_ = s.st_ctime;
	st->atime_ = s.st_atime;
	st->mtime_ = s.st_mtime;
	return true;
}
#endif

/* A host time into the guest's 8-byte form; nothing when the host cannot
 * break the time down. */
static void host_time(uint8_t out[8], const time_t* t)
{
	const struct tm* lt = localtime(t);
	if (!lt)
		return;
	out[6] = (unsigned char)lt->tm_year;
	out[5] = (unsigned char)lt->tm_mon + 1;
	out[4] = (unsigned char)lt->tm_mday;
	out[3] = (unsigned char)lt->tm_hour;
	out[2] = (unsigned char)lt->tm_min;
	out[1] = (unsigned char)lt->tm_sec;
}

static int host_stat(const char* path, fio_stat_t* host_stats, const fio_stat_flags* flags)
{
	host_file_stat file_stats;
	char file_path[PCSX2_PATH_MAX];

	host_path(file_path, sizeof(file_path), path, 1);

	if (!host_stat_file(file_path, &file_stats))
		return -IOP_ENOENT;

	host_stats->size = file_stats.size;
	host_stats->hisize = 0;

	/* Convert the mode. */
	host_stats->mode = (file_stats.mode & (flags->IROTH | flags->IWOTH | flags->IXOTH));
#ifndef _WIN32
	if (S_ISLNK(file_stats.mode))
		host_stats->mode |= flags->IFLNK;
#endif
	if (S_ISREG(file_stats.mode))
		host_stats->mode |= flags->IFREG;
	if (S_ISDIR(file_stats.mode))
		host_stats->mode |= flags->IFDIR;

	host_time(host_stats->ctime, &file_stats.ctime_);
	host_time(host_stats->atime, &file_stats.atime_);
	host_time(host_stats->mtime, &file_stats.mtime_);

	return 0;
}

static int host_statx(const char* path, fxio_stat_t* host_stats)
{
	return host_stat(path, &host_stats->_fioStat, &iomanx_stat);
}

/* ---- host: files --------------------------------------------------------
 *
 * host: I/O goes through the libretro VFS rather than open(2). The
 * frontend can then serve these paths itself -- on Android a content://
 * URI is not something open(2) can take at all. A file is its RFILE. */

/* TODO: sandbox option, other permissions */
static int host_file_open(RFILE** file, const char* full_path, s32 flags)
{
	const char* colon = strchr(full_path, ':');
	char file_path[PCSX2_PATH_MAX];
	unsigned vfs_mode;
	RFILE* fp;

	host_path(file_path, sizeof(file_path), colon ? colon + 1 : full_path, 0);

	switch (flags & IOP_O_RDWR)
	{
		case IOP_O_WRONLY:
			vfs_mode = RETRO_VFS_FILE_ACCESS_WRITE;
			break;
		case IOP_O_RDWR:
			vfs_mode = RETRO_VFS_FILE_ACCESS_READ_WRITE;
			break;
		case IOP_O_RDONLY:
		default:
			vfs_mode = RETRO_VFS_FILE_ACCESS_READ;
			break;
	}

	/* O_TRUNC is the VFS default for a writable open; without O_TRUNC the
	 * existing contents have to be kept, and O_APPEND needs them kept as
	 * well before the seek to the end below. */
	if ((vfs_mode & RETRO_VFS_FILE_ACCESS_WRITE) &&
	    !(flags & IOP_O_TRUNC))
		vfs_mode |= RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;

	/* A writable VFS open creates the file, unless it is to keep the
	 * contents: that one opens only a file that exists. IOP_O_CREAT
	 * without IOP_O_TRUNC therefore drops the keeping when there is
	 * nothing to keep, or the open fails where it should create. A
	 * read-only open of a missing file fails below either way. */
	if ((vfs_mode & RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING) &&
	    (flags & IOP_O_CREAT) && !path_is_valid(file_path))
		vfs_mode &= ~RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;

	fp = filestream_open(file_path, vfs_mode,
			RETRO_VFS_FILE_ACCESS_HINT_NONE);
	if (!fp)
		return -IOP_ENOENT;

	if (flags & IOP_O_APPEND)
		filestream_seek(fp, 0, RETRO_VFS_SEEK_POSITION_END);

	*file = fp;
	return 0;
}

static int host_file_lseek(RFILE* fp, s32 offset, s32 whence)
{
	int seek_position;

	switch (whence)
	{
		case IOP_SEEK_SET:
			seek_position = RETRO_VFS_SEEK_POSITION_START;
			break;
		case IOP_SEEK_CUR:
			seek_position = RETRO_VFS_SEEK_POSITION_CURRENT;
			break;
		case IOP_SEEK_END:
			seek_position = RETRO_VFS_SEEK_POSITION_END;
			break;
		default:
			return -IOP_EIO;
	}

	/* lseek answers the new position. filestream_seek answers 0 for
	 * success, which this used to hand the guest as the position. */
	if (filestream_seek(fp, offset, seek_position) < 0)
		return -IOP_EIO;
	return (int)filestream_tell(fp);
}

/* ---- host: directories -------------------------------------------------- */

typedef struct HostDir
{
	FILESYSTEM_FIND_RESULTS results; /* owned */
	size_t pos;
	char basedir[PCSX2_PATH_MAX];
} HostDir;

static int host_dir_open(HostDir** dir, const char* full_path)
{
	const char* colon = strchr(full_path, ':');
	static char path[PCSX2_PATH_MAX];
	FILESYSTEM_FIND_RESULTS results;
	HostDir* d;

	host_path(path, sizeof(path), colon ? colon + 1 : full_path, 1);

	if (!path_is_directory(path))
		return -IOP_ENOENT; /* Should return ENOTDIR if path is a file? */

	memset(&results, 0, sizeof(results));
	FileSystem_FindFiles(path, "*", FILESYSTEM_FIND_FILES | FILESYSTEM_FIND_FOLDERS | FILESYSTEM_FIND_RELATIVE_PATHS | FILESYSTEM_FIND_HIDDEN_FILES, &results);

	d = (HostDir*)malloc(sizeof(*d));
	if (!d)
	{
		FileSystem_FreeFindResults(&results);
		return -IOP_ENOMEM;
	}
	d->results = results;
	d->pos     = 0;
	strlcpy(d->basedir, path, sizeof(d->basedir));
	*dir = d;
	return 0;
}

static void host_dir_close(HostDir* dir)
{
	FileSystem_FreeFindResults(&dir->results);
	free(dir);
}

/* The next entry's name, and its stat when the joined path fits: a
 * truncated join names some other file, and an empty stat beats a stat of
 * the wrong path. */
static int host_dir_read(HostDir* dir, char* name, size_t name_size, fio_stat_t* stat, fxio_stat_t* statx)
{
	static char joined[PCSX2_PATH_MAX];
	const char* entry;
	size_t base_len, entry_len;

	if (dir->pos == dir->results.count)
		return 0;

	entry = dir->results.items[dir->pos].FileName;
	strlcpy(name, entry, name_size);

	base_len  = strlen(dir->basedir);
	entry_len = strlen(entry);
	if (base_len + 1 + entry_len < sizeof(joined))
	{
		memcpy(joined, dir->basedir, base_len);
		joined[base_len] = '/';
		memcpy(joined + base_len + 1, entry, entry_len + 1);
		if (statx)
			host_statx(joined, statx);
		else
			host_stat(joined, stat, &ioman_stat);
	}

	dir->pos++;
	return 1;
}

/* ---- ioman ---------------------------------------------------------------- */

#define IOMAN_FIRSTFD 0x100
#define IOMAN_MAXFDS  0x100

enum
{
	FILE_FREE,
	FILE_FILE,
	FILE_DIR
};

typedef struct filedesc
{
	int type;
	RFILE* file;
	HostDir* dir;
} filedesc;

static filedesc ioman_fds[IOMAN_MAXFDS];
static int ioman_openfds;

static int ioman_freefdcount(void)
{
	return IOMAN_MAXFDS - ioman_openfds;
}

static void ioman_fd_close(filedesc* fd)
{
	switch (fd->type)
	{
		case FILE_FILE:
			filestream_close(fd->file);
			fd->file = NULL;
			break;
		case FILE_DIR:
			host_dir_close(fd->dir);
			fd->dir = NULL;
			break;
		default:
			return;
	}

	fd->type = FILE_FREE;
	ioman_openfds--;
}

/* The open file or directory behind a guest fd, or NULL when the fd is out
 * of range or holds the other kind. */
static RFILE* ioman_getfile(int fd)
{
	fd -= IOMAN_FIRSTFD;
	if (fd < 0 || fd >= IOMAN_MAXFDS || ioman_fds[fd].type != FILE_FILE)
		return NULL;
	return ioman_fds[fd].file;
}

static HostDir* ioman_getdir(int fd)
{
	fd -= IOMAN_FIRSTFD;
	if (fd < 0 || fd >= IOMAN_MAXFDS || ioman_fds[fd].type != FILE_DIR)
		return NULL;
	return ioman_fds[fd].dir;
}

/* A free fd for file or dir (one of them set); closes it when there is
 * none. */
static int ioman_allocfd(RFILE* file, HostDir* dir)
{
	int i;
	for (i = 0; i < IOMAN_MAXFDS; i++)
	{
		if (ioman_fds[i].type == FILE_FREE)
		{
			ioman_fds[i].type = file ? FILE_FILE : FILE_DIR;
			ioman_fds[i].file = file;
			ioman_fds[i].dir  = dir;
			ioman_openfds++;
			return IOMAN_FIRSTFD + i;
		}
	}

	if (file)
		filestream_close(file);
	else
		host_dir_close(dir);
	return -IOP_EMFILE;
}

static void ioman_freefd(int fd)
{
	fd -= IOMAN_FIRSTFD;

	if (fd < 0 || fd >= IOMAN_MAXFDS)
		return;

	ioman_fd_close(&ioman_fds[fd]);
}

static bool s_ttt_fast_io_allocation_attempted;
u32 irxGetTTTFastIOState(void)
{
 return s_ttt_fast_io_allocation_attempted ? 1u : 0u;
}
void irxSetTTTFastIOState(u32 state)
{
 s_ttt_fast_io_allocation_attempted = (state & 1u) != 0;
}
void irxIomanReset(void)
{
	int i;
 s_ttt_fast_io_allocation_attempted = false;
	for (i = 0; i < IOMAN_MAXFDS; i++)
		ioman_fd_close(&ioman_fds[i]);
}

/* "host:", or "host0:" through "host9...:" -- the digits between the name
 * and the colon are a unit number and are ignored. */
static int is_host(const char* path)
{
	size_t i;

	if (strncmp(path, "host", 4))
		return 0;

	for (i = 4; path[i] >= '0' && path[i] <= '9'; i++)
		;
	if (path[i] != ':')
		return 0;

	return (!g_GameStarted || emu_config_host_fs());
}

static int ioman_open_HLE(void)
{
	RFILE* file = NULL;
	static char path_raw[PCSX2_PATH_MAX];
	static char path[PCSX2_PATH_MAX];
	s32 flags;
	int err;

	Ra0_BUF(path_raw);
	clean_path(path, sizeof(path), path_raw);
	flags = a1;

	if (!is_host(path))
		return 0;

	if (!ioman_freefdcount())
	{
		v0 = -IOP_EMFILE;
		pc = ra;
		return 1;
	}

	err = host_file_open(&file, path, flags);
	if (err != 0 || !file)
		v0 = err ? err : -IOP_EIO;
	else
		v0 = ioman_allocfd(file, NULL);

	pc = ra;
	return 1;
}

static int ioman_close_HLE(void)
{
	s32 fd = a0;

	if (!ioman_getfile(fd))
		return 0;

	ioman_freefd(fd);
	v0 = 0;
	pc = ra;
	return 1;
}

static int ioman_dopen_HLE(void)
{
	HostDir* dir = NULL;
	static char path_raw[PCSX2_PATH_MAX];
	static char path[PCSX2_PATH_MAX];
	int err;

	Ra0_BUF(path_raw);
	clean_path(path, sizeof(path), path_raw);

	if (!is_host(path))
		return 0;

	err = host_dir_open(&dir, path);
	if (err != 0 || !dir)
		v0 = err ? err : -IOP_EIO;
	else
		v0 = ioman_allocfd(NULL, dir);

	pc = ra;
	return 1;
}

static int ioman_dclose_HLE(void)
{
	s32 fd = a0;

	if (!ioman_getdir(fd))
		return 0;

	ioman_freefd(fd);
	v0 = 0;
	pc = ra;
	return 1;
}

/* Bytes into guest memory one at a time, as the guest's own stores would
 * land: a range may run over RAM, a mirror or a register. */
static void guest_write(u32 data, const void* src, u32 count)
{
	const u8* b = (const u8*)src;
	u32 i;
	for (i = 0; i < count; i++)
		iopMemWrite8(data + i, b[i]);
}

static int ioman_dread(bool iomanX)
{
	s32 fh = a0;
	u32 data = a1;
	HostDir* dir = ioman_getdir(fh);

	if (!dir)
		return 0;

	/* Cleared, so an entry whose stat fails or whose name is short hands
	 * the guest zeros rather than whatever the stack held. */
	if (iomanX)
	{
		fxio_dirent_t ent;
		memset(&ent, 0, sizeof(ent));
		v0 = host_dir_read(dir, ent.name, sizeof(ent.name), NULL, &ent.stat);
		guest_write(data, &ent, sizeof(ent));
	}
	else
	{
		fio_dirent_t ent;
		memset(&ent, 0, sizeof(ent));
		v0 = host_dir_read(dir, ent.name, sizeof(ent.name), &ent.stat, NULL);
		guest_write(data, &ent, sizeof(ent));
	}

	pc = ra;
	return 1;
}

static int ioman_dread_HLE(void)
{
	return ioman_dread(false);
}

static int ioman_dreadx_HLE(void)
{
	return ioman_dread(true);
}

static int ioman_getStat(bool iomanx)
{
	static char path_raw[PCSX2_PATH_MAX];
	static char path[PCSX2_PATH_MAX];
	static char full_path[PCSX2_PATH_MAX];
	const char* colon;
	u32 data;

	Ra0_BUF(path_raw);
	clean_path(path, sizeof(path), path_raw);
	data = a1;

	if (!is_host(path))
		return 0;

	colon = strchr(path, ':');
	host_path(full_path, sizeof(full_path), colon ? colon + 1 : path, 1);
	/* Cleared, as a failed stat leaves it unwritten. */
	if (iomanx)
	{
		fxio_stat_t st;
		memset(&st, 0, sizeof(st));
		v0 = host_statx(full_path, &st);
		guest_write(data, &st, sizeof(st));
	}
	else
	{
		fio_stat_t st;
		memset(&st, 0, sizeof(st));
		v0 = host_stat(full_path, &st, &ioman_stat);
		guest_write(data, &st, sizeof(st));
	}
	pc = ra;
	return 1;
}

static int ioman_getStat_HLE(void)
{
	return ioman_getStat(false);
}

static int ioman_getStatx_HLE(void)
{
	return ioman_getStat(true);
}

static int ioman_lseek_HLE(void)
{
	s32 fd = a0;
	s32 offset = a1;
	s32 whence = a2;
	RFILE* file = ioman_getfile(fd);

	if (!file)
		return 0;

	v0 = host_file_lseek(file, offset, whence);
	pc = ra;
	return 1;
}

static int ioman_remove_HLE(void)
{
	static char full_path_raw[PCSX2_PATH_MAX];
	static char full_path[PCSX2_PATH_MAX];
	static char file_path[PCSX2_PATH_MAX];
	const char* colon;
	bool succeeded;

	Ra0_BUF(full_path_raw);
	clean_path(full_path, sizeof(full_path), full_path_raw);

	if (!is_host(full_path))
		return 0;

	colon = strchr(full_path, ':');
	host_path(file_path, sizeof(file_path), colon ? colon + 1 : full_path, 0);
	/* The PS2 kernel's remove refuses directories; keep that split here,
	 * since filestream_delete itself would take an empty directory out.
	 * Guard and delete go through the same VFS, so both see the same
	 * filesystem. */
	succeeded = !path_is_directory(file_path) &&
		filestream_delete(file_path) == 0;
	if (!succeeded)
		log_cb(RETRO_LOG_WARN, "IOPHLE remove_HLE failed for '%s'\n", file_path);
	v0 = succeeded ? 0 : -IOP_EIO;
	pc = ra;
	/* Handled, as mkdir and rmdir are. It used to answer 0 after setting
	 * the return address, so the caller went on into the guest's own
	 * remove from there, with its result overwriting this one. */
	return 1;
}

static int ioman_mkdir_HLE(void)
{
	static char full_path_raw[PCSX2_PATH_MAX];
	static char full_path[PCSX2_PATH_MAX];
	static char folder_path[PCSX2_PATH_MAX];
	const char* colon;
	bool succeeded;

	Ra0_BUF(full_path_raw);
	clean_path(full_path, sizeof(full_path), full_path_raw);

	if (!is_host(full_path))
		return 0;

	colon = strchr(full_path, ':');
	/* NOTE: Don't allow creating the ELF directory. */
	host_path(folder_path, sizeof(folder_path), colon ? colon + 1 : full_path, 0);
	succeeded = path_mkdir(folder_path);
	if (!succeeded)
		log_cb(RETRO_LOG_WARN, "IOPHLE mkdir_HLE failed for '%s'\n", folder_path);
	v0 = succeeded ? 0 : -IOP_EIO;
	pc = ra;
	return 1;
}

static int ioman_rmdir_HLE(void)
{
	static char full_path_raw[PCSX2_PATH_MAX];
	static char full_path[PCSX2_PATH_MAX];
	static char folder_path[PCSX2_PATH_MAX];
	const char* colon;
	bool succeeded;

	Ra0_BUF(full_path_raw);
	clean_path(full_path, sizeof(full_path), full_path_raw);

	if (!is_host(full_path))
		return 0;

	colon = strchr(full_path, ':');
	/* NOTE: Don't allow removing the elf directory itself. */
	host_path(folder_path, sizeof(folder_path), colon ? colon + 1 : full_path, 0);
	/* rmdir's inverse guard: only a directory may go. */
	succeeded = path_is_directory(folder_path) &&
		filestream_delete(folder_path) == 0;
	if (!succeeded)
		log_cb(RETRO_LOG_WARN, "IOPHLE rmdir_HLE failed for '%s'\n", folder_path);
	v0 = succeeded ? 0 : -IOP_EIO;
	pc = ra;
	return 1;
}

/* read and write move through this, a chunk at a time: the guest's count
 * is its own, and a buffer of that size every call -- up to 4 GiB -- was
 * an allocation the guest chose. */
static u8 s_io_chunk[64 * 1024];

static int ioman_read_HLE(void)
{
	s32 fd = a0;
	u32 data = a1;
	u32 count = a2;
	RFILE* file = ioman_getfile(fd);
	u32 total = 0;
	int failed = 0;

	if (!file)
		return 0;

	while (total < count)
	{
		const u32 want = (count - total < (u32)sizeof(s_io_chunk)) ? count - total : (u32)sizeof(s_io_chunk);
		const int64_t r = filestream_read(file, s_io_chunk, want);
		if (r < 0)
		{
			failed = 1;
			break;
		}
		guest_write(data + total, s_io_chunk, (u32)r);
		total += (u32)r;
		if ((u32)r < want)
			break;
	}

	v0 = (failed && total == 0) ? (u32)-IOP_EIO : total;
	pc = ra;
	return 1;
}

static int ioman_write_HLE(void)
{
	s32 fd = a0;
	u32 data = a1;
	u32 count = a2;
	RFILE* file;
	u32 total = 0;
	int failed = 0;

	if (fd == 1) /* stdout */
	{
		static char s[PCSX2_PATH_MAX];
		Ra1_BUF(s);
		pc = ra;
		v0 = a2;
		return 1;
	}

	file = ioman_getfile(fd);
	if (!file)
		return 0;

	while (total < count)
	{
		const u32 want = (count - total < (u32)sizeof(s_io_chunk)) ? count - total : (u32)sizeof(s_io_chunk);
		int64_t w;
		u32 i;
		for (i = 0; i < want; i++)
			s_io_chunk[i] = iopMemRead8(data + total + i);
		w = filestream_write(file, s_io_chunk, want);
		if (w < 0)
		{
			failed = 1;
			break;
		}
		total += (u32)w;
		if ((u32)w < want)
			break;
	}

	v0 = (failed && total == 0) ? (u32)-IOP_EIO : total;
	pc = ra;
	return 1;
}

/* ---- the other modules --------------------------------------------------- */

static int sysmem_Kprintf_HLE(void)
{
	/* Emulate the expected Kprintf functionality: */
	iopMemWrite32(sp, a0);
	iopMemWrite32(sp + 4, a1);
	iopMemWrite32(sp + 8, a2);
	iopMemWrite32(sp + 12, a3);
	pc = ra;

	return 1;
}

static int loadcore_RegisterLibraryEntries_HLE(void)
{
	return 0;
}

/* The Fast I/O adapter observes registration, then returns zero so the
 * original SIFCMD implementation still executes. This is independent of
 * System HLE Emulation and never replaces an RPC protocol or transfer. */
static uint64_t s_ttt_fast_io_hash, s_ttt_fast_io_image_hash;
static const TttEarlyJpFastIO* s_ttt_fast_io_early_jp;
static bool s_ttt_fast_io_supported;
static bool s_ttt_fast_io_korea;
static bool s_ttt_fast_io_enabled;
static bool s_ttt_fast_io_expansion;
static int sysmem_AllocSysMemory_FastIO(void);
void irxSetTTTFastIO(bool supported, bool enabled, bool expansion, u32 crc)
{
 const TttFastIOIdentity* identity = ttt_fastio_identity(crc);
 supported = supported && identity != NULL;
 s_ttt_fast_io_early_jp=supported?ttt_early_jp_fastio_layout(crc):NULL;
 s_ttt_fast_io_hash = supported ? identity->code_hash : 0;
 s_ttt_fast_io_image_hash = supported ? identity->image_hash : 0;
 s_ttt_fast_io_korea = supported && crc == 0xD73A8856u;
 s_ttt_fast_io_expansion = supported && enabled && expansion && !s_ttt_fast_io_korea && !s_ttt_fast_io_early_jp;
 s_ttt_fast_io_supported = supported;
 s_ttt_fast_io_enabled = supported && enabled;
}
static u8* irxTTTFastIORam(void)
{
 u32 page;
 uptr base;
 if (!psxMemRLUT || !(base = psxMemRLUT[0]))
  return NULL;
 for (page = 1; page < (ps2_exposed_iop_ram >> 16); page++)
  if (psxMemRLUT[page] != base + (page << 16))
   return NULL;
 return (u8*)base;
}
/* Korea keeps its original owned buffers; only the ordinary 288-KiB cap
 * changes. The USA loader/allocation proof cannot authorize this layout. */
static bool irxTTTFastIOApplyEarlyJp(u8* ram,u32 base)
{
 const TttEarlyJpFastIO* layout=s_ttt_fast_io_early_jp;
 u32 check,limit;u8* code;
 if(!layout || (base&3u) || base>=ps2_exposed_iop_ram)return false;
 code=ram+base;
 if(!ttt_early_jp_fastio_plan(code,base,ps2_exposed_iop_ram-base,layout,s_ttt_fast_io_enabled,&check,&limit))return false;
 if(ttt_fastio_word(code+layout->check)!=check){memcpy(code+layout->check,&check,4);memcpy(code+layout->limit,&limit,4);psxCpu->Clear(base+layout->check,1);psxCpu->Clear(base+layout->limit,1);}
 return true;
}
static bool irxTTTFastIOApplyKorea(u8* ram,u32 base)
{
 u8* code;u32 check,limit,old_check,old_limit;
 if((base&3u) || base>=ps2_exposed_iop_ram || 0x11cc54u>ps2_exposed_iop_ram-base)return false;
 code=ram+base;
 check=s_ttt_fast_io_enabled && code[0x11b5e2u]==0?TTT_FASTIO_NEW_CHECK:TTT_FASTIO_OLD_CHECK;
 limit=check==TTT_FASTIO_NEW_CHECK?TTT_FASTIO_NEW_LIMIT:TTT_FASTIO_OLD_LIMIT;
 old_check=ttt_fastio_word(code+0x20f4u);old_limit=ttt_fastio_word(code+0x2100u);
 if(old_check==check && old_limit==limit)return true;
 if(!ttt_fastio_matches_hash_at(code,base,&ttt_korea_fastio_profile,s_ttt_fast_io_hash,0x20f4u,0x2100u))return false;
 memcpy(code+0x20f4u,&check,4);memcpy(code+0x2100u,&limit,4);
 psxCpu->Clear(base+0x20f4u,1);psxCpu->Clear(base+0x2100u,1);return true;
}
static unsigned irxTTTFastIOOwned(const u8* ram,u32* bases)
{
 if(s_ttt_fast_io_early_jp)return ttt_fastio_owned_modules_layout(ram,ps2_exposed_iop_ram,bases,s_ttt_fast_io_early_jp->text_size,0xd90u,0x1124b4u);
 return s_ttt_fast_io_korea?ttt_fastio_owned_modules_layout(ram,ps2_exposed_iop_ram,bases,0x9ae0u,0xcf0u,0x112484u):ttt_fastio_owned_modules(ram,ps2_exposed_iop_ram,bases);
}
static bool irxTTTFastIOApply(u32 base, bool registration)
{
 u8* code;
 u8* ram = irxTTTFastIORam();
 u32 check, limit, bank, old_check, old_limit;
 bool large, expanded, upgrade;
 unsigned i;
 if(s_ttt_fast_io_early_jp)return ram && psxCpu?irxTTTFastIOApplyEarlyJp(ram,base):false;
 if (s_ttt_fast_io_korea)return ram && psxCpu?irxTTTFastIOApplyKorea(ram,base):false;
 if (!ram || !psxCpu || (base & 3) || base >= ps2_exposed_iop_ram ||
  TTT_FASTIO_MODULE_SIZE > ps2_exposed_iop_ram - base)
  return false;
 code = ram + base;
 large = s_ttt_fast_io_enabled && code[0x11b602u] == 0;
 /* A same-cap state needs no authorization or writes. A geometry hint
  * chooses that no-op path; full allocation/code proof precedes mutations. */
 expanded = ttt_fastio_word(code + ttt_fastio_bank_offsets[0]) ==
  ttt_fastio_bank_word(0, 0);
 /* Geometry changes only before this module registers its file service.
  * Loaded states retain their owned geometry, including queued DMA counts. */
 upgrade = registration && large && s_ttt_fast_io_expansion && !expanded &&
  base >= 48u && ttt_fastio_heap(ram, ps2_exposed_iop_ram,
   base - 48u, TTT_FASTIO_EXPANDED_BLOCK, NULL);
 check = large ? (s_ttt_fast_io_expansion && (expanded || upgrade) ?
  TTT_FASTIO_WIDE_CHECK : TTT_FASTIO_NEW_CHECK) : TTT_FASTIO_OLD_CHECK;
 limit = large ? (s_ttt_fast_io_expansion && (expanded || upgrade) ?
  TTT_FASTIO_WIDE_LIMIT : TTT_FASTIO_NEW_LIMIT) : TTT_FASTIO_OLD_LIMIT;
 old_check = ttt_fastio_word(code + TTT_FASTIO_CHECK);
 old_limit = ttt_fastio_word(code + TTT_FASTIO_LIMIT);
 if (!upgrade && old_check == check && old_limit == limit)
  return true;
 if (expanded)
 {
  if (!ttt_fastio_expanded_geometry(ram, ps2_exposed_iop_ram, base) ||
   !((old_check == TTT_FASTIO_WIDE_CHECK && old_limit == TTT_FASTIO_WIDE_LIMIT) ||
   (old_check == TTT_FASTIO_NEW_CHECK && old_limit == TTT_FASTIO_NEW_LIMIT) ||
   (old_check == TTT_FASTIO_OLD_CHECK && old_limit == TTT_FASTIO_OLD_LIMIT)) ||
   ttt_fastio_fingerprint_geometry(code, base, &ttt_fastio_profile, 1) != s_ttt_fast_io_hash)
   return false;
 }
 else if (!ttt_fastio_matches_hash(code, base, &ttt_fastio_profile, s_ttt_fast_io_hash))
  return false;
 if (upgrade)
 {
  bank = base - 48u + TTT_FASTIO_ORIGINAL_BLOCK;
  for (i = 0; i < 15u; i++)
  {
   u32 word = ttt_fastio_bank_word(i, bank);
   memcpy(code + ttt_fastio_bank_offsets[i], &word, 4);
   psxCpu->Clear(base + ttt_fastio_bank_offsets[i], 1);
  }
 }
 if (old_check != check)
 {
  memcpy(code + TTT_FASTIO_CHECK, &check, 4);
  memcpy(code + TTT_FASTIO_LIMIT, &limit, 4);
  psxCpu->Clear(base + TTT_FASTIO_CHECK, 1);
  psxCpu->Clear(base + TTT_FASTIO_LIMIT, 1);
 }
 return true;
}
/* A timed control-flow adapter skips only the verified J/LI import edge.
 * The allocation itself always runs in the native guest SYSMEM routine.
 * Returning zero after changing a1 would be unsafe with cached JIT GPRs. */
static int sysmem_AllocSysMemory_FastIO(void)
{
 u8* ram;
 bool interp;
 u32 stub, extra;
 if (!s_ttt_fast_io_expansion || s_ttt_fast_io_allocation_attempted ||
  a0 != 0 || a1 != 0x11cca4u || a2 != 0 || ra != 0x14e70u ||
  iopIsDelaySlot || (psxHu32(HW_ICFG) & 8))
  return 0;
 interp = psxRegs.code >> 26 == 2;
 if (interp && psxCpu != &psxInt) return 0;
 stub = pc - (interp ? 4u : 8u);
 if (stub != 0x154f4u) return 0;
 extra = interp ? 1u : 0u;
 if ((s32)(psxRegs.iopNextEventCycle - psxRegs.cycle) <= (s32)extra ||
  psxRegs.iopCycleEE <= (s32)(extra * 8u) ||
  (psxHu32(0x1078) && (psxHu32(0x1070) & psxHu32(0x1074)))) return 0;
 ram = irxTTTFastIORam();
 if (!ram || !ttt_fastio_allocation_context_hash(ram, ps2_exposed_iop_ram,
  psxRegs.GPR.n.s4, sp, s_ttt_fast_io_image_hash)) return 0;
 s_ttt_fast_io_allocation_attempted = true;
 a1 += TTT_FASTIO_EXTRA_BYTES;
 pc = 0xb1cu;
 psxRegs.code = 0x24000004u;
 psxRegs.cycle += extra;
 psxRegs.iopCycleEE -= extra * 8u;
 if (interp) iopEventTest();
 return 2;
}
static int sifcmd_RegisterRpc_FastIO(void)
{
 u32 bases[TTT_FASTIO_MAX_MODULES], base;
 u32 callback=s_ttt_fast_io_early_jp?s_ttt_fast_io_early_jp->rpc_callback:0xd0u;
 unsigned count, i;
 u8* ram;
 if (!s_ttt_fast_io_enabled || a1 != 0x80000601u || a2 < callback)
  return 0;
 ram = irxTTTFastIORam();
 if (!ram)
  return 0;
 base = (a2 - callback) & 0x1fffffffu;
 count = irxTTTFastIOOwned(ram,bases);
 for (i = 0; i < count; i++)
  if (bases[i] == base)
   irxTTTFastIOApply(base,
    ((ra & 0x1fffffffu) == base + 0x874u) &&
    (((pc - (psxRegs.code >> 26 == 2 ? 4u : 8u)) & 0x1fffffffu) == base + 0x99c4u) &&
    !ttt_fastio_word(ram + base + 0x11b684u) &&
    !ttt_fastio_word(ram + base + 0x11b68cu));
 return 0;
}
void irxRestoreTTTFastIO(void)
{
 u32 bases[TTT_FASTIO_MAX_MODULES];
 unsigned count, i;
 u8* ram;
 if (!s_ttt_fast_io_supported)
  return;
 ram = irxTTTFastIORam();
 if (!ram)
  return;
 count = irxTTTFastIOOwned(ram,bases);
 for (i = 0; i < count; i++)
  irxTTTFastIOApply(bases[i], false);
}

static void loadcore_RegisterLibraryEntries_DEBUG(void)
{
}

static void intrman_RegisterIntrHandler_DEBUG(void)
{
}

static void sifcmd_sceSifRegisterRpc_DEBUG(void)
{
}

/* ---- the import tables --------------------------------------------------- */

void irxImportName(u32 table, u32* name0, u32* name1)
{
	u8 raw[8];
	u32 w0 = 0, w1 = 0;
	int i, end = 8;
	for (i = 0; i < 8; i++)
		raw[i] = iopMemRead8(table + 12 + (u32)i);
	for (i = 0; i < 8; i++)
		if (raw[i] == 0) { end = i; break; }
	for (i = 0; i < 4 && i < end; i++)
		w0 |= (u32)raw[i] << (8 * i);
	for (i = 4; i < 8 && i < end; i++)
		w1 |= (u32)raw[i] << (8 * (i - 4));
	*name0 = w0;
	*name1 = w1;
}

u32 irxImportTableAddr(u32 entrypc)
{
	u32 i;

	i = entrypc - 0x18;
	while (entrypc - i < 0x2000)
	{
		if (iopMemRead32(i) == 0x41e00000)
			return i;
		i -= 4;
	}

	return 0;
}

/* The two words of an 8-byte module name, as irxImportName reads them:
 * little-endian, zero past the name. */
#define IRX_W(c0, c1, c2, c3) \
	((u32)(unsigned char)(c0) | ((u32)(unsigned char)(c1) << 8) \
	 | ((u32)(unsigned char)(c2) << 16) | ((u32)(unsigned char)(c3) << 24))

#define IRX_SYSMEM0   IRX_W('s', 'y', 's', 'm')
#define IRX_SYSMEM1   IRX_W('e', 'm', 0, 0)
#define IRX_LOADCORE0 IRX_W('l', 'o', 'a', 'd')
#define IRX_LOADCORE1 IRX_W('c', 'o', 'r', 'e')
#define IRX_IOMAN0    IRX_W('i', 'o', 'm', 'a')
#define IRX_IOMAN1    IRX_W('n', 0, 0, 0)
#define IRX_IOMANX1   IRX_W('n', 'x', 0, 0)
#define IRX_INTRMAN0  IRX_W('i', 'n', 't', 'r')
#define IRX_INTRMAN1  IRX_W('m', 'a', 'n', 0)
#define IRX_SIFCMD0   IRX_W('s', 'i', 'f', 'c')
#define IRX_SIFCMD1   IRX_W('m', 'd', 0, 0)

static bool s_module_hle_enabled;
static int sysclib_memcpy_HLE(void);
static int sysclib_memset_HLE(void);
static int intrman_QueryIntrContext_HLE(void);
static int intrman_CpuSuspendIntr_HLE(void);
static int intrman_CpuResumeIntr_HLE(void);
static int timrman_GetTimerCounter_HLE(void);

bool irxHLEIsTimed(irxHLE hle)
{
	return hle == sysmem_AllocSysMemory_FastIO || hle == sysclib_memcpy_HLE || hle == sysclib_memset_HLE ||
		hle == intrman_QueryIntrContext_HLE ||
		hle == intrman_CpuSuspendIntr_HLE || hle == intrman_CpuResumeIntr_HLE ||
		hle == timrman_GetTimerCounter_HLE;
}

irxHLE irxImportHLE(u32 name0, u32 name1, u16 index)
{
 if (s_ttt_fast_io_expansion && name0 == IRX_SYSMEM0 && name1 == IRX_SYSMEM1 && index == 4)
  return sysmem_AllocSysMemory_FastIO;
 if (s_ttt_fast_io_enabled && name0 == IRX_SIFCMD0 && name1 == IRX_SIFCMD1 && index == 17)
  return sifcmd_RegisterRpc_FastIO;
	if (s_module_hle_enabled && name0 == IRX_W('s', 'y', 's', 'c') &&
		name1 == IRX_W('l', 'i', 'b', 0))
	{
		if (index == 12)
			return sysclib_memcpy_HLE;
		if (index == 14)
			return sysclib_memset_HLE;
	}
	if (s_module_hle_enabled && name0 == IRX_INTRMAN0 && name1 == IRX_INTRMAN1)
	{
		if (index == 17)
			return intrman_CpuSuspendIntr_HLE;
		if (index == 18)
			return intrman_CpuResumeIntr_HLE;
		if (index == 23)
			return intrman_QueryIntrContext_HLE;
	}
	if (s_module_hle_enabled && name0 == IRX_W('t', 'i', 'm', 'r') &&
		name1 == IRX_W('m', 'a', 'n', 0) && index == 10)
		return timrman_GetTimerCounter_HLE;
	if (name0 == IRX_SYSMEM0 && name1 == IRX_SYSMEM1)
	{
		if (index == 14)
			return sysmem_Kprintf_HLE;
	}
	else if (name0 == IRX_LOADCORE0 && name1 == IRX_LOADCORE1)
	{
		/* For grabbing the thread list from thbase */
		if (index == 6)
			return loadcore_RegisterLibraryEntries_HLE;
	}
	/* ioman and iomanX are mostly compatible, excluding the stat
	 * structures */
	else if (name0 == IRX_IOMAN0 && (name1 == IRX_IOMAN1 || name1 == IRX_IOMANX1))
	{
		const bool use_ioman = name1 == IRX_IOMAN1;
		switch (index)
		{
			case 4:  return ioman_open_HLE;
			case 5:  return ioman_close_HLE;
			case 6:  return ioman_read_HLE;
			case 7:  return ioman_write_HLE;
			case 8:  return ioman_lseek_HLE;
			case 10: return ioman_remove_HLE;
			case 11: return ioman_mkdir_HLE;
			case 12: return ioman_rmdir_HLE;
			case 13: return ioman_dopen_HLE;
			case 14: return ioman_dclose_HLE;
			case 15: return use_ioman ? ioman_dread_HLE : ioman_dreadx_HLE;
			case 16: return use_ioman ? ioman_getStat_HLE : ioman_getStatx_HLE;
			default: break;
		}
	}
	return NULL;
}

irxDEBUG irxImportDebug(u32 name0, u32 name1, u16 index)
{
	if (name0 == IRX_LOADCORE0 && name1 == IRX_LOADCORE1)
	{
		if (index == 6)
			return loadcore_RegisterLibraryEntries_DEBUG;
	}
	else if (name0 == IRX_INTRMAN0 && name1 == IRX_INTRMAN1)
	{
		if (index == 4)
			return intrman_RegisterIntrHandler_DEBUG;
	}
	else if (name0 == IRX_SIFCMD0 && name1 == IRX_SIFCMD1)
	{
		if (index == 17)
			return sifcmd_sceSifRegisterRpc_DEBUG;
	}
	return NULL;
}

int irxImportExec(u32 import_table, u16 index)
{
	u32 n0, n1;
	irxHLE hle;
	irxDEBUG debug;

	if (!import_table)
		return 0;

	irxImportName(import_table, &n0, &n1);
	hle   = irxImportHLE(n0, n1, index);
	debug = irxImportDebug(n0, n1, index);

	if (debug)
		debug();

	if (hle)
		return hle();
	return 0;
}

/* Per-stub cache of the import resolution. psxJ runs the module-import
 * stub's hook on every execution: a backward scan of up to 0x2000 bytes
 * for the table magic and a compare chain on the name. The resolution
 * depends only on the table magic, the 8-byte name and the index, so it is
 * cached per stub pc and those inputs revalidated with three RAM reads per
 * hit. A module loaded over the stub rewrites name or magic and fails the
 * revalidation, which re-resolves. A stub with no table is not cached:
 * there is nothing stable to revalidate against.
 *
 * The cache is a fixed open-addressing table: a multiply-shift hash,
 * linear probing, no allocation. A stub pc is 4-byte aligned, so the hash
 * starts from pc >> 2. A full probe window overwrites its first slot --
 * this is a cache, and a lost entry is a re-resolve, never a wrong answer.
 * Empty is stub 0, the IOP's reset vector and never a J stub. */
typedef struct JStubCacheEntry
{
	u32 stub;         /* key: the stub pc; 0 = empty                   */
	u32 table;
	u32 name0, name1; /* raw words as read: revalidation compares raw */
	u16 index;
	irxHLE hle;
	irxDEBUG debug;
} JStubCacheEntry;

/* 1024 slots for a few hundred stubs at most: low load, short probes. */
#define JSTUB_CACHE_BITS  10
#define JSTUB_CACHE_SIZE  (1 << JSTUB_CACHE_BITS)
#define JSTUB_CACHE_PROBE 8
static JStubCacheEntry s_jstub_cache[JSTUB_CACHE_SIZE];

static __fi u32 jstub_hash(u32 stub)
{
	/* Fibonacci hashing: the 32-bit golden-ratio multiplier spreads the
	 * sequential stub addresses of one import table across the slots; the
	 * top bits are the best-mixed ones. */
	return ((stub >> 2) * 0x9E3779B9u) >> (32 - JSTUB_CACHE_BITS);
}

/* The slot holding stub, or NULL. */
static __fi JStubCacheEntry* jstub_find(u32 stub)
{
	u32 i = jstub_hash(stub);
	u32 n;
	for (n = 0; n < JSTUB_CACHE_PROBE; n++)
	{
		JStubCacheEntry* e = &s_jstub_cache[(i + n) & (JSTUB_CACHE_SIZE - 1)];
		if (e->stub == stub)
			return e;
		if (e->stub == 0)
			return NULL;
	}
	return NULL;
}

/* The slot to write stub into: its own if present, else the first empty in
 * the window, else the window's first slot (evict). */
static __fi JStubCacheEntry* jstub_slot(u32 stub)
{
	u32 i = jstub_hash(stub);
	u32 n;
	for (n = 0; n < JSTUB_CACHE_PROBE; n++)
	{
		JStubCacheEntry* e = &s_jstub_cache[(i + n) & (JSTUB_CACHE_SIZE - 1)];
		if (e->stub == stub || e->stub == 0)
			return e;
	}
	return &s_jstub_cache[i & (JSTUB_CACHE_SIZE - 1)];
}

int irxImportExecCached(u32 stubpc, u16 index)
{
	JStubCacheEntry* e = jstub_find(stubpc);
	u32 table;

	if (e)
	{
		if (e->index == index &&
			iopMemRead32(e->table) == 0x41e00000 &&
			iopMemRead32(e->table + 12) == e->name0 &&
			iopMemRead32(e->table + 16) == e->name1)
		{
			if (e->debug)
				e->debug();
			if (e->hle)
				return e->hle();
			return 0;
		}
		/* Stale: fall through and overwrite this slot below. */
	}
	table = irxImportTableAddr(stubpc);
	if (!table)
		return 0;
	if (!e)
		e = jstub_slot(stubpc);
	e->stub  = stubpc;
	e->table = table;
	e->name0 = iopMemRead32(table + 12);
	e->name1 = iopMemRead32(table + 16);
	e->index = index;
	{
		u32 n0, n1;
		irxImportName(table, &n0, &n1);
		e->hle   = irxImportHLE(n0, n1, index);
		e->debug = irxImportDebug(n0, n1, index);
	}
	if (e->debug)
		e->debug();
	if (e->hle)
		return e->hle();
	return 0;
}

/* Optional module HLE. This first adapter covers the SYSCLIB 1.1
 * memcpy/memset implementation identified below, not every function in
 * SYSCLIB. Stateful modules (PADMAN, MCMAN, etc.) continue to run LLE.
 * Names and versions alone are not sufficient: revalidate executable
 * fingerprints on every call, including after a state load or relink. */
typedef struct IrxHLECodeCache
{
	u32 target, helper;
	bool copy;
	u8 wrapper[0x68];
	u8 body[0x7c];
} IrxHLECodeCache;

/* A direct-mapped cache for the small number of implementations resident
 * at once. Eviction only repeats verification; it never broadens support. */
static IrxHLECodeCache s_hle_code[8];

typedef struct IrxHLEImportCache
{
	u32 stub, target, table, span, index, name0, name1, version, size;
	u64 fingerprint;
	u8 body[48];
	u8 imports[256];
} IrxHLEImportCache;
static IrxHLEImportCache s_hle_import_code[32];

void irxSetHLEEnabled(bool enabled)
{
	s_module_hle_enabled = enabled;
	memset(s_jstub_cache, 0, sizeof(s_jstub_cache));
	memset(s_hle_code, 0, sizeof(s_hle_code));
	memset(s_hle_import_code, 0, sizeof(s_hle_import_code));
}

/* No RAM mirrors, hardware, wraparound or noncontiguous test/host maps. */
static u8* irxHLERam(u32 addr, u32 size)
{
	u32 phys = addr & 0x1fffffff;
	u32 page, last;
	uptr base;
	if (!size || phys >= ps2_exposed_iop_ram ||
		size > ps2_exposed_iop_ram - phys || !psxMemRLUT)
		return NULL;
	base = psxMemRLUT[0];
	if (!base)
		return NULL;
	last = (phys + size - 1) >> 16;
	for (page = phys >> 16; page <= last; page++)
	{
		if (psxMemRLUT[page] != base + (page << 16))
			return NULL;
	}
	return (u8*)base + phys;
}

static bool irxHLEOverlap(u32 left, u32 count, u32 right, u32 size)
{
	left &= 0x1fffffff;
	right &= 0x1fffffff;
	return left < right + size && right < left + count;
}

/* Fingerprints of instruction words, with relocation fields removed from
 * the wrapper's JAL and J. Their actual destinations are checked too.
 * A new module revision gets its own adapter and differential tests. */
static u64 irxHLEFingerprint(const u8* code, u32 size, bool wrapper)
{
	u64 hash = 14695981039346656037ULL;
	u32 off, word;
	for (off = 0; off < size; off += 4)
	{
		memcpy(&word, code + off, sizeof(word));
		if (wrapper && (off == 0x24 || off == 0x2c))
			word &= 0xfc000000;
		hash = (hash ^ word) * 1099511628211ULL;
	}
	return hash;
}

/* Keep the verified bytes: these copies let a fast byte comparison reject
 * guest modifications and state replacements without hashing every call.
 * Nothing borrows guest code beyond the synchronous check. */
static bool irxHLECodeMatches(u32 target, u32 helper, const u8* wrapper,
	const u8* body, bool copy)
{
	u32 wrapper_size = copy ? 0x68 : 0x60;
	u32 helper_size = copy ? 0x7c : 0x60;
	IrxHLECodeCache* entry = &s_hle_code[((target >> 2) * 0x9e3779b9u) >> 29];
	if (entry->target == target && entry->helper == helper && entry->copy == copy &&
		!memcmp(entry->wrapper, wrapper, wrapper_size) &&
		!memcmp(entry->body, body, helper_size))
		return true;
	if (irxHLEFingerprint(wrapper, wrapper_size, true) !=
		(copy ? 0x7d56dbc8f3711360ULL : 0x4211d40f8edd510fULL) ||
		irxHLEFingerprint(body, helper_size, false) !=
		(copy ? 0x1daf427fc73332e7ULL : 0x6ecb247df3a28bbeULL))
		return false;
	entry->target = target;
	entry->helper = helper;
	entry->copy = copy;
	memcpy(entry->wrapper, wrapper, wrapper_size);
	memcpy(entry->body, body, helper_size);
	return true;
}

static int sysclib_memory_HLE(bool copy)
{
	u32 stub, table, target, helper, jump, n, words, rem, groups;
	u32 dst, src, stack, cycles, extra, scale, value, t1, t2, t3, t4;
	u32 wrapper_size, helper_size, return_offset;
	bool interp, aligned;
	u8 *destination, *source, *saved_ra, *wrapper, *helper_code;

	if (!s_module_hle_enabled || iopIsDelaySlot ||
		(psxRegs.CP0.n.Status & 0x10000) || (psxHu32(HW_ICFG) & 8))
		return 0;
	n = a2;
	/* Tiny calls cost less in the JIT; long calls must remain preemptible. */
	if (n < 16 || n > 16384)
		return 0;
	interp = psxRegs.code >> 26 == 2;
	extra = interp ? 1 : 0; /* interpreter has not executed the stub delay slot */
	stub = pc - (interp ? 4 : 8);
	if (!irxHLERam(stub, 8))
		return 0;
	jump = iopMemRead32(stub);
	if (jump >> 26 != 2 || iopMemRead32(stub + 4) !=
		(0x24000000u | (copy ? 12 : 14)))
		return 0;
	/* Refind the nearest header: a module replacement may leave an older
	 * cached header intact while inserting a new identity before the stub. */
	table = irxImportTableAddr(stub + 4);
	if (table > stub || !irxHLERam(table, 20) || iopMemRead32(table) != 0x41e00000 ||
		(iopMemRead32(table + 8) & 0xffff) != 0x0101 ||
		iopMemRead32(table + 12) != IRX_W('s', 'y', 's', 'c') ||
		iopMemRead32(table + 16) != IRX_W('l', 'i', 'b', 0))
		return 0;
	target = ((stub + 4) & 0xf0000000) | ((jump & 0x03ffffff) << 2);
	wrapper_size = copy ? 0x68 : 0x60;
	helper_size = copy ? 0x7c : 0x60;
	return_offset = copy ? 0x58 : 0x50;
	wrapper = irxHLERam(target, wrapper_size);
	if (!wrapper)
		return 0;
	jump = iopMemRead32(target + 0x24);
	helper = ((target + 0x28) & 0xf0000000) | ((jump & 0x03ffffff) << 2);
	helper_code = irxHLERam(helper, helper_size);
	jump = iopMemRead32(target + 0x2c);
	if (!helper_code || (((target + 0x30) & 0xf0000000) |
		((jump & 0x03ffffff) << 2)) != target + return_offset ||
		!irxHLECodeMatches(target, helper, wrapper, helper_code, copy))
		return 0;

	dst = a0;
	src = a1;
	stack = sp - 8;
	destination = irxHLERam(dst, n);
	source = copy ? irxHLERam(src, n) : NULL;
	saved_ra = irxHLERam(stack, 4);
	if (!destination || (copy && !source) || !saved_ra || (sp & 3) ||
		!dst || (copy && irxHLEOverlap(dst, n, src, n)) ||
		irxHLEOverlap(dst, n, stack, 4) ||
		(copy && irxHLEOverlap(src, n, stack, 4)))
		return 0;
	/* Writes must not change instructions that the LLE call would execute,
	 * or the import identity while it is being used. */
	if (irxHLEOverlap(dst, n, target, wrapper_size) ||
		irxHLEOverlap(dst, n, helper, helper_size) ||
		irxHLEOverlap(dst, n, table, stub + 8 - table) ||
		irxHLEOverlap(stack, 4, target, wrapper_size) ||
		irxHLEOverlap(stack, 4, helper, helper_size) ||
		irxHLEOverlap(stack, 4, table, stub + 8 - table))
		return 0;

	aligned = copy ? ((dst | src | n) & 3) == 0 :
		(src == 0 && ((dst | n) & 3) == 0);
	words = n >> 2;
	rem = words & 3;
	groups = words >> 2;
	if (aligned)
		cycles = 27 + (copy ? 7 : 5) * rem +
			(copy ? 12 : 7) * groups + (rem ? 2 : 0);
	else if (copy)
		cycles = 16 + 6 * n;
	else
		cycles = (src ? 12 : 16) + 4 * n;
	cycles += extra;
	scale = 8; /* PS1 clock mode was rejected above. */
	/* Do not step across a scheduled interrupt, counter update or EE/IOP
	 * timeslice. LLE can yield within the routine; this atomic host call
	 * cannot. Also reject an already asserted hardware interrupt. */
	if ((s32)(psxRegs.iopNextEventCycle - psxRegs.cycle) <= (s32)cycles ||
		psxRegs.iopCycleEE <= (s32)(cycles * scale) ||
		(psxHu32(0x1078) && (psxHu32(0x1070) & psxHu32(0x1074))))
		return 0;

	/* Preserve the wrapper's observable stack store and caller-clobbered
	 * register values, not just its ABI return. Borrow RAM synchronously:
	 * the required guest copy writes directly into its final destination. */
	t1 = t2 = t3 = t4 = 0;
	if (copy && aligned)
	{
		if (groups)
		{
			memcpy(&t1, source + n - 16, 4);
			memcpy(&t2, source + n - 12, 4);
			memcpy(&t3, source + n - 8, 4);
			memcpy(&t4, source + n - 4, 4);
		}
		else
			memcpy(&t1, source + n - 4, 4);
	}
	value = ra;
	memcpy(saved_ra, &value, 4);
	psxCpu->Clear((stack & 0x1fffffff) & ~3u, 1);
	if (copy)
		memcpy(destination, source, n);
	else
		memset(destination, src & 255, n);
	psxCpu->Clear((dst & 0x1fffffff) & ~3u, ((dst & 3) + n + 3) >> 2);
	v0 = dst;
	if (aligned)
	{
		a0 = dst + n;
		a2 = words;
		psxRegs.GPR.n.v1 = rem;
		psxRegs.GPR.n.t0 = words;
		if (copy)
		{
			a1 = src + n;
			psxRegs.GPR.n.t1 = t1;
			if (groups)
			{
				psxRegs.GPR.n.t2 = t2;
				psxRegs.GPR.n.t3 = t3;
				psxRegs.GPR.n.t4 = t4;
			}
		}
	}
	else
	{
		a2 = 0;
		if (copy)
		{
			a1 = src + n;
			psxRegs.GPR.n.v1 = dst + n;
		}
	}
	/* The final JR delay slot restores SP; the saved RA is unchanged. */
	pc = ra;
	psxRegs.code = 0x27bd0018;
	psxRegs.cycle += cycles;
	psxRegs.iopCycleEE -= cycles * scale;
	if (interp)
		iopEventTest();
	/* No scheduled event was skipped; the JIT normally leaves its earlier
	 * deadline intact until due, unlike the interpreter's branch checks. */
	return 2;
}

static int sysclib_memcpy_HLE(void)
{
	return sysclib_memory_HLE(true);
}

static int sysclib_memset_HLE(void)
{
	return sysclib_memory_HLE(false);
}

/* Version and executable matching shared by the small module adapters.
 * Fixed snapshots verify the complete import identity on every hit. */
static bool irxHLEModuleResolve(u32 name0, u32 name1, u32 version,
	u32 index, u32 size, u64 fingerprint,
	bool* is_interp, u32* resolved_target, u32* resolved_table, u32* resolved_stub)
{
	u32 stub, table, jump, target, span;
	bool interp;
	u8 *body, *imports;
	IrxHLEImportCache* entry;
	if (!s_module_hle_enabled || iopIsDelaySlot || (psxHu32(HW_ICFG) & 8))
		return 0;
	interp = psxRegs.code >> 26 == 2;
	stub = pc - (interp ? 4 : 8);
	entry = &s_hle_import_code[((stub >> 2) * 0x9e3779b9u) >> 27];
	if (entry->stub == stub && entry->index == index &&
		entry->name0 == name0 && entry->name1 == name1 && entry->version == version &&
		entry->size == size && entry->fingerprint == fingerprint)
	{
		imports = irxHLERam(entry->table, entry->span);
		body = irxHLERam(entry->target, size);
		/* The complete header-to-stub span includes the resolved J and
		 * ordinal. It also detects a nearer header inserted into that
		 * span. These snapshots replace a repeated backward scan, not
		 * the requirement to check module identity and code every call. */
		if (imports && body && !memcmp(entry->imports, imports, entry->span) &&
			!memcmp(entry->body, body, size))
		{
			target = entry->target;
			table = entry->table;
			goto module_verified;
		}
	}
	if (!irxHLERam(stub, 8))
		return 0;
	jump = iopMemRead32(stub);
	if (jump >> 26 != 2 || iopMemRead32(stub + 4) != (0x24000000u | index))
		return 0;
	table = irxImportTableAddr(stub + 4);
	if (table > stub || !irxHLERam(table, 20) || iopMemRead32(table) != 0x41e00000 ||
		(iopMemRead32(table + 8) & 0xffff) != version ||
		iopMemRead32(table + 12) != name0 || iopMemRead32(table + 16) != name1)
		return 0;
	target = ((stub + 4) & 0xf0000000) | ((jump & 0x03ffffff) << 2);
	body = irxHLERam(target, size);
	if (!body)
		return 0;
	if (irxHLEFingerprint(body, size, false) != fingerprint)
		return 0;
	span = stub + 8 - table;
	if (span <= sizeof(entry->imports) && (imports = irxHLERam(table, span)) != NULL)
	{
		entry->stub = stub;
		entry->index = index;
		entry->name0 = name0; entry->name1 = name1; entry->version = version;
		entry->size = size; entry->fingerprint = fingerprint;
		entry->target = target;
		entry->table = table;
		entry->span = span;
		memcpy(entry->body, body, size);
		memcpy(entry->imports, imports, span);
	}
module_verified:
	if (is_interp)
		*is_interp = interp;
	if (resolved_target)
		*resolved_target = target;
	if (resolved_table)
		*resolved_table = table;
	if (resolved_stub)
		*resolved_stub = stub;
	return true;
}

/* INTRMAN 1.2 QueryIntrContext recomputes the raw-SP range test. */
static int intrman_QueryIntrContext_HLE(void)
{
	u32 cycles, extra, top, value;
	bool interp;
	if (!irxHLEModuleResolve(IRX_INTRMAN0, IRX_INTRMAN1, 0x0102, 23, 40, 0x8e4d4391a5d423abULL, &interp, NULL, NULL, NULL))
		return 0;
	extra = interp ? 1 : 0;
	/* Both constants are part of the verified implementation fingerprint. */
	top = 0x5b30;
	value = sp;
	cycles = (value < top ? 10 : 8) + extra;
	if ((s32)(psxRegs.iopNextEventCycle - psxRegs.cycle) <= (s32)cycles ||
		psxRegs.iopCycleEE <= (s32)(cycles * 8) ||
		(psxHu32(0x1078) && (psxHu32(0x1070) & psxHu32(0x1074))))
		return 0;
	a0 = value;
	if (value < top)
	{
		psxRegs.GPR.n.v1 = top - 2048;
		v0 = value > top - 2048;
	}
	else
	{
		psxRegs.GPR.n.v1 = top;
		v0 = 0;
	}
	pc = ra;
	psxRegs.code = 0;
	psxRegs.cycle += cycles;
	psxRegs.iopCycleEE -= cycles * 8;
	if (interp)
		iopEventTest();
	return 2;
}

/* Preserve destructive I_CTRL reads and normal register/memory write
 * paths. Pending IRQs stay LLE: resume can otherwise request a branch or
 * enter an exception within the call. All validation precedes I/O. */
static int intrman_interrupt_HLE(bool resume)
{
	u32 target, table, stub, output, state, cycles, extra, done;
	bool interp;
	/* Reject the common IRQ-context fallback before scanning/verifying
	 * module code. These backing-word checks have no device side effects. */
	if ((psxRegs.CP0.n.Status & 0x10000) ||
		(psxHu32(HW_IREG) & psxHu32(HW_IMASK)))
		return 0;
	if (!irxHLEModuleResolve(IRX_INTRMAN0, IRX_INTRMAN1, 0x0102, resume ? 18 : 17, resume ? 20 : 44,
		resume ? 0x088b48b1524b34bcULL : 0x544a74de518f8bf0ULL, &interp, &target, &table, &stub))
		return 0;
	output = a0;
	state = psxHu32(HW_ICTRL);
	if (!resume && output && ((output & 3) || !irxHLERam(output, 4) ||
		irxHLEOverlap(output, 4, target, 44) ||
		irxHLEOverlap(output, 4, table, stub + 8 - table)))
		return 0;
	extra = interp ? 1 : 0;
	cycles = (resume ? 5 : 9 + (output ? 1 : 0) + (state ? 0 : 1)) + extra;
	if ((s32)(psxRegs.iopNextEventCycle - psxRegs.cycle) <= (s32)cycles ||
		psxRegs.iopCycleEE <= (s32)(cycles * 8))
		return 0;

	/* Reach the third instruction, the hardware access, including the
	 * interpreter's not-yet-executed import delay slot. Use the actual
	 * device path rather than editing the backing word. */
	done = 3 + extra;
	psxRegs.cycle += done;
	psxRegs.iopCycleEE -= done * 8;
	v0 = 0xbf801078;
	pc = target + 12;
	if (resume)
	{
		psxRegs.code = 0xac440000;
		iopMemWrite32(0xbf801078, output);
	}
	else
	{
		psxRegs.code = 0x8c430000;
		state = iopMemRead32(0xbf801078);
		psxRegs.GPR.n.v1 = state;
		if (output)
		{
			psxRegs.cycle += 3;
			psxRegs.iopCycleEE -= 24;
			done += 3;
			pc = target + 24;
			psxRegs.code = 0xac830000;
			iopMemWrite32(output, state);
		}
	}
	v0 = resume || state ? 0 : (u32)-102;
	pc = ra;
	psxRegs.code = resume ? 0x00001021 : 0;
	psxRegs.cycle += cycles - done;
	psxRegs.iopCycleEE -= (cycles - done) * 8;
	if (interp)
		iopEventTest();
	return 2;
}

static int intrman_CpuSuspendIntr_HLE(void)
{
	return intrman_interrupt_HLE(false);
}

static int intrman_CpuResumeIntr_HLE(void)
{
	return intrman_interrupt_HLE(true);
}

/* TIMRMAN 1.1 verified counter accessor. Timer IDs encode MMIO addresses;
 * accept only its six counter registers. Other IDs stay with native code. */
static int timrman_GetTimerCounter_HLE(void)
{
	u32 address, target, cycles, extra, done;
	bool interp, wide;
	address = a0 << 2;
	switch (address)
	{
		case 0xbf801100: case 0xbf801110: case 0xbf801120:
		case 0xbf801480: case 0xbf801490: case 0xbf8014a0:
			break;
		default: return 0;
	}
	if ((psxRegs.CP0.n.Status & 0x10000) ||
		(psxHu32(HW_ICTRL) && (psxHu32(HW_IREG) & psxHu32(HW_IMASK))))
		return 0;
	if (!irxHLEModuleResolve(IRX_W('t', 'i', 'm', 'r'), IRX_W('m', 'a', 'n', 0),
		0x0101, 10, 48, 0x6c38f816b2c92335ULL, &interp, &target, NULL, NULL))
		return 0;
	/* A native backend may hand only the import stub to the interpreter.
	 * That does not establish interpreter timing for the target routine.
	 * Keep such mixed paths native until their MMIO contract is verified. */
	if (interp && psxCpu != &psxInt)
		return 0;
	extra = interp ? 1 : 0;
	cycles = 9 + extra;
	if ((s32)(psxRegs.iopNextEventCycle - psxRegs.cycle) <= (s32)cycles ||
		psxRegs.iopCycleEE <= (s32)(cycles * 8))
		return 0;
	wide = address > 0xbf80147f;
	/* The interpreter timestamps the seventh instruction (plus its pending
	 * import delay slot). Native x86 charges the first six-instruction branch
	 * block before the load, then the remaining three at JR. Keep each
	 * backend's existing counter-read timestamp rather than shifting values. */
	done = interp ? 8 : 6;
	psxRegs.cycle += done;
	psxRegs.iopCycleEE -= done * 8;
	a0 = address;
	v0 = wide;
	pc = target + (wide ? 0x1c : 0x28);
	psxRegs.code = wide ? 0x8c820000 : 0x94820000;
	v0 = wide ? iopMemRead32(address) : iopMemRead16(address);
	pc = ra;
	psxRegs.code = 0;
	psxRegs.cycle += cycles - done;
	psxRegs.iopCycleEE -= (cycles - done) * 8;
	if (interp)
		iopEventTest();
	return 2;
}
