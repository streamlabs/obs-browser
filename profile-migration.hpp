#pragma once

#include <filesystem>

// Returns true only on the launch that finishes migration. Filesystem errors can be retried before CEF starts.
bool MigrateBrowserProfiles(const std::filesystem::path &root);
