// SPDX-License-Identifier: GPL-2.0-or-later
//
// ZIP content for the libretro core: DOSBox Staging mounts folders, not
// archives, so a game's .zip is unpacked once into a folder of its own and
// that folder is mounted. Stored and deflated entries, as DOS game archives
// have them; the deflate through zlib-ng, which DOSBox Staging links already.

#include "zip_extract.h"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <string>
#include <vector>

#include "dosbox_config.h"
#include "misc/fs_utils_libretro.h"
#if C_ZLIB_NG
#include <zlib-ng.h>
#define ZIP_STREAM zng_stream
#define ZIP_INFLATE_INIT2 zng_inflateInit2
#define ZIP_INFLATE zng_inflate
#define ZIP_INFLATE_END zng_inflateEnd
#else
#include <zlib.h>
#define ZIP_STREAM z_stream
#define ZIP_INFLATE_INIT2 inflateInit2
#define ZIP_INFLATE inflate
#define ZIP_INFLATE_END inflateEnd
#endif

namespace fs = std::filesystem;

namespace {

// Frontend paths are UTF-8, on Windows too
fs::path utf8_path(const std::string& s)
{
	return fs::path(std::u8string(s.begin(), s.end()));
}

std::string path_text(const fs::path& p)
{
	const auto u8 = p.u8string();
	return std::string(u8.begin(), u8.end());
}

uint16_t u16(const uint8_t* p)
{
	return static_cast<uint16_t>(p[0] | p[1] << 8);
}

uint32_t u32(const uint8_t* p)
{
	return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16) |
	       static_cast<uint32_t>(p[3]) << 24;
}

bool inflate_raw(const uint8_t* in, const size_t in_size, std::vector<uint8_t>& out)
{
	ZIP_STREAM z = {};
	if (ZIP_INFLATE_INIT2(&z, -15) != Z_OK) {
		return false;
	}
	z.next_in   = const_cast<uint8_t*>(in);
	z.avail_in  = static_cast<uint32_t>(in_size);
	z.next_out  = out.data();
	z.avail_out = static_cast<uint32_t>(out.size());
	const int rc = ZIP_INFLATE(&z, Z_FINISH);
	const bool ok = (rc == Z_STREAM_END) && z.total_out == out.size();
	ZIP_INFLATE_END(&z);
	return ok;
}

// A name from the archive as a path inside `dest`: no absolute paths and
// no "..", backslashes as separators
bool safe_path(const fs::path& dest, std::string name, fs::path& out)
{
	for (auto& c : name) {
		if (c == '\\') {
			c = '/';
		}
	}
	const fs::path rel = fs::path(name).lexically_normal();
	if (rel.empty() || rel.is_absolute() || rel.has_root_name()) {
		return false;
	}
	for (const auto& part : rel) {
		if (part == "..") {
			return false;
		}
	}
	out = dest / rel;
	return true;
}

} // namespace

bool ZIP_Extract(const std::string& zip_path, const std::string& dest_dir,
                 std::string& error)
{
	// Through the frontend's VFS when it has one
	std::vector<uint8_t> data;
	if (LRVFS_Active()) {
		auto read = LRVFS_ReadFile(zip_path);
		if (!read) {
			error = "cannot open " + zip_path;
			return false;
		}
		data = std::move(*read);
	} else {
		std::ifstream file(utf8_path(zip_path), std::ios::binary);
		if (!file) {
			error = "cannot open " + zip_path;
			return false;
		}
		data.assign(std::istreambuf_iterator<char>(file),
		            std::istreambuf_iterator<char>());
	}

	// The end of central directory record, searched back over its comment
	constexpr size_t EocdSize = 22;
	if (data.size() < EocdSize) {
		error = "not a ZIP file";
		return false;
	}
	size_t eocd = data.size() - EocdSize;
	const size_t lowest = data.size() > EocdSize + 0xFFFF ? data.size() - EocdSize - 0xFFFF : 0;
	while (u32(&data[eocd]) != 0x06054b50) {
		if (eocd == lowest) {
			error = "not a ZIP file";
			return false;
		}
		--eocd;
	}
	const unsigned entries = u16(&data[eocd + 10]);
	size_t at              = u32(&data[eocd + 16]);

	const fs::path dest = utf8_path(dest_dir);
	std::error_code ec;
	fs::create_directories(dest, ec);

	for (unsigned i = 0; i < entries; ++i) {
		if (at + 46 > data.size() || u32(&data[at]) != 0x02014b50) {
			error = "damaged central directory";
			return false;
		}
		const uint16_t method   = u16(&data[at + 10]);
		const uint32_t packed   = u32(&data[at + 20]);
		const uint32_t size     = u32(&data[at + 24]);
		const uint16_t name_len = u16(&data[at + 28]);
		const uint16_t extra    = u16(&data[at + 30]);
		const uint16_t comment  = u16(&data[at + 32]);
		const uint32_t local    = u32(&data[at + 42]);
		if (at + 46 + name_len > data.size()) {
			error = "damaged central directory";
			return false;
		}
		const std::string name(reinterpret_cast<const char*>(&data[at + 46]), name_len);
		at += 46 + name_len + extra + comment;

		fs::path target;
		if (!safe_path(dest, name, target)) {
			continue;
		}
		if (name.back() == '/' || name.back() == '\\') {
			fs::create_directories(target, ec);
			continue;
		}
		if (local + 30 > data.size() || u32(&data[local]) != 0x04034b50) {
			error = "damaged entry " + name;
			return false;
		}
		const size_t start = local + 30 + u16(&data[local + 26]) + u16(&data[local + 28]);
		if (start + packed > data.size()) {
			error = "damaged entry " + name;
			return false;
		}

		std::vector<uint8_t> out(size);
		if (method == 0) {
			if (packed != size) {
				error = "damaged entry " + name;
				return false;
			}
			std::memcpy(out.data(), &data[start], size);
		} else if (method == 8) {
			if (!inflate_raw(&data[start], packed, out)) {
				error = "cannot unpack " + name;
				return false;
			}
		} else {
			error = "unsupported compression in " + name;
			return false;
		}

		fs::create_directories(target.parent_path(), ec);
		std::ofstream f(target, std::ios::binary);
		f.write(reinterpret_cast<const char*>(out.data()),
		        static_cast<std::streamsize>(out.size()));
		if (!f) {
			error = "cannot write " + path_text(target);
			return false;
		}
	}
	return true;
}
