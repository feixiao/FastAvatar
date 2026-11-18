#pragma once

#include <string>
#include <vector>

namespace avatar_harness {

/**
 * @brief 抽象文件系统接口 (由平台胶水或标准 POSIX 注入)
 */
class IFileSystem {
public:
    virtual ~IFileSystem() = default;

    /**
     * @brief 读取整个文件文本内容，失败返回空串
     */
    virtual std::string ReadFile(const std::string& path) = 0;

    /**
     * @brief 整体替换文件内容，成功返回 true
     * 实现必须保证原子替换（读者只会看到旧内容或完整新内容），并允许多线程并发调用。
     */
    virtual bool WriteFile(const std::string& path, const std::string& content) = 0;

    /**
     * @brief 检查文件或目录是否存在
     */
    virtual bool FileExists(const std::string& path) = 0;

    /**
     * @brief 递归创建目录
     */
    virtual bool CreateDirectories(const std::string& path) = 0;

    /**
     * @brief 获取应用持久化数据目录路径 (如 macOS ~/.avatar/ 或 Android Context.getFilesDir())
     */
    virtual std::string GetAppDataDir() = 0;
};

} // namespace avatar_harness
