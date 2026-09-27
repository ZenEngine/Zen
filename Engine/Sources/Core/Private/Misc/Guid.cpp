#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Math/RandomStream.h>
#include <cstdio>

namespace zen
{
	Guid Guid::Generate()
	{
		// プラットフォーム非依存のversion 4 (ランダム) GUID。種は OS のエントロピー(Random::Entropy64・再現不要)。
		Guid guid{};
		guid.low = Random::Entropy64();
		guid.high = Random::Entropy64();

		// version(4)とvariant(10xx)ビットを規格どおりに設定する。
		guid.high = (guid.high & 0xFFFFFFFFFFFF0FFFull) | 0x0000000000004000ull;
		guid.low = (guid.low & 0x3FFFFFFFFFFFFFFFull) | 0x8000000000000000ull;
		return guid;
	}

	String Guid::ToString() const
	{
		// レイアウト: high上位32bit-high次16bit-highバージョン16bit-low上位16bit-low下位48bit
		char buffer[40];
		std::snprintf(buffer, sizeof(buffer), "%08x-%04x-%04x-%04x-%012llx",
			static_cast<uint32_t>(high >> 32),
			static_cast<uint32_t>((high >> 16) & 0xFFFF),
			static_cast<uint32_t>(high & 0xFFFF),
			static_cast<uint32_t>(low >> 48),
			static_cast<unsigned long long>(low & 0x0000FFFFFFFFFFFFull));
		return String{ AsUtf8(buffer) };
	}
}
