#include <ZnCore/Io/InputFileStream.h>
#include <ZnFileSystem/FileHandle.h>
#include <utility>
#include <algorithm>

namespace zen
{
	InputFileStream::InputFileStream(std::unique_ptr<IFileHandle>&& fileHandle, int64_t sizeInBytes)
		: _fileHandle{ std::move(fileHandle) }
		, _sizeInBytes{ sizeInBytes }
	{
	}

	InputFileStream::~InputFileStream()
	{
		Close();
	}

	void InputFileStream::ReadSome(std::span<std::byte> bytes)
	{
		// Validate input
		if (bytes.empty())
		{
			return;
		}

		// Check for integer overflow in bounds check
		if (_position > _sizeInBytes || 
		    static_cast<size_t>(bytes.size()) > static_cast<size_t>(_sizeInBytes - _position))
		{
			// Out of bounds - this is an error condition
			return;
		}
		
		const bool isOutsideBufferWindow{ _position < _offset || _position >= _offset + static_cast<int64_t>(_buffer.size()) };
		if (isOutsideBufferWindow)
		{
			_offset = _position;
			_buffer.clear();
			// Seek to the new position
			if (!_fileHandle->Seek(_position))
			{
				return;
			}
		}

		if (_fileHandle->ReadExactly(bytes))
		{
			// Update position after successful read
			_position += static_cast<int64_t>(bytes.size());
		}
		else
		{
			// Read failed - position is unchanged
		}		
	}

	void InputFileStream::Close()
	{
		if (_fileHandle)
		{
			_fileHandle.reset();
		}
	}
}