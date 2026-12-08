// SPDX-License-Identifier: GPL-2.0-or-later
//
// The libretro core's host file access through the frontend's virtual file
// system (RetroArch's VFS: Android's storage access framework, archives,
// network shares...). When the frontend offers VFS v3 or newer, the native
// file and directory functions of fs_utils and cross go through it;
// otherwise they stay native.

#ifndef DOSBOX_FS_UTILS_LIBRETRO_H
#define DOSBOX_FS_UTILS_LIBRETRO_H

#include "dosbox_config.h"

#if C_LIBRETRO

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "utils/fs_utils.h"

struct retro_vfs_interface;

// The frontend's interface and its version, or nullptr to stay native
void LRVFS_SetInterface(const retro_vfs_interface* vfs, unsigned version);
bool LRVFS_Active();

// The whole file, or nothing when it cannot be read
std::optional<std::vector<uint8_t>> LRVFS_ReadFile(const std::string& path);

// Whether the path is there, and whether it is a directory
bool LRVFS_Stat(const char* path, bool& is_directory);

bool LRVFS_RenameFileOrDirectory(const char* old_path, const char* new_path);
bool LRVFS_PathExists(const char* path);
uint16_t LRVFS_CreateDir(const char* path);
bool LRVFS_RemoveDir(const char* path);
uint16_t LRVFS_GetAttributes(const char* path, FatAttributeFlags& attributes);
uint16_t LRVFS_SetAttributes(const char* path, const FatAttributeFlags attributes);

NativeFileHandle LRVFS_OpenFile(const char* path, const bool write_access);
NativeFileHandle LRVFS_CreateFile(const char* path);
NativeIoResult LRVFS_ReadFile(const NativeFileHandle handle, uint8_t* buffer,
                              const int64_t num_bytes_requested);
NativeIoResult LRVFS_WriteFile(const NativeFileHandle handle, const uint8_t* buffer,
                               const int64_t num_bytes_requested);
int64_t LRVFS_SeekFile(const NativeFileHandle handle, const int64_t offset,
                       const NativeSeek type);
void LRVFS_CloseFile(const NativeFileHandle handle);
bool LRVFS_TruncateFile(const NativeFileHandle handle);
DosDateTime LRVFS_GetFileTime(const NativeFileHandle handle);
void LRVFS_SetFileTime(const NativeFileHandle handle, const uint16_t date,
                       const uint16_t time);
bool LRVFS_DeleteFile(const char* path);
uint32_t LRVFS_GetFileSize(const NativeFileHandle handle);

// Directory listing (cross.h's open_directory and friends)
void* LRVFS_OpenDir(const char* path);
bool LRVFS_ReadDir(void* dir, std::string& name, bool& is_directory);
void LRVFS_CloseDir(void* dir);

// Native file functions: through the VFS when it is active
#define LRVFS_ROUTE(call) \
	do { \
		if (LRVFS_Active()) { \
			return call; \
		} \
	} while (0)

#else

#define LRVFS_ROUTE(call) \
	do { \
	} while (0)

#endif

#endif
