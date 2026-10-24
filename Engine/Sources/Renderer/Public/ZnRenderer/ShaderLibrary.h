#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Misc/Path.h>
#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace zen
{
	/**
	* シェーダパッケージ(.shaderpkg)。ZenShaderBuild がソース単位で出力する。
	* メタ(エントリ名)は構造化、bytecode はバルク。エンジンの Archive(ZnFileSystem/Archive.h)で読み書きする。
	*/
	struct ShaderEntry final
	{
		String name;
		std::vector<std::byte> bytecode;

		template<typename Ar>
		void Serialize(Ar& ar) { ar(name, bytecode); }
	};

	struct ShaderPackage final
	{
		std::vector<ShaderEntry> entries;

		template<typename Ar>
		void Serialize(Ar& ar) { ar(entries); }
	};

	/**
	* コンパイル済みシェーダを「シェーダ名 + エントリ名」で引く実行時ストア。
	* .shaderpkg をエンジン Archive で読み、bytecode(バルク)を PSO へ渡す。
	* Phase1: dev の Intermediate/runtime ディレクトリを参照(デプロイ/ホットリロードは後日)。
	*/
	class ZNRENDERER_API ShaderLibrary final
	{
	public:
		ShaderLibrary();

		/** 例: GetBytecode("MeshForward", "VsMeshForward")。失敗時は空 Span。 */
		[[nodiscard]] Span<const std::byte> GetBytecode(const char* shaderName, const char* entryPoint);

	private:
		const ShaderPackage* LoadPackage(const char* shaderName);

		Path _runtimeDir;
		std::unordered_map<std::string, ShaderPackage> _packages;
	};
}
