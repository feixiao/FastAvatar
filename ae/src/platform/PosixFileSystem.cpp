#include "platform/PosixFileSystem.hpp"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <cstdlib>

namespace fs = std::filesystem;

namespace avatar_harness {

PosixFileSystem::PosixFileSystem(std::string custom_data_dir)
    : custom_data_dir_(std::move(custom_data_dir)) {}

std::string PosixFileSystem::ReadFile(const std::string& path) {
    std::ifstream file(path, std::ios::in | std::ios::binary);
    if (!file.is_open()) {
        return "";
    }
    std::ostringstream ss;
    ss << file.rdbuf();
    return ss.str();
}

bool PosixFileSystem::WriteFile(const std::string& path, const std::string& content) {
    try {
        fs::path p(path);
        if (p.has_parent_path()) {
            fs::create_directories(p.parent_path());
        }
        std::ofstream file(path, std::ios::out | std::ios::binary | std::ios::trunc);
        if (!file.is_open()) {
            return false;
        }
        file << content;
        file.flush();
        return file.good();
    } catch (...) {
        return false;
    }
}

bool PosixFileSystem::FileExists(const std::string& path) {
    try {
        return fs::exists(path);
    } catch (...) {
        return false;
    }
}

bool PosixFileSystem::CreateDirectories(const std::string& path) {
    try {
        return fs::create_directories(path);
    } catch (...) {
        return false;
    }
}

std::string PosixFileSystem::GetAppDataDir() {
    if (!custom_data_dir_.empty()) {
        CreateDirectories(custom_data_dir_);
        return custom_data_dir_;
    }

    const char* home = std::getenv("HOME");
    if (!home) {
        home = std::getenv("USERPROFILE");
    }

    std::string base = home ? std::string(home) + "/.avatar" : "./.avatar";
    CreateDirectories(base);
    return base;
}

} // namespace avatar_harness
