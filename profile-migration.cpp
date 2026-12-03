#include "profile-migration.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <iterator>
#include <memory>

#ifdef _WIN32
#include <share.h>
#else
#include <sys/file.h>
#endif

namespace {
namespace fs = std::filesystem;

auto LockMigration(const fs::path &path)
{
#ifdef _WIN32
	auto *file = _wfsopen(path.c_str(), L"ab", _SH_DENYWR);
	const bool locked = file != nullptr;
#else
	auto *file = std::fopen(path.c_str(), "ab");
	const bool locked = file && flock(fileno(file), LOCK_EX | LOCK_NB) == 0;
#endif
	std::unique_ptr<FILE, decltype(&std::fclose)> lock(file, std::fclose);
	if (!locked) {
		throw fs::filesystem_error("locking browser profile migration", path,
					   std::error_code(errno, std::generic_category()));
	}
	return lock;
}

constexpr const char *journalSuffixes[] = {"-journal", "-wal", "-shm"};

bool IsJournal(const fs::path &path)
{
	const auto name = path.filename().native();
	return std::any_of(std::begin(journalSuffixes), std::end(journalSuffixes),
			   [&](auto suffix) { return name.ends_with(fs::path(suffix).native()); });
}

void CopyJournals(const fs::path &source, const fs::path &dest, const fs::path &scratch)
{
	// Publish a database last. A retry can then replace its unfinished WAL or discard a checkpointed journal.
	for (auto suffix : journalSuffixes) {
		auto journal = source;
		auto target = dest;
		journal += suffix;
		target += suffix;
		if (fs::is_regular_file(fs::symlink_status(journal))) {
			fs::copy_file(journal, scratch);
			fs::rename(scratch, target);
		} else if (fs::is_regular_file(fs::symlink_status(target))) {
			fs::remove(target);
		}
	}
}

void CopyMissing(const fs::path &source, const fs::path &dest, const fs::path &scratch)
{
	const auto type = fs::symlink_status(source);
	if (!fs::is_directory(type) && (!fs::is_regular_file(type) || IsJournal(source))) {
		return;
	}
	const auto existing = fs::symlink_status(dest);
	if (fs::exists(existing)) {
		if (type.type() != existing.type()) {
			throw fs::filesystem_error("incompatible browser profile entry", dest,
						   std::make_error_code(std::errc::file_exists));
		}
		if (!fs::is_directory(type) || !fs::is_empty(dest) || fs::is_empty(source)) {
			return;
		}
	}
	if (fs::is_regular_file(type)) {
		CopyJournals(source, dest, scratch);
	}
	fs::copy(source, scratch, fs::copy_options::recursive | fs::copy_options::skip_symlinks);
	if (fs::is_directory(existing)) {
		fs::remove(dest);
	}
	fs::rename(scratch, dest);
}

void CopyStore(const fs::path &source, const fs::path &dest, const fs::path &scratch)
{
	const auto store = source.filename();
	if ((store != "Network" && store != "IndexedDB" && store != "Local Storage") ||
	    !fs::is_directory(fs::symlink_status(source)) || !fs::is_directory(fs::symlink_status(dest))) {
		CopyMissing(source, dest, scratch);
		return;
	}
	for (const auto &entry : fs::directory_iterator(source)) {
		const auto &path = entry.path();
		const auto name = path.filename();
		if (store == "IndexedDB") {
			// Blobs and LevelDB files for an origin must come from the same profile.
			if (name.extension() == ".blob" && fs::exists(fs::path(path).replace_extension(".leveldb"))) {
				continue;
			}
			const auto current = fs::symlink_status(dest / name);
			if (name.extension() == ".leveldb" &&
			    (!fs::exists(current) || (fs::is_directory(current) && fs::is_empty(dest / name)))) {
				auto blobs = fs::path(name).replace_extension(".blob");
				CopyMissing(source / blobs, dest / blobs, scratch);
			}
		}
		CopyMissing(path, dest / name, scratch);
	}
}

void EnsureDirectory(const fs::path &path)
{
	if (!fs::create_directory(path) && !fs::is_directory(fs::symlink_status(path))) {
		throw fs::filesystem_error("invalid browser profile directory", path,
					   std::make_error_code(std::errc::not_a_directory));
	}
}
} // namespace

bool MigrateBrowserProfiles(const std::filesystem::path &root)
{
	const auto completed = root / ".obs-browser-profile-migration-v1.done";
	if (fs::is_directory(fs::symlink_status(completed))) {
		return false;
	}
	const auto prefs = root / "LocalPrefs.json";
	const auto services = root / "obs_profile_cookies";
	constexpr const char *stores[] = {"Local Storage", "Session Storage", "Network", "IndexedDB"};
	if (!fs::exists(prefs) && !fs::exists(services) && !fs::exists(root / "Cookies") &&
	    std::none_of(std::begin(stores), std::end(stores), [&](auto store) { return fs::exists(root / store); })) {
		return false;
	}

	const auto lock = LockMigration(root / ".obs-browser-profile-migration.lock");
	if (fs::is_directory(fs::symlink_status(completed))) {
		return false;
	}
	const auto pending = root / ".obs-browser-profile-migration-v1.pending";
	EnsureDirectory(pending);
	const auto scratch = pending / "copy";
	fs::remove_all(scratch);

	CopyMissing(prefs, root / "Local State", scratch);
	const auto profile = root / "Default";
	EnsureDirectory(profile);
	CopyMissing(root / "Cookies", profile / "Cookies", scratch);
	for (auto name : stores) {
		CopyStore(root / name, profile / name, scratch);
	}

	if (fs::is_directory(fs::symlink_status(services))) {
		for (const auto &entry : fs::directory_iterator(services)) {
			if (!fs::is_directory(entry.symlink_status())) {
				continue;
			}
			auto dest = root / "obs_profile_cookies_";
			dest += entry.path().filename();
			EnsureDirectory(dest);
			for (const auto &child : fs::directory_iterator(entry.path())) {
				CopyStore(child.path(), dest / child.path().filename(), scratch);
			}
		}
	}
	fs::rename(pending, completed);
	return true;
}
