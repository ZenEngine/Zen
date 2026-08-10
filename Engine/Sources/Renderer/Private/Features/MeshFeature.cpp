#include <ZnCore/Containers/Array.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderView.h>
// シェーダ MeshMaterial.slang の push 定数(b0)の生成ミラー(レイアウトは static_assert 済み)。
#include <Passes/MeshGBuffer.VsMeshGBufferMaterial.g.h>
// TAA velocity パスの push 定数(独自 136B。専用収集なので G-Buffer レイアウトと独立)。
#include <Passes/MeshVelocity.VsMeshVelocity.g.h>
// GPU ピッキング / 選択アウトラインの push 定数(いずれも専用収集の 80B)。
#include <Passes/MeshPicking.VsMeshPicking.g.h>
#include <Passes/SelectionOutline.VsSelectionMask.g.h>
#include <Passes/Wireframe.VsWireframe.g.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Console/Console.h>
#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		// MeshMaterial.slang の MeshPushConstants(80B = 20 dword)。手書きミラー禁止。
		using MeshPushConstants = generated::targets::windows_dx12::MeshPushConstantsCB;
		static_assert(sizeof(MeshPushConstants) == 80, "push 定数のサイズがシェーダと一致しない");
		static_assert(sizeof(Matrix44f) == 64, "Matrix44f は 16 float 連続(列優先)である前提");

		// Masked マテリアルを VisBuffer 経路に乗せるか(0 = 従来どおり全レガシー描画。切り分け用)。
		// MeshletPathSupported 経由で MeshFeature の提出スキップと MeshletScene の収集が同じ値を見る。
		static CVarInt GCVarVisBufferMasked(
			u8"r.VisBuffer.Masked", 1, u8"Masked(アルファテスト)マテリアルのメッシュレット/VisBuffer 統合: 0=Off(レガシー描画) 1=On");
	}

	MeshFeature::MeshFeature(rhi::Device& device)
		: _device{ device }
	{
		// この feature は content(mesh/材質)への結線のみ保持する。PSO はマテリアル由来
		// (MeshMaterialBinding。所有は MaterialShaderCache)、geometry は資産(ResourceManager)所有。
	}

	MeshFeature::~MeshFeature() = default;

	MeshHandle MeshFeature::AcquireMesh(
		const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials, const Matrix44f& transform)
	{
		// prev は現在値で初期化(初フレームに velocity を出さない)。
		const MeshHandle handle{ _instances.emplace(
			MeshInstance{ &mesh, std::move(slotMaterials), transform, transform, true }) };
		MarkMeshletDirty(handle); // メッシュレット GPU シーンへの差分通知(追加)
		return handle;
	}

	void MeshFeature::SetTransform(MeshHandle handle, const Matrix44f& transform)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			// 実際に変わったときだけ差分通知(binder が毎フレーム同値 push するケースの空回り防止)。
			if (std::memcmp(&instance->transform, &transform, sizeof(Matrix44f)) != 0)
			{
				instance->transform = transform;
				MarkMeshletDirty(handle);
			}
		}
	}

	void MeshFeature::SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->mesh = &mesh;
			instance->slotMaterials = std::move(slotMaterials);
			MarkMeshletDirty(handle); // 予約数/スロットテーブル/SRV が変わり得る
		}
	}

	void MeshFeature::SetSkinnedFrameState(MeshHandle handle, const uint32_t curSrv, const uint32_t prevSrv,
		const Vector3f& boundsCenterLocal, const float boundsRadiusLocal)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->skinnedVertexSrv = curSrv;
			instance->skinnedPrevVertexSrv = prevSrv;
			instance->skinnedBounds[0] = boundsCenterLocal.GetX();
			instance->skinnedBounds[1] = boundsCenterLocal.GetY();
			instance->skinnedBounds[2] = boundsCenterLocal.GetZ();
			instance->skinnedBounds[3] = boundsRadiusLocal;
			MarkMeshletDirty(handle); // SRV は ping-pong で毎フレーム変わる=毎フレーム差分
		}
	}

	void MeshFeature::ReleaseMesh(MeshHandle handle)
	{
		const MeshInstance* instance{ _instances.get(handle) };
		if (instance == nullptr)
		{
			return; // 無効/解放済みハンドルは no-op(冪等)。released を積まない(二重解放通知の防止)
		}
		if (instance->selected)
		{
			--_selectedCount; // 選択中のまま消えるインスタンスのぶんカウントを戻す
		}
		_meshletDirty.released.push_back(handle); // scene 側の handle→slot マップが解決する
		_instances.erase(handle);
	}

	void MeshFeature::SetPickingId(MeshHandle handle, uint32_t pickingId)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			if (instance->pickingId != pickingId)
			{
				instance->pickingId = pickingId; // インスタンスレコード byte92(payload 直引きピッキング)
				MarkMeshletDirty(handle);
			}
		}
	}

	void MeshFeature::SetSelected(MeshHandle handle, bool selected)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			if (instance->selected != selected)
			{
				instance->selected = selected;
				_selectedCount += selected ? 1u : static_cast<uint32_t>(-1);
			}
		}
	}

	void MeshFeature::ClearSelection()
	{
		if (_selectedCount == 0)
		{
			return;
		}
		for (MeshInstance& instance : _instances)
		{
			instance.selected = false;
		}
		_selectedCount = 0;
	}

	namespace
	{
		// 収集の出力先(チャンク=インスタンス区間ごとのタグ別ローカルリスト)。
		// worker はローカルへ書くだけで view には触れない(view への連結はゲームスレッドが
		// チャンク順に行う=結果の並びは逐次収集と同一)。
		struct CollectChunk final
		{
			TArray<DrawPacket> lists[kDrawListCount]{};

			void Add(DrawListTag tag, DrawPacket&& packet)
			{
				lists[static_cast<size_t>(tag)].Add(std::move(packet));
			}
		};

		// サブメッシュ間で push が不変なリスト(Velocity/Picking/SelectionMask)の共通提出経路。
		// PSO/b1 はパス側 set-once 規約のため packet 側は無効/0。
		template<typename TPush>
		void EmitUniformPackets(CollectChunk& sink, DrawListTag tag, StringId name,
			const StaticMeshRenderResource& mesh, rhi::GpuVirtualAddress indexBufferVA, const TPush& push)
		{
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					name, rhi::PipelineHandle{},
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, 0 /*sortKey*/) };
				packet.arguments.firstIndex = subMesh.firstIndex;
				packet.arguments.vertexOffset = subMesh.baseVertex;
				packet.SetPushConstants(push);
				sink.Add(tag, std::move(packet));
			}
		}
	}

	bool MeshletPathSupported(const MeshInstance& instance)
	{
		if (instance.mesh == nullptr || !instance.mesh->HasMeshlets())
		{
			return false;
		}
		// マテリアル未結線(未割り当てモデル等)。submesh が 0 個だと下のループが回らず vacuous true に
		// なるのを防ぐ(MeshletScene 側は slotMaterials.front() を読む前提)。
		if (instance.slotMaterials.empty())
		{
			return false;
		}
		for (const SubMesh& subMesh : instance.mesh->SubMeshes())
		{
			if (subMesh.materialSlot >= instance.slotMaterials.size())
			{
				return false; // 結線未解決(レガシーも描かない)= 経路差を作らない
			}
			const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
			if (!binding.pipeline.IsValid() || !binding.resolvePipeline.IsValid())
			{
				return false; // リゾルブ PSO の無いマテリアル(旧 cook 等)はレガシー描画のまま
			}
			if (binding.masked
				&& (GCVarVisBufferMasked.Get() == 0 || !binding.visBufferMaskPipeline.IsValid()))
			{
				// Masked はマスクラスタ PSO(cook 産マスク評価 PS + エンジン MS)があるときだけ
				// メッシュレット経路に乗せる(バケット毎 dispatch がマスク付きで描く)。旧 cook /
				// CVar off はレガシー描画へフォールバック(マスク無視の穴あき欠落を防ぐ)。
				return false;
			}
		}
		return true;
	}

	bool MeshletShadowPathSupported(const MeshInstance& instance)
	{
		if (!MeshletPathSupported(instance))
		{
			return false;
		}
		for (const MeshMaterialBinding& binding : instance.slotMaterials)
		{
			if (binding.masked)
			{
				// Masked を含むインスタンスの影はレガシー経路が描く(depth-only MS はマスクを評価できない)。
				// GPU 側の対 = シャドウビューのカリングが excludeFlagsMask(hasMasked)で同集合を除外。
				return false;
			}
		}
		return true;
	}

	void MeshFeature::CollectDrawPackets(RenderView& view)
	{
		const bool wantGBuffer{ view.NeedsDrawList(DrawListTag::GBuffer) };
		const bool wantShadow{ view.NeedsDrawList(DrawListTag::ShadowDepth) };
		const bool wantShadowDistance{ view.NeedsDrawList(DrawListTag::ShadowDistance) };
		const bool wantVelocity{ view.NeedsDrawList(DrawListTag::Velocity) };
		const bool wantPicking{ view.NeedsDrawList(DrawListTag::Picking) };
		const bool wantSelection{ view.NeedsDrawList(DrawListTag::SelectionMask) };
		const bool wantWireframe{ view.NeedsDrawList(DrawListTag::Wireframe) };

		// per-view 定数(viewProj)は view 準備側(RenderViewport)が upload 済み。ここは収集のみ(GPU upload なし)。
		const rhi::GpuVirtualAddress viewConstants{ view.ViewConstants() };
		// 共有マテリアルバッファの SRV は record 時に毎フレーム pull(再生成で index が変わっても常に最新)。
		const uint32_t materialBufferSrv{
			_materials != nullptr ? _materials->BufferSrvIndex() : rhi::InvalidBindlessIndex };

		using VelocityPushConstants = generated::targets::windows_dx12::VelocityPushConstantsCB;
		using PickingPushConstants = generated::targets::windows_dx12::PickingPushConstantsCB;
		using MaskPushConstants = generated::targets::windows_dx12::MaskPushConstantsCB;
		using WireframePushConstants = generated::targets::windows_dx12::WireframePushConstantsCB;

		// slot_map はページ式でインデックス分割できないため、走査順を固定したポインタ配列を作る
		// (O(n)・8B×N。チャンク境界=この配列の区間で、順序はページ走査順=逐次収集と同一)。
		std::vector<const MeshInstance*> instancePtrs{};
		instancePtrs.reserve(_instances.size());
		for (const MeshInstance& instance : _instances)
		{
			instancePtrs.push_back(&instance);
		}
		const size_t count{ instancePtrs.size() };
		if (count == 0)
		{
			return;
		}

		// 1チャンク分の収集本体。worker から呼ばれても安全な操作のみ:
		//  - _instances/instancePtrs は収集中不変(変更はゲームスレッドの別位相)
		//  - _device.GetSrvIndex(buffer)/GetGpuAddress は生成済み値の読み取り専用
		//  - StringId の登録はレジストリ内部のバケット mutex で保護済み
		const auto collectRange = [&](CollectChunk& sink, const size_t rangeBegin, const size_t rangeEnd)
		{
			ZEN_PROFILE_ZONE_NAMED("MeshFeature::CollectRange");
			for (size_t index{ rangeBegin }; index < rangeEnd; ++index)
			{
				const MeshInstance& instance{ *instancePtrs[index] };
				const StaticMeshRenderResource& mesh{ *instance.mesh };
				const uint32_t vertexBufferSrv{ _device.GetSrvIndex(mesh.VertexBuffer()) };
				const rhi::GpuVirtualAddress indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
				// VisBuffer 経路の view では、メッシュレット経路が描けるインスタンスは GPU 駆動側が描く =
				// GBuffer と Picking の提出をスキップ(shadow/velocity/selection は従来通り)。
				// Picking もスキップする理由: ID 再ラスタは深度 EQUAL 前提だが、メッシュレット経路の深度は
				// DAG 簡約ジオメトリ(LOD cut)+ MS の変換式で書かれておりフル解像度の再ラスタと一致しない
				// (カーテン等の簡約が効く面で全滅)。代わりに抽出 CS が VisBuffer payload → instance →
				// pickingId を直引きする(PickingPass の meshlet フォールバック)。
				const bool meshletCapable{ MeshletPathSupported(instance) };
				const bool gbufferByMeshletPath{ view.MeshletGBufferSkip() && meshletCapable };
				// メッシュレットシャドウ有効の view では、対応インスタンスの影は GPU 駆動側
				// (ライト空間カリング + MS 深度ラスタ)が描く = ShadowDepth 提出をスキップ。
				// Masked を含むインスタンスは対象外(depth-only MS でマスク不可 → レガシー影を維持し、
				// GPU 側はシャドウカリングの excludeFlagsMask が同集合を除外する)。
				const bool shadowByMeshletPath{ view.MeshletShadowSkip() && MeshletShadowPathSupported(instance) };

				// ---- GBuffer / ShadowDepth: マテリアル結線がサブメッシュ単位なので同一ループで提出。
				//      ShadowDepth は PSO 無効/b1=0 の「洗い済み」packet(パス先頭で set-once)。
				if (wantGBuffer || wantShadow)
				{
					MeshPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					push.gMaterialBufferIndex = materialBufferSrv; // 共有パラメータバッファ(offset で Load)

					for (const SubMesh& subMesh : mesh.SubMeshes())
					{
						// slot→material 結線: PSO(マテリアルシェーダ)とパラメータオフセットを slot から引く。
						const MeshMaterialBinding binding{ (subMesh.materialSlot < instance.slotMaterials.size())
							? instance.slotMaterials[subMesh.materialSlot] : MeshMaterialBinding{} };
						if (!binding.pipeline.IsValid())
						{
							continue; // 結線未解決(既定すら無い初期化順)は描かない
						}
						push.gMaterialParamOffset = binding.paramOffset;

						if (wantGBuffer && !gbufferByMeshletPath)
						{
							DrawPacket packet{ DrawPacket::CreateDrawIndexed(
								StringId{ u8"MeshGBuffer" }, binding.pipeline,
								indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
								subMesh.indexCount, subMesh.materialSlot /*sortKey=materialSlot*/) };
							packet.state.viewConstants = viewConstants;
							packet.arguments.firstIndex = subMesh.firstIndex;
							packet.arguments.vertexOffset = subMesh.baseVertex;
							packet.SetPushConstants(push);
							sink.Add(DrawListTag::GBuffer, std::move(packet));
						}
						if (wantShadow && !shadowByMeshletPath)
						{
							// Masked は per-draw の shadowPipeline(マスク discard 入り depth PSO)を載せる。
							// 無効(Opaque)は従来の「洗い済み」= パス側 set-once の共通 depth PSO で描く
							// (Execute 後の共通 PSO への復帰はパス側 ExecuteShadowPackets が行う)。
							DrawPacket packet{ DrawPacket::CreateDrawIndexed(
								StringId{ u8"MeshShadowDepth" }, binding.shadowPipeline,
								indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
								subMesh.indexCount, 0 /*sortKey*/) };
							packet.arguments.firstIndex = subMesh.firstIndex;
							packet.arguments.vertexOffset = subMesh.baseVertex;
							packet.SetPushConstants(push);
							sink.Add(DrawListTag::ShadowDepth, std::move(packet));

							// Masked はポイントライト距離マップ用の専用リストへも提出する(距離パスは
							// ShadowDepth リストの Masked packet をスキップし、こちらの per-material
							// 距離 PSO(マスク discard + 距離出力)で描く。PSO 無効=共通 PSO で不透明縮退)。
							if (binding.masked && wantShadowDistance)
							{
								DrawPacket distancePacket{ DrawPacket::CreateDrawIndexed(
									StringId{ u8"MeshShadowDistanceMasked" }, binding.shadowDistancePipeline,
									indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
									subMesh.indexCount, 0 /*sortKey*/) };
								distancePacket.arguments.firstIndex = subMesh.firstIndex;
								distancePacket.arguments.vertexOffset = subMesh.baseVertex;
								distancePacket.SetPushConstants(push);
								sink.Add(DrawListTag::ShadowDistance, std::move(distancePacket));
							}
						}
					}
				}

				// ---- Velocity: 動いたインスタンスのみ(静的シーンでは 0 draw)。メッシュレット経路の
				//      インスタンスは MS 再ラスタ側(MeshletVelocity)が描く: レガシーの depth EQUAL は
				//      メッシュレット深度(DAG cut+MS 変換)と一致しないため(picking と同じ崩れ方)。
				if (wantVelocity && !gbufferByMeshletPath && instance.prevValid
					&& std::memcmp(&instance.transform, &instance.prevTransform, sizeof(Matrix44f)) != 0)
				{
					VelocityPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					std::memcpy(&push.gPrevModel, &instance.prevTransform, sizeof(push.gPrevModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					EmitUniformPackets(sink, DrawListTag::Velocity, StringId{ u8"MeshVelocity" }, mesh, indexBufferVA, push);
				}

				// ---- Picking: pickingId != 0 のみ(メッシュレット経路は VisBuffer payload 直引きへ)。
				if (wantPicking && instance.pickingId != 0 && !gbufferByMeshletPath)
				{
					PickingPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					push.gPickingId = instance.pickingId;
					EmitUniformPackets(sink, DrawListTag::Picking, StringId{ u8"MeshPicking" }, mesh, indexBufferVA, push);
				}

				// ---- SelectionMask: selected のみ(複数選択はマスクの合併としてそのまま表現される)。
				if (wantSelection && instance.selected)
				{
					MaskPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					EmitUniformPackets(sink, DrawListTag::SelectionMask, StringId{ u8"SelectionMask" }, mesh, indexBufferVA, push);
				}

				// ---- Wireframe(ViewMode::Wireframe): 全インスタンスを一律提出。メッシュレット経路の
				//      別を問わない(線表示は DAG 簡約ではなくフル解像度ジオメトリで描く)。
				if (wantWireframe)
				{
					WireframePushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					EmitUniformPackets(sink, DrawListTag::Wireframe, StringId{ u8"MeshWireframe" }, mesh, indexBufferVA, push);
				}
			}
		};

		// チャンク数を決める。TaskSystem 未設定・少数インスタンス・worker 上(再入)では 1=逐次。
		size_t chunkCount{ 1 };
		if (_taskSystem != nullptr && !TaskSystem::IsWorkerThread())
		{
			constexpr size_t kMinInstancesPerChunk{ 64 }; // 1チャンクの最低粒度(タスク発行コストの回収ライン)
			const size_t maxChunks{ (std::max)(static_cast<size_t>(_taskSystem->GetWorkerCount()), size_t{ 1 }) };
			chunkCount = std::clamp<size_t>(count / kMinInstancesPerChunk, size_t{ 1 }, maxChunks);
		}

		std::vector<CollectChunk> chunks(chunkCount);
		if (chunkCount == 1)
		{
			collectRange(chunks[0], 0, count);
		}
		else
		{
			const size_t perChunk{ (count + chunkCount - 1) / chunkCount };
			TaskGroup group{ *_taskSystem };
			for (size_t chunkIndex{ 0 }; chunkIndex < chunkCount; ++chunkIndex)
			{
				const size_t rangeBegin{ chunkIndex * perChunk };
				const size_t rangeEnd{ (std::min)(rangeBegin + perChunk, count) };
				if (rangeBegin >= rangeEnd)
				{
					break;
				}
				group.Launch(TaskDesc{ .name = u8"MeshFeature.Collect" },
					[&collectRange, &chunks, chunkIndex, rangeBegin, rangeEnd]
					{
						collectRange(chunks[chunkIndex], rangeBegin, rangeEnd);
					});
			}
			group.Wait();
		}

		// チャンク順に view へ連結(=インスタンス順。逐次収集と同一の決定的な並び)。
		for (size_t tagIndex{ 0 }; tagIndex < kDrawListCount; ++tagIndex)
		{
			const DrawListTag tag{ static_cast<DrawListTag>(tagIndex) };
			size_t total{ 0 };
			for (const CollectChunk& chunk : chunks)
			{
				total += chunk.lists[tagIndex].Num();
			}
			if (total == 0)
			{
				continue;
			}
			view.ReserveDrawPackets(tag, view.GetDrawPacketCount(tag) + total);
			for (CollectChunk& chunk : chunks)
			{
				for (DrawPacket& packet : chunk.lists[tagIndex])
				{
					view.AddDrawPacket(tag, std::move(packet));
				}
			}
		}
	}

	void MeshFeature::EndFrame()
	{
		for (MeshInstance& instance : _instances)
		{
			instance.prevTransform = instance.transform;
			instance.prevValid = true;
		}
	}
}
