#include "ZnFileSystem/Windows/PhysicalFileProviderWindows.h"
#include <ZnCore/Containers/Span.h>
#include "ZnFileSystem/FileHandle.h"
#include <ZnFileSystem/IFileProvider.h>
#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/Windows/WindowsWrapper.h>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <algorithm>
#include <memory>

namespace zen
{
    class FileHandleWindows : public IFileHandle
    {
    public:
        FileHandleWindows(HANDLE nativeFileHandle, const bool writable)
            : _fileHandle{ nativeFileHandle }
            , _writable{ writable }
        {
            UpdateFileSize();
        }

        ~FileHandleWindows()
        {
            ::CloseHandle(_fileHandle);
        }

        // コピーするとデストラクタでハンドルを二重Closeしてしまうため禁止する。
        FileHandleWindows(const FileHandleWindows&) = delete;
        FileHandleWindows& operator=(const FileHandleWindows&) = delete;

        bool Seek(int64_t position) override
        {
            if (position < 0)
            {
                return false;
            }
            // _filePosが読み取り位置の唯一の真実。ReadExactlyのチャンク継続も
            // ここを基準に進むため、OVERLAPPEDだけでなく必ず両方更新する。
            _filePos = static_cast<uint64_t>(position);
            UpdateOverlappedPos();
            return true;
        }

        bool ReadExactly(zen::Span<std::byte> dest) override
        {
            std::size_t totalRead{ 0 };
            DWORD numBytesRead;
            do
            {
                const uint32_t bytesToRead{ static_cast<uint32_t>((std::min)(static_cast<std::size_t>(std::numeric_limits<DWORD>::max()), dest.size() - totalRead)) };
                // 要求したバイト数をすべて読み込む保証はないので、ループさせる。
                if (!::ReadFile(_fileHandle, dest.data() + totalRead, bytesToRead, &numBytesRead, &_overlapped))
                {
                    const DWORD error{ ::GetLastError() };
                    if (error != ERROR_IO_PENDING)
                    {
                        return false;
                    }

                    if (!::GetOverlappedResult(_fileHandle, &_overlapped, &numBytesRead, true))
                    {
                        return false;
                    }
                }

                if (numBytesRead == 0)
                {
                    return false;
                }

                totalRead += numBytesRead;
                _filePos += numBytesRead;
                UpdateOverlappedPos();

            } while (totalRead < dest.size());

            return true;
        }

        void UpdateOverlappedPos()
        {
            _overlapped.Offset = static_cast<DWORD>(_filePos);
            _overlapped.OffsetHigh = static_cast<DWORD>(_filePos >> 32);
        }

        bool Write(zen::Span<const std::byte> buffer) override
        {
            std::size_t totalWritten{ 0 };
            DWORD numBytesWritten;
            while (totalWritten < buffer.size())
            {
                const uint32_t bytesToWrite{ static_cast<uint32_t>((std::min)(static_cast<std::size_t>(std::numeric_limits<DWORD>::max()), buffer.size() - totalWritten)) };
                // 要求したバイト数をすべて書き込む保証はないので、ループさせる。
                if (!::WriteFile(_fileHandle, buffer.data() + totalWritten, bytesToWrite, &numBytesWritten, &_overlapped))
                {
                    const DWORD error{ ::GetLastError() };
                    if (error != ERROR_IO_PENDING)
                    {
                        return false;
                    }

                    if (!::GetOverlappedResult(_fileHandle, &_overlapped, &numBytesWritten, true))
                    {
                        return false;
                    }
                }

                if (numBytesWritten == 0)
                {
                    return false;
                }

                totalWritten += numBytesWritten;
                _filePos += numBytesWritten;
                UpdateOverlappedPos();
            }

            UpdateFileSize();
            return true;
        }

        bool Flush() override
        {
            return !_writable || ::FlushFileBuffers(_fileHandle) != FALSE;
        }

        int64_t Size() const override
        {
            return _fileSize;
        }

        void UpdateFileSize()
        {
            LARGE_INTEGER li;
            if (::GetFileSizeEx(_fileHandle, &li))
            {
                _fileSize = li.QuadPart;
            }
            else
            {
                _fileSize = -1;
            }
        }

    private:
        HANDLE _fileHandle{ INVALID_HANDLE_VALUE };
        uint64_t _filePos{};
        OVERLAPPED _overlapped{};
        int64_t _fileSize{};
        bool _writable{};
    };

    std::unique_ptr<IFileHandle> PhysicalFileProviderWindows::OpenRead(const char8_t* path)
    {
        const TStringCast<wchar_t> osPath{ StrCast<wchar_t>(path) };
        // 現時点では、オーバーラップI/Oは使用しない。
        HANDLE nativeHandle{ ::CreateFileW(osPath.Get(),
            GENERIC_READ,
            FILE_SHARE_READ,
            nullptr,
            OPEN_EXISTING,
            FILE_ATTRIBUTE_NORMAL,
            nullptr) };

        if (nativeHandle != INVALID_HANDLE_VALUE)
        {
            return std::make_unique<FileHandleWindows>(nativeHandle, false);
        }

        return nullptr;
    }

    std::unique_ptr<IFileHandle> PhysicalFileProviderWindows::OpenWrite(const char8_t* path)
    {
        const TStringCast<wchar_t> osPath{ StrCast<wchar_t>(path) };
        HANDLE nativeHandle{ ::CreateFileW(osPath.Get(),
            GENERIC_WRITE,
            0,
            nullptr,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            nullptr) };

        if (nativeHandle != INVALID_HANDLE_VALUE)
        {
            return std::make_unique<FileHandleWindows>(nativeHandle, true);
        }

        return nullptr;
    }

    bool PhysicalFileProviderWindows::FileExists(const char8_t* path) const
    {
        const TStringCast<wchar_t> osPath{ StrCast<wchar_t>(path) };
        const DWORD attributes{ ::GetFileAttributesW(osPath.Get()) };
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
    }

    bool PhysicalFileProviderWindows::MakeDirectory(const char8_t* path)
    {
        const TStringCast<wchar_t> osPath{ StrCast<wchar_t>(path) };
        return ::CreateDirectoryW(osPath.Get(), nullptr)
            || (::GetLastError() == ERROR_ALREADY_EXISTS && DirectoryExists(path));
    }

    bool PhysicalFileProviderWindows::DirectoryExists(const char8_t* path) const
    {
        const TStringCast<wchar_t> osPath{ StrCast<wchar_t>(path) };
        const DWORD attributes{ ::GetFileAttributesW(osPath.Get()) };
        return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }

    bool PhysicalFileProviderWindows::RenameFile(const char8_t* from, const char8_t* to)
    {
        const TStringCast<wchar_t> fromOsPath{ StrCast<wchar_t>(from) };
        const TStringCast<wchar_t> toOsPath{ StrCast<wchar_t>(to) };
        // 既存の to は置き換える。同一ボリューム内は rename=原子的(write-then-rename の安全保存に使える)。
        // ボリュームを跨ぐ場合はコピーへフォールバックする(その場合の原子性は無い=契約どおり)。
        return ::MoveFileExW(fromOsPath.Get(), toOsPath.Get(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) != FALSE;
    }

    IFileProvider& IFileProvider::GetPhysicalProvider()
    {
        static PhysicalFileProviderWindows instance{};
        return instance;
    }
}
