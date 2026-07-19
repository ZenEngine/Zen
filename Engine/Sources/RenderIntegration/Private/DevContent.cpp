#include <ZnRenderIntegration/DevContent.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/GpuMaterial.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Containers/Span.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	namespace
	{
		// dev 合成資産の固定 Guid(ブリッジキャッシュのキーに有効 Guid が要る。ファイル資産と衝突しない値)。
		constexpr Guid kDevCheckerTextureGuid{ 0x00000000DEC0DE01ull, 0x5A454E00DEADC0DEull };
		constexpr Guid kDevFallbackMaterialGuid{ 0x00000000DEC0DE02ull, 0x5A454E00DEADC0DEull };
		// マテリアルスロットごとに視覚的に区別できる baseColor(materialId 引きの検証用)。既定 fallback には
		// 使わない(先頭が赤寄りのため)。per-slot デバッグ用に残す。
		[[maybe_unused]] [[nodiscard]] GpuMaterial MakeSlotMaterial(uint32_t slot)
		{
			static constexpr float kPalette[][3]{
				{ 0.85f, 0.30f, 0.30f }, { 0.30f, 0.70f, 0.85f }, { 0.45f, 0.80f, 0.40f }, { 0.90f, 0.75f, 0.30f },
				{ 0.65f, 0.45f, 0.85f }, { 0.85f, 0.55f, 0.35f }, { 0.40f, 0.80f, 0.75f }, { 0.80f, 0.45f, 0.65f },
			};
			const auto& c{ kPalette[slot % (sizeof(kPalette) / sizeof(kPalette[0]))] };
			GpuMaterial material{};
			material.baseColor[0] = c[0];
			material.baseColor[1] = c[1];
			material.baseColor[2] = c[2];
			material.baseColor[3] = 1.0f;
			return material;
		}

		// 手続きチェッカー柄(RGBA8)。テクスチャサンプリング検証用(image デコード非依存)。
		[[nodiscard]] std::vector<std::byte> MakeCheckerboardRgba8(uint32_t width, uint32_t height)
		{
			std::vector<std::byte> pixels(static_cast<size_t>(width) * height * 4);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < width; ++x)
				{
					const bool cell{ (((x >> 5) ^ (y >> 5)) & 1u) != 0u }; // 32px セル
					const uint8_t c{ cell ? static_cast<uint8_t>(255) : static_cast<uint8_t>(64) };
					const size_t i{ (static_cast<size_t>(y) * width + x) * 4 };
					pixels[i + 0] = std::byte{ c };
					pixels[i + 1] = std::byte{ c };
					pixels[i + 2] = std::byte{ c };
					pixels[i + 3] = std::byte{ 255 };
				}
			}
			return pixels;
		}
	}

	// メッシュはここでは登録しない: World の StaticMeshComponent は RenderSceneBinder が push で結線する。
	// SRV の配線は不要(MeshFeature が record 時に MaterialSystem から毎フレーム pull する)。
	// 本物のテクスチャ/マテリアルは cook-on-resolve(RegisterAssetPath)経路のみ。ここは合成 fallback だけ。
	void CreateDevMaterialContent(ResourceManager& resources, RenderSystem& renderSystem, RenderResourceBridge& bridge)
	{
		// 手続きチェッカー柄の albedo(CPU 生成・ResourceManager 所有)。GPU 化はブリッジ。
		const std::vector<std::byte> checkerPixels{ MakeCheckerboardRgba8(256, 256) };
		const TResourcePtr<ResTexture> albedo{ resources.AddProcedural<ResTexture>(ResTexture::FromPixels(
			256, 256, rhi::TextureFormat::R8G8B8A8_Unorm,
			Span<const std::byte>{ checkerPixels.data(), checkerPixels.size() }, kDevCheckerTextureGuid)) };
		const TextureRenderResource* albedoGpu{ albedo ? bridge.ResolveTexture(*albedo) : nullptr };
		const uint32_t albedoSrv{ albedoGpu != nullptr ? albedoGpu->SrvIndex() : rhi::InvalidBindlessIndex };

		// レコード合成+MaterialSystem 登録+fallback 宣言+Upload は Renderer 側。所有登録はこちら。
		const GpuMaterial record{ renderSystem.RegisterDevFallbackMaterial(albedoSrv) };
		const auto* recordBytes{ reinterpret_cast<const std::byte*>(&record) };
		(void)resources.AddProcedural<ResMaterial>(ResMaterial::FromParamBlock(
			kDevFallbackMaterialGuid, Span<const std::byte>{ recordBytes, sizeof(record) })); // 所有は ResourceManager
	}
}
