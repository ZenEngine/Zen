#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderMeshSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneUpdate.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnMeshCook/SkinnedMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <cstdint>
#include <cstddef>
#include <gtest/gtest.h>

#include <ZnMeshCook/MeshVertexPack.h> // CPU リファレンス(pack/quant はシェーダと 1 バイト契約)
#include <ZnMeshCook/RenderMesh.h>

#include <cstring>
#include <memory>
#include <vector>

// コンピュートスキニング(Skinning.slang)を実 GPU で検証する:
// パック済みソース頂点 → SkinningFeature(palette: joint0=identity / joint1=+X 平行移動)→
// スキン済みバッファを読み戻し、CPU リファレンス(同じ量子化契約)と比較する。
// 位置は ±1 格子(丸め差)、oct 法線は ±2、uv はビット一致を要求 = フォーマット契約の凍結。
// SkinFrameUpdate.EntriesAreThisFramesValues: スキニングの毎フレームの入力(ApplySkinFrame)は今フレームの値そのもので、
// LOD の切り替えとポーズの戻しは描画側の今の状態と比べて行う(前のフレームとの差を渡さない)。
namespace zen::test
{
	namespace
	{
		class SkinningPassTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_uploads = std::make_unique<GpuUploadManager>(*_device);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_uploads.reset();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<GpuUploadManager> _uploads{};
		};

		/** 2 joint のテストメッシュ(y<1 = joint0、y>=1 = joint1、境界 1 頂点は 50/50 混合)。 */
		[[nodiscard]] SkinnedRenderMeshData MakeTestMesh()
		{
			SkinnedRenderMeshData mesh{};
			const float positions[][3]{
				{ -0.4f, 0.0f, -0.3f }, { 0.4f, 0.0f, -0.3f }, { 0.0f, 0.5f, 0.35f },
				{ -0.4f, 1.5f, -0.3f }, { 0.4f, 1.5f, -0.3f }, { 0.0f, 2.0f, 0.35f },
				{ 0.0f, 1.0f, 0.0f },
			};
			for (size_t i = 0; i < std::size(positions); ++i)
			{
				StaticMeshVertex v{};
				std::memcpy(v.position, positions[i], sizeof(v.position));
				const float n[3]{ 0.3f, 0.8f, -0.52f };
				std::memcpy(v.normal, n, sizeof(v.normal));
				v.uv[0] = 0.125f * static_cast<float>(i);
				v.uv[1] = 1.0f - 0.0625f * static_cast<float>(i);
				mesh.base.vertices.push_back(v);

				SkinWeight w{};
				if (i < 3) { w.joints[0] = 0; w.weights[0] = 65535; }
				else if (i < 6) { w.joints[0] = 1; w.weights[0] = 65535; }
				else { w.joints[0] = 0; w.joints[1] = 1; w.weights[0] = 32768; w.weights[1] = 32767; }
				mesh.weights.push_back(w);
			}
			mesh.base.indices = { 0, 1, 2, 3, 4, 5, 0, 3, 6 };
			mesh.base.subMeshes.push_back(StaticMeshSubMesh{ 0, 9, 0 });
			mesh.base.boundsMin = Vector3f{ -0.4f, 0.0f, -0.3f };
			mesh.base.boundsMax = Vector3f{ 0.4f, 2.0f, 0.35f };
			mesh.skeletonGuid = Guid::Generate();
			mesh.skinJointPathHashes = { HashJointPath(u8"root"), HashJointPath(u8"root/spine") };
			mesh.inverseBind.assign(24, 0.0f);
			mesh.inverseBind[0] = mesh.inverseBind[5] = mesh.inverseBind[10] = 1.0f;
			mesh.inverseBind[12] = mesh.inverseBind[17] = mesh.inverseBind[22] = 1.0f;
			mesh.jointBounds = { 1.0f, 1.5f };
			mesh.quantBoundsMin = Vector3f{ -2.0f, -1.0f, -2.0f };
			mesh.quantBoundsMax = Vector3f{ 3.0f, 3.0f, 2.0f };
			return mesh;
		}
	}

	TEST_F(SkinningPassTest, ComputeSkinningMatchesCpuReference)
	{
		const SkinnedRenderMeshData data{ MakeTestMesh() };
		SkinnedMeshRenderResource resource{ SkinnedMeshRenderResource::Create(*_device, *_uploads, data, u8"SkinTest") };
		ASSERT_TRUE(resource.IsValid());
		_uploads->Flush(); // ソース頂点/ウェイト/ヘッダを GPU へ

		SkinningFeature feature{ *_device, *_uploads, *_shaders, *_psoCache };
		const SkinningHandle handle{ feature.Acquire(&resource) };
		const SkinnedInstance* instance{ feature.GetInstance(handle) };
		ASSERT_NE(instance, nullptr);
		ASSERT_EQ(instance->vertexCount, data.base.vertices.size());
		_uploads->Flush(); // Acquire が書いた dst ヘッダ 32B

		// palette: joint0 = identity / joint1 = +X 1m 平行移動(ブレンド頂点は +0.5m になるはず)。
		SkinningPaletteRecord palette[2]{};
		palette[0].rows[0] = palette[0].rows[5] = palette[0].rows[10] = 1.0f;
		palette[1] = palette[0];
		palette[1].rows[3] = 1.0f;
		feature.SetPalette(handle, Span<const SkinningPaletteRecord>{ palette, 2 });

		feature.BeginFrame(1);
		{
			RenderGraph graph{ *_device, *_pool };
			feature.AddPasses(graph, 1);
			graph.Compile();
			graph.Execute();
		}
		_device->WaitIdle();

		// スキン済みバッファを読み戻す。
		const rhi::BufferHandle skinnedVb{ instance->skinnedVb[instance->curIndex] };
		const uint64_t sizeBytes{ _device->GetBufferDesc(skinnedVb).sizeInBytes };
		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = sizeBytes,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
			.debugName = u8"SkinTestReadback" }) };
		{
			rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(readback, 0, skinnedVb, 0, sizeBytes);
			rhi::CommandContext* contexts[]{ context };
			_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
		}
		const std::byte* mapped{ static_cast<const std::byte*>(_device->GetMappedAddress(readback)) };

		// CPU リファレンス: ソースと同じ量子化契約で pack → decode → blend → dst 格子へ再量子化。
		const float srcMin[3]{ data.base.boundsMin.GetX(), data.base.boundsMin.GetY(), data.base.boundsMin.GetZ() };
		const float srcMax[3]{ data.base.boundsMax.GetX(), data.base.boundsMax.GetY(), data.base.boundsMax.GetZ() };
		const MeshVertexQuantization srcQuant{ ComputeMeshVertexQuantization(srcMin, srcMax) };
		const float dstMin[3]{ data.quantBoundsMin.GetX(), data.quantBoundsMin.GetY(), data.quantBoundsMin.GetZ() };
		const float dstMax[3]{ data.quantBoundsMax.GetX(), data.quantBoundsMax.GetY(), data.quantBoundsMax.GetZ() };
		const MeshVertexQuantization dstQuant{ ComputeMeshVertexQuantization(dstMin, dstMax) };
		EXPECT_EQ(instance->quantStep[instance->curIndex], dstQuant.step);

		// dst ヘッダ(bias/step)が期待どおりか。
		float headerBias[3]{};
		float headerStep{ 0.0f };
		std::memcpy(headerBias, mapped, sizeof(headerBias));
		std::memcpy(&headerStep, mapped + 12, sizeof(headerStep));
		EXPECT_EQ(headerStep, dstQuant.step);
		EXPECT_EQ(headerBias[0], dstQuant.bias[0]);

		for (size_t v = 0; v < data.base.vertices.size(); ++v)
		{
			// ソース pack → decode(GPU が読む値と同一)。
			std::byte packed[kPackedMeshVertexStride]{};
			PackMeshVertex(data.base.vertices[v], srcQuant, packed);
			int16_t sourceQ[4]{};
			std::memcpy(sourceQ, packed, sizeof(sourceQ));
			float position[3]{};
			for (int axis = 0; axis < 3; ++axis)
			{
				position[axis] = srcQuant.bias[axis] + static_cast<float>(sourceQ[axis]) * srcQuant.step;
			}
			// blend(このテストの palette は平行移動のみ=位置に joint1 重みぶんの +X)。
			const SkinWeight& weight{ data.weights[v] };
			const float w1{ (weight.joints[0] == 1 ? weight.weights[0] : 0.0f)
				+ (weight.joints[1] == 1 ? weight.weights[1] : 0.0f) };
			position[0] += w1 / 65535.0f;

			const std::byte* outVertex{ mapped + kPackedMeshVertexHeaderBytes + v * kPackedMeshVertexStride };
			int16_t gpuQ[4]{};
			std::memcpy(gpuQ, outVertex, sizeof(gpuQ));
			for (int axis = 0; axis < 3; ++axis)
			{
				const float expected{ (position[axis] - dstQuant.bias[axis]) / dstQuant.step };
				EXPECT_NEAR(static_cast<float>(gpuQ[axis]), expected, 1.5f)
					<< "vertex " << v << " axis " << axis;
			}

			// 法線: 平行移動 palette なので向き不変 → ソースの oct と ±2 以内。
			int16_t sourceOct[2]{};
			std::memcpy(sourceOct, packed + 8, sizeof(sourceOct));
			int16_t gpuOct[2]{};
			std::memcpy(gpuOct, outVertex + 8, sizeof(gpuOct));
			EXPECT_NEAR(gpuOct[0], sourceOct[0], 2) << "vertex " << v;
			EXPECT_NEAR(gpuOct[1], sourceOct[1], 2) << "vertex " << v;

			// uv: passthrough = ビット一致。
			EXPECT_EQ(0, std::memcmp(outVertex + 12, packed + 12, 4)) << "vertex " << v;
		}

		_device->DestroyBuffer(readback);
		feature.Release(handle);
		resource.Destroy(*_device);
	}

	// ping-pong(M3): フレーム 2 で palette を動かしたとき、cur=新ポーズ / prev=フレーム 1 の結果が
	// 別バッファに残ること(velocity がスキンの prev 位置を読む前提)。BeginFrame の
	// 「フレームに 1 回だけ flip」契約(同 frameIndex 再呼び出し no-op)も併せて検証する。
	TEST_F(SkinningPassTest, PingPongKeepsPreviousFrameVertices)
	{
		const SkinnedRenderMeshData data{ MakeTestMesh() };
		SkinnedMeshRenderResource resource{ SkinnedMeshRenderResource::Create(*_device, *_uploads, data, u8"SkinPingPong") };
		ASSERT_TRUE(resource.IsValid());
		SkinningFeature feature{ *_device, *_uploads, *_shaders, *_psoCache };
		const SkinningHandle handle{ feature.Acquire(&resource) };
		_uploads->Flush();

		const auto runFrame{ [&](const uint64_t frame, const float translateX)
		{
			SkinningPaletteRecord palette[2]{};
			palette[0].rows[0] = palette[0].rows[5] = palette[0].rows[10] = 1.0f;
			palette[0].rows[3] = translateX; // 両 joint とも +X 平行移動(全頂点が一様に動く)
			palette[1] = palette[0];
			feature.SetPalette(handle, Span<const SkinningPaletteRecord>{ palette, 2 });
			feature.BeginFrame(frame);
			feature.BeginFrame(frame); // 同 frameIndex の再呼び出しは no-op(二重 flip しない)
			RenderGraph graph{ *_device, *_pool };
			feature.AddPasses(graph, frame);
			graph.Compile();
			graph.Execute();
			_device->WaitIdle();
		} };
		runFrame(1, 0.0f);
		runFrame(2, 1.0f); // フレーム 2 で全頂点 +1m

		const SkinnedInstance* instance{ feature.GetInstance(handle) };
		ASSERT_NE(instance, nullptr);
		const SkinningFeature::FrameState state{ feature.GetFrameState(handle) };
		EXPECT_NE(state.curSrv, state.prevSrv); // フレーム 2 以降は別バッファ

		// cur / prev の頂点 0 の X 格子値を読み比べる(差 ≈ 1m / step)。
		const auto readVertexX{ [&](const rhi::BufferHandle buffer) -> int16_t
		{
			const uint64_t size{ _device->GetBufferDesc(buffer).sizeInBytes };
			const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = size,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"PingPongReadback" }) };
			rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
			context->CopyBuffer(readback, 0, buffer, 0, size);
			rhi::CommandContext* contexts[]{ context };
			_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			int16_t x{};
			std::memcpy(&x, static_cast<const std::byte*>(_device->GetMappedAddress(readback))
				+ kPackedMeshVertexHeaderBytes, sizeof(x));
			_device->DestroyBuffer(readback);
			return x;
		} };
		const int16_t curX{ readVertexX(instance->skinnedVb[instance->curIndex]) };
		const int16_t prevX{ readVertexX(instance->skinnedVb[instance->curIndex ^ 1]) };
		const float step{ instance->quantStep[instance->curIndex] };
		EXPECT_NEAR(static_cast<float>(curX - prevX) * step, 1.0f, 0.01f); // +1m の差が prev に残る

		feature.Release(handle);
		resource.Destroy(*_device);
	}

	TEST(SkinFrameUpdate, EntriesAreThisFramesValues)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		rhi::Device& gpu{ system.GetDevice() };

		// LOD0 = joint 2 つ、LOD1 = joint 1 つ(LOD で joint 集合が変わる)。
		const SkinnedRenderMeshData lod0{ MakeTestMesh() };
		SkinnedRenderMeshData lod1{ MakeTestMesh() };
		lod1.skinJointPathHashes = { HashJointPath(u8"root") };
		lod1.inverseBind.resize(12);
		lod1.jointBounds = { 1.5f };
		for (SkinWeight& weight : lod1.weights)
		{
			weight = SkinWeight{};
			weight.joints[0] = 0;
			weight.weights[0] = 65535;
		}
		// 資産の表に登録する(描画物はキーで資産を指す)。
		const RenderAssetKey key{ Guid{ 0x5C11, 0x1 }, 1 };
		const LoadedSkinnedMeshLod extraLods[]{ LoadedSkinnedMeshLod{ lod1.View(), 0.25f } };
		const SkinnedMeshRenderResource* const resolved{ system.GetRenderMeshSystem().ResolveSkinned(
			key, lod0.View(), Span<const LoadedSkinnedMeshLod>{ extraLods, 1 }) };
		ASSERT_NE(resolved, nullptr);
		const SkinnedMeshRenderResource& resource{ *resolved };
		ASSERT_EQ(resource.LodCount(), 2u);
		{
			RenderScene scene{ system };
			MeshFeature& meshes{ scene.GetMeshFeature() };
			SkinningFeature& skinning{ scene.GetSkinningFeature() };
			MeshMaterialBinding material{};
			material.paramOffset = 7; // LOD を切り替えても同じ結線が残ることの目印
			// 描画物は scene の更新(SkinnedMeshState)で作る。毎フレームの入力は同じ ID で指す。
			const RenderObjectId object{ 0, 1 };
			MeshHandle mesh{};
			SkinningHandle skin{};
			{
				RenderSceneUpdate create{};
				create.sceneEpoch = scene.Epoch();
				SkinnedMeshState state{};
				state.object = object;
				state.mesh = key;
				state.materials = { material };
				state.transform = Matrix44f::Identity;
				create.skinnedMeshes.states.push_back(std::move(state));
				const RenderSceneSyncWindowScope window{};
				EXPECT_FALSE(scene.ApplyUpdate(create).rejected);
				ASSERT_TRUE(skinning.TryGetObject(object, mesh, skin));
			}

			uint64_t frame{ 0 };
			// 入力 1 フレームぶんを適用する(posed = ポーズの供給があるか。joint 数は LOD に合わせる)。
			const auto apply = [&](const uint32_t lod, const bool posed)
			{
				system.BeginRenderFrame();
				SkinFrameUpdate update{};
				update.valid = true;
				update.frameIndex = ++frame;
				update.sceneEpoch = scene.Epoch();
				SkinFrameEntry entry{};
				entry.object = object;
				entry.lod = lod;
				entry.posed = posed;
				if (posed)
				{
					const uint32_t jointCount{ static_cast<uint32_t>(resource.LodSkinJointPathHashes(lod).size()) };
					SkinningPaletteRecord record{};
					record.rows[0] = record.rows[5] = record.rows[10] = 1.0f;
					record.rows[3] = 1.0f; // +X 1 m
					entry.paletteCount = jointCount;
					update.palettes.assign(jointCount, record);
				}
				entry.windowCenter = entry.boundsCenter = Vector3f{ 0.0f, 1.0f, 0.0f };
				entry.windowRadius = entry.boundsRadius = 2.0f;
				update.entries.push_back(entry);
				{
					const RenderSceneSyncWindowScope window{};
					EXPECT_TRUE(ApplySkinFrame(scene, update));
				}
				system.GetUploads().Flush();
				system.EndRenderFrame();
			};
			const auto lodOf = [&]() { return skinning.GetInstance(skin)->lodIndex; };
			const auto posedOf = [&]() { return skinning.GetInstance(skin)->palettePosed; };
			const auto meshOf = [&]() { return meshes.TryGetInstance(mesh)->mesh; };

			// LOD0 + ポーズあり。
			apply(0, true);
			EXPECT_EQ(lodOf(), 0u);
			EXPECT_TRUE(posedOf());
			EXPECT_EQ(meshOf(), &resource.Base());

			// 「今フレームは LOD1」と渡すだけで、表示ジオメトリとスキニングが切り替わる(結線はそのまま)。
			apply(1, true);
			EXPECT_EQ(lodOf(), 1u);
			EXPECT_EQ(meshOf(), &resource.LodBase(1));
			ASSERT_EQ(meshes.TryGetInstance(mesh)->slotMaterials.size(), 1u);
			EXPECT_EQ(meshes.TryGetInstance(mesh)->slotMaterials[0].paramOffset, 7u);

			// 同じ値をもう 1 回渡しても、切り替えは起きない(入力は差分ではない)。
			const uint64_t setMeshCalls{ meshes.SetMeshCallCount() };
			apply(1, true);
			EXPECT_EQ(lodOf(), 1u);
			EXPECT_EQ(meshes.SetMeshCallCount(), setMeshCalls);

			// ポーズの供給が止まった: 「ポーズなし」と渡すだけで、変形なしへ戻る。LOD も今フレームの値(0)へ戻る。
			apply(0, false);
			EXPECT_EQ(lodOf(), 0u);
			EXPECT_FALSE(posedOf());
			EXPECT_EQ(meshOf(), &resource.Base());

			// ポーズなしを続けても何も起きない。途中のフレームが届かなくても、次の入力だけで正しい状態になる
			// (LOD1 + ポーズあり → 次に届いたのが LOD0 + ポーズなし、でも結果は同じ)。
			apply(0, false);
			apply(1, true);
			apply(0, false);
			EXPECT_EQ(lodOf(), 0u);
			EXPECT_FALSE(posedOf());

			// 世代の違う入力(別の scene 宛て)は適用しない。
			{
				SkinFrameUpdate stale{};
				stale.valid = true;
				stale.frameIndex = ++frame;
				stale.sceneEpoch = scene.Epoch() + 1;
				const RenderSceneSyncWindowScope window{};
				EXPECT_FALSE(ApplySkinFrame(scene, stale));
			}

			// もう無い描画物宛ての入力は飛ばされる(適用そのものは成功する)。
			{
				RenderSceneUpdate remove{};
				remove.sceneEpoch = scene.Epoch();
				remove.skinnedMeshes.removes.push_back(object);
				const RenderSceneSyncWindowScope window{};
				EXPECT_FALSE(scene.ApplyUpdate(remove).rejected);
				EXPECT_FALSE(skinning.TryGetObject(object, mesh, skin));
				EXPECT_EQ(scene.UpdateObjectCount(), 0u);
			}
			apply(1, true);
			// scene が積んだ転送を、壊す前に流す。
			system.BeginRenderFrame();
			system.GetUploads().Flush();
			system.EndRenderFrame();
			gpu.WaitIdle();
		}
		gpu.WaitIdle();
	}
}
