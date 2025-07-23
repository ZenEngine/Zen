#include <ZnFileSystem/BufferedArchiveReader.h>
#include <ZnFileSystem/FileHandle.h>
#include <utility>
#include <algorithm>

namespace zen
{
	BasicArchiveReader::BasicArchiveReader(std::unique_ptr<IFileHandle>&& fileHandle, int64_t sizeInBytes)
		: _fileHandle{ std::move(fileHandle) }
		, _sizeInBytes{ sizeInBytes }
	{
	}

	BasicArchiveReader::~BasicArchiveReader()
	{
		Close();
	}

	void BasicArchiveReader::Serialize(std::span<std::byte> bytes)
	{
		if (_position + bytes.size() > _sizeInBytes)
		{
			//ZLOG();
			return;
		}
		
		const bool isOutsideBufferWindow{ _position < _offset || _position >= _offset + _buffer.size() };
		if (isOutsideBufferWindow)
		{
			_offset = _position;
			_buffer.clear();
		}

		if (_fileHandle->ReadExactly(bytes))
		{

		}
		else
		{
		}		
	}

	void BasicArchiveReader::Close()
	{
		if (_fileHandle)
		{
			_fileHandle.reset();
		}
	}
}