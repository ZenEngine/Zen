#include "ZnFileSystem/Linux/PhysicalFileProviderLinux.h"
#include <ZnCore/Containers/Span.h>
#include "ZnFileSystem/FileHandle.h"
#include <ZnCore/Strings/String.h>

#include <cerrno>
#include <cstdint>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace zen
{
    // char8_t*(UTF-8)を POSIX API 用の const char* として見る。Linux のパスはバイト列なので変換は不要。
    namespace
    {
        [[nodiscard]] const char* ToOsPath(const char8_t* path) noexcept
        {
            return reinterpret_cast<const char*>(path);
        }
    }

    class FileHandleLinux final : public IFileHandle
    {
    public:
        FileHandleLinux(int fd, bool writable)
            : _fd{ fd }
            , _writable{ writable }
        {
            UpdateFileSize();
        }

        ~FileHandleLinux() override
        {
            if (_fd >= 0)
            {
                ::close(_fd);
            }
        }

        FileHandleLinux(const FileHandleLinux&) = delete;
        FileHandleLinux& operator=(const FileHandleLinux&) = delete;

        bool Seek(int64_t position) override
        {
            if (position < 0)
            {
                return false;
            }
            _filePos = static_cast<uint64_t>(position);
            return true;
        }

        bool ReadExactly(zen::Span<std::byte> dest) override
        {
            size_t totalRead{ 0 };
            while (totalRead < dest.size())
            {
                const ssize_t numRead{ ::pread(
                    _fd,
                    dest.data() + totalRead,
                    dest.size() - totalRead,
                    static_cast<off_t>(_filePos)) };
                if (numRead < 0)
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }
                    return false;
                }
                if (numRead == 0)
                {
                    return false; // 期待したサイズに満たない EOF。
                }
                totalRead += static_cast<size_t>(numRead);
                _filePos += static_cast<uint64_t>(numRead);
            }
            return true;
        }

        bool Write(zen::Span<const std::byte> buffer) override
        {
            size_t totalWritten{ 0 };
            while (totalWritten < buffer.size())
            {
                const ssize_t numWritten{ ::pwrite(
                    _fd,
                    buffer.data() + totalWritten,
                    buffer.size() - totalWritten,
                    static_cast<off_t>(_filePos)) };
                if (numWritten < 0)
                {
                    if (errno == EINTR)
                    {
                        continue;
                    }
                    return false;
                }
                totalWritten += static_cast<size_t>(numWritten);
                _filePos += static_cast<uint64_t>(numWritten);
            }
            UpdateFileSize();
            return true;
        }

        bool Flush() override
        {
            return !_writable || ::fsync(_fd) == 0;
        }

        int64_t Size() const override
        {
            return _fileSize;
        }

    private:
        void UpdateFileSize()
        {
            struct stat st{};
            _fileSize = (::fstat(_fd, &st) == 0) ? static_cast<int64_t>(st.st_size) : -1;
        }

        int _fd{ -1 };
        uint64_t _filePos{ 0 };
        int64_t _fileSize{ 0 };
        bool _writable{ false };
    };

    std::unique_ptr<IFileHandle> PhysicalFileProviderLinux::OpenRead(const char8_t* path)
    {
        const int fd{ ::open(ToOsPath(path), O_RDONLY) };
        if (fd < 0)
        {
            return nullptr;
        }
        return std::make_unique<FileHandleLinux>(fd, false);
    }

    std::unique_ptr<IFileHandle> PhysicalFileProviderLinux::OpenWrite(const char8_t* path)
    {
        const int fd{ ::open(ToOsPath(path), O_WRONLY | O_CREAT | O_TRUNC, 0644) };
        if (fd < 0)
        {
            return nullptr;
        }
        return std::make_unique<FileHandleLinux>(fd, true);
    }

    bool PhysicalFileProviderLinux::FileExists(const char8_t* path) const
    {
        struct stat st{};
        return ::stat(ToOsPath(path), &st) == 0 && S_ISREG(st.st_mode);
    }

    bool PhysicalFileProviderLinux::MakeDirectory(const char8_t* path)
    {
        if (::mkdir(ToOsPath(path), 0755) == 0)
        {
            return true;
        }
        return errno == EEXIST && DirectoryExists(path);
    }

    bool PhysicalFileProviderLinux::DirectoryExists(const char8_t* path) const
    {
        struct stat st{};
        return ::stat(ToOsPath(path), &st) == 0 && S_ISDIR(st.st_mode);
    }

    bool PhysicalFileProviderLinux::RenameFile(const char8_t* from, const char8_t* to)
    {
        // POSIX rename は既存の to を置き換え、同一ファイルシステム内なら原子的。
        // ファイルシステムを跨ぐ場合(EXDEV)は失敗を返す(コピーフォールバックはしない)。
        return ::rename(ToOsPath(from), ToOsPath(to)) == 0;
    }

    IFileProvider& IFileProvider::GetPhysicalProvider()
    {
        static PhysicalFileProviderLinux instance{};
        return instance;
    }
}
