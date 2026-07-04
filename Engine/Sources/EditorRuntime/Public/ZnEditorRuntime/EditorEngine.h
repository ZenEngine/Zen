#pragma once
#include <ZnCore/Containers/Array.h>
#include <memory>

namespace zen
{
	class EditorSubsystem;

	class EditorEngine final
	{
	public:

	private:
		TArray<std::unique_ptr<EditorSubsystem>> _subsystems;
	};
}