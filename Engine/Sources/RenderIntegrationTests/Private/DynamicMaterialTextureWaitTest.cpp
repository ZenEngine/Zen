// Dynamic Material Instance の上書きテクスチャ待ち(Docs/Design/DynamicMaterialInstance.md §5)を実デバイスで検証する:
//  - 未ロードのテクスチャを差す → 結線時は「読み込み中」の既定値 → 資源 Ready と GPU 表示可能を経て、世代を変えずに
//    同じ位置(paramOffset)の欄が実テクスチャへ焼き直される(ブロックを追記しない = D2)
//  - パス未登録のテクスチャを差す → 欠落の既定値(カラー欄はマゼンタ)→ パス登録で回復して焼き直される
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MaterialTextureRef.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnTextureCook/TextureProduct.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <ZenTesting/TempDirectory.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zen::test
{
	namespace
	{
		// MaterialProductBlobTest / DynamicMaterialInstanceTest と同じ golden blob(テクスチャ欄 Albedo@24 = Color / Normal@28 = Normal)。
		constexpr char kGoldenHex[] =
			"505A5242A70E0C589800000010020000A800000008000000000000000100000002000000B0000000020000003001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000080010000000000008001000003000000000000000000000000000000000000001002000000000000100200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB000000000000200100000600000001000202000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD00000000000026010000060000000302000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09700100000900000000000000010000001817161514131211201F1E1D1C1B1A1979010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";
		constexpr uint32_t kAlbedoOffset{ 24 };

		std::vector<std::byte> FromHex(const char* hex)
		{
			const size_t length{ std::strlen(hex) };
			std::vector<std::byte> bytes{};
			bytes.reserve(length / 2);
			auto nibble = [](char c) -> uint8_t
			{
				return c >= 'A' ? static_cast<uint8_t>(c - 'A' + 10) : static_cast<uint8_t>(c - '0');
			};
			for (size_t i = 0; i + 1 < length; i += 2)
			{
				bytes.push_back(static_cast<std::byte>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
			}
			return bytes;
		}

		struct Harness final
		{
			explicit Harness(std::unique_ptr<rhi::Device> device)
				: system{ std::move(device) }
				, scene{ system }
				, bridge{ resources, scene, system.GetRenderTextureSystem(), system.GetRenderMeshSystem(), system.GetRenderTerrainSystem() }
				, binder{ world, scene, resources, bridge }
			{
				RegisterEngineResourceTypes(resources);
			}

			~Harness()
			{
				system.GetUploads().Flush();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitIdle();
			}

			/** 親マテリアル(golden + ダミー bulk。シェーダは PSO 生成に失敗して既定へ倒れる)を書いて LoadSync する。 */
			TResourcePtr<ResMaterial> LoadParent(const Guid& guid)
			{
				const std::vector<std::byte> payload{ FromHex(kGoldenHex) };
				std::vector<std::vector<std::byte>> storage{};
				storage.push_back(std::vector<std::byte>(32)); // パラメータブロック(Roughness/Tint/テクスチャ欄 2 つ)
				for (int32_t i{ 1 }; i < 9; ++i)
				{
					storage.push_back(std::vector<std::byte>(8, static_cast<std::byte>(0x40 + i)));
				}
				std::vector<Span<const std::byte>> bulks{};
				for (const auto& b : storage) { bulks.emplace_back(b.data(), b.size()); }
				AssetFileHeader header{};
				header.assetGuid = guid;
				header.assetTypeId = ResMaterial::kTypeId;
				header.schemaVersion = ProductTraits<MaterialProduct>::kVersion;
				header.isProduct = true;
				const std::u8string path{ (scratch / (std::to_string(guid.low) + ".znasset")).u8string() };
				if (!SaveAssetFile(path.c_str(), header, Span<const std::byte>{ payload.data(), payload.size() },
					Span<const Span<const std::byte>>{ bulks.data(), bulks.size() }))
				{
					return {};
				}
				resources.RegisterAssetPath(ResourceId{ guid }, path);
				return resources.LoadSync<ResMaterial>(ResourceId{ guid });
			}

			/** 16x16 の単色 RGBA8 テクスチャ product を書く(登録はしない)。 */
			[[nodiscard]] std::u8string WriteTexture(const Guid& guid)
			{
				std::vector<std::byte> pixels(16u * 16u * 4u, std::byte{ 0x80 });
				const std::u8string path{ (scratch / ("tex_" + std::to_string(guid.low) + ".znasset")).u8string() };
				EXPECT_TRUE(WriteTextureProduct(path.c_str(), guid, 16, 16, 1, TextureProductFormat::Rgba8Unorm, false, 0,
					Span<const std::byte>{ pixels.data(), pixels.size() }));
				return path;
			}

			/** フレーム駆動の同期点を 1 回回す(ロード → 同期点 → 動的インスタンスの同期 → GPU 側の作成・転送)。 */
			void PumpFrame()
			{
				resources.PumpLoads();
				binder.FlushChangedEntities();
				binder.BeginFrame(++frame);
				rhi::Device& device{ system.GetDevice() };
				device.BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetRenderTextureSystem().BeginFrame();
				system.GetUploads().Flush();
				device.EndFrame();
			}

			[[nodiscard]] uint32_t SlotSrv(const MeshMaterialBinding& binding, const uint32_t offsetInBlock) const
			{
				const Span<const std::byte> bytes{ scene.GetMaterialSystem().ReadBlock(binding.paramOffset + offsetInBlock, 4) };
				uint32_t packed{ rhi::InvalidBindlessIndex };
				if (bytes.size() == 4)
				{
					std::memcpy(&packed, bytes.data(), 4);
				}
				return packed == rhi::InvalidBindlessIndex ? packed : UnpackMaterialTextureSrv(packed);
			}

			[[nodiscard]] uint32_t DefaultSrv(const RenderTextureSystem::DefaultTexture texture)
			{
				return system.GetRenderTextureSystem().GetDefaultTextureSrv(texture);
			}

			/** テクスチャの GPU 実体の SRV(表示できる世代。未作成は Invalid)。 */
			[[nodiscard]] uint32_t TextureSrv(const Guid& guid)
			{
				const TResourcePtr<ResTexture> texture{ resources.TryGet<ResTexture>(ResourceId{ guid }) };
				return texture ? system.GetRenderTextureSystem().FindRegisteredSrv(RenderAssetKey{ guid, texture->Generation() })
					: rhi::InvalidBindlessIndex;
			}

			/** 欄が実テクスチャの SRV になるまでフレームを回す(非同期の mip 読み込みを待つ)。 */
			[[nodiscard]] bool PumpUntilSlotIs(const MeshMaterialBinding& binding, const Guid& texture_)
			{
				for (int32_t attempt{ 0 }; attempt < 2000; ++attempt)
				{
					PumpFrame();
					const uint32_t expected{ TextureSrv(texture_) };
					if (expected != rhi::InvalidBindlessIndex && SlotSrv(binding, kAlbedoOffset) == expected)
					{
						return true;
					}
					std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
				}
				const TResourcePtr<ResTexture> texture{ resources.TryGet<ResTexture>(ResourceId{ texture_ }) };
				ADD_FAILURE() << "slot=" << SlotSrv(binding, kAlbedoOffset) << " textureSrv=" << TextureSrv(texture_)
					<< " state=" << static_cast<int32_t>(resources.GetState(ResourceId{ texture_ }))
					<< " loaded=" << texture.IsValid() << " gray=" << DefaultSrv(RenderTextureSystem::DefaultTexture::Gray)
					<< " magenta=" << DefaultSrv(RenderTextureSystem::DefaultTexture::Magenta)
					<< " pending=" << system.GetRenderTextureSystem().PendingTextureCount()
					<< " failed=" << (texture ? system.GetRenderTextureSystem().HasFailed(RenderAssetKey{ texture_, texture->Generation() }) : false)
					<< " canReadMip=" << (texture ? texture->CanReadMip() : false);
				return false;
			}

			TempDirectory scratch{ "zen_dmi_texture_wait" };
			World world{};
			ResourceManager resources{};
			RenderSystem system;
			RenderScene scene;
			RenderResourceBridge bridge;
			RenderSceneBinder binder;
			uint64_t frame{ 0 };
		};

		[[nodiscard]] std::unique_ptr<rhi::Device> CreateTestDevice()
		{
			return rhi::CreateDevice(rhi::DeviceDesc{
				.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
		}
	}

	TEST(DynamicMaterialTextureWait, OverrideTextureLoadedLaterIsBakedInPlaceWithoutNewGeneration)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		Harness h{ std::move(device) };
		h.PumpFrame(); // 初回の同期点(サンプラ設定の初回確認で結線が捨てられるので、結線より先に回す = 実運用と同じ順)
		const TResourcePtr<ResMaterial> parent{ h.LoadParent(Guid{ 0xD17E, 0x1 }) };
		ASSERT_TRUE(parent.IsValid());

		// 未ロード(パス登録のみ)のテクスチャを差す。
		const Guid textureGuid{ 0xD17E, 0x10 };
		h.resources.RegisterAssetPath(ResourceId{ textureGuid }, h.WriteTexture(textureGuid));
		ResMaterial local{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD17E, 0x100 }) };
		ASSERT_TRUE(local.SetTextureParameterValue(StringView{ u8"Albedo" }, textureGuid));
		const TResourcePtr<ResMaterial> instance{ h.resources.AddProcedural<ResMaterial>(std::move(local)) };
		h.PumpFrame(); // 個体の登録(procedural の Ready 通知)を同期点で先に適用する = 実運用と同じ順(登録 → 同期点 → 結線)
		const uint32_t generation{ instance->DynamicGeneration() };

		const MeshMaterialBinding first{ h.bridge.ResolveMaterial(*instance) };
		// 結線時は読み込み中 = カラー欄の中立値(灰)。欠落のマゼンタではない。
		EXPECT_EQ(h.SlotSrv(first, kAlbedoOffset), h.DefaultSrv(RenderTextureSystem::DefaultTexture::Gray));

		// 資源の Ready → GPU の表示可能を経て、同じ位置の欄が実テクスチャへ焼き直される。
		ASSERT_TRUE(h.PumpUntilSlotIs(first, textureGuid)) << "テクスチャが使えるようになっても焼き直されない";
		EXPECT_EQ(instance->DynamicGeneration(), generation) << "世代を変えずに焼き直すはず";
		const MeshMaterialBinding after{ h.bridge.ResolveMaterial(*instance) };
		EXPECT_EQ(after.paramOffset, first.paramOffset) << "ブロックを追記した(その場書き換えのはず)";
		// RT のベースカラーは SRV を写さず、同じブロックの同じ欄を所在として指す(焼き直した欄をそのまま読む = 旧 SRV を指し続けない)。
		EXPECT_TRUE(after.rtBaseColor.valid);
		EXPECT_EQ(after.rtBaseColor.textureRefOffset, kAlbedoOffset);
	}

	TEST(DynamicMaterialTextureWait, LoadingThenAsyncFailureSwitchesToMissing)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		Harness h{ std::move(device) };
		h.PumpFrame(); // 初回の同期点(サンプラ設定の初回確認で結線が捨てられるので、結線より先に回す = 実運用と同じ順)
		const TResourcePtr<ResMaterial> parent{ h.LoadParent(Guid{ 0xD17E, 0x3 }) };
		ASSERT_TRUE(parent.IsValid());

		// パスは登録済みだが中身が壊れている = 要求の時点では読み込み中、ロード(非同期の decode)で失敗が確定する。
		const Guid textureGuid{ 0xD17E, 0x30 };
		const std::filesystem::path broken{ h.scratch / "broken.znasset" };
		{
			std::ofstream file{ broken, std::ios::binary }; // path のネイティブ(ワイド)文字列で開く(日本語の一時フォルダでも可)
			ASSERT_TRUE(static_cast<bool>(file << "not a znasset"));
		}
		const std::u8string brokenPath{ broken.u8string() };
		h.resources.RegisterAssetPath(ResourceId{ textureGuid }, brokenPath);
		ResMaterial local{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD17E, 0x300 }) };
		ASSERT_TRUE(local.SetTextureParameterValue(StringView{ u8"Albedo" }, textureGuid));
		const TResourcePtr<ResMaterial> instance{ h.resources.AddProcedural<ResMaterial>(std::move(local)) };
		h.PumpFrame(); // 個体の登録(procedural の Ready 通知)を同期点で先に適用する = 実運用と同じ順(登録 → 同期点 → 結線)
		const uint32_t generation{ instance->DynamicGeneration() };

		const MeshMaterialBinding first{ h.bridge.ResolveMaterial(*instance) };
		EXPECT_EQ(h.SlotSrv(first, kAlbedoOffset), h.DefaultSrv(RenderTextureSystem::DefaultTexture::Gray)) << "要求時点は読み込み中";

#if !defined(ZEN_BUILD_RETAIL)
		// 失敗の確定(ResourceManager の失敗リスナー)で、世代を変えずに欠落の既定値へ焼き直される。
		const uint32_t magenta{ h.DefaultSrv(RenderTextureSystem::DefaultTexture::Magenta) };
		bool switched{ false };
		for (int32_t attempt{ 0 }; attempt < 2000 && !switched; ++attempt)
		{
			h.PumpFrame();
			switched = h.SlotSrv(first, kAlbedoOffset) == magenta;
			std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		}
		EXPECT_TRUE(switched) << "ロード失敗が確定しても欠落の表示へ切り替わらない(state="
			<< static_cast<int32_t>(h.resources.GetState(ResourceId{ textureGuid })) << ")";
#endif
		EXPECT_EQ(instance->DynamicGeneration(), generation);
		EXPECT_EQ(h.bridge.ResolveMaterial(*instance).paramOffset, first.paramOffset);
	}

	TEST(DynamicMaterialTextureWait, MissingOverrideShowsMagentaThenRecoversOnPathRegistration)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		Harness h{ std::move(device) };
		h.PumpFrame(); // 初回の同期点(サンプラ設定の初回確認で結線が捨てられるので、結線より先に回す = 実運用と同じ順)
		const TResourcePtr<ResMaterial> parent{ h.LoadParent(Guid{ 0xD17E, 0x2 }) };
		ASSERT_TRUE(parent.IsValid());

		// パス未登録のテクスチャを差す = 読み込み要求の時点で失敗が確定する(欠落)。
		const Guid textureGuid{ 0xD17E, 0x20 };
		ResMaterial local{ ResMaterial::CreateDynamicInstance(parent.Get(), Guid{ 0xD17E, 0x200 }) };
		ASSERT_TRUE(local.SetTextureParameterValue(StringView{ u8"Albedo" }, textureGuid));
		const TResourcePtr<ResMaterial> instance{ h.resources.AddProcedural<ResMaterial>(std::move(local)) };
		h.PumpFrame(); // 個体の登録(procedural の Ready 通知)を同期点で先に適用する = 実運用と同じ順(登録 → 同期点 → 結線)

		const MeshMaterialBinding first{ h.bridge.ResolveMaterial(*instance) };
#if !defined(ZEN_BUILD_RETAIL)
		EXPECT_EQ(h.SlotSrv(first, kAlbedoOffset), h.DefaultSrv(RenderTextureSystem::DefaultTexture::Magenta));
#endif
		// パス後着 → 失敗行の再試行 → Ready → 焼き直し。
		h.resources.RegisterAssetPath(ResourceId{ textureGuid }, h.WriteTexture(textureGuid));
		ASSERT_TRUE(h.PumpUntilSlotIs(first, textureGuid)) << "パス登録で回復しても焼き直されない";
		EXPECT_EQ(h.bridge.ResolveMaterial(*instance).paramOffset, first.paramOffset);
	}
}
