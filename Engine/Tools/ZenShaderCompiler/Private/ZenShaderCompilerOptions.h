#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace zen::shader_compiler
{
	enum class BytecodeFormat
	{
		Dxil,
		Spirv,
		Hlsl,
	};

	/** プロセスの終了コード(ZenShaderBuild / テストが失敗の理由を区別する)。 */
	enum class CompilerExitCode : int32_t
	{
		Success = 0,
		Error = 1,
		NonUniformCheckFailed = 3, // DxilNonUniformCheck が nonuniform の印の混在を見つけた
	};

	/**
	* シェーダの最適化レベル(DXC / clang の -O に合わせた名前)。Slang の Optimization 欄で渡し、Slang が同じ番号の
	* -O を DXC へ渡す(O0 = NONE / O1 = DEFAULT / O2 = HIGH / O3 = MAXIMAL)。DXC の -O を DownstreamArgs で直接渡しても
	* Slang 自身の -O が勝つので効かない(2026-10-07 に確認: -Xdxc -Od / -O3 で DXIL 不変・-Xdxc -Ofoo はエラー)。
	* 最適化を切る(O0)のはシェーダのデバッグ用途だけで、構成(Debug / Profile)では分けない。
	*/
	enum class ShaderOptimization : uint8_t
	{
		O0,
		O1,
		O2,
		O3,
	};

	/**
	* 既定 = O3(DXC の既定と同じ)。エントリごとの上書きはソースの指示行 `// zen-shader-optimization: O1 <理由>`
	* (ZenShaderBuild が拾って --optimization で渡し、ビルドキャッシュの鍵に含める)。
	* **O1 を既定にしない理由**: DXC -O1 は、同じ descriptor index のハンドルを分岐の中と合流後の両方で作ると、合流後の
	* ハンドル(index を phi で受けたもの)から nonuniform の印を落とす。ソースで全部に nonuniform を付けていても起きる
	* (-O0 / -O2 / -O3 では起きない。Slang 2026.5.2 / DXC 1.9.2602 で再現。2026-10-06 の MeshletCull の GBV 1451)。
	* O1 を許すのは、descriptor index が一様(定数バッファの固定位置)と分かっていて、O3 だと PSO 生成(ドライバの
	* コンパイル)が極端に重いエントリだけ(雲ノイズ: O3 で 63ms→7.9s / 20ms→4.0s、RTX 3070、2026-10-06)。
	*/
	inline constexpr ShaderOptimization kDefaultShaderOptimization{ ShaderOptimization::O3 };

	/** "O0".."O3"(大文字小文字は問わない)。それ以外は false。 */
	[[nodiscard]] inline bool TryParseShaderOptimization(const std::string_view text, ShaderOptimization& out)
	{
		if (text.size() != 2 || (text[0] != 'O' && text[0] != 'o') || text[1] < '0' || text[1] > '3')
		{
			return false;
		}
		out = static_cast<ShaderOptimization>(text[1] - '0');
		return true;
	}

	struct GenerateOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string namespaceName;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		ShaderOptimization optimization{ kDefaultShaderOptimization };
		std::vector<std::string> defines;
		std::vector<std::string> searchPaths; // import 解決の追加検索パス(ソースルート等)
	};

	struct CompileOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		ShaderOptimization optimization{ kDefaultShaderOptimization };
		std::vector<std::string> defines;
		std::vector<std::string> searchPaths;
	};

	struct ReflectOptions
	{
		std::string inputPath;
		std::string outputPath;
		std::string entryPoint;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		ShaderOptimization optimization{ kDefaultShaderOptimization };
		std::string bytecodeFileName;
		std::vector<std::string> defines;
		std::vector<std::string> searchPaths;
	};

	struct CompilerOptions
	{
		std::string inputPath;
		std::string headerOutputPath;
		std::string reflectionOutputPath;
		std::string bytecodeOutputPath;
		std::string shaderBinaryOutputPath;
		std::string entryPoint;
		std::string namespaceName;
		std::string profile{ "sm_6_6" };
		BytecodeFormat format{ BytecodeFormat::Dxil };
		ShaderOptimization optimization{ kDefaultShaderOptimization }; // --optimization
		std::vector<std::string> defines;
		std::vector<std::string> searchPaths; // --search-path。サブフォルダのモジュール(import A.B.C)解決用
	};
}
