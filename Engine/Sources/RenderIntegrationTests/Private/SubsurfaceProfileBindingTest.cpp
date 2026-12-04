// マテリアルの結線がサブサーフェスのプロファイルの枠番号をパラメータブロックへ書くこと(Docs/Design/SubsurfaceScattering.md §8.1)を
// 実デバイスで検証する:
//  - ロード済みのプロファイル → シーンの表へ登録され、欄にその枠番号が入る(表の中身 = 資産の値)
//  - 同じプロファイルを使う 2 つ目のマテリアルは同じ枠
//  - プロファイル未指定 → 枠 0(既定)
//  - 結線時に未ロードのプロファイル → 枠 0 で描き、ロード後に結線が引き直されて枠番号が入る
#include <ZnRenderIntegration/RenderSceneBinder.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderTextureSystem.h>
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/Products/MaterialProduct.h>
#include <ZnEngine/Assets/Products/SubsurfaceProfileProduct.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResSubsurfaceProfile.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>
#include <ZnAsset/AssetFile.h>
#include <ZnAsset/ProductBlob.h>
#include <ZnEngine/Engine.products.generated.h>
#include <ZnRhi/Rhi.h>
#include <gtest/gtest.h>
#include <ZenTesting/TempDirectory.h>

#include <chrono>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace zen::test
{
	namespace
	{
		// MaterialProductBlobTest と同じ golden blob(パラメータブロック 32B。プロファイルの指定は無い = 下で root を書き換える)。
		constexpr char kMaterialGoldenHex[] =
			"505A52422237E4939800000020020000A800000008000000000000000100000002000000B0000000020000004001000002000000010000000000803E0300000004000000050000000600000007000000000000000800000090010000000000009001000003000000000000000000000000000000000000002002000000000000200200000000000000000000000000000000000000000000000000000900000025000000000000004341464542414245180000000000000044443333222211118888777766665555AAAA000000000000BBBB0000000000003001000006000000010002020000000000000000000000001C0000000000000001000000000000000200000000000000CCCC000000000000DDDD000000000000360100000600000003020000000000000000000000000000416C6265646F4E6F726D616C000000000807060504030201100F0E0D0C0B0A09800100000900000000000000010000001817161514131211201F1E1D1C1B1A1989010000040000000400000003000000526F7567686E65737354696E7400000001000000000000001817161514131211201F1E1D1C1B1A19000300000000003F0000003F0000003F0000000000000000010003000000000000000000000000000000000000000000000000000000803F0000803F0000803F000000000000000000FF00000000000000000000000000000000000000000000000000000000803F0000803F0000803F0000000000000000";
		// SubsurfaceProfileProductTest と同じ golden blob(Scatter Radius 2cm・色 (1, 0.5, 0.25) / Transmission 0.5 …)。
		constexpr char kProfileGoldenHex[] =
			"505A5242CB03AD7044000000540000000AD7A33C0AD7233C0AD7A33B0000003F0AD7233D0000403F0000003F0000C03F0000803E0000803E0000003F0000803F0000803F0000003F0000803E0000003E01000000";
		// 枠番号の欄を置く位置(ブロック内。テクスチャ欄 24 / 28 と重ならない所)。
		constexpr uint32_t kSlotOffset{ 16 };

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

			/**
			* マテリアル(golden の root を書き換えて、枠番号の欄 = kSlotOffset・プロファイル = profile)を書いて LoadSync する。
			* ヘッダに Import を書かない = プロファイルは一緒にロードされない(「結線時に未ロード」を作れる)。
			* ブロックは 0xEE で埋める(結線が欄を書いたことが分かるように)。
			*/
			TResourcePtr<ResMaterial> LoadMaterial(const Guid& guid, const Guid& profile)
			{
				std::vector<std::byte> payload{ FromHex(kMaterialGoldenHex) };
				const uint32_t offsetPlusOne{ kSlotOffset + 1 };
				std::memcpy(payload.data() + sizeof(ProductBlobHeader) + offsetof(MaterialProduct, subsurfaceProfile), &profile, sizeof(profile));
				std::memcpy(payload.data() + sizeof(ProductBlobHeader) + offsetof(MaterialProduct, subsurfaceProfileOffsetPlusOne),
					&offsetPlusOne, sizeof(offsetPlusOne));
				std::vector<std::vector<std::byte>> storage{};
				storage.push_back(std::vector<std::byte>(32, std::byte{ 0xEE }));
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

			/** プロファイルの product を書いてパスを登録する(ロードはしない)。 */
			void RegisterProfile(const Guid& guid)
			{
				const std::vector<std::byte> payload{ FromHex(kProfileGoldenHex) };
				AssetFileHeader header{};
				header.assetGuid = guid;
				header.assetTypeId = ResSubsurfaceProfile::kTypeId;
				header.schemaVersion = ProductTraits<SubsurfaceProfileProduct>::kVersion;
				header.isProduct = true;
				const std::u8string path{ (scratch / ("profile_" + std::to_string(guid.low) + ".znasset")).u8string() };
				ASSERT_TRUE(SaveAssetFile(path.c_str(), header, Span<const std::byte>{ payload.data(), payload.size() },
					Span<const Span<const std::byte>>{}));
				resources.RegisterAssetPath(ResourceId{ guid }, path);
			}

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

			/** 結線が登録したブロックの、枠番号の欄の値。 */
			[[nodiscard]] uint32_t SlotInBlock(const MeshMaterialBinding& binding) const
			{
				const Span<const std::byte> bytes{ scene.GetMaterialSystem().ReadBlock(binding.paramOffset + kSlotOffset, 4) };
				uint32_t slot{ 0xFFFFFFFFu };
				if (bytes.size() == 4)
				{
					std::memcpy(&slot, bytes.data(), 4);
				}
				return slot;
			}

			[[nodiscard]] SubsurfaceProfileTable& Table() { return scene.GetSubsurfaceProfiles().Table(); }

			TempDirectory scratch{ "zen_subsurface_profile_binding" };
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

	TEST(SubsurfaceProfileBinding, LoadedProfileGetsATableSlotWrittenIntoTheBlock)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		Harness h{ std::move(device) };
		h.PumpFrame();
		const Guid profileGuid{ 0x55AA, 0x1 };
		h.RegisterProfile(profileGuid);
		const TResourcePtr<ResSubsurfaceProfile> profile{ h.resources.LoadSync<ResSubsurfaceProfile>(ResourceId{ profileGuid }) };
		ASSERT_TRUE(profile.IsValid());
		ASSERT_TRUE(profile->IsLoaded());

		const TResourcePtr<ResMaterial> material{ h.LoadMaterial(Guid{ 0x55AA, 0x10 }, profileGuid) };
		ASSERT_TRUE(material.IsValid());
		ASSERT_EQ(material->SubsurfaceProfileOffset(), kSlotOffset);
		const MeshMaterialBinding binding{ h.bridge.ResolveMaterial(*material) };

		const uint32_t slot{ h.SlotInBlock(binding) };
		EXPECT_NE(slot, SubsurfaceProfileTable::kDefaultSlot) << "プロファイルが表へ登録されていない";
		ASSERT_LT(slot, SubsurfaceProfileTable::kCapacity);
		EXPECT_EQ(slot, h.Table().FindSlot(profileGuid));
		// 表の中身 = 資産の値(全項目)。
		const SubsurfaceProfileGpu& entry{ h.Table().Entries()[slot] };
		const SubsurfaceProfileData& data{ profile->Data() };
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			EXPECT_EQ(entry.diffusionDistance[c], data.diffusionDistance[c]);
			EXPECT_EQ(entry.boundaryBleed[c], data.boundaryBleed[c]);
			EXPECT_EQ(entry.transmissionTint[c], data.transmissionTint[c]);
		}
		EXPECT_EQ(entry.transmission, data.transmission);
		EXPECT_EQ(entry.thicknessScale, data.thicknessScale);
		EXPECT_EQ(entry.shadowThickness, data.shadowThickness);
		EXPECT_EQ(entry.roughness0, data.roughness0);
		EXPECT_EQ(entry.roughness1, data.roughness1);
		EXPECT_EQ(entry.lobeMix, data.lobeMix);
		EXPECT_EQ(entry.transmissionNormalScale, data.transmissionNormalScale);
		EXPECT_EQ(entry.albedoMode, static_cast<uint32_t>(data.albedoMode));
		// golden は既定の肌と違う値(前提: 既定値のままでは上の一致が何も言わない)。
		EXPECT_NE(entry.transmission, SubsurfaceProfileGpu{}.transmission);

		// 同じプロファイルを使う別のマテリアルは同じ枠(枠を増やさない)。
		const TResourcePtr<ResMaterial> second{ h.LoadMaterial(Guid{ 0x55AA, 0x11 }, profileGuid) };
		ASSERT_TRUE(second.IsValid());
		EXPECT_EQ(h.SlotInBlock(h.bridge.ResolveMaterial(*second)), slot);
		EXPECT_EQ(h.Table().UsedCount(), 1u);

		// プロファイル未指定 = 枠 0(欄は必ず書く: ブロックの元の値 0xEEEEEEEE のままにしない)。
		const TResourcePtr<ResMaterial> unspecified{ h.LoadMaterial(Guid{ 0x55AA, 0x12 }, Guid{}) };
		ASSERT_TRUE(unspecified.IsValid());
		EXPECT_EQ(h.SlotInBlock(h.bridge.ResolveMaterial(*unspecified)), SubsurfaceProfileTable::kDefaultSlot);
	}

	TEST(SubsurfaceProfileBinding, ProfileLoadedAfterBindingRebindsWithItsSlot)
	{
		std::unique_ptr<rhi::Device> device{ CreateTestDevice() };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		Harness h{ std::move(device) };
		h.PumpFrame();
		const Guid profileGuid{ 0x55AA, 0x2 };
		h.RegisterProfile(profileGuid); // パスの登録だけ(未ロード)

		const TResourcePtr<ResMaterial> material{ h.LoadMaterial(Guid{ 0x55AA, 0x20 }, profileGuid) };
		ASSERT_TRUE(material.IsValid());
		ASSERT_FALSE(h.resources.TryGet<ResSubsurfaceProfile>(ResourceId{ profileGuid }).IsValid()) << "前提: 結線時は未ロード";
		const MeshMaterialBinding first{ h.bridge.ResolveMaterial(*material) };
		EXPECT_EQ(h.SlotInBlock(first), SubsurfaceProfileTable::kDefaultSlot) << "未ロードの間は既定のプロファイル";

		// 結線が読み込みを要求している。ロード後の同期で結線が引き直され、枠番号が入る。
		bool rebound{ false };
		for (int32_t attempt{ 0 }; attempt < 2000 && !rebound; ++attempt)
		{
			h.PumpFrame();
			const uint32_t slot{ h.SlotInBlock(h.bridge.ResolveMaterial(*material)) };
			rebound = slot != SubsurfaceProfileTable::kDefaultSlot && slot == h.Table().FindSlot(profileGuid);
			if (!rebound)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
			}
		}
		EXPECT_TRUE(rebound) << "プロファイルがロードされても結線が引き直されない(state="
			<< static_cast<int32_t>(h.resources.GetState(ResourceId{ profileGuid })) << ")";
	}
}
