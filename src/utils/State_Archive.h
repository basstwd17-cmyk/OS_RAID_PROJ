#ifndef STATE_ARCHIVE_H
#define STATE_ARCHIVE_H

#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace Utils
{
	// One code path writes and reads a device state file, so both directions always
	// visit the same fields in the same order. A checksum closes each part.
	class State_Archive
	{
	public:
		State_Archive(const std::string& path, bool loading) : path(path), loading(loading), buffer(1 << 20)
		{
			file.rdbuf()->pubsetbuf(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			file.open(path, std::ios::binary | (loading ? std::ios::in : std::ios::out | std::ios::trunc));
			if (!file) throw std::runtime_error("Cannot open device state file: " + path);
		}

		bool Loading() const { return loading; }
		uint64_t Checksum() const { return checksum; }

		// Variable-length integer. Adding one makes the all-ones "unmapped" markers one byte long.
		template <typename T> void Value(T& value)
		{
			uint64_t raw = loading ? 0 : static_cast<uint64_t>(value) + 1;
			if (loading) {
				unsigned shift = 0;
				unsigned char part;
				do {
					part = Get();
					if (shift > 63) Fail("invalid integer");
					raw |= static_cast<uint64_t>(part & 0x7f) << shift;
					shift += 7;
				} while (part & 0x80);
				value = static_cast<T>(raw - 1);
				if (static_cast<uint64_t>(value) != raw - 1) Fail("value does not fit its field");
			} else {
				while (raw >= 0x80) { Put(static_cast<unsigned char>(raw | 0x80)); raw >>= 7; }
				Put(static_cast<unsigned char>(raw));
			}
		}

		// Index or length that must not exceed limit.
		uint64_t Bounded(uint64_t value, uint64_t limit)
		{
			Value(value);
			if (value > limit) Fail("index or length out of range");
			return value;
		}

		void Real(double& value)
		{
			unsigned char bytes[sizeof(double)];
			std::memcpy(bytes, &value, sizeof(double));
			for (unsigned char& byte : bytes) { if (loading) byte = Get(); else Put(byte); }
			std::memcpy(&value, bytes, sizeof(double));
		}

		void Text(std::string& value)
		{
			value.resize(static_cast<size_t>(Bounded(value.size(), 1 << 16)));
			for (char& c : value) { if (loading) c = static_cast<char>(Get()); else Put(static_cast<unsigned char>(c)); }
		}

		void Bits(std::vector<bool>& bits, uint64_t limit)
		{
			bits.resize(static_cast<size_t>(Bounded(bits.size(), limit)));
			for (size_t start = 0; start < bits.size(); start += 8) {
				unsigned char byte = loading ? Get() : 0;
				for (size_t i = start; i < bits.size() && i < start + 8; ++i) {
					if (loading) bits[i] = (byte >> (i - start)) & 1;
					else if (bits[i]) byte |= static_cast<unsigned char>(1u << (i - start));
				}
				if (!loading) Put(byte);
			}
		}

		void Section(const std::string& name)
		{
			std::string found = name;
			Text(found);
			if (found != name) Fail("expected section " + name);
		}

		// Ends the current part, checks its checksum and starts a new one.
		uint64_t Close_part()
		{
			const uint64_t computed = checksum;
			uint64_t stored = computed;
			for (unsigned i = 0; i < 8; ++i) {
				if (loading) stored = (stored & ~(uint64_t(0xff) << (8 * i))) | (static_cast<uint64_t>(Get()) << (8 * i));
				else Put(static_cast<unsigned char>(computed >> (8 * i)));
			}
			if (stored != computed) Fail("checksum mismatch");
			checksum = Seed();
			return computed;
		}

		// Reads past the unused tail of the last part, keeping its checksum verified.
		void Skip_to_checksum()
		{
			const std::streamoff here = file.tellg();
			file.seekg(0, std::ios::end);
			std::streamoff remaining = static_cast<std::streamoff>(file.tellg()) - here - 8;
			file.seekg(here);
			while (remaining-- > 0) Get();
		}

		void Finish()
		{
			if (loading) {
				if (file.peek() != std::char_traits<char>::eof()) Fail("unexpected trailing data");
			} else {
				file.flush();
				if (!file) Fail("write error (disk full?)");
			}
			file.close();
		}

		[[noreturn]] void Fail(const std::string& reason) const
		{
			throw std::runtime_error("Device state file " + path + ": " + reason);
		}

	private:
		static uint64_t Seed() { return 1469598103934665603ULL; } // FNV-1a
		void Mix(unsigned char byte) { checksum = (checksum ^ byte) * 1099511628211ULL; }
		void Put(unsigned char byte)
		{
			if (file.rdbuf()->sputc(static_cast<char>(byte)) == std::char_traits<char>::eof()) Fail("write error (disk full?)");
			Mix(byte);
		}
		unsigned char Get()
		{
			const int byte = file.rdbuf()->sbumpc();
			if (byte == std::char_traits<char>::eof()) Fail("truncated file");
			Mix(static_cast<unsigned char>(byte));
			return static_cast<unsigned char>(byte);
		}

		std::string path;
		bool loading;
		std::vector<char> buffer; // must outlive file
		std::fstream file;
		uint64_t checksum = Seed();
	};
}

#endif // !STATE_ARCHIVE_H
