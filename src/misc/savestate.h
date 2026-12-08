// SPDX-License-Identifier: GPL-2.0-or-later
//
// Save states of the emulated machine, for the libretro core.
//
// Each part of the machine registers one function that walks its state
// through a StateArchive, which either writes it out or reads it back, so
// a part's saving and loading cannot drift apart.
//
// A state can only be loaded into the same build of the core, with the same
// machine settings, and with the emulator at the same depth of nested runs
// (DOSBox runs DOS programs from inside its own C++ code, the shell and the
// interrupt callbacks, whose stack frames a state cannot hold).

#ifndef DOSBOX_SAVESTATE_H
#define DOSBOX_SAVESTATE_H

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

class StateArchive {
public:
	// Writing into out
	explicit StateArchive(std::vector<uint8_t>& out) : out_(&out) {}

	// Reading from data
	StateArchive(const uint8_t* data, size_t size)
	        : in_(data),
	          left_(size)
	{}

	bool IsLoading() const
	{
		return out_ == nullptr;
	}
	bool IsSaving() const
	{
		return out_ != nullptr;
	}

	// False once a read ran past the end
	bool Good() const
	{
		return good_;
	}

	// A part that finds the state does not fit the machine
	void Fail()
	{
		good_ = false;
	}

	// Reading: where it is, what is left, and skipping ahead
	const uint8_t* Position() const
	{
		return in_;
	}
	size_t Left() const
	{
		return left_;
	}
	void Skip(size_t size)
	{
		if (size > left_) {
			good_ = false;
			return;
		}
		in_ += size;
		left_ -= size;
	}

	void Bytes(void* data, size_t size)
	{
		if (out_) {
			const auto* p = static_cast<const uint8_t*>(data);
			out_->insert(out_->end(), p, p + size);
			return;
		}
		if (size > left_) {
			good_ = false;
			std::memset(data, 0, size);
			return;
		}
		std::memcpy(data, in_, size);
		in_ += size;
		left_ -= size;
	}

	// Plain data. Register unions of bit views are not trivially copyable
	// to the compiler though they are only bytes: what owns memory (a string,
	// a vector) is told apart by its destructor instead
	template <typename T>
	void Pod(T& value)
	{
		static_assert(std::is_trivially_destructible_v<T> &&
		                      !std::is_polymorphic_v<T>,
		              "Only plain data can be saved as bytes");
		Bytes(&value, sizeof(T));
	}

	// Data that is only bytes, though not trivially copyable to the compiler
	// (register unions of bit views): the caller makes sure it owns nothing
	// and handles any host pointer in it
	template <typename T>
	void Raw(T& value)
	{
		static_assert(!std::is_polymorphic_v<T>, "Not with a virtual table");
		Bytes(&value, sizeof(T));
	}

	template <typename T, size_t N>
	void Array(T (&values)[N])
	{
		Pod(values);
	}

	// A vector of plain data, its size included
	template <typename T>
	void Vector(std::vector<T>& values)
	{
		static_assert(std::is_trivially_destructible_v<T> &&
		                      !std::is_polymorphic_v<T>,
		              "Only plain data can be saved as bytes");
		uint64_t n = values.size();
		Pod(n);
		if (IsLoading()) {
			if (!good_ || n > left_ / (sizeof(T) ? sizeof(T) : 1)) {
				good_ = false;
				return;
			}
			values.resize(static_cast<size_t>(n));
		}
		if (n) {
			Bytes(values.data(), static_cast<size_t>(n) * sizeof(T));
		}
	}

	void String(std::string& value)
	{
		uint32_t n = static_cast<uint32_t>(value.size());
		Pod(n);
		if (IsLoading()) {
			if (!good_ || n > left_) {
				good_ = false;
				return;
			}
			value.resize(n);
		}
		if (n) {
			Bytes(value.data(), n);
		}
	}

	// A pointer to a function or a static object of the core, kept as its
	// distance from a fixed point of the core: the same in every run of
	// the same build, wherever the core is loaded
	template <typename T>
	void CodePointer(T*& pointer)
	{
		int64_t offset = 0;
		if (out_) {
			offset = pointer ? static_cast<int64_t>(
			                           reinterpret_cast<uintptr_t>(pointer) -
			                           Anchor())
			                 : INT64_MIN;
		}
		Pod(offset);
		if (IsLoading()) {
			pointer = (offset == INT64_MIN)
			                ? nullptr
			                : reinterpret_cast<T*>(Anchor() +
			                                       static_cast<uintptr_t>(offset));
		}
	}

	// Plain data that points into itself (as an emulated chip's slots point
	// at its channels): saved with the address it had, and its pointers into
	// itself moved to where it is now when loaded
	template <typename T>
	void SelfRelative(T& value)
	{
		static_assert(std::is_trivially_copyable_v<T>,
		              "Only plain data can be saved as bytes");
		uint64_t base = reinterpret_cast<uintptr_t>(&value);
		Pod(base);
		Pod(value);
		if (!IsLoading() || !good_) {
			return;
		}
		const auto now   = reinterpret_cast<uintptr_t>(&value);
		auto* words      = reinterpret_cast<uint8_t*>(&value);
		const auto count = sizeof(T) / sizeof(uintptr_t);
		for (size_t i = 0; i < count; ++i) {
			uintptr_t word = 0;
			std::memcpy(&word, words + i * sizeof(uintptr_t), sizeof(word));
			if (word >= base && word <= base + sizeof(T)) {
				word = word - static_cast<uintptr_t>(base) + now;
				std::memcpy(words + i * sizeof(uintptr_t), &word, sizeof(word));
			}
		}
	}

private:
	static uintptr_t Anchor();

	std::vector<uint8_t>* out_ = nullptr;
	const uint8_t* in_         = nullptr;
	size_t left_               = 0;
	bool good_                 = true;
};

using SaveStateFunction = void (*)(StateArchive&);

// The order parts are saved and loaded in: a part that builds on another's
// state when loading comes after it
enum class SaveStateOrder : int {
	First    = 0,
	Memory   = 10,
	Cpu      = 20,
	Paging   = 30,
	Hardware = 40,
	Video    = 50,
	// After everything that can change the video card's state
	VideoFinish = 95,
	Audio    = 60,
	Dos      = 70,
	Last     = 100,
};

// Registers (or replaces) a part of the machine
void SAVESTATE_Register(const char* name, SaveStateOrder order,
                        SaveStateFunction function);

// What a state must match to load: the frontend's description of the
// machine settings (those that change what the parts are)
void SAVESTATE_SetSignature(const std::string& signature);

// The depth of nested emulation loops, and where each one started
void SAVESTATE_EnterRun(uint32_t cs, uint32_t eip);
void SAVESTATE_LeaveRun();

// A device whose state cannot be saved yet: no state is saved while it is
// part of the machine (the description names it to the user)
void SAVESTATE_Unsupported(const std::string& description);

// False, with the reason, when the machine cannot be saved
bool SAVESTATE_Save(std::vector<uint8_t>& out, std::string* error = nullptr);
bool SAVESTATE_Load(const uint8_t* data, size_t size, std::string& error);

// True while a state is being loaded (for parts that must not react to the
// values they are given then)
bool SAVESTATE_IsLoading();

#endif
