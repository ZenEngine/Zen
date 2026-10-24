#include <gtest/gtest.h>

#include <process.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

namespace
{
	[[nodiscard]] std::filesystem::path FindRepositoryRoot()
	{
		std::error_code ec{};
		std::filesystem::path current{ std::filesystem::current_path(ec) };
		if (ec)
		{
			return {};
		}

		for (;;)
		{
			if (std::filesystem::exists(current / "Engine" / "Tools" / "ZenShaderBuild", ec))
			{
				return current;
			}

			const std::filesystem::path parent{ current.parent_path() };
			if (parent.empty() || parent == current)
			{
				return {};
			}
			current = parent;
		}
	}

	[[nodiscard]] std::filesystem::path MakeTempDirectory()
	{
		std::error_code ec{};
		const std::filesystem::path base{ std::filesystem::temp_directory_path(ec) };
		if (ec)
		{
			return {};
		}

		const auto ticks{ std::chrono::steady_clock::now().time_since_epoch().count() };
		const std::filesystem::path dir{ base / ("ZenShaderBuildTests_" + std::to_string(ticks)) };
		std::filesystem::create_directories(dir, ec);
		if (ec)
		{
			return {};
		}
		return dir;
	}

	[[nodiscard]] bool WriteTextFile(const std::filesystem::path& path, const char* text)
	{
		std::ofstream file{ path, std::ios::binary };
		if (!file)
		{
			return false;
		}
		file << text;
		return true;
	}

	[[nodiscard]] std::string ReadTextFile(const std::filesystem::path& path)
	{
		std::ifstream file{ path, std::ios::binary };
		if (!file)
		{
			return {};
		}

		return std::string{
			std::istreambuf_iterator<char>{ file },
			std::istreambuf_iterator<char>{}
		};
	}

	[[nodiscard]] std::filesystem::path ZenShaderBuildPath()
	{
		const std::filesystem::path root{ FindRepositoryRoot() };
		if (root.empty())
		{
			return {};
		}
		// ツール群の配備先は Engine/binaries/tools(古い win64 配下の残骸を拾わないこと)。
		return root / "Engine" / "binaries" / "tools" / "Zen-ShaderBuild.exe";
	}

	[[nodiscard]] std::filesystem::path ZenShaderCompilerPath()
	{
		const std::filesystem::path root{ FindRepositoryRoot() };
		if (root.empty())
		{
			return {};
		}
		return root / "Engine" / "binaries" / "tools" / "Zen-ShaderCompiler.exe";
	}

	[[nodiscard]] bool RunZenShaderCompiler(
		const std::filesystem::path& shaderPath,
		const std::filesystem::path& headerPath,
		const std::filesystem::path& reflectionPath,
		const std::filesystem::path& bytecodePath,
		const std::filesystem::path& shaderBinPath)
	{
		const std::filesystem::path toolPath{ ZenShaderCompilerPath() };
		if (toolPath.empty())
		{
			return false;
		}

		const std::wstring inputOption{ L"--input" };
		const std::wstring shader{ shaderPath.wstring() };
		const std::wstring headerOption{ L"--out-header" };
		const std::wstring header{ headerPath.wstring() };
		const std::wstring reflectionOption{ L"--out-reflection" };
		const std::wstring reflection{ reflectionPath.wstring() };
		const std::wstring bytecodeOption{ L"--out-bytecode" };
		const std::wstring bytecode{ bytecodePath.wstring() };
		const std::wstring shaderBinOption{ L"--out-shaderbin" };
		const std::wstring shaderBin{ shaderBinPath.wstring() };
		const std::wstring entryOption{ L"--entry" };
		const std::wstring entryName{ L"main" };

		std::array<const wchar_t*, 14> argv{
			toolPath.c_str(),
			inputOption.c_str(),
			shader.c_str(),
			headerOption.c_str(),
			header.c_str(),
			reflectionOption.c_str(),
			reflection.c_str(),
			bytecodeOption.c_str(),
			bytecode.c_str(),
			shaderBinOption.c_str(),
			shaderBin.c_str(),
			entryOption.c_str(),
			entryName.c_str(),
			nullptr
		};

		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data()) == 0;
	}

	[[nodiscard]] bool RunZenShaderCompilerForHeader(
		const std::filesystem::path& shaderPath,
		const std::filesystem::path& headerPath)
	{
		const std::filesystem::path outputDir{ headerPath.parent_path() };
		const std::string outputName{ shaderPath.stem().string() };
		return RunZenShaderCompiler(
			shaderPath,
			headerPath,
			outputDir / (outputName + ".shader.json"),
			outputDir / (outputName + ".dxil"),
			outputDir / (outputName + ".shaderbin"));
	}

	/** ZenShaderBuild build の終了コード(起動できなければ -1)。コンパイラの終了コードはそのまま伝わる。 */
	[[nodiscard]] intptr_t RunZenShaderBuildManifestExitCode(
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& sourceRoot,
		const std::filesystem::path& generatedDir)
	{
		const std::filesystem::path toolPath{ ZenShaderBuildPath() };
		if (toolPath.empty())
		{
			return -1;
		}

		const std::wstring command{ L"build" };
		const std::wstring manifestOption{ L"--manifest" };
		const std::wstring manifest{ manifestPath.wstring() };
		const std::wstring sourceRootOption{ L"--source-root" };
		const std::wstring sourceRootText{ sourceRoot.wstring() };
		const std::wstring generatedDirOption{ L"--generated-dir" };
		const std::wstring generatedDirText{ generatedDir.wstring() };

		std::array<const wchar_t*, 9> argv{
			toolPath.c_str(),
			command.c_str(),
			manifestOption.c_str(),
			manifest.c_str(),
			sourceRootOption.c_str(),
			sourceRootText.c_str(),
			generatedDirOption.c_str(),
			generatedDirText.c_str(),
			nullptr
		};

		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data());
	}

	[[nodiscard]] bool RunZenShaderBuildManifest(
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& sourceRoot,
		const std::filesystem::path& generatedDir)
	{
		return RunZenShaderBuildManifestExitCode(manifestPath, sourceRoot, generatedDir) == 0;
	}

	[[nodiscard]] bool RunZenShaderBuildManifestForTarget(
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& sourceRoot,
		const std::filesystem::path& generatedDir,
		const wchar_t* targetName)
	{
		const std::filesystem::path toolPath{ ZenShaderBuildPath() };
		if (toolPath.empty())
		{
			return false;
		}

		const std::wstring command{ L"build" };
		const std::wstring manifestOption{ L"--manifest" };
		const std::wstring manifest{ manifestPath.wstring() };
		const std::wstring sourceRootOption{ L"--source-root" };
		const std::wstring sourceRootText{ sourceRoot.wstring() };
		const std::wstring generatedDirOption{ L"--generated-dir" };
		const std::wstring generatedDirText{ generatedDir.wstring() };
		const std::wstring targetOption{ L"--target" };

		std::array<const wchar_t*, 11> argv{
			toolPath.c_str(),
			command.c_str(),
			manifestOption.c_str(),
			manifest.c_str(),
			sourceRootOption.c_str(),
			sourceRootText.c_str(),
			generatedDirOption.c_str(),
			generatedDirText.c_str(),
			targetOption.c_str(),
			targetName,
			nullptr
		};

		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data()) == 0;
	}

	[[nodiscard]] bool RunZenShaderBuildListShaders(
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& sourceRoot,
		const wchar_t* targetName)
	{
		const std::filesystem::path toolPath{ ZenShaderBuildPath() };
		if (toolPath.empty())
		{
			return false;
		}

		const std::wstring command{ L"list-shaders" };
		const std::wstring manifestOption{ L"--manifest" };
		const std::wstring manifest{ manifestPath.wstring() };
		const std::wstring sourceRootOption{ L"--source-root" };
		const std::wstring sourceRootText{ sourceRoot.wstring() };
		const std::wstring targetOption{ L"--target" };

		std::array<const wchar_t*, 9> argv{
			toolPath.c_str(),
			command.c_str(),
			manifestOption.c_str(),
			manifest.c_str(),
			sourceRootOption.c_str(),
			sourceRootText.c_str(),
			targetOption.c_str(),
			targetName,
			nullptr
		};

		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data()) == 0;
	}

	[[nodiscard]] bool RunZenShaderBuildClean(
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& generatedDir,
		const wchar_t* targetName)
	{
		const std::filesystem::path toolPath{ ZenShaderBuildPath() };
		if (toolPath.empty())
		{
			return false;
		}

		const std::wstring command{ L"clean" };
		const std::wstring manifestOption{ L"--manifest" };
		const std::wstring manifest{ manifestPath.wstring() };
		const std::wstring generatedDirOption{ L"--generated-dir" };
		const std::wstring generatedDirText{ generatedDir.wstring() };
		const std::wstring targetOption{ L"--target" };

		std::array<const wchar_t*, 9> argv{
			toolPath.c_str(),
			command.c_str(),
			manifestOption.c_str(),
			manifest.c_str(),
			generatedDirOption.c_str(),
			generatedDirText.c_str(),
			targetOption.c_str(),
			targetName,
			nullptr
		};

		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data()) == 0;
	}

	[[nodiscard]] bool Contains(const std::string& text, const char* needle)
	{
		return text.find(needle) != std::string::npos;
	}

	struct ShaderBinaryHeader final
	{
		uint32_t magic{};
		uint32_t version{};
		uint32_t flags{};
		uint32_t reserved{};
		uint64_t reflectionJsonSize{};
		uint64_t bytecodeSize{};
	};

	constexpr const char* TypedConstantBufferShader = R"(
struct DrawConstants
{
	float2 uvScale;
	float3 worldPosition;
	float4 color;
	float4x4 localToWorld;
	int counter;
	bool enabled;
};

struct ViewConstants
{
	float4x4 viewProjection;
};

struct FrameConstants
{
	float timeSeconds;
};

ConstantBuffer<FrameConstants> g_FrameCB : register(b1);
ConstantBuffer<ViewConstants> g_ViewCB : register(b2);
ConstantBuffer<DrawConstants> g_DrawCB : register(b3);

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target
{
	return g_DrawCB.color + float4(g_DrawCB.uvScale, 0.0f, 0.0f) + mul(g_ViewCB.viewProjection, position) * 0.0f + g_FrameCB.timeSeconds * 0.0f;
}
)";

constexpr const char* EmptyBindingShader = R"(
float4 main(float4 position : SV_Position) : SV_Target
{
	return float4(1.0f, 0.0f, 1.0f, 1.0f);
}
)";

	constexpr const char* MaterialNamedConstantBufferShader = R"(
struct MaterialConstants
{
	float4 baseColor;
};

ConstantBuffer<MaterialConstants> g_MaterialCB : register(b10);

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target
{
	return g_MaterialCB.baseColor + position * 0.0f;
}
)";

	constexpr const char* RegisterMappedConstantBufferShader = R"(
struct GlobalConstants
{
	float timeSeconds;
};

struct CameraConstants
{
	float4x4 viewProjection;
};

ConstantBuffer<GlobalConstants> g_GlobalCB : register(b1);
ConstantBuffer<CameraConstants> g_CameraCB : register(b2);

[shader("fragment")]
float4 main(float4 position : SV_Position) : SV_Target
{
	return mul(g_CameraCB.viewProjection, position) + g_GlobalCB.timeSeconds * 0.0f;
}
)";

	constexpr const char* RuntimePackageShader = R"([shader("vertex")]
float4 main(uint id : SV_VertexID) : SV_POSITION
{
	float2 uv = float2((id << 1) & 2, id & 2);
	return float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
}
)";
}

TEST(ZenShaderBuildGeneratedHeaderTest, IncludesOnlyHeadersRequiredByGeneratedTypes)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path shaderPath{ tempDir / "TypedConstants.slang" };
	const std::filesystem::path headerPath{ tempDir / "TypedConstants.g.h" };
	ASSERT_TRUE(WriteTextFile(shaderPath, TypedConstantBufferShader));

	ASSERT_TRUE(RunZenShaderCompilerForHeader(shaderPath, headerPath));

	const std::string header{ ReadTextFile(headerPath) };
	ASSERT_FALSE(header.empty());

	EXPECT_TRUE(Contains(header, "#include <ZnCore/Math/Matrix44.h>"));
	EXPECT_TRUE(Contains(header, "#include <ZnCore/Math/Vector2.h>"));
	EXPECT_TRUE(Contains(header, "#include <ZnCore/Math/Vector3.h>"));
	EXPECT_TRUE(Contains(header, "#include <ZnCore/Math/Vector4.h>"));
	EXPECT_TRUE(Contains(header, "#include <ZnRenderCore/ShaderConstantSlot.h>"));
	EXPECT_TRUE(Contains(header, "#include <cstddef>"));
	EXPECT_TRUE(Contains(header, "#include <cstdint>"));
	EXPECT_TRUE(Contains(header, "#include <type_traits>"));

	EXPECT_TRUE(Contains(header, "::zen::Vector2f uvScale;"));
	EXPECT_TRUE(Contains(header, "::zen::Vector3f worldPosition;"));
	EXPECT_TRUE(Contains(header, "::zen::Vector4f color;"));
	EXPECT_TRUE(Contains(header, "::zen::Matrix44f localToWorld;"));
	EXPECT_TRUE(Contains(header, "int32_t counter;"));
	EXPECT_TRUE(Contains(header, "uint32_t enabled;"));
	EXPECT_TRUE(Contains(header, "static constexpr ::zen::ShaderConstantSlot g_FrameCB_Slot = ::zen::ShaderConstantSlot::View;"));
	EXPECT_TRUE(Contains(header, "static constexpr ::zen::ShaderConstantSlot g_ViewCB_Slot = ::zen::ShaderConstantSlot::Pass;"));
	EXPECT_TRUE(Contains(header, "static constexpr uint32_t g_DrawCB_bRegister = 3u;"));
	EXPECT_FALSE(Contains(header, "static constexpr ::zen::ShaderConstantSlot g_DrawCB_Slot"));
	EXPECT_FALSE(Contains(header, "::zen::ShaderConstantSlot::Draw"));
}

TEST(ZenShaderBuildGeneratedHeaderTest, OmitsMathAndStandardHeadersWhenNoGeneratedCodeUsesThem)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path shaderPath{ tempDir / "EmptyBinding.slang" };
	const std::filesystem::path headerPath{ tempDir / "EmptyBinding.g.h" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));

	ASSERT_TRUE(RunZenShaderCompilerForHeader(shaderPath, headerPath));

	const std::string header{ ReadTextFile(headerPath) };
	ASSERT_FALSE(header.empty());

	EXPECT_FALSE(Contains(header, "#include <ZnCore/Math/Matrix44.h>"));
	EXPECT_FALSE(Contains(header, "#include <ZnCore/Math/Vector2.h>"));
	EXPECT_FALSE(Contains(header, "#include <ZnCore/Math/Vector3.h>"));
	EXPECT_FALSE(Contains(header, "#include <ZnCore/Math/Vector4.h>"));
	EXPECT_FALSE(Contains(header, "#include <ZnRenderCore/ShaderConstantSlot.h>"));
	EXPECT_FALSE(Contains(header, "#include <cstddef>"));
	EXPECT_FALSE(Contains(header, "#include <cstdint>"));
	EXPECT_FALSE(Contains(header, "#include <type_traits>"));

	EXPECT_TRUE(Contains(header, "struct EmptyBindingmainParams"));
}

TEST(ZenShaderBuildGeneratedHeaderTest, DoesNotReserveRootConstantSlotForMaterialBuffers)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path shaderPath{ tempDir / "MaterialNamedConstants.slang" };
	const std::filesystem::path headerPath{ tempDir / "MaterialNamedConstants.g.h" };
	ASSERT_TRUE(WriteTextFile(shaderPath, MaterialNamedConstantBufferShader));

	ASSERT_TRUE(RunZenShaderCompilerForHeader(shaderPath, headerPath));

	const std::string header{ ReadTextFile(headerPath) };
	ASSERT_FALSE(header.empty());

	EXPECT_TRUE(Contains(header, "static constexpr uint32_t g_MaterialCB_bRegister = 10u;"));
	EXPECT_FALSE(Contains(header, "ShaderConstantSlot::Material"));
	EXPECT_FALSE(Contains(header, "g_MaterialCB_Slot"));
}

TEST(ZenShaderBuildGeneratedHeaderTest, MapsEngineConstantSlotsFromRegistersNotNames)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path shaderPath{ tempDir / "RegisterMappedConstants.slang" };
	const std::filesystem::path headerPath{ tempDir / "RegisterMappedConstants.g.h" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RegisterMappedConstantBufferShader));

	ASSERT_TRUE(RunZenShaderCompilerForHeader(shaderPath, headerPath));

	const std::string header{ ReadTextFile(headerPath) };
	ASSERT_FALSE(header.empty());

	EXPECT_TRUE(Contains(header, "static constexpr uint32_t g_GlobalCB_bRegister = 1u;"));
	EXPECT_TRUE(Contains(header, "static constexpr ::zen::ShaderConstantSlot g_GlobalCB_Slot = ::zen::ShaderConstantSlot::View;"));
	EXPECT_TRUE(Contains(header, "static constexpr uint32_t g_CameraCB_bRegister = 2u;"));
	EXPECT_TRUE(Contains(header, "static constexpr ::zen::ShaderConstantSlot g_CameraCB_Slot = ::zen::ShaderConstantSlot::Pass;"));
}

TEST(ZenShaderBuildGeneratedHeaderTest, BuildProducesRuntimeShaderBinaryPackage)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path shaderPath{ tempDir / "RuntimePackage.slang" };
	const std::filesystem::path headerPath{ tempDir / "RuntimePackage.g.h" };
	const std::filesystem::path reflectionPath{ tempDir / "RuntimePackage.shader.json" };
	const std::filesystem::path bytecodePath{ tempDir / "RuntimePackage.dxil" };
	const std::filesystem::path shaderBinPath{ tempDir / "RuntimePackage.shaderbin" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));

	ASSERT_TRUE(RunZenShaderCompiler(shaderPath, headerPath, reflectionPath, bytecodePath, shaderBinPath));

	const std::string reflection{ ReadTextFile(reflectionPath) };
	ASSERT_FALSE(reflection.empty());
	EXPECT_TRUE(Contains(reflection, "\"layoutHash\""));
	EXPECT_TRUE(Contains(reflection, "\"entryPoints\""));
	EXPECT_TRUE(Contains(reflection, "\"stage\":\"Vertex\""));
	EXPECT_TRUE(Contains(reflection, "\"bindingLayout\""));
	EXPECT_TRUE(Contains(reflection, "\"bytecode\":\"RuntimePackage.dxil\""));

	const std::string bytecode{ ReadTextFile(bytecodePath) };
	const std::string shaderBin{ ReadTextFile(shaderBinPath) };
	ASSERT_GE(shaderBin.size(), sizeof(ShaderBinaryHeader));

	ShaderBinaryHeader header{};
	std::memcpy(&header, shaderBin.data(), sizeof(header));
	EXPECT_EQ(header.magic, 0x4448535Au);
	EXPECT_EQ(header.version, 1u);
	EXPECT_EQ(header.flags, 0u);
	EXPECT_EQ(header.reflectionJsonSize, reflection.size());
	EXPECT_EQ(header.bytecodeSize, bytecode.size());
	EXPECT_EQ(shaderBin.size(), sizeof(ShaderBinaryHeader) + reflection.size() + bytecode.size());
}

TEST(ZenShaderBuildGeneratedHeaderTest, BuildManifestDiscoversShaderEntryPoints)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir, ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path shaderPath{ privateDir / "RuntimePackage.slang" };
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));

	const std::filesystem::path headerDir{ generatedDir / "include" / "targets" / "windows-dx12" };
	const std::filesystem::path runtimeDir{ generatedDir / "runtime" / "targets" / "windows-dx12" };
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	EXPECT_TRUE(std::filesystem::exists(headerDir / "RuntimePackage.g.h"));
	EXPECT_TRUE(std::filesystem::exists(runtimeDir / "RuntimePackage.shaderbin"));
	EXPECT_TRUE(std::filesystem::exists(objDir / "RuntimePackage.shader.json"));
	EXPECT_TRUE(std::filesystem::exists(objDir / "RuntimePackage.dxil"));
	EXPECT_FALSE(std::filesystem::exists(headerDir / "RuntimePackage.shaderbin"));
	EXPECT_FALSE(std::filesystem::exists(runtimeDir / "RuntimePackage.g.h"));
	const std::string header{ ReadTextFile(headerDir / "RuntimePackage.g.h") };
	EXPECT_TRUE(Contains(header, "namespace zen::generated_test::targets::windows_dx12"));
}

// 依存走査は `__exported import`(再公開)も辿る。拾わないと、再公開経由の間接依存(例: SceneLighting ←
// TranslucentPassConstants ← MeshGBuffer)を変えても依存元が再ビルドされず、C++ の生成ミラーとレイアウトが食い違う。
TEST(ZenShaderBuildGeneratedHeaderTest, DependencyScanFollowsExportedImports)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path moduleDir{ privateDir / "Mods" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(moduleDir, ec);
	ASSERT_FALSE(ec);

	// Leaf(値を持つ)← Middle(__exported import で再公開)← Entry(Middle だけを import)
	ASSERT_TRUE(WriteTextFile(moduleDir / "Leaf.slang", R"(module "Mods.Leaf";
public static const float kLeafValue = 0.25;
)"));
	ASSERT_TRUE(WriteTextFile(moduleDir / "Middle.slang", R"(module "Mods.Middle";
__exported import Mods.Leaf;
)"));
	ASSERT_TRUE(WriteTextFile(privateDir / "ExportedEntry.slang", R"(import Mods.Middle;
[shader("vertex")]
float4 main(uint id : SV_VertexID) : SV_POSITION
{
	return float4(kLeafValue, 0, 0, 1);
}
)"));
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	const std::string deps{ ReadTextFile(objDir / "ExportedEntry.deps.json") };
	EXPECT_TRUE(Contains(deps, "Middle.slang")) << deps;
	EXPECT_TRUE(Contains(deps, "Leaf.slang")) << "再公開(__exported import)先が依存に入っていない: " << deps;
}

// nonuniform の印の検査(Zen-ShaderCompiler の DxilNonUniformCheck)と最適化レベル。DXC -O1 は、同じ descriptor index の
// ハンドルを分岐の中と合流後の両方で作ると、合流後のハンドルから nonuniform の印を落とす(全部に nonuniform を付けていても。
// 2026-10-06 の MeshletCull)。既定は O3、O1 はエントリの指示行でだけ選べ、その場合も検査が掛かる。
namespace
{
	/** Zen-ShaderCompiler を任意の引数で起動して終了コードを返す(起動できなければ -1)。 */
	[[nodiscard]] intptr_t RunZenShaderCompilerWithArgs(const std::vector<std::wstring>& args)
	{
		const std::filesystem::path toolPath{ ZenShaderCompilerPath() };
		if (toolPath.empty())
		{
			return -1;
		}
		std::vector<const wchar_t*> argv{};
		argv.push_back(toolPath.c_str());
		for (const std::wstring& arg : args)
		{
			argv.push_back(arg.c_str());
		}
		argv.push_back(nullptr);
		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data());
	}

	constexpr intptr_t kExitNonUniformCheckFailed{ 3 }; // CompilerExitCode::NonUniformCheckFailed

	/** 分岐の中と合流後の両方で、同じ index を**どちらも nonuniform 付きで**読む(ソースとしては正しい)。 */
	constexpr const char* kMarkedBranchShader = R"(struct Rec { uint srv; uint off; };
StructuredBuffer<Rec> gRecs;
RWStructuredBuffer<uint> gOut;
uint ReadMarked(uint srv, uint off)
{
	ByteAddressBuffer b = nonuniform((DescriptorHandle<ByteAddressBuffer>)srv);
	return b.Load(off);
}
%DIRECTIVE%
[numthreads(64, 1, 1)]
[shader("compute")]
void CsMarked(uint3 id : SV_DispatchThreadID)
{
	Rec r = gRecs[id.x];
	uint v = 0;
	if (r.off != 0)
	{
		v = ReadMarked(r.srv, r.off);
	}
	gOut[id.x] = v + ReadMarked(r.srv, r.off + 8);
}
)";

	[[nodiscard]] std::string MarkedBranchShader(const char* directive)
	{
		std::string text{ kMarkedBranchShader };
		const size_t at{ text.find("%DIRECTIVE%") };
		text.replace(at, std::strlen("%DIRECTIVE%"), directive);
		return text;
	}

	constexpr intptr_t kExitSetupFailed{ -100 }; // テスト側の準備失敗(ツールの終了コードと混ざらない値)

	/** 1 本のシェーダ(Private/Marked.slang)を ZenShaderBuild でビルドし、終了コードを返す。 */
	[[nodiscard]] intptr_t BuildSingleShader(const std::filesystem::path& tempDir, const std::string& source)
	{
		const std::filesystem::path privateDir{ tempDir / "Private" };
		std::error_code ec{};
		std::filesystem::create_directories(privateDir, ec);
		if (ec || !WriteTextFile(privateDir / "Marked.slang", source.c_str()))
		{
			return kExitSetupFailed;
		}
		const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
		if (!WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"))
		{
			return kExitSetupFailed;
		}
		return RunZenShaderBuildManifestExitCode(manifestPath, tempDir, tempDir / "Generated");
	}
}

// 検査器そのもの(コンパイラの出力の形に依存しない固定テキスト)。
TEST(ZenShaderBuildGeneratedHeaderTest, NonUniformCheckFindsMarkDroppedAfterBranch)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());
	// DXC -O1 が実際に出した形(分岐の中の印付きは残り、合流後の phi 経由が無印)。
	const std::filesystem::path dropped{ tempDir / "dropped.ll" };
	ASSERT_TRUE(WriteTextFile(dropped, R"(define void @CsMarked() {
  %6 = extractvalue %dx.types.ResRet.i32 %5, 0
  %11 = call %dx.types.Handle @dx.op.createHandleFromHeap(i32 218, i32 %6, i1 false, i1 true)  ; CreateHandleFromHeap(index,samplerHeap,nonUniformIndex)
  %19 = phi i32 [ %6, %10 ], [ %6, %13 ]
  %21 = call %dx.types.Handle @dx.op.createHandleFromHeap(i32 218, i32 %19, i1 false, i1 false)  ; CreateHandleFromHeap(index,samplerHeap,nonUniformIndex)
  ret void
}
)"));
	EXPECT_EQ(RunZenShaderCompilerWithArgs({ L"--check-disassembly", dropped.wstring() }), kExitNonUniformCheckFailed);

	// 同じ SSA 名でも関数が違えば別の値(関数ごとに判定する)。
	const std::filesystem::path twoFunctions{ tempDir / "two_functions.ll" };
	ASSERT_TRUE(WriteTextFile(twoFunctions, R"(define void @A() {
  %6 = extractvalue %dx.types.ResRet.i32 %5, 0
  %7 = call %dx.types.Handle @dx.op.createHandleFromHeap(i32 218, i32 %6, i1 false, i1 true)  ; CreateHandleFromHeap
  ret void
}
define void @B() {
  %6 = extractvalue %dx.types.ResRet.i32 %5, 0
  %7 = call %dx.types.Handle @dx.op.createHandleFromHeap(i32 218, i32 %6, i1 false, i1 false)  ; CreateHandleFromHeap
  ret void
}
)"));
	EXPECT_EQ(RunZenShaderCompilerWithArgs({ L"--check-disassembly", twoFunctions.wstring() }), 0);

	// 定数 index は一様(対象外)。印付きが 1 本だけなら混在ではない。
	const std::filesystem::path consistent{ tempDir / "consistent.ll" };
	ASSERT_TRUE(WriteTextFile(consistent, R"(define void @C() {
  %3 = call %dx.types.Handle @dx.op.createHandleFromHeap(i32 218, i32 0, i1 false, i1 false)  ; CreateHandleFromHeap
  %8 = call %dx.types.Handle @dx.op.createHandleFromHeap(i32 218, i32 %6, i1 false, i1 true)  ; CreateHandleFromHeap
  ret void
}
)"));
	EXPECT_EQ(RunZenShaderCompilerWithArgs({ L"--check-disassembly", consistent.wstring() }), 0);
}

// 既定(O3)では、全部に nonuniform を付けた分岐の形が正しく(印付き 1 本に)コンパイルされる。
TEST(ZenShaderBuildGeneratedHeaderTest, MarkedNonUniformBranchCompilesAtDefaultOptimization)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());
	const std::filesystem::path shaderPath{ tempDir / "Marked.slang" };
	ASSERT_TRUE(WriteTextFile(shaderPath, MarkedBranchShader("").c_str()));
	const std::filesystem::path bytecodePath{ tempDir / "Marked.dxil" };
	EXPECT_EQ(RunZenShaderCompilerWithArgs({ L"--input", shaderPath.wstring(), L"--entry", L"CsMarked",
		L"--out-header", (tempDir / "Marked.h").wstring(), L"--out-reflection", (tempDir / "Marked.shader.json").wstring(),
		L"--out-bytecode", bytecodePath.wstring() }), 0);
	EXPECT_TRUE(std::filesystem::exists(bytecodePath));
}

// O1 では同じソースの印が落ち、検査が拒否する(DXC の不具合の記録。DXC が直ってこのテストが落ちたら、既定と例外を見直す)。
TEST(ZenShaderBuildGeneratedHeaderTest, MarkedNonUniformBranchIsRejectedAtO1)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());
	const std::filesystem::path shaderPath{ tempDir / "Marked.slang" };
	ASSERT_TRUE(WriteTextFile(shaderPath, MarkedBranchShader("").c_str()));
	const std::filesystem::path bytecodePath{ tempDir / "Marked.dxil" };
	EXPECT_EQ(RunZenShaderCompilerWithArgs({ L"--input", shaderPath.wstring(), L"--entry", L"CsMarked",
		L"--out-header", (tempDir / "Marked.h").wstring(), L"--out-reflection", (tempDir / "Marked.shader.json").wstring(),
		L"--out-bytecode", bytecodePath.wstring(), L"--optimization", L"O1" }), kExitNonUniformCheckFailed);
	EXPECT_FALSE(std::filesystem::exists(bytecodePath)) << "検査に落ちた DXIL を書いている";
}

// ZenShaderBuild はエントリ直前の指示行で最適化レベルを選ぶ(O1 にすると上の検査に落ちる = 指示が届いている)。
// 書式の誤り・置き場所の誤りは発見の段階で失敗(終了コード 1)にし、黙って既定 O3 に戻さない。
TEST(ZenShaderBuildGeneratedHeaderTest, OptimizationDirectiveSelectsLevelPerEntry)
{
	const auto build = [](const std::string& source)
	{
		const std::filesystem::path dir{ MakeTempDirectory() };
		return dir.empty() ? kExitSetupFailed : BuildSingleShader(dir, source);
	};
	constexpr intptr_t kExitDiscoveryError{ 1 };

	EXPECT_EQ(build(MarkedBranchShader("")), 0) << "既定(O3)で通るはず";
	EXPECT_EQ(build(MarkedBranchShader("// zen-shader-optimization: O1 テスト用(印が落ちることの確認)")), kExitNonUniformCheckFailed)
		<< "指示行の O1 が Zen-ShaderCompiler に届いていない";
	EXPECT_EQ(build(MarkedBranchShader("// zen-shader-optimization: O3")), kExitDiscoveryError) << "理由の無い指示行を受け付けた";
	EXPECT_EQ(build(MarkedBranchShader("// zen-shader-optimization:")), kExitDiscoveryError)
		<< "レベルの無い指示行を既定扱いにした";
	EXPECT_EQ(build(MarkedBranchShader("// zen-shader-optimization: O7 範囲外")), kExitDiscoveryError) << "O0..O3 以外を受け付けた";

	// [shader] と関数の間の指示行は、エントリの探索から外れる置き場所 = 黙って無視せず誤りにする。
	std::string misplaced{ MarkedBranchShader("") };
	const std::string shaderAttribute{ "[shader(\"compute\")]\n" };
	misplaced.insert(misplaced.find(shaderAttribute) + shaderAttribute.size(), "// zen-shader-optimization: O1 置き場所の誤り\n");
	// 別の正しいエントリも置く(探索が 0 件で失敗するのではなく、指示行の検査で失敗することを確かめる)。
	misplaced += "[numthreads(1, 1, 1)]\n[shader(\"compute\")]\nvoid CsOther(uint3 id : SV_DispatchThreadID) { gOut[id.x] = 0; }\n";
	EXPECT_EQ(build(misplaced), kExitDiscoveryError) << "置き場所を誤った指示行を黙って無視した";
}

TEST(ZenShaderBuildGeneratedHeaderTest, ListShadersDiscoversShaderEntryPointsWithoutBuilding)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir, ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path shaderPath{ privateDir / "RuntimePackage.slang" };
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildListShaders(manifestPath, tempDir, L"windows-dx12"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir));
}

TEST(ZenShaderBuildGeneratedHeaderTest, CleanRemovesCurrentAndLegacyShaderArtifacts)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir, ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path shaderPath{ privateDir / "RuntimePackage.slang" };
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));

	const std::filesystem::path headerDir{ generatedDir / "include" / "targets" / "windows-dx12" };
	const std::filesystem::path runtimeDir{ generatedDir / "runtime" / "targets" / "windows-dx12" };
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	const std::filesystem::path legacyTargetDir{ generatedDir / "targets" / "windows-dx12" };
	const std::filesystem::path legacyCommonDir{ generatedDir / "common" };
	std::filesystem::create_directories(legacyTargetDir, ec);
	ASSERT_FALSE(ec);
	std::filesystem::create_directories(legacyCommonDir, ec);
	ASSERT_FALSE(ec);
	ASSERT_TRUE(WriteTextFile(legacyTargetDir / "RuntimePackage.layout.g.h", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / "RuntimePackage.generated.h", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / "RuntimePackage.shaderbin", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / "RuntimePackage.dxil", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / "RuntimePackage.shader.json", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / "RuntimePackage.deps.json", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / ".shaderbuildcache.json", "legacy"));
	ASSERT_TRUE(WriteTextFile(generatedDir / "artifacts.json", "legacy"));
	ASSERT_TRUE(WriteTextFile(legacyCommonDir / "OldGeneratedHeader.g.h", "legacy"));

	ASSERT_TRUE(RunZenShaderBuildClean(manifestPath, generatedDir, L"windows-dx12"));

	EXPECT_FALSE(std::filesystem::exists(headerDir));
	EXPECT_FALSE(std::filesystem::exists(runtimeDir));
	EXPECT_FALSE(std::filesystem::exists(objDir));
	EXPECT_FALSE(std::filesystem::exists(legacyTargetDir));
	EXPECT_FALSE(std::filesystem::exists(legacyCommonDir));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "targets"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "RuntimePackage.generated.h"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "RuntimePackage.shaderbin"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "RuntimePackage.dxil"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "RuntimePackage.shader.json"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "RuntimePackage.deps.json"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / ".shaderbuildcache.json"));
	EXPECT_FALSE(std::filesystem::exists(generatedDir / "artifacts.json"));
}

TEST(ZenShaderBuildGeneratedHeaderTest, BuildManifestRemovesStaleShaderArtifacts)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir, ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path liveShaderPath{ privateDir / "RuntimePackage.slang" };
	const std::filesystem::path staleShaderPath{ privateDir / "StalePackage.slang" };
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(liveShaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(staleShaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));

	const std::filesystem::path headerDir{ generatedDir / "include" / "targets" / "windows-dx12" };
	const std::filesystem::path runtimeDir{ generatedDir / "runtime" / "targets" / "windows-dx12" };
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	ASSERT_TRUE(std::filesystem::exists(headerDir / "RuntimePackage.g.h"));
	ASSERT_TRUE(std::filesystem::exists(runtimeDir / "RuntimePackage.shaderbin"));
	ASSERT_TRUE(std::filesystem::exists(headerDir / "StalePackage.g.h"));
	ASSERT_TRUE(std::filesystem::exists(runtimeDir / "StalePackage.shaderbin"));
	ASSERT_TRUE(std::filesystem::exists(objDir / "StalePackage.shader.json"));
	ASSERT_TRUE(std::filesystem::exists(objDir / "StalePackage.dxil"));
	ASSERT_TRUE(std::filesystem::exists(objDir / "StalePackage.deps.json"));

	std::filesystem::remove(staleShaderPath, ec);
	ASSERT_FALSE(ec);
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));

	EXPECT_TRUE(std::filesystem::exists(headerDir / "RuntimePackage.g.h"));
	EXPECT_TRUE(std::filesystem::exists(runtimeDir / "RuntimePackage.shaderbin"));
	EXPECT_FALSE(std::filesystem::exists(headerDir / "StalePackage.g.h"));
	EXPECT_FALSE(std::filesystem::exists(runtimeDir / "StalePackage.shaderbin"));
	EXPECT_FALSE(std::filesystem::exists(objDir / "StalePackage.shader.json"));
	EXPECT_FALSE(std::filesystem::exists(objDir / "StalePackage.dxil"));
	EXPECT_FALSE(std::filesystem::exists(objDir / "StalePackage.deps.json"));

	const std::string artifacts{ ReadTextFile(objDir / "artifacts.json") };
	ASSERT_FALSE(artifacts.empty());
	EXPECT_TRUE(Contains(artifacts, "RuntimePackage"));
	EXPECT_FALSE(Contains(artifacts, "StalePackage"));

	const std::string cache{ ReadTextFile(objDir / ".shaderbuildcache.json") };
	ASSERT_FALSE(cache.empty());
	EXPECT_TRUE(Contains(cache, "RuntimePackage"));
	EXPECT_FALSE(Contains(cache, "StalePackage"));
}

TEST(ZenShaderBuildGeneratedHeaderTest, BuildManifestSkipsUnchangedShaderJobs)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir, ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path shaderPath{ privateDir / "RuntimePackage.slang" };
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	const std::filesystem::path runtimeDir{ generatedDir / "runtime" / "targets" / "windows-dx12" };
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	const std::filesystem::path shaderBinPath{ runtimeDir / "RuntimePackage.shaderbin" };
	ASSERT_TRUE(std::filesystem::exists(shaderBinPath));
	const std::filesystem::file_time_type firstWriteTime{ std::filesystem::last_write_time(shaderBinPath) };

	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	const std::filesystem::file_time_type secondWriteTime{ std::filesystem::last_write_time(shaderBinPath) };

	EXPECT_EQ(firstWriteTime, secondWriteTime);
	EXPECT_TRUE(std::filesystem::exists(objDir / "RuntimePackage.deps.json"));
	EXPECT_TRUE(std::filesystem::exists(objDir / "artifacts.json"));
}

// `__exported import` で再エクスポートされたモジュールも依存として追う: 末端のモジュールだけを変えたら、
// それを間接的に使うシェーダは作り直される(追わないと [skip] されて古い DXIL と定数ミラーが残る)。
TEST(ZenShaderBuildGeneratedHeaderTest, BuildManifestRebuildsWhenAReExportedModuleChanges)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir / "Shared", ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path leafPath{ privateDir / "Shared" / "Leaf.slang" };
	ASSERT_TRUE(WriteTextFile(leafPath, R"(module "Shared.Leaf";
public static const float kLeafValue = 1.0;
)"));
	ASSERT_TRUE(WriteTextFile(privateDir / "Shared" / "Middle.slang", R"(module "Shared.Middle";
__exported import Shared.Leaf;
)"));
	ASSERT_TRUE(WriteTextFile(privateDir / "ReExport.slang", R"(import Shared.Middle;
[shader("vertex")]
float4 main(uint id : SV_VertexID) : SV_POSITION
{
	return float4(float(id), kLeafValue, 0, 1);
}
)"));
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	const std::filesystem::path shaderBinPath{ generatedDir / "runtime" / "targets" / "windows-dx12" / "ReExport.shaderbin" };
	ASSERT_TRUE(std::filesystem::exists(shaderBinPath));
	const std::filesystem::file_time_type firstWriteTime{ std::filesystem::last_write_time(shaderBinPath) };

	// 何も変えなければ作り直さない(前提: 下の「変わった」が毎回の作り直しではないこと)。
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	ASSERT_EQ(std::filesystem::last_write_time(shaderBinPath), firstWriteTime);

	// 末端のモジュールだけを変える。
	std::this_thread::sleep_for(std::chrono::milliseconds(50));
	ASSERT_TRUE(WriteTextFile(leafPath, R"(module "Shared.Leaf";
public static const float kLeafValue = 2.0;
)"));
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	EXPECT_NE(std::filesystem::last_write_time(shaderBinPath), firstWriteTime)
		<< "再エクスポートされたモジュールの変更でシェーダが作り直されていない";
}

// 途中のジョブが失敗したビルドの後始末: 失敗したビルドはそこで止まるので、後ろのジョブの出力は古いまま残る
// (2026-10-07 にマージ後の obj で雲のフォグ 4 本だけが古い定数レイアウトのまま残っていた。最も有力な原因)。
// 次に成功したビルドでは、共有モジュールの変更を受けた後ろのジョブも必ず作り直されること。
TEST(ZenShaderBuildGeneratedHeaderTest, BuildManifestRebuildsJobsLeftStaleByAFailedBuild)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());
	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path moduleDir{ privateDir / "Mods" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(moduleDir, ec);
	ASSERT_FALSE(ec);

	const auto writeCommon = [&](const char* value)
	{
		return WriteTextFile(moduleDir / "Common.slang",
			(std::string{ "module \"Mods.Common\";\npublic static const uint kCommonValue = " } + value + ";\n").c_str());
	};
	constexpr const char* kUsesCommon = R"(import Mods.Common;
RWStructuredBuffer<uint> gOut;
[numthreads(1, 1, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID) { gOut[id.x] = kCommonValue; }
)";
	constexpr const char* kGood = R"(RWStructuredBuffer<uint> gOut;
[numthreads(1, 1, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID) { gOut[id.x] = 7; }
)";
	constexpr const char* kBroken = R"(RWStructuredBuffer<uint> gOut;
[numthreads(1, 1, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID) { gOut[id.x] = undefinedSymbol; }
)";
	// ジョブはパス順(A → B → C)。B が失敗すると C は作られない。
	ASSERT_TRUE(writeCommon("1"));
	ASSERT_TRUE(WriteTextFile(privateDir / "A.slang", kUsesCommon));
	ASSERT_TRUE(WriteTextFile(privateDir / "B.slang", kGood));
	ASSERT_TRUE(WriteTextFile(privateDir / "C.slang", kUsesCommon));
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	const std::string cBefore{ ReadTextFile(objDir / "C.dxil") };
	ASSERT_FALSE(cBefore.empty());

	// 共有モジュールを変え、同時に B を壊す → 失敗。C は古いまま(失敗したビルドの出力は信用しない)。
	ASSERT_TRUE(writeCommon("2"));
	ASSERT_TRUE(WriteTextFile(privateDir / "B.slang", kBroken));
	EXPECT_FALSE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	EXPECT_EQ(ReadTextFile(objDir / "C.dxil"), cBefore) << "前提: 失敗したジョブより後ろは作られない";

	// B を直して成功させる → C は新しい Common で作り直される(古いまま [skip] されない)。
	ASSERT_TRUE(WriteTextFile(privateDir / "B.slang", kGood));
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	EXPECT_NE(ReadTextFile(objDir / "C.dxil"), cBefore) << "失敗の後の成功ビルドで、取り残された C が作り直されていない";
}

// 先のジョブが成功し、後のジョブが失敗したビルドの後で入力を元へ戻す: 先のジョブの出力は「新しい入力」由来のまま。
// ディスク上のキャッシュがその鍵を持っていなければ、戻した入力(= 前回の成功の鍵)で [skip] されて新しい入力の出力が残る。
// ドライバはジョブごとにキャッシュを外して保存 → 成功で記録して保存するので、戻した入力では作り直される。
TEST(ZenShaderBuildGeneratedHeaderTest, RevertingInputsAfterAPartlyFailedBuildRebuildsEarlierJobs)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());
	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path moduleDir{ privateDir / "Mods" };
	std::error_code ec{};
	std::filesystem::create_directories(moduleDir, ec);
	ASSERT_FALSE(ec);
	const auto writeCommon = [&](const char* value)
	{
		return WriteTextFile(moduleDir / "Common.slang",
			(std::string{ "module \"Mods.Common\";\npublic static const uint kCommonValue = " } + value + ";\n").c_str());
	};
	constexpr const char* kUsesCommon = R"(import Mods.Common;
RWStructuredBuffer<uint> gOut;
[numthreads(1, 1, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID) { gOut[id.x] = kCommonValue; }
)";
	constexpr const char* kGood = R"(RWStructuredBuffer<uint> gOut;
[numthreads(1, 1, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID) { gOut[id.x] = 7; }
)";
	constexpr const char* kBroken = R"(RWStructuredBuffer<uint> gOut;
[numthreads(1, 1, 1)]
[shader("compute")]
void main(uint3 id : SV_DispatchThreadID) { gOut[id.x] = undefinedSymbol; }
)";
	ASSERT_TRUE(writeCommon("1"));
	ASSERT_TRUE(WriteTextFile(privateDir / "A.slang", kUsesCommon)); // パス順で先(成功する)
	ASSERT_TRUE(WriteTextFile(privateDir / "B.slang", kGood));       // 後(壊す)
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"
)"));
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	const std::string aWithOne{ ReadTextFile(objDir / "A.dxil") };

	ASSERT_TRUE(writeCommon("2"));
	ASSERT_TRUE(WriteTextFile(privateDir / "B.slang", kBroken));
	EXPECT_FALSE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	ASSERT_NE(ReadTextFile(objDir / "A.dxil"), aWithOne) << "前提: A は新しい Common(2)で作り直されている";

	ASSERT_TRUE(writeCommon("1")); // 入力を元へ戻す(A の鍵は最初の成功と同じ)
	ASSERT_TRUE(WriteTextFile(privateDir / "B.slang", kGood));
	ASSERT_TRUE(RunZenShaderBuildManifest(manifestPath, tempDir, generatedDir));
	EXPECT_EQ(ReadTextFile(objDir / "A.dxil"), aWithOne) << "戻した入力で A が [skip] され、Common = 2 の出力が残った";
}

// 失敗したジョブ自身の出力: コンパイラは Header → Reflection → Bytecode の順に書くので、後段で失敗すると新旧が混ざる。
// ドライバはコンパイル前にジョブの出力を消す = 失敗後は「出力が無い」になり、入力を戻して鍵が前回の成功と一致しても
// 混ざった出力を [skip] しない。
TEST(ZenShaderBuildGeneratedHeaderTest, FailedJobLeavesNoOutputsToSkipLater)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());
	const std::string good{ MarkedBranchShader("") };
	// O1 指示 = ヘッダと反射は書けるが、バイトコードの nonuniform 検査で落ちる(後段の失敗)。
	const std::string failsLate{ MarkedBranchShader("// zen-shader-optimization: O1 後段で落とすテスト") };
	ASSERT_EQ(BuildSingleShader(tempDir, good), 0);
	const std::filesystem::path objDir{ tempDir / "Generated" / "obj" / "targets" / "windows-dx12" };
	const std::filesystem::path dxil{ objDir / "Marked.CsMarked.dxil" }; // 単一エントリでも main 以外は「パッケージ.エントリ」
	ASSERT_TRUE(std::filesystem::exists(dxil));

	ASSERT_EQ(BuildSingleShader(tempDir, failsLate), kExitNonUniformCheckFailed);
	EXPECT_FALSE(std::filesystem::exists(dxil)) << "失敗したジョブの前回の DXIL が残っている(混ざった出力が次で [skip] されうる)";

	ASSERT_EQ(BuildSingleShader(tempDir, good), 0) << "入力を戻したビルドが通らない";
	EXPECT_TRUE(std::filesystem::exists(dxil)) << "入力を戻したビルドで作り直されていない";
}

TEST(ZenShaderBuildGeneratedHeaderTest, BuildManifestUsesTargetFormat)
{
	const std::filesystem::path tempDir{ MakeTempDirectory() };
	ASSERT_FALSE(tempDir.empty());

	const std::filesystem::path privateDir{ tempDir / "Private" };
	const std::filesystem::path generatedDir{ tempDir / "Generated" };
	std::error_code ec{};
	std::filesystem::create_directories(privateDir, ec);
	ASSERT_FALSE(ec);

	const std::filesystem::path shaderPath{ privateDir / "RuntimePackage.slang" };
	const std::filesystem::path manifestPath{ tempDir / "Shaders.toml" };
	ASSERT_TRUE(WriteTextFile(shaderPath, RuntimePackageShader));
	ASSERT_TRUE(WriteTextFile(manifestPath, R"(
[project]
name = "TestShaders"
sourceDir = "Private"

[generated]
cppNamespace = "zen::generated_test"

[build]
defaultTarget = "windows-dx12"

[target.windows-dx12]
shaderProfile = "sm_6_6"
bytecodeFormat = "dxil"

[target.debug-hlsl]
shaderProfile = "sm_6_6"
bytecodeFormat = "hlsl"
)"));

	ASSERT_TRUE(RunZenShaderBuildManifestForTarget(manifestPath, tempDir, generatedDir, L"windows-dx12"));

	const std::filesystem::path objDir{ generatedDir / "obj" / "targets" / "windows-dx12" };
	EXPECT_TRUE(std::filesystem::exists(objDir / "RuntimePackage.dxil"));
	EXPECT_FALSE(std::filesystem::exists(objDir / "RuntimePackage.hlsl"));

	const std::string reflection{ ReadTextFile(objDir / "RuntimePackage.shader.json") };
	ASSERT_FALSE(reflection.empty());
	EXPECT_TRUE(Contains(reflection, "\"format\":\"dxil\""));
	EXPECT_TRUE(Contains(reflection, "\"bytecode\":\"RuntimePackage.dxil\""));
}

