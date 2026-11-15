#pragma once

#include "IFileSystem.hpp"
#include <string>

namespace avatar_harness {

/**
 * @brief 基于 ISO C++17 <filesystem> 与 POSIX 标准库的标准跨平台实现
 */
class PosixFileSystem : public IFileSystem {
public:
    explicit PosixFileSystem(std::string custom_data_dir = "");
    ~PosixFileSystem() override = default;

    std::string ReadFile(const std::string& path) override;
    bool WriteFile(const std::string& path, const std::string& content) override;
    bool FileExists(const std::string& path) override;
    bool CreateDirectories(const std::string& path) override;
    std::string GetAppDataDir() override;

private:
    std::string custom_data_dir_;
};

} // namespace avatar_harness
