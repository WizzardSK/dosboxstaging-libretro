// SPDX-License-Identifier: GPL-2.0-or-later

#include "misc/fs_utils_libretro.h"

#include <cstring>
#include <ctime>

#include <libretro.h>

#include "dos/dos.h"
#include "misc/cross.h"

namespace {

const retro_vfs_interface* vfs = nullptr;
unsigned vfs_version           = 0;

// Open files: a handle is its index here, plus one (so no handle is 0 or
// the invalid handle). DOS files are opened and closed on the emulator's
// thread only.
struct OpenFile {
	retro_vfs_file_handle* file = nullptr;
	std::string path;
};
std::vector<OpenFile> open_files;

NativeFileHandle to_handle(const size_t index)
{
#if defined(WIN32)
	return reinterpret_cast<NativeFileHandle>(static_cast<intptr_t>(index + 1));
#else
	return static_cast<NativeFileHandle>(index + 1);
#endif
}

OpenFile* from_handle(const NativeFileHandle handle)
{
#if defined(WIN32)
	const auto value = reinterpret_cast<intptr_t>(handle);
#else
	const auto value = static_cast<intptr_t>(handle);
#endif
	if (value < 1 || static_cast<size_t>(value) > open_files.size()) {
		return nullptr;
	}
	auto& entry = open_files[static_cast<size_t>(value - 1)];
	return entry.file ? &entry : nullptr;
}

NativeFileHandle open_with(const char* path, const unsigned mode)
{
	if (!path || !*path) {
		return InvalidNativeFileHandle;
	}
	auto* file = vfs->open(path, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	if (!file) {
		return InvalidNativeFileHandle;
	}
	size_t index = 0;
	while (index < open_files.size() && open_files[index].file) {
		++index;
	}
	if (index == open_files.size()) {
		open_files.emplace_back();
	}
	open_files[index] = {file, path};
	return to_handle(index);
}

int stat_flags(const char* path)
{
	if (!path || !*path) {
		return 0;
	}
	int32_t size = 0;
	return vfs->stat(path, &size);
}

// A path without the separator at its end (as a DOS directory's may have),
// which some file systems would not find
std::string without_trailing_separator(const char* path)
{
	std::string p = path ? path : "";
	while (p.size() > 1 && (p.back() == '/' || p.back() == '\\')) {
		if (p.size() == 3 && p[1] == ':') {
			break; // a Windows drive's root
		}
		p.pop_back();
	}
	return p;
}

} // namespace

// (Not "interface": a macro on Windows)
void LRVFS_SetInterface(const retro_vfs_interface* frontend_vfs, const unsigned version)
{
	vfs         = (frontend_vfs && version >= 3) ? frontend_vfs : nullptr;
	vfs_version = vfs ? version : 0;
}

bool LRVFS_Active()
{
	return vfs != nullptr;
}

std::optional<std::vector<uint8_t>> LRVFS_ReadFile(const std::string& path)
{
	if (!vfs) {
		return {};
	}
	auto* file = vfs->open(path.c_str(),
	                       RETRO_VFS_FILE_ACCESS_READ,
	                       RETRO_VFS_FILE_ACCESS_HINT_NONE);
	if (!file) {
		return {};
	}
	const int64_t size = vfs->size(file);
	std::vector<uint8_t> data;
	if (size > 0) {
		data.resize(static_cast<size_t>(size));
		int64_t done = 0;
		while (done < size) {
			const auto n = vfs->read(file, data.data() + done, size - done);
			if (n <= 0) {
				break;
			}
			done += n;
		}
		data.resize(static_cast<size_t>(done));
	}
	vfs->close(file);
	return data;
}

bool LRVFS_Stat(const char* path, bool& is_directory)
{
	const auto flags = stat_flags(without_trailing_separator(path).c_str());
	is_directory     = flags & RETRO_VFS_STAT_IS_DIRECTORY;
	return flags & RETRO_VFS_STAT_IS_VALID;
}

bool LRVFS_RenameFileOrDirectory(const char* old_path, const char* new_path)
{
	return vfs->rename(old_path, new_path) == 0;
}

bool LRVFS_PathExists(const char* path)
{
	bool is_directory = false;
	return LRVFS_Stat(path, is_directory);
}

uint16_t LRVFS_CreateDir(const char* path)
{
	// 0 made, -2 already there
	return vfs->mkdir(without_trailing_separator(path).c_str()) == 0
	             ? DOSERR_NONE
	             : DOSERR_ACCESS_DENIED;
}

bool LRVFS_RemoveDir(const char* path)
{
	bool is_directory = false;
	if (!LRVFS_Stat(path, is_directory) || !is_directory) {
		return false;
	}
	return vfs->remove(without_trailing_separator(path).c_str()) == 0;
}

// The VFS keeps no DOS attributes: a file is "archive", read-only as the
// host has it (VFS v3 reports it)
uint16_t LRVFS_GetAttributes(const char* path, FatAttributeFlags& attributes)
{
	const auto flags = stat_flags(without_trailing_separator(path).c_str());
	if (!(flags & RETRO_VFS_STAT_IS_VALID)) {
		attributes = 0;
		return DOSERR_FILE_NOT_FOUND;
	}
	const bool is_directory = flags & RETRO_VFS_STAT_IS_DIRECTORY;
	attributes              = 0;
	attributes.directory    = is_directory;
	attributes.archive      = !is_directory;
	attributes.read_only    = !is_directory && (flags & RETRO_VFS_STAT_IS_READONLY);
	return DOSERR_NONE;
}

uint16_t LRVFS_SetAttributes(const char* path, const FatAttributeFlags attributes)
{
	bool is_directory = false;
	if (!LRVFS_Stat(path, is_directory)) {
		return DOSERR_FILE_NOT_FOUND;
	}
	// Only read-only can be kept, and only by VFS v5
	if (!is_directory && vfs_version >= 5 && vfs->set_readonly) {
		vfs->set_readonly(path, attributes.read_only ? 1 : 0);
	}
	return DOSERR_NONE;
}

NativeFileHandle LRVFS_OpenFile(const char* path, const bool write_access)
{
	return open_with(path,
	                 write_access ? (RETRO_VFS_FILE_ACCESS_READ_WRITE |
	                                 RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING)
	                              : RETRO_VFS_FILE_ACCESS_READ);
}

NativeFileHandle LRVFS_CreateFile(const char* path)
{
	return open_with(path, RETRO_VFS_FILE_ACCESS_READ_WRITE);
}

NativeIoResult LRVFS_ReadFile(const NativeFileHandle handle, uint8_t* buffer,
                              const int64_t num_bytes_requested)
{
	NativeIoResult ret = {};
	auto* f            = from_handle(handle);
	if (!f) {
		ret.error = true;
		return ret;
	}
	while (ret.num_bytes < num_bytes_requested) {
		const auto n = vfs->read(f->file,
		                         buffer + ret.num_bytes,
		                         num_bytes_requested - ret.num_bytes);
		if (n <= 0) {
			ret.error = n < 0;
			break;
		}
		ret.num_bytes += n;
	}
	return ret;
}

NativeIoResult LRVFS_WriteFile(const NativeFileHandle handle, const uint8_t* buffer,
                               const int64_t num_bytes_requested)
{
	NativeIoResult ret = {};
	auto* f            = from_handle(handle);
	if (!f) {
		ret.error = true;
		return ret;
	}
	while (ret.num_bytes < num_bytes_requested) {
		const auto n = vfs->write(f->file,
		                          buffer + ret.num_bytes,
		                          num_bytes_requested - ret.num_bytes);
		if (n <= 0) {
			ret.error = n < 0;
			break;
		}
		ret.num_bytes += n;
	}
	return ret;
}

int64_t LRVFS_SeekFile(const NativeFileHandle handle, const int64_t offset,
                       const NativeSeek type)
{
	auto* f = from_handle(handle);
	if (!f) {
		return NativeSeekFailed;
	}
	int whence = RETRO_VFS_SEEK_POSITION_START;
	switch (type) {
	case NativeSeek::Set: whence = RETRO_VFS_SEEK_POSITION_START; break;
	case NativeSeek::Current: whence = RETRO_VFS_SEEK_POSITION_CURRENT; break;
	case NativeSeek::End: whence = RETRO_VFS_SEEK_POSITION_END; break;
	}
	if (vfs->seek(f->file, offset, whence) < 0) {
		return NativeSeekFailed;
	}
	// RetroArch's seek gives 0, not the position, on success
	const auto position = vfs->tell(f->file);
	return position < 0 ? NativeSeekFailed : position;
}

void LRVFS_CloseFile(const NativeFileHandle handle)
{
	auto* f = from_handle(handle);
	if (!f) {
		return;
	}
	vfs->close(f->file);
	*f = {};
}

bool LRVFS_TruncateFile(const NativeFileHandle handle)
{
	auto* f = from_handle(handle);
	if (!f || !vfs->truncate) {
		return false;
	}
	const auto position = vfs->tell(f->file);
	if (position < 0) {
		return false;
	}
	return vfs->truncate(f->file, position) == 0;
}

DosDateTime LRVFS_GetFileTime(const NativeFileHandle handle)
{
	// Legal defaults when the frontend cannot tell (before VFS v5)
	DosDateTime ret = {};
	ret.time        = 1;
	ret.date        = 1;

	auto* f = from_handle(handle);
	int64_t mtime = 0;
	if (!f || vfs_version < 5 || !vfs->get_mtime ||
	    vfs->get_mtime(f->path.c_str(), &mtime) != 0) {
		return ret;
	}
	const auto seconds = static_cast<time_t>(mtime);
	struct tm datetime = {};
	if (!cross::localtime_r(&seconds, &datetime)) {
		return ret;
	}
	ret.time = DOS_PackTime(datetime);
	ret.date = DOS_PackDate(datetime);
	return ret;
}

void LRVFS_SetFileTime(const NativeFileHandle handle, const uint16_t date,
                       const uint16_t time)
{
	auto* f = from_handle(handle);
	if (!f || vfs_version < 5 || !vfs->set_mtime) {
		return;
	}
	auto datetime      = DOS_UnpackDateTime(date, time);
	const auto seconds = mktime(&datetime);
	if (seconds == -1) {
		return;
	}
	vfs->flush(f->file);
	vfs->set_mtime(f->path.c_str(), static_cast<int64_t>(seconds));
}

bool LRVFS_DeleteFile(const char* path)
{
	bool is_directory = false;
	if (!LRVFS_Stat(path, is_directory) || is_directory) {
		return false;
	}
	return vfs->remove(path) == 0;
}

uint32_t LRVFS_GetFileSize(const NativeFileHandle handle)
{
	auto* f = from_handle(handle);
	if (!f) {
		return 0;
	}
	const auto size = vfs->size(f->file);
	return size > 0 ? static_cast<uint32_t>(size) : 0;
}

void* LRVFS_OpenDir(const char* path)
{
	const auto p = without_trailing_separator(path);
	if (p.empty()) {
		return nullptr;
	}
	return vfs->opendir(p.c_str(), true);
}

bool LRVFS_ReadDir(void* dir, std::string& name, bool& is_directory)
{
	auto* d = static_cast<retro_vfs_dir_handle*>(dir);
	if (!d || !vfs->readdir(d)) {
		return false;
	}
	const char* n = vfs->dirent_get_name(d);
	name          = n ? n : "";
	is_directory  = vfs->dirent_is_dir(d);
	return true;
}

void LRVFS_CloseDir(void* dir)
{
	if (dir) {
		vfs->closedir(static_cast<retro_vfs_dir_handle*>(dir));
	}
}
