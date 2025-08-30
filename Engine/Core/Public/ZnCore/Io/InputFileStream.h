#pragma once
#include <span>
#include <string.h>
#include <vector>
#include <cstddef>
#include <memory>

namespace zen
{
	class IFileHandle;
	class InputFileStream
	{
	public:
		InputFileStream(std::unique_ptr<IFileHandle>&& fileHandle, int64_t sizeInBytes);

		~InputFileStream();

		void ReadSome(std::span<std::byte> bytes);

		void Close();

	private:
		std::unique_ptr<IFileHandle> _fileHandle;
		/// ファイル全体のサイズ
		int64_t _sizeInBytes;
		/// バッファの先頭がファイル内のどこか
		int64_t _offset{};
		/// 読み取り位置
		int64_t _position{};
		/// キャッシュ
		std::vector<std::byte> _buffer;
	};
}