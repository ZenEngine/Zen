#pragma once

#include <ZnCore/Misc/Path.h>

#include <memory>

namespace zen
{
	class FileLogSink final
	{
	public:
		explicit FileLogSink(PathView path);
		~FileLogSink();

		FileLogSink(const FileLogSink&) = delete;
		FileLogSink& operator=(const FileLogSink&) = delete;

		[[nodiscard]] bool IsOpen() const noexcept;

	private:
		class Impl;
		std::unique_ptr<Impl> _impl;
	};
}
