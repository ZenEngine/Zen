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

	[[nodiscard]] bool RunZenShaderBuildManifest(
		const std::filesystem::path& manifestPath,
		const std::filesystem::path& sourceRoot,
		const std::filesystem::path& generatedDir)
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

		return _wspawnv(_P_WAIT, toolPath.c_str(), argv.data()) == 0;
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

