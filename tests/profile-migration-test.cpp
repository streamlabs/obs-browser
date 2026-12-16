#include "profile-migration.hpp"

#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;

namespace {
void Check(bool result, const char *message)
{
	if (!result) {
		throw std::runtime_error(message);
	}
}

void Write(const fs::path &path, const std::string &value)
{
	fs::create_directories(path.parent_path());
	std::ofstream file;
	file.exceptions(std::ios::badbit | std::ios::failbit);
	file.open(path, std::ios::binary);
	file << value;
	file.close();
}

void Expect(const fs::path &path, const std::string &value)
{
	std::ifstream file(path, std::ios::binary);
	if (!file || std::string(std::istreambuf_iterator<char>(file), {}) != value) {
		throw std::runtime_error("unexpected contents of " + path.filename().string());
	}
}

void TestFresh(const fs::path &root)
{
	Check(!MigrateBrowserProfiles(root), "first launch without legacy data");
	Write(root / "LocalPrefs.json", "original preferences");
	Write(root / "Cookies", "mac cookies");
	Write(root / "Cookies-wal", "mac cookie WAL");
	Write(root / "Cookies-shm", "mac cookie SHM");
	Write(root / "IndexedDB/site.indexeddb.leveldb/CURRENT", "site database");
	Write(root / "IndexedDB/site.indexeddb.blob/1/00/2", "site blob");
	Write(root / "Local Storage/leveldb/CURRENT", "local");
	Write(root / "Session Storage/CURRENT", "session");
	const auto service = root / u8"obs_profile_cookies/café";
	Write(service / "Network/Cookies", "windows cookies");
	Write(service / "Network/Cookies-journal", "cookie journal");
	Write(service / "IndexedDB/site.indexeddb.leveldb/CURRENT", "service database");
	Write(service / "Preferences", "service preference");

	Check(MigrateBrowserProfiles(root), "legacy profile migrated");
	Expect(root / "Local State", "original preferences");
	Expect(root / "Default/Cookies", "mac cookies");
	Expect(root / "Default/Cookies-wal", "mac cookie WAL");
	Expect(root / "Default/Cookies-shm", "mac cookie SHM");
	Expect(root / "Default/IndexedDB/site.indexeddb.leveldb/CURRENT", "site database");
	Expect(root / "Default/IndexedDB/site.indexeddb.blob/1/00/2", "site blob");
	Expect(root / "Default/Local Storage/leveldb/CURRENT", "local");
	Expect(root / "Default/Session Storage/CURRENT", "session");
	const auto named = root / u8"obs_profile_cookies_café";
	Expect(named / "Network/Cookies", "windows cookies");
	Expect(named / "Network/Cookies-journal", "cookie journal");
	Expect(named / "IndexedDB/site.indexeddb.leveldb/CURRENT", "service database");
	Expect(named / "Preferences", "service preference");
	Expect(service / "Network/Cookies", "windows cookies");

	fs::remove(root / "Default/Cookies");
	Check(!MigrateBrowserProfiles(root), "completed migration was repeated");
	Check(!fs::exists(root / "Default/Cookies"), "signed-out cookies were restored");
}

void TestRetry(const fs::path &root)
{
	Write(root / "Cookies", "original");
	Write(root / "Network/Cookies", "network cookies");
	Write(root / "Network/Cookies-wal", "network WAL");
	Write(root / "Network/Reporting and NEL", "old network database");
	Write(root / "Network/Reporting and NEL-journal", "old network journal");
	Write(root / "IndexedDB/old.indexeddb.leveldb/CURRENT", "missing origin");
	Write(root / "IndexedDB/old.indexeddb.blob/1/00/1", "missing blob");
	Write(root / "IndexedDB/active.indexeddb.leveldb/CURRENT", "old site state");
	Write(root / "IndexedDB/active.indexeddb.blob/1/00/2", "old blob");
	Write(root / "Default/IndexedDB/active.indexeddb.leveldb/CURRENT", "new site state");
	Write(root / "LocalPrefs.json", "old preferences");
	Write(root / "Local State", "new preferences");
	Write(root / "Default/Cookies", "new login");
	Write(root / "Cookies-wal", "old WAL");
	Write(root / "Default/Network", "prevents directory copy");

	bool failed = false;
	try {
		MigrateBrowserProfiles(root);
	} catch (const fs::filesystem_error &) {
		failed = true;
	}
	Check(failed, "copy error must leave migration pending");
	fs::remove(root / "Default/Network");
	fs::create_directory(root / "Default/Network");
	Write(root / "Default/Network/Reporting and NEL", "current network database");
	Write(root / "Default/Network/Cookies-wal", "incomplete WAL");
	Write(root / "Default/Network/Cookies-journal", "stale journal");
	fs::create_directory(root / "Default/IndexedDB/old.indexeddb.leveldb");
	Write(root / ".obs-browser-profile-migration-v1.pending/copy/partial", "incomplete copy");
	Check(MigrateBrowserProfiles(root), "interrupted migration did not resume");
	Expect(root / "Local State", "new preferences");
	Expect(root / "Default/Cookies", "new login");
	Check(!fs::exists(root / "Default/Cookies-wal"), "legacy WAL applied to an existing login database");
	Expect(root / "Default/Network/Cookies", "network cookies");
	Expect(root / "Default/Network/Cookies-wal", "network WAL");
	Check(!fs::exists(root / "Default/Network/Cookies-journal"), "stale journal left with recovered cookies");
	Expect(root / "Default/Network/Reporting and NEL", "current network database");
	Check(!fs::exists(root / "Default/Network/Reporting and NEL-journal"),
	      "old journal attached to a new database");
	Expect(root / "Default/IndexedDB/old.indexeddb.leveldb/CURRENT", "missing origin");
	Expect(root / "Default/IndexedDB/old.indexeddb.blob/1/00/1", "missing blob");
	Expect(root / "Default/IndexedDB/active.indexeddb.leveldb/CURRENT", "new site state");
	Check(!fs::exists(root / "Default/IndexedDB/active.indexeddb.blob"), "old blob attached to changed origin");
	Check(!MigrateBrowserProfiles(root), "retry did not mark migration complete");
}
} // namespace

int main()
{
	auto root = fs::temp_directory_path() / ("obs-browser-profile-test-" + std::to_string(std::random_device{}()));
	if (!fs::create_directory(root)) {
		return 1;
	}
	try {
		TestFresh(root / "fresh");
		TestRetry(root / "retry");
	} catch (const std::exception &error) {
		std::fprintf(stderr, "%s\n", error.what());
		fs::remove_all(root);
		return 1;
	}
	fs::remove_all(root);
	return 0;
}
