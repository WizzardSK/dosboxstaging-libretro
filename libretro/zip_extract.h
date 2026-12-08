// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef DOSBOX_LIBRETRO_ZIP_EXTRACT_H
#define DOSBOX_LIBRETRO_ZIP_EXTRACT_H

#include <string>

// Unpacks the ZIP file at zip_path into dest_dir (made if missing). False,
// with the reason in error, when the archive cannot be read or unpacked.
bool ZIP_Extract(const std::string& zip_path, const std::string& dest_dir,
                 std::string& error);

#endif
