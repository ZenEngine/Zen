#include <ZnCore/Containers/Array.h>
#include "../Shadow/ShadowDrawSupport.h" // ShadowCullVariant(シャドウ packet の面の扱い)
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/DrawList.h>
#include <ZnCore/Misc/StringId.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RendererDrawListTags.h>
#include "../Translucency/TranslucentSortKey.h"
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include "../Pipeline/PipelineCommon.h" // SpecularAaStrength()(VisBuffer リゾルブと同じ値を使う)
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
#include <bit>
#include <atomic>
#include <cstring>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		// MeshMaterial.slang の MeshPushConstants(128B = 32 dword)。手書きミラー禁止。
		using MeshPushConstants = generated::targets::windows_dx12::MeshPushConstantsCB;
		static_assert(sizeof(MeshPushConstants) == 128, "push 定数のサイズがシェーダと一致しない");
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

	uint64_t MeshFeature::NextInstanceSetVersion() noexcept
	{
		static std::atomic<uint64_t> next{ 1 };
		return next.fetch_add(1, std::memory_order_relaxed);
	}

	MeshHandle MeshFeature::AcquireMesh(
		const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials, const Matrix44f& transform)
	{
		_instanceSetVersion = NextInstanceSetVersion();
		// prev は現在値で初期化(初フレームに velocity を出さない)。
		const MeshHandle handle{ _instances.emplace(
			MeshInstance{ &mesh, std::move(slotMaterials), transform, transform, true }) };
		// Per-Instance Random の既定の種 = ハンドルから(binder が個体の識別子で上書きする)。
		MeshInstance& instance{ *_instances.get(handle) };
		instance.randomSeed = InstanceRandomSeedFrom(std::bit_cast<uint64_t>(handle));
		Reclassify(handle, instance); // 従来経路の packet が要るか(メッシュレット経路の view での走査対象か)
		MarkMeshletDirty(handle); // メッシュレット GPU シーンへの差分通知(追加)
		++_rayTracingSerial;      // TLAS に載りうる(この時点では頂点差し替えが無い)
		return handle;
	}

	void MeshFeature::SetTransform(MeshHandle handle, const Matrix44f& transform)
	{
		++_setTransformCalls;
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			// 実際に変わったときだけ差分通知(binder が毎フレーム同値 push するケースの空回り防止)。
			if (std::memcmp(&instance->transform, &transform, sizeof(Matrix44f)) != 0)
			{
				instance->transform = transform;
				if (!instance->prevPending)
				{
					// EndFrame が prevTransform を追従させる列へ(1 フレームに何度動いても 1 回)。
					instance->prevPending = true;
					_prevPending.push_back(handle);
				}
				MarkMeshletDirty(handle);
				if (instance->vertexBufferOverrideSrv == 0)
				{
					++_rayTracingSerial; // TLAS の変換が変わる(頂点差し替えのインスタンスは TLAS に載らない)
				}
			}
		}
	}

	void MeshFeature::SetMesh(MeshHandle handle, const StaticMeshRenderResource& mesh, std::vector<MeshMaterialBinding> slotMaterials)
	{
		++_setMeshCalls;
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			// 実際に変わったときだけ差分通知(SetTransform と同じ規律)。binder は per-entity 再導出のため、
			// 同一 entity の別 component(ライトの強度など)が変わっただけでも同値の SetMesh が飛んでくる。
			// そこで dirty を積むと GPUScene の 128B レコードが無変更のまま再アップロードされる。
			// resource は Create 専用の不変型 = ポインタ同値なら内容も同値(reload は RenderMeshSystem が
			// 新実体を作り、binder が引き直すのでポインタが変わる)。
			if (instance->mesh == &mesh && instance->slotMaterials == slotMaterials)
			{
				return;
			}
			instance->mesh = &mesh;
			instance->slotMaterials = std::move(slotMaterials);
			Reclassify(handle, *instance); // meshlet の有無・結線で従来経路の要否が変わる
			MarkMeshletDirty(handle); // 予約数/スロットテーブル/SRV が変わり得る
			++_rayTracingSerial;      // BLAS・シェーディング表のエントリが変わりうる
		}
	}

	void MeshFeature::SetSkinnedFrameState(MeshHandle handle, const uint32_t curSrv, const uint32_t prevSrv,
		const Vector3f& boundsCenterLocal, const float boundsRadiusLocal, const SkinningHandle skinning)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			// RT に効くのはスキンの入り切りと供給元だけ(TLAS に載るスキンは毎フレーム refit するので据え置かない。SRV の ping-pong は
			// RT シーンの変化に数えない)。
			if (!(instance->skinning == skinning) || (instance->skinnedVertexSrv == 0) != (curSrv == 0))
			{
				++_rayTracingSerial;
			}
			instance->skinning = skinning;
			instance->skinnedVertexSrv = curSrv;
			instance->skinnedPrevVertexSrv = prevSrv;
			instance->skinnedBounds[0] = boundsCenterLocal.GetX();
			instance->skinnedBounds[1] = boundsCenterLocal.GetY();
			instance->skinnedBounds[2] = boundsCenterLocal.GetZ();
			instance->skinnedBounds[3] = boundsRadiusLocal;
			MarkMeshletDirty(handle); // SRV は ping-pong で毎フレーム変わる=毎フレーム差分
		}
	}

	void MeshFeature::SetTranslucentSortDepth(MeshHandle handle, const float viewDepth)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			instance->translucentSortDepthOverride = viewDepth; // 半透明リストは毎フレーム再収集 = dirty 不要
		}
	}

	void MeshFeature::SetVertexBufferOverridePrev(MeshHandle handle, const uint32_t prevSrv)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			if (instance->overridePrevVertexSrv != prevSrv)
			{
				instance->overridePrevVertexSrv = prevSrv;
				MarkMeshletDirty(handle); // ping-pong で毎フレーム変わる=毎フレーム差分
			}
		}
	}

	void MeshFeature::SetVertexBufferOverride(MeshHandle handle, const uint32_t srv, const float* boundsLocal)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			bool changed{ instance->vertexBufferOverrideSrv != srv };
			if ((instance->vertexBufferOverrideSrv == 0) != (srv == 0))
			{
				++_rayTracingSerial; // TLAS に載る / 載らないが入れ替わる(差し替えの SRV と球は RT に効かない)
			}
			instance->vertexBufferOverrideSrv = srv;
			if (boundsLocal != nullptr)
			{
				changed |= !instance->hasOverrideBounds
					|| std::memcmp(instance->overrideBounds, boundsLocal, sizeof(instance->overrideBounds)) != 0;
				std::memcpy(instance->overrideBounds, boundsLocal, sizeof(instance->overrideBounds));
				instance->hasOverrideBounds = true;
			}
			else if (instance->hasOverrideBounds)
			{
				instance->hasOverrideBounds = false;
				changed = true;
			}
			if (changed)
			{
				MarkMeshletDirty(handle);
			}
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
		RemoveFromLegacySet(*_instances.get(handle)); // 集合は生きているハンドルだけを持つ
		_meshletDirty.released.push_back(handle); // scene 側の handle→slot マップが解決する
		if (instance->vertexBufferOverrideSrv == 0)
		{
			++_rayTracingSerial; // TLAS から消える(頂点差し替えのインスタンスは元から載らない)
		}
		_instances.erase(handle);
		_instanceSetVersion = NextInstanceSetVersion();
	}

	void MeshFeature::SetInstanceRandomSeed(const MeshHandle handle, const uint32_t seed)
	{
		if (MeshInstance* instance{ _instances.get(handle) })
		{
			if (instance->randomSeed != seed)
			{
				instance->randomSeed = seed; // インスタンスレコードの列 0 の w(VisBuffer)/ push 定数(ラスタ)
				MarkMeshletDirty(handle);
			}
		}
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
				Reclassify(handle, *instance); // 選択中は SelectionMask の packet を CPU が出す
			}
		}
	}

	void MeshFeature::SetSelectionList(const SelectionGroup group, const Span<const MeshHandle> handles)
	{
		std::vector<MeshHandle>& list{ _selectionLists[static_cast<size_t>(group)] };
		for (const MeshHandle handle : list)
		{
			SetSelected(handle, false); // もう無いハンドルは no-op
		}
		list.assign(handles.begin(), handles.end());
		for (const MeshHandle handle : list)
		{
			SetSelected(handle, true);
		}
	}

	void MeshFeature::ClearSelection()
	{
		for (std::vector<MeshHandle>& list : _selectionLists)
		{
			list.clear();
		}
		if (_selectedCount == 0)
		{
			return;
		}
		for (auto& kv : _instances.items())
		{
			MeshInstance& instance{ kv.second.get() };
			if (instance.selected)
			{
				instance.selected = false;
				Reclassify(kv.first, instance);
			}
		}
		_selectedCount = 0;
	}

	bool MeshFeature::NeedsLegacyPackets(const MeshInstance& instance)
	{
		if (!MeshletPathSupported(instance) || instance.selected)
		{
			return true;
		}
		// MeshletPathSupported が true = mesh あり・全サブメッシュの slot が結線済み(範囲は検査済み)。
		for (const SubMesh& subMesh : instance.mesh->SubMeshes())
		{
			const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
			if (binding.translucent || binding.water || binding.masked)
			{
				return true; // Translucent / Water / ShadowReceiver / 距離マップ・Masked 影の packet を CPU が出す
			}
		}
		return false;
	}

	void MeshFeature::Reclassify(const MeshHandle handle, MeshInstance& instance)
	{
		const bool needs{ NeedsLegacyPackets(instance) };
		const bool inSet{ instance.legacyPos != MeshInstance::kNoLegacyPos };
		if (needs == inSet)
		{
			return;
		}
		if (needs)
		{
			instance.legacyPos = static_cast<uint32_t>(_legacySet.size());
			_legacySet.push_back(handle);
			_legacySetSorted = false; // 末尾に足した = 番号順が崩れうる(収集の直前に並べ直す)
			return;
		}
		RemoveFromLegacySet(instance);
	}

	void MeshFeature::RemoveFromLegacySet(MeshInstance& instance)
	{
		if (instance.legacyPos == MeshInstance::kNoLegacyPos)
		{
			return;
		}
		const uint32_t position{ instance.legacyPos };
		const MeshHandle last{ _legacySet.back() };
		_legacySet.pop_back();
		if (position < _legacySet.size())
		{
			_legacySet[position] = last; // 末尾を詰める(O(1)。順は収集の直前に並べ直す)
			if (MeshInstance* const moved{ _instances.get(last) })
			{
				moved->legacyPos = position;
			}
			_legacySetSorted = false;
		}
		instance.legacyPos = MeshInstance::kNoLegacyPos;
	}

	namespace
	{
		// 収集の出力先(チャンク=インスタンス区間ごとのタグ別ローカルリスト)。
		// worker はローカルへ書くだけで view には触れない(view への連結はゲームスレッドが
		// チャンク順に行う=結果の並びは逐次収集と同一)。
		struct CollectChunk final
		{
			TArray<DrawPacket> lists[kDrawListTagCapacity]{};

			void Add(DrawListTag tag, DrawPacket&& packet)
			{
				lists[tag.Index()].Add(std::move(packet));
			}
		};

		// サブメッシュ間で push が不変なリスト(Velocity/Picking/SelectionMask)の共通提出経路。
		// PSO/b1 はパス側 set-once 規約のため packet 側は無効/0。
		template<typename TPush>
		void EmitUniformPackets(CollectChunk& sink, DrawListTag tag, StringId name,
			const StaticMeshRenderResource& mesh, rhi::GpuVirtualAddress indexBufferVA, const TPush& push,
			uint64_t sortKey = 0)
		{
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				DrawPacket packet{ DrawPacket::CreateDrawIndexed(
					name, rhi::PipelineHandle{},
					indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
					subMesh.indexCount, sortKey) };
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
			if (binding.usesVertexStage)
			{
				// WPO はメッシュレット経路に乗せない: ラスタ MS もリゾルブの三角形復元もエンジン共有
				// コードで頂点を変換しており、evalVertex のオフセットが乗らない(位置がズレたまま
				// G-Buffer が書かれる)。統合には per-material MS + リゾルブ側の evalVertex 適用が要る
				// (Masked 統合と同型の後続作業)。それまではレガシー描画へフォールバック。
				return false;
			}
		}
		return true;
	}

	bool MeshletShadowPathSupported(const MeshInstance& instance)
	{
		// Masked はスロット単位で分担する(MeshletShadowSubMeshByLegacy)= インスタンスの判定は描画経路と同じ。
		return MeshletPathSupported(instance);
	}

	bool MeshletShadowSubMeshByLegacy(const MeshMaterialBinding& binding)
	{
		return binding.masked && !binding.meshletShadowMaskPipeline.IsValid();
	}

	void MeshFeature::CollectDrawPackets(RenderView& view)
	{
		const bool wantGBuffer{ view.NeedsDrawList(DrawListTags::GBuffer) };
		const bool wantShadow{ view.NeedsDrawList(DrawListTags::ShadowDepth) };
		const bool wantShadowDistance{ view.NeedsDrawList(DrawListTags::ShadowDistance) };
		const bool wantVelocity{ view.NeedsDrawList(DrawListTags::Velocity) };
		const bool wantPicking{ view.NeedsDrawList(DrawListTags::Picking) };
		const bool wantSelection{ view.NeedsDrawList(DrawListTags::SelectionMask) };
		const bool wantWireframe{ view.NeedsDrawList(DrawListTags::Wireframe) };
		const bool wantTranslucent{ view.NeedsDrawList(DrawListTags::Translucent) };
		// DOF 後に合成する半透明(マテリアルの Composite After DOF。TranslucencyPass.md §10)。
		const bool wantTranslucentAfterDof{ view.NeedsDrawList(DrawListTags::TranslucentAfterDof) };
		const bool wantAnyTranslucent{ wantTranslucent || wantTranslucentAfterDof };
		const bool wantWater{ view.NeedsDrawList(DrawListTags::Water) };
		// 影の受光面の印(r.Shadow.Meshlet.Occlusion 2): 半透明・水面のサブメッシュを別の packet で出す(洗い済み。WPO のマテリアルは
		// 印の PSO 付き。深度に無い受光面。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。
		const bool wantShadowReceiver{ view.NeedsDrawList(DrawListTags::ShadowReceiver) };

		// per-view 定数(viewProj)は view 準備側(RenderViewport)が upload 済み。ここは収集のみ(GPU upload なし)。
		const rhi::GpuVirtualAddress viewConstants{ view.GetViewConstants() };
		// 共有マテリアルバッファの SRV は record 時に毎フレーム pull(再生成で index が変わっても常に最新)。
		// DrawPacket に焼き込む index は graph に Read を宣言しない(多数のノードが実行する)。upload copy との
		// 順序は MaterialSystem::Flush が積む MaterialUploadPublish パス(同一キュー・後続全パスより前)が確定させる。
		const uint32_t materialBufferSrv{
			_materials != nullptr ? _materials->BufferSrvIndex() : rhi::InvalidBindlessIndex };

		using VelocityPushConstants = generated::targets::windows_dx12::VelocityPushConstantsCB;
		using PickingPushConstants = generated::targets::windows_dx12::PickingPushConstantsCB;
		using MaskPushConstants = generated::targets::windows_dx12::MaskPushConstantsCB;
		using WireframePushConstants = generated::targets::windows_dx12::WireframePushConstantsCB;

		// 走査の対象を決める(チャンク境界 = この配列の区間。順序 = slot の番号順 = 全件走査と同じ並び):
		//  - view がメッシュレット経路を使う(GBuffer と影の両方をスキップ)なら、従来経路の packet が要るインスタンス(_legacySet)だけ。
		//    静的な不透明インスタンスはここで触らない = 費用がインスタンス数に比例しない。
		//  - それ以外(レガシー描画の view・ワイヤフレーム = 全インスタンスを線で描く)は全件。
		// stableId(半透明・水のソートの同深度の順)は slot の番号なので、どちらの道でも同じ値になる。
		struct CollectEntry final
		{
			const MeshInstance* instance;
			uint32_t slotIndex;
		};
		std::vector<CollectEntry> entries{};
		const bool subsetOnly{ view.IsMeshletGBufferSkipped() && view.IsMeshletShadowSkipped() && !wantWireframe };
		{
			ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::CollectDrawSerial, "MeshFeature::CollectDrawPackets.Pointers");
			if (subsetOnly)
			{
				if (!_legacySetSorted)
				{
					std::sort(_legacySet.begin(), _legacySet.end(), [](const MeshHandle a, const MeshHandle b)
					{
						return MeshHandle::toIndex(a) < MeshHandle::toIndex(b);
					});
					for (uint32_t position{ 0 }; position < _legacySet.size(); ++position)
					{
						_instances.get(_legacySet[position])->legacyPos = position; // 集合は生きているハンドルだけ(Release で外す)
					}
					_legacySetSorted = true;
				}
				entries.reserve(_legacySet.size());
				for (const MeshHandle handle : _legacySet)
				{
					entries.push_back(CollectEntry{ _instances.get(handle), MeshHandle::toIndex(handle) });
				}
			}
			else
			{
				entries.reserve(_instances.size());
				for (const auto& kv : std::as_const(_instances).items())
				{
					entries.push_back(CollectEntry{ &kv.second.get(), MeshHandle::toIndex(kv.first) });
				}
			}
		}
		const size_t count{ entries.size() };
		_lastCollectVisited = count;
		if (count == 0)
		{
			return;
		}

		// 1チャンク分の収集本体。worker から呼ばれても安全な操作のみ:
		//  - _instances/entries は収集中不変(変更はゲームスレッドの別位相)
		//  - _device.GetSrvIndex(buffer)/GetGpuAddress は生成済み値の読み取り専用
		//  - StringId の登録はレジストリ内部のバケット mutex で保護済み
		const auto collectRange = [&](CollectChunk& sink, const size_t rangeBegin, const size_t rangeEnd)
		{
			ZEN_PROFILE_ZONE_NAMED("MeshFeature::CollectRange");
			for (size_t index{ rangeBegin }; index < rangeEnd; ++index)
			{
				const MeshInstance& instance{ *entries[index].instance };
				const uint32_t slotIndex{ entries[index].slotIndex }; // 安定 ID の元(走査の道に依らない)
				const StaticMeshRenderResource& mesh{ *instance.mesh };
				// スキンメッシュはスキン済み VB(SkinningFeature が毎フレーム SetSkinnedFrameState で
				// 供給する cur SRV)から描く。レイアウトは base と同一(16B パック再量子化)なので
				// 全パス無改造で差し替わる。0 = 非スキン(base の bind ジオメトリ)。
				// 非スキンの頂点差し替え(地形/海洋の GPU 生成頂点)も補助パス(selection/wireframe/velocity、
				// r.VisBuffer 0 時のレガシー G-Buffer)で読む(Terrain.md §3 / Ocean.md §0)。
				const uint32_t vertexBufferSrv{ instance.skinnedVertexSrv != 0
					? instance.skinnedVertexSrv
					: (instance.vertexBufferOverrideSrv != 0 ? instance.vertexBufferOverrideSrv : mesh.VertexSrv()) };
				// ページ化メッシュ(MeshStreaming.md §8): 頂点 SRV はプール上の範囲、index は代用形状(根の切り口)。
				const rhi::GpuVirtualAddress indexBufferVA{ _device.GetGpuAddress(mesh.IndexBuffer()) };
				// 半透明だけのインスタンスは深度を書かない = ID 再ラスタ(深度 EQUAL)が通らない。Picking の判定に使うので、
				// GBuffer 系のリストを集めない view(ワイヤフレーム = Wireframe+Picking だけ)でも必ず求める。
				bool anyOpaqueSubMesh{ false };
				for (const SubMesh& subMesh : mesh.SubMeshes())
				{
					const MeshMaterialBinding binding{ (subMesh.materialSlot < instance.slotMaterials.size())
						? instance.slotMaterials[subMesh.materialSlot] : MeshMaterialBinding{} };
					if (!binding.translucent && !binding.water)
					{
						anyOpaqueSubMesh = true;
						break;
					}
				}
				// VisBuffer 経路の view では、メッシュレット経路が描けるインスタンスは GPU 駆動側が描く =
				// GBuffer と Picking の提出をスキップ(shadow/velocity/selection は従来通り)。
				// Picking もスキップする理由: ID 再ラスタは深度 EQUAL 前提だが、メッシュレット経路の深度は
				// DAG 簡約ジオメトリ(LOD cut)+ MS の変換式で書かれておりフル解像度の再ラスタと一致しない
				// (カーテン等の簡約が効く面で全滅)。代わりに抽出 CS が VisBuffer payload → instance →
				// pickingId を直引きする(PickingPass の meshlet フォールバック)。
				const bool meshletCapable{ MeshletPathSupported(instance) };
				const bool gbufferByMeshletPath{ view.IsMeshletGBufferSkipped() && meshletCapable };
				// メッシュレットシャドウ有効の view では、対応インスタンスの影は GPU 駆動側
				// (ライト空間カリング + MS 深度ラスタ)が描く = ShadowDepth 提出をスキップ。
				// Masked はサブメッシュ単位: 影 PSO があれば GPU のバケット毎 dispatch、無ければそのサブメッシュだけ従来経路
				// (MeshletShadowSubMeshByLegacy。Docs/Design/MeshletShadowMasked.md §3.1)。
				const bool shadowByMeshletPath{ view.IsMeshletShadowSkipped() && MeshletShadowPathSupported(instance) };

				// ---- GBuffer / ShadowDepth / Translucent: マテリアル結線がサブメッシュ単位なので同一ループで提出。
				//      ShadowDepth は PSO 無効/b1=0 の「洗い済み」packet(パス先頭で set-once)。
				if (wantGBuffer || wantShadow || wantTranslucent || wantWater || wantShadowReceiver)
				{
					MeshPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					// 鏡映(det<0)インスタンスは三角形の巻き順が反転し、Back cull の PSO では裏返って
					// 描かれる。winding 反転バリアント(mirroredPipeline)へ差し替える(VisBuffer 経路の
					// i1↔i2 入替・MeshletScene の bit1 フラグと同じ判定)。det(M^T)=det(M) なので
					// 列/行の解釈に依存しない。シャドウ系も片面は巻き順に依存する(鏡映版 PSO / 共通 PSO の種類で補正)。
					float m[16];
					std::memcpy(m, &instance.transform, sizeof(m));
					const float transformDet{
						m[0] * (m[5] * m[10] - m[6] * m[9])
						- m[1] * (m[4] * m[10] - m[6] * m[8])
						+ m[2] * (m[4] * m[9] - m[5] * m[8]) };
					const bool mirrored{ transformDet < 0.0f };
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					push.gMaterialBufferIndex = materialBufferSrv; // 共有パラメータバッファ(offset で Load)
					push.gTimeSeconds = view.GetTimeSeconds();        // SurfaceContext.time(GBuffer/シャドウ共用 packet)
					push.gSpecularAaStrength = SpecularAaStrength(); // 幾何スペキュラ AA(PS のみ消費)
					// Object Bounds(未変形メッシュの AABB。VisBuffer のメッシュ記録と同じ値)と Per-Instance Random の種。
					{
						const Vector3f boundsCenter{ (mesh.BoundsMin() + mesh.BoundsMax()) * 0.5f };
						const Vector3f boundsExtent{ (mesh.BoundsMax() - mesh.BoundsMin()) * 0.5f };
						push.gObjectBoundsCenter = boundsCenter;
						push.gObjectBoundsExtent = boundsExtent;
						push.gInstanceSeed = instance.randomSeed;
					}

					// 半透明ソート深度(v0: メッシュ全体 bounds 中心の view 前方距離。SubMesh は AABB を
					// 持たないため。cook への per-submesh bounds 追加は後続 = TranslucencyPass.md §5)。
					float translucentViewDepth{ 0.0f };
					if (wantAnyTranslucent && instance.translucentSortDepthOverride >= 0.0f)
					{
						translucentViewDepth = instance.translucentSortDepthOverride;
					}
					else if (wantAnyTranslucent)
					{
						const Vector3f centerLocal{ (mesh.BoundsMin() + mesh.BoundsMax()) * 0.5f };
						const Vector4f centerWorld{ instance.transform
							* Vector4f{ centerLocal.GetX(), centerLocal.GetY(), centerLocal.GetZ(), 1.0f } };
						const Vector4f centerView{ view.GetWorldToView() * centerWorld };
						translucentViewDepth = -centerView.GetZ(); // RH: 前方 = -Z
					}

					uint32_t subMeshIndex{ 0 };
					for (const SubMesh& subMesh : mesh.SubMeshes())
					{
						const uint32_t currentSubMesh{ subMeshIndex++ };
						// slot→material 結線: PSO(マテリアルシェーダ)とパラメータオフセットを slot から引く。
						const MeshMaterialBinding binding{ (subMesh.materialSlot < instance.slotMaterials.size())
							? instance.slotMaterials[subMesh.materialSlot] : MeshMaterialBinding{} };
						// ---- 半透明サブメッシュ: Translucent リストへ forward PSO で提出し、
						//      GBuffer/ShadowDepth へは載せない(影も落とさない。TranslucencyPass.md §3/§5)。
						// ---- 水面サブメッシュ: Water リストへ WaterForward PSO で提出(深度 + velocity を書く準不透明)。
						//      前フレーム頂点(ping-pong VB)は push 定数で VS へ。ソートは不要(ノードは重ならない)。
						// 影の受光面の印の packet(push は水 / 半透明の packet と同じ値を使う)。WPO のマテリアルは cook 産の VS と組んだ
						// 印の PSO を載せる(変位後の面を印す)。それ以外は洗い済み(PSO 無効 = パスが sortKey の経路の共有 PSO で描く)。
						const auto emitShadowReceiver = [&](const uint64_t kind)
						{
							DrawPacket packet{ DrawPacket::CreateDrawIndexed(
								StringId{ u8"MeshShadowReceiver" }, binding.shadowReceiverMarkPipeline,
								indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
								subMesh.indexCount, kind) };
							packet.state.viewConstants = viewConstants;
							packet.arguments.firstIndex = subMesh.firstIndex;
							packet.arguments.vertexOffset = subMesh.baseVertex;
							packet.SetPushConstants(push);
							sink.Add(DrawListTags::ShadowReceiver, std::move(packet));
						};
						if (binding.water)
						{
							if ((wantWater || wantShadowReceiver) && binding.forwardPipeline.IsValid())
							{
								push.gMaterialParamOffset = binding.paramOffset;
								push.gPrevVertexBufferIndex = instance.overridePrevVertexSrv;
							}
							if (wantWater && binding.forwardPipeline.IsValid())
							{
								const uint32_t stableId{ (slotIndex << 8) | (currentSubMesh & 0xFFu) };
								DrawPacket packet{ DrawPacket::CreateDrawIndexed(
									StringId{ u8"MeshWater" }, binding.forwardPipeline,
									indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
									subMesh.indexCount, stableId) };
								packet.state.viewConstants = viewConstants;
								packet.arguments.firstIndex = subMesh.firstIndex;
								packet.arguments.vertexOffset = subMesh.baseVertex;
								packet.SetPushConstants(push);
								sink.Add(DrawListTags::Water, std::move(packet));
							}
							if (wantShadowReceiver && binding.forwardPipeline.IsValid())
							{
								emitShadowReceiver(binding.waterVertexDisplacement
									? ShadowReceiverPacketKind::WaterDisplaced : ShadowReceiverPacketKind::Mesh);
							}
							continue;
						}
						if (binding.translucent)
						{
							// DOF 後に合成するマテリアルは別のリスト(別の層へ描く PSO が binding に入っている)。TAA の後で合成するので
							// b1 は unjittered の per-view 定数(ジッタ入りで描くと層が毎フレーム ±0.5px 揺れる)。
							const bool afterDof{ binding.translucentAfterDof };
							const bool wantThisTranslucent{ afterDof ? wantTranslucentAfterDof : wantTranslucent };
							if ((wantThisTranslucent || wantShadowReceiver) && binding.forwardPipeline.IsValid())
							{
								push.gMaterialParamOffset = binding.paramOffset;
								push.gMaterialFlags = binding.twoSided ? 1u : 0u; // bit0 = TwoSided(PS が裏面で法線反転。push は使い回すので必ず書く)
							}
							if (wantShadowReceiver && binding.forwardPipeline.IsValid())
							{
								emitShadowReceiver(ShadowReceiverPacketKind::Mesh);
							}
							if (wantThisTranslucent && binding.forwardPipeline.IsValid())
							{
								// 安定 ID = インスタンスの slot 番号×サブメッシュ順(同深度バケットの順序を
								// フレーム間で固定する。TranslucentSortKey.h)。
								const uint32_t stableId{ (slotIndex << 8) | (currentSubMesh & 0xFFu) };
								const rhi::PipelineHandle forwardPipeline{
									(mirrored && binding.forwardMirroredPipeline.IsValid())
										? binding.forwardMirroredPipeline : binding.forwardPipeline };
								DrawPacket packet{ DrawPacket::CreateDrawIndexed(
									StringId{ u8"MeshTranslucent" }, forwardPipeline,
									indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
									subMesh.indexCount,
									MakeTranslucentSortKey(translucentViewDepth, stableId)) };
								packet.state.viewConstants = afterDof ? view.GetViewConstantsUnjittered() : viewConstants;
								packet.arguments.firstIndex = subMesh.firstIndex;
								packet.arguments.vertexOffset = subMesh.baseVertex;
								packet.SetPushConstants(push);
								sink.Add(afterDof ? DrawListTags::TranslucentAfterDof : DrawListTags::Translucent, std::move(packet));
							}
							continue;
						}
						if (!binding.pipeline.IsValid())
						{
							continue; // 結線未解決(既定すら無い初期化順)は描かない
						}
						push.gMaterialParamOffset = binding.paramOffset;
						push.gMaterialFlags = binding.twoSided ? 1u : 0u; // bit0 = TwoSided(PS が裏面で法線反転)

						if (wantGBuffer && !gbufferByMeshletPath)
						{
							const rhi::PipelineHandle gbufferPipeline{
								(mirrored && binding.mirroredPipeline.IsValid())
									? binding.mirroredPipeline : binding.pipeline };
							DrawPacket packet{ DrawPacket::CreateDrawIndexed(
								StringId{ u8"MeshGBuffer" }, gbufferPipeline,
								indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
								subMesh.indexCount, subMesh.materialSlot /*sortKey=materialSlot*/) };
							packet.state.viewConstants = viewConstants;
							packet.arguments.firstIndex = subMesh.firstIndex;
							packet.arguments.vertexOffset = subMesh.baseVertex;
							packet.SetPushConstants(push);
							sink.Add(DrawListTags::GBuffer, std::move(packet));
						}
						// 深度の影を従来経路で描くサブメッシュ: メッシュレット影の対象外、または Masked で影 PSO が無い。
						const bool shadowDepthByLegacy{ !shadowByMeshletPath || MeshletShadowSubMeshByLegacy(binding) };
						if (wantShadow && shadowDepthByLegacy)
						{
							// Masked は per-draw の shadowPipeline(マスク discard 入り depth PSO)を載せる。
							// 無効(Opaque)は「洗い済み」= パス側の共通 depth PSO で描く。片面は表面だけが影を落とすので、
							// 共通 PSO の種類(片面 / 片面・鏡映 / 両面)を sortKey で伝える(ShadowDrawSupport.h)。
							const ShadowCullVariant shadowCull{ ShadowCullVariantOf(binding.twoSided, mirrored) };
							const rhi::PipelineHandle shadowPipeline{
								(mirrored && binding.shadowMirroredPipeline.IsValid()) ? binding.shadowMirroredPipeline : binding.shadowPipeline };
							DrawPacket packet{ DrawPacket::CreateDrawIndexed(
								StringId{ u8"MeshShadowDepth" }, shadowPipeline,
								indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
								subMesh.indexCount, ShadowPacketSortKey(shadowCull)) };
							packet.arguments.firstIndex = subMesh.firstIndex;
							packet.arguments.vertexOffset = subMesh.baseVertex;
							packet.SetPushConstants(push);
							sink.Add(DrawListTags::ShadowDepth, std::move(packet));
						}
						// Masked / WPO はポイントライト距離マップ用の専用リストへも提出する(距離パスは
						// ShadowDepth リストの per-material packet をスキップし、こちらの per-material
						// 距離 PSO(マスク discard / 生成 VS + 距離出力)で描く。PSO 無効=共通 PSO で不透明縮退)。
						// メッシュレット影の対象でも Masked のサブメッシュは出す(距離マップの共有 MS は Masked のスロットを飛ばし、
						// 距離版のマスク PS は無い = 従来経路が描く。Docs/Design/MeshletShadowMasked.md §3.5)。
						if (wantShadow && (shadowDepthByLegacy || binding.masked))
						{
							const ShadowCullVariant shadowCull{ ShadowCullVariantOf(binding.twoSided, mirrored) };
							if ((binding.masked || binding.usesVertexStage) && wantShadowDistance)
							{
								const rhi::PipelineHandle distancePipeline{
									(mirrored && binding.shadowDistanceMirroredPipeline.IsValid())
										? binding.shadowDistanceMirroredPipeline : binding.shadowDistancePipeline };
								DrawPacket distancePacket{ DrawPacket::CreateDrawIndexed(
									StringId{ u8"MeshShadowDistanceMasked" }, distancePipeline,
									indexBufferVA, mesh.IndexSizeInBytes(), mesh.GetIndexFormat(),
									subMesh.indexCount, ShadowPacketSortKey(shadowCull)) };
								distancePacket.arguments.firstIndex = subMesh.firstIndex;
								distancePacket.arguments.vertexOffset = subMesh.baseVertex;
								distancePacket.SetPushConstants(push);
								sink.Add(DrawListTags::ShadowDistance, std::move(distancePacket));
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
					EmitUniformPackets(sink, DrawListTags::Velocity, StringId{ u8"MeshVelocity" }, mesh, indexBufferVA, push);
				}

				// ---- Picking: pickingId != 0 のみ(メッシュレット経路は VisBuffer payload 直引きへ)。
				// 半透明のみのインスタンス(海洋ノード等)は提出しない: 深度を書かないので EQUAL 再ラスタでは
				// 1 ピクセルも通らず、129 描画 × 8 万頂点が毎ピックで無駄になるだけ(TranslucencyPass.md の残課題)。
				// ワイヤフレーム表示は線そのものを ID ラインラスタ+自前深度で当てる(深度 EQUAL を使わない)ので、
				// 線を描くインスタンスはすべて選べる(AddWireframe が積む PickingPass)。
				if (wantPicking && instance.pickingId != 0 && !gbufferByMeshletPath && (wantWireframe || anyOpaqueSubMesh))
				{
					PickingPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					push.gPickingId = instance.pickingId;
					EmitUniformPackets(sink, DrawListTags::Picking, StringId{ u8"MeshPicking" }, mesh, indexBufferVA, push);
				}

				// ---- SelectionMask: selected のみ(複数選択はマスクの合併としてそのまま表現される)。
				if (wantSelection && instance.selected)
				{
					MaskPushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					EmitUniformPackets(sink, DrawListTags::SelectionMask, StringId{ u8"SelectionMask" }, mesh, indexBufferVA, push);
				}

				// ---- Wireframe(ViewMode::Wireframe): 全インスタンスを一律提出。メッシュレット経路の
				//      別を問わない(線表示は DAG 簡約ではなくフル解像度ジオメトリで描く)。
				if (wantWireframe)
				{
					WireframePushConstants push{};
					std::memcpy(&push.gModel, &instance.transform, sizeof(push.gModel));
					push.gVertexBufferIndex = vertexBufferSrv;
					push.gVertexOffsetBytes = 0;
					push.gSelected = instance.selected ? 1u : 0u; // 選択中は線色を選択オレンジに
					// 透視型(深度テストなし)は描画順=重なり順。選択を sortKey=1 で後段に回し、
					// オレンジ線が他インスタンスのシアン線に上書きされないようにする(リストは
					// CollectDrawLists 側で sortKey 昇順ソート)。
					EmitUniformPackets(sink, DrawListTags::Wireframe, StringId{ u8"MeshWireframe" }, mesh,
						indexBufferVA, push, instance.selected ? 1u : 0u /*sortKey*/);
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
		// stats.RenderPhases の並列部 = チャンクの収集(fork から join までの壁時計。逐次になったときも同じ区間)。
		RenderPhaseScope parallelPhase{ RenderPhaseZone::CollectDrawParallel };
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
		parallelPhase.Stop();

		// チャンク順に view へ連結(=インスタンス順。逐次収集と同一の決定的な並び)。直列部の続き(回数はポインタ配列の側で数えた)。
		ZEN_PROFILE_ZONE_NAMED("MeshFeature::CollectDrawPackets.Concat");
		const RenderPhaseScope concatPhase{ RenderPhaseZone::CollectDrawSerial, /*countCall*/ false };
		for (size_t tagIndex{ 0 }; tagIndex < kDrawListTagCapacity; ++tagIndex)
		{
			const DrawListTag tag{ static_cast<uint8_t>(tagIndex) };
			size_t total{ 0 };
			for (const CollectChunk& chunk : chunks)
			{
				total += chunk.lists[tagIndex].Num();
			}
			if (total == 0)
			{
				continue;
			}
			view.ReserveDrawPackets(tag, view.NumDrawPackets(tag) + total);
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
		ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::MeshEndFrame, "MeshFeature::EndFrame");
		// 前回の EndFrame から transform が変わったインスタンスだけを追従させる。列に無いインスタンスは前回の EndFrame
		// (または AcquireMesh = prev も同じ値で始まる)から transform が変わっていない = 既に prevTransform == transform。
		// 全件を写していたときと結果は同じ(EndFrame の後は全インスタンスで prev == transform)。
		for (const MeshHandle handle : _prevPending)
		{
			if (MeshInstance* const instance{ _instances.get(handle) })
			{
				instance->prevTransform = instance->transform;
				instance->prevValid = true;
				instance->prevPending = false;
			}
			// 引けない = 列に積んだ後に解放された(スロットが再利用されていても版が違うので別物として飛ばす)。
		}
		_prevPending.clear();
	}
}
