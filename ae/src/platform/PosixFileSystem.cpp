#include "platform/PosixFileSystem.hpp"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <cstdlib>

#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace avatar_harness {

namespace {

std::atomic<uint64_t> g_tmp_seq{0};

bool WriteAll(int fd, const char* data, size_t len) {
    while (len > 0) {
        ssize_t n = ::write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        data += n;
        len -= static_cast<size_t>(n);
    }
    return true;
}

} // namespace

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
        fs::path dir = p.has_parent_path() ? p.parent_path() : fs::path(".");
        if (p.has_parent_path()) {
            fs::create_directories(dir);
        }

        // 同目录唯一临时文件：rename 不跨文件系统，并发写者互不覆盖彼此的半成品
        std::string tmp = path + ".tmp." + std::to_string(::getpid()) + "." +
                          std::to_string(g_tmp_seq.fetch_add(1, std::memory_order_relaxed));
        int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd < 0) {
            return false;
        }
        bool ok = WriteAll(fd, content.data(), content.size()) && ::fsync(fd) == 0;
        ok = (::close(fd) == 0) && ok;
        if (!ok || ::rename(tmp.c_str(), path.c_str()) != 0) {
            ::unlink(tmp.c_str());
            return false;
        }

        // 持久化目录项，掉电后 rename 结果可见
        int dfd = ::open(dir.c_str(), O_RDONLY | O_CLOEXEC);
        if (dfd >= 0) {
            ::fsync(dfd);
            ::close(dfd);
        }
        return true;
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
