// SPDX-License-Identifier: GPL-2.0-or-later

#include "misc/savestate.h"

#include <algorithm>
#include <utility>

#include "dosbox.h"

namespace {

struct Part {
	std::string name;
	SaveStateOrder order;
	SaveStateFunction function;
};

std::vector<Part>& parts()
{
	static std::vector<Part> list;
	return list;
}

std::string signature;

// Where each nested emulation loop started (CS << 32 | EIP)
std::vector<uint64_t> runs;

bool loading = false;

// The devices of the machine whose state cannot be saved
std::vector<std::string> unsupported;

constexpr char Magic[8]   = {'D', 'B', 'S', 'S', 'T', 'A', 'T', 'E'};
constexpr uint32_t Format = 1;

void anchor() {}

struct Header {
	bool valid = true;
	std::string build;
	std::string signature;
	std::vector<uint64_t> runs;
};

void walk_header(StateArchive& ar, Header& h)
{
	char magic[sizeof(Magic)];
	std::memcpy(magic, Magic, sizeof(Magic));
	ar.Array(magic);
	uint32_t format = Format;
	ar.Pod(format);
	ar.String(h.build);
	ar.String(h.signature);
	ar.Vector(h.runs);
	if (ar.IsLoading()) {
		h.valid = ar.Good() &&
		          std::memcmp(magic, Magic, sizeof(Magic)) == 0 &&
		          format == Format;
	}
}

using SectionData = std::pair<const uint8_t*, size_t>;

// The parts' data after the header, by name
bool read_sections(StateArchive& ar,
                   std::vector<std::pair<std::string, SectionData>>& sections)
{
	while (ar.Good() && ar.Left() > 0) {
		std::string name;
		ar.String(name);
		if (name.empty()) {
			// The end (what follows is the frontend's padding)
			return ar.Good();
		}
		uint64_t length = 0;
		ar.Pod(length);
		if (!ar.Good() || length > ar.Left()) {
			return false;
		}
		sections.push_back({name, {ar.Position(), static_cast<size_t>(length)}});
		ar.Skip(static_cast<size_t>(length));
	}
	return ar.Good();
}

// Loads every part from the sections; the name of the part that failed, or
// empty
std::string load_parts(const std::vector<std::pair<std::string, SectionData>>& sections)
{
	loading = true;
	for (const auto& part : parts()) {
		const auto found = std::find_if(sections.begin(),
		                                sections.end(),
		                                [&](const auto& s) {
			                                return s.first == part.name;
		                                });
		if (found == sections.end()) {
			loading = false;
			return part.name;
		}
		StateArchive in(found->second.first, found->second.second);
		part.function(in);
		if (!in.Good()) {
			loading = false;
			return part.name;
		}
	}
	loading = false;
	return {};
}

} // namespace

uintptr_t StateArchive::Anchor()
{
	return reinterpret_cast<uintptr_t>(&anchor);
}

void SAVESTATE_Register(const char* name, const SaveStateOrder order,
                        const SaveStateFunction function)
{
	auto& list = parts();
	for (auto& part : list) {
		if (part.name == name) {
			part.order    = order;
			part.function = function;
			return;
		}
	}
	list.push_back({name, order, function});
	std::stable_sort(list.begin(), list.end(), [](const Part& a, const Part& b) {
		return static_cast<int>(a.order) < static_cast<int>(b.order);
	});
}

void SAVESTATE_SetSignature(const std::string& value)
{
	signature = value;
	unsupported.clear(); // a new machine: its devices register again
}

void SAVESTATE_Unsupported(const std::string& description)
{
	if (std::find(unsupported.begin(), unsupported.end(), description) ==
	    unsupported.end()) {
		unsupported.push_back(description);
	}
}

void SAVESTATE_EnterRun(const uint32_t cs, const uint32_t eip)
{
	runs.push_back(static_cast<uint64_t>(cs) << 32 | eip);
}

void SAVESTATE_LeaveRun()
{
	if (!runs.empty()) {
		runs.pop_back();
	}
}

bool SAVESTATE_IsLoading()
{
	return loading;
}

bool SAVESTATE_Save(std::vector<uint8_t>& out, std::string* error)
{
	out.clear();
	if (!unsupported.empty()) {
		if (error) {
			*error = "save states do not support the " + unsupported.front() + " yet";
		}
		return false;
	}
	StateArchive ar(out);

	Header h = {};
	h.build     = DOSBOX_GetDetailedVersion();
	h.signature = signature;
	h.runs      = runs;
	walk_header(ar, h);

	for (const auto& part : parts()) {
		std::string name = part.name;
		ar.String(name);
		// The part's size, filled in once it is written
		const size_t size_at = out.size();
		uint64_t size        = 0;
		ar.Pod(size);
		const size_t start = out.size();
		part.function(ar);
		if (!ar.Good()) {
			if (error) {
				*error = "the " + part.name + " cannot be saved";
			}
			out.clear();
			return false;
		}
		size = out.size() - start;
		std::memcpy(out.data() + size_at, &size, sizeof(size));
	}
	std::string end;
	ar.String(end);
	return true;
}

bool SAVESTATE_Load(const uint8_t* data, const size_t size, std::string& error)
{
	StateArchive ar(data, size);
	Header h = {};
	walk_header(ar, h);
	if (!h.valid) {
		error = "not a DOSBox Staging state";
		return false;
	}
	if (h.build != DOSBOX_GetDetailedVersion()) {
		error = "the state is from another build of the core (" + h.build + ")";
		return false;
	}
	if (h.signature != signature) {
		error = "the state was saved with other machine settings";
		return false;
	}
	if (h.runs != runs) {
		error = "the state was saved while another program was running "
		        "(start the game the same way to load it)";
		return false;
	}

	std::vector<std::pair<std::string, SectionData>> sections;
	if (!read_sections(ar, sections)) {
		error = "the state is cut short";
		return false;
	}
	for (const auto& part : parts()) {
		const bool has = std::any_of(sections.begin(),
		                             sections.end(),
		                             [&](const auto& s) {
			                             return s.first == part.name;
		                             });
		if (!has) {
			error = "the state has no " + part.name;
			return false;
		}
	}

	// The machine as it is, to go back to should a part fail to load
	std::vector<uint8_t> backup;
	SAVESTATE_Save(backup);

	const auto failed = load_parts(sections);
	if (failed.empty()) {
		return true;
	}
	error = "the state's " + failed + " is damaged";

	StateArchive back(backup.data(), backup.size());
	Header ignored = {};
	walk_header(back, ignored);
	std::vector<std::pair<std::string, SectionData>> backup_sections;
	if (read_sections(back, backup_sections)) {
		load_parts(backup_sections);
	}
	return false;
}
