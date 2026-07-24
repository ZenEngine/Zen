#include <ZnCore/Strings/String.h>
#include <ZnEngine/Subsystems/SubsystemCollection.h>
#include <ZnCore/Logging/Log.h>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSubsystem, Info, All);

	namespace subsystem_detail
	{
		void LogInitializationError(StringView error)
		{
			// LastError を読まない呼び出し側でも失敗が無言にならないよう、必ずログにも出す。
			ZEN_LOG(LogSubsystem, Warning, u8"サブシステム初期化に失敗: {Error}", error);
		}
	}
}
