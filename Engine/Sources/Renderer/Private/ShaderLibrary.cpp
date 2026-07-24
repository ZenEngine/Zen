#include <ZnCore/Misc/Path.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnFileSystem/Archive.h>
#include <cstddef>
#include <cstring>
#include <string>
#include <optional>
#include <string_view>
#include <utility>

namespace zen
{
	ShaderLibrary::ShaderLibrary()
	{
		// dev: エンジンの Intermediate 生成物(runtime パッケージ)を直接参照する(デプロイは後日)。
		_runtimeDir = PathOps::Combine(
			Paths::EngineDirectory(), u8"Intermediate/Generated/Shaders/runtime/targets/windows-dx12");
	}

	const ShaderPackage* ShaderLibrary::LoadPackage(const char* shaderName)
	{
		std::string key{ shaderName };
		if (const auto it{ _packages.find(key) }; it != _packages.end())
		{
			return &it->second;
		}

		const std::string fileName{ key + ".shaderpkg" };
		const Path full{ PathOps::Combine(_runtimeDir, reinterpret_cast<const char8_t*>(fileName.c_str())) };

		std::optional<BinaryReader> reader{ LoadArchiveFromFile(full.c_str()) };
		if (!reader)
		{
			return nullptr;
		}

		ShaderPackage package{};
		(*reader)(package);
		if (reader->HasError())
		{
			return nullptr;
		}

		const auto [iter, inserted] { _packages.emplace(std::move(key), std::move(package)) };
		return &iter->second;
	}

	Span<const std::byte> ShaderLibrary::GetBytecode(const char* shaderName, const char* entryPoint)
	{
		const ShaderPackage* package{ LoadPackage(shaderName) };
		if (package == nullptr)
		{
			return {};
		}

		const std::string_view want{ entryPoint };
		for (const ShaderEntry& entry : package->entries)
		{
			if (entry.name.size() == want.size()
				&& std::memcmp(entry.name.data(), want.data(), want.size()) == 0)
			{
				return Span<const std::byte>{ entry.bytecode.data(), entry.bytecode.size() };
			}
		}
		return {};
	}
}
