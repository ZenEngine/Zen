#include "MeshletScene.h"
#include <ZnRenderer/RtSurfaceBakeCache.h> // kRtSurfaceReadTime(影のキャッシュ: Time を読む Masked は常に動的)
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <unordered_set>

namespace zen
{
	namespace
	{
		/**
		* スロットのデバッグ用テクスチャ(マテリアルのストリーミング対象のテクスチャ 8 枚ぶん。無ければ 0xFFFFFFFF)。
		* 語 = SRV 番号(下位 24 bit)| UV の倍率の符号(上位 8 bit = round((log2(倍率) + 8) × 8)。倍率なし = 64)。
		* TextureStreaming ビューが「要る mip」にマテリアルのタイリングを入れるのに使う(見積もりと同じ倍率)。
		*/
		[[nodiscard]] MeshletSlotTexturesGpu SlotDebugTexture(const MeshMaterialBinding& binding) noexcept
		{
			MeshletSlotTexturesGpu out{};
			static_assert(MeshMaterialBinding::kMaxStreamingTextures == std::size(out.srvs));
			for (uint32_t index{ 0 }; index < binding.streamingTextureCount && index < std::size(out.srvs); ++index)
			{
				const float scaleLog2{ -std::log2((std::max)(binding.streamingTextureInvUvScales[index], 1.0e-6f)) };
				const uint32_t scaleCode{ static_cast<uint32_t>(std::clamp(std::round((scaleLog2 + 8.0f) * 8.0f), 0.0f, 254.0f)) };
				out.srvs[index] = (binding.streamingTextureSrvs[index] & 0x00FFFFFFu) | (scaleCode << 24);
			}
			return out;
		}

		/**
		* スロットのデバッグ用の見積もりの入力。密度 = cook の UV0 の密度(同じスロットを使うサブメッシュが複数あれば低い方。見積もりは要求の
		* 最大を取る = 密度の低い方が効く)。箱 = 見積もりが距離を測る箱(サブメッシュが自分の箱を持てばその箱。複数あれば包む箱。無ければメッシュ全体)。
		*/
		[[nodiscard]] MeshletSlotEstimateGpu SlotDebugUvDensity(const StaticMeshRenderResource& mesh, const uint32_t slot) noexcept
		{
			MeshletSlotEstimateGpu out{};
			bool hasOwnBox{ false };
			Vector3f boxMin{};
			Vector3f boxMax{};
			for (const SubMesh& subMesh : mesh.SubMeshes())
			{
				if (subMesh.materialSlot != slot)
				{
					continue;
				}
				if (subMesh.uvDensity > 0.0f)
				{
					out.uvDensity = out.uvDensity > 0.0f ? (std::min)(out.uvDensity, subMesh.uvDensity) : subMesh.uvDensity;
				}
				if (subMesh.hasBounds)
				{
					const Vector3f subMin{ subMesh.bounds.Min() };
					const Vector3f subMax{ subMesh.bounds.Max() };
					for (int32_t axis{ 0 }; axis < 3; ++axis)
					{
						boxMin[axis] = hasOwnBox ? (std::min)(boxMin[axis], subMin[axis]) : subMin[axis];
						boxMax[axis] = hasOwnBox ? (std::max)(boxMax[axis], subMax[axis]) : subMax[axis];
					}
					hasOwnBox = true;
				}
			}
			const BoxSphereBounds bounds{ hasOwnBox ? BoxSphereBounds::FromMinMax(boxMin, boxMax) : mesh.Bounds() };
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				out.boxCenter[axis] = bounds.center[axis];
				out.boxHalfExtent[axis] = bounds.boxHalfExtent[axis];
			}
			out.boxValid = 1u;
			return out;
		}
	}

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshletScene, Info, All);

		// 列(基底ベクトル)の長さの最小/最大。最大値が球半径の保守的なワールド換算になる。
		void ColumnScaleRange(const float model[16], float& outMin, float& outMax)
		{
			float lengths[3]{};
			for (int c = 0; c < 3; ++c)
			{
				const float* column{ &model[c * 4] };
				lengths[c] = std::sqrt(column[0] * column[0] + column[1] * column[1] + column[2] * column[2]);
			}
			outMin = (std::min)((std::min)(lengths[0], lengths[1]), lengths[2]);
			outMax = (std::max)((std::max)(lengths[0], lengths[1]), lengths[2]);
		}

		[[nodiscard]] uint64_t RawHandle(const MeshHandle handle) noexcept
		{
			static_assert(sizeof(MeshHandle) == sizeof(uint64_t));
			return std::bit_cast<uint64_t>(handle);
		}

		constexpr uint32_t kInvalidSlot{ 0xFFFFFFFFu };

		// 予約数(capacity 寄与)。DAG(v3)は全クラスタ [0,total) を予約(cut は per-cluster で空きスロットを
		// 残す)、v2 は従来通り最大 LOD 段のメッシュレット数(1 段選択)。
		[[nodiscard]] uint32_t ComputeReservation(const StaticMeshRenderResource& mesh)
		{
			if (mesh.HasClusterDag())
			{
				return mesh.MeshletCount();
			}
			uint32_t maxLodMeshlets{ 0 };
			for (const MeshletLodRange& lod : mesh.MeshletLods())
			{
				maxLodMeshlets = (std::max)(maxLodMeshlets, lod.meshletCount);
			}
			return maxLodMeshlets;
		}

		// スロットテーブル要素数。meshlet の counts に埋まる slot が範囲外参照にならないよう
		// submesh 数ぶん確保する(未結線の余剰 slot は slot0 と同じ内容で埋める)。
		[[nodiscard]] uint32_t ComputeSlotCount(const MeshInstance& instance)
		{
			size_t slotCount{ instance.slotMaterials.size() };
			for (const SubMesh& subMesh : instance.mesh->SubMeshes())
			{
				slotCount = (std::max)(slotCount, static_cast<size_t>(subMesh.materialSlot) + 1);
			}
			return static_cast<uint32_t>(slotCount);
		}

		// 前フレーム transform(並列配列)。初回 acquire(prevValid=false)は現 transform で代用
		// (= 静止扱い。occlusion は前フレーム空間で判定するため)。
		[[nodiscard]] MeshletInstancePrevGpu BuildPrevRecord(const MeshInstance& instance)
		{
			MeshletInstancePrevGpu prevRecord{};
			static_assert(sizeof(prevRecord.model) == sizeof(Matrix44f));
			const Matrix44f& prevTransform{ instance.prevValid ? instance.prevTransform : instance.transform };
			std::memcpy(prevRecord.model, &prevTransform, sizeof(prevRecord.model));
			float prevMinScale{ 0.0f };
			ColumnScaleRange(prevRecord.model, prevMinScale, prevRecord.maxScale);
			// 0 = 剛体(cur 頂点 × prev 行列)。スキン > override の順(スキンと override は排他運用)。
			prevRecord.prevVertexBufferSrv = instance.skinnedPrevVertexSrv != 0
				? instance.skinnedPrevVertexSrv
				: instance.overridePrevVertexSrv;
			return prevRecord;
		}

		// メッシュレコード(80B)のメッシュ由来の値。同じメッシュを使う全インスタンスで共有する。
		[[nodiscard]] MeshletMeshGpu BuildMeshRecord(const StaticMeshRenderResource& mesh)
		{
			MeshletMeshGpu record{};
			// ローカル AABB → 内包球。
			const Vector3f center{ (mesh.BoundsMin() + mesh.BoundsMax()) * 0.5f };
			const Vector3f extent{ (mesh.BoundsMax() - mesh.BoundsMin()) * 0.5f };
			record.boundsCenterRadius[0] = center.GetX();
			record.boundsCenterRadius[1] = center.GetY();
			record.boundsCenterRadius[2] = center.GetZ();
			// 描くのは量子化後の頂点なので、fp32 の AABB の外へ出うる分だけ広げる(MeshletRevision.md A1)。
			record.boundsCenterRadius[3] = std::sqrt(
				extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ())
				+ mesh.BoundsQuantizationSlack();
			// Object Bounds(MaterialObjectContext.md O2)は未変形メッシュの AABB(カリング用の膨らみは含めない)。
			record.aabbCenter[0] = center.GetX();
			record.aabbCenter[1] = center.GetY();
			record.aabbCenter[2] = center.GetZ();
			record.aabbExtent[0] = extent.GetX();
			record.aabbExtent[1] = extent.GetY();
			record.aabbExtent[2] = extent.GetZ();
			record.vertexBufferSrv = mesh.VertexSrv();
			record.meshletBufferSrv = mesh.MeshletSrv();
			// ページ化メッシュの印はここに置かない。カリングはメッシュレットバッファのストリーミングヘッダで判定する
			// (Docs/Design/MeshStreaming.md §5.3)。
			record.lodCount = static_cast<uint32_t>(mesh.MeshletLods().size());
			record.lodsOffsetBytes = mesh.MeshletLodsOffsetBytes();
			record.verticesOffsetBytes = mesh.MeshletVerticesOffsetBytes();
			record.trianglesOffsetBytes = mesh.MeshletTrianglesOffsetBytes();
			// クラスタ LOD DAG(v3)。cullInfoOffset!=0 なら CsMeshletCull が全クラスタを per-cluster cut する。
			record.cullInfoOffsetBytes = mesh.MeshletCullInfoOffsetBytes();
			record.totalMeshletCount = mesh.MeshletCount();
			record.hierarchyOffsetBytes = mesh.MeshletHierarchyOffsetBytes();
			return record;
		}

		// 頂点バッファか境界がインスタンスごとに違う = 専用のメッシュレコードが要る(スキン・地形 / 海のノード)。
		[[nodiscard]] bool NeedsOwnedMeshRecord(const MeshInstance& instance)
		{
			return instance.skinnedVertexSrv != 0 || instance.vertexBufferOverrideSrv != 0;
		}

		// 専用のメッシュレコード: メッシュの値に、インスタンスの頂点バッファと境界を重ねる。
		[[nodiscard]] MeshletMeshGpu BuildOwnedMeshRecord(const MeshInstance& instance)
		{
			MeshletMeshGpu record{ BuildMeshRecord(*instance.mesh) };
			if (instance.skinnedVertexSrv != 0)
			{
				// スキン: cooked の球はバインドポーズ由来で嘘 = 毎フレームの swept 境界で置き換える。AABB は未変形のまま。
				record.vertexBufferSrv = instance.skinnedVertexSrv;
				std::memcpy(record.boundsCenterRadius, instance.skinnedBounds, sizeof(record.boundsCenterRadius));
			}
			else if (instance.vertexBufferOverrideSrv != 0)
			{
				// 非スキンの頂点差し替え(地形ノード等の GPU 生成頂点)。球だけ差し替え側の値(mesh の球はダミー頂点由来で嘘)。
				record.vertexBufferSrv = instance.vertexBufferOverrideSrv;
				if (instance.hasOverrideBounds)
				{
					std::memcpy(record.boundsCenterRadius, instance.overrideBounds, sizeof(record.boundsCenterRadius));
				}
			}
			return record;
		}

		// インスタンスレコード(80B)の構築。メッシュの値はメッシュレコード(meshIndex)へ。outMoved = bit2(velocity 対象)を立てたか。
		[[nodiscard]] MeshletInstanceGpu BuildInstanceRecord(
			const MeshInstance& instance, const uint32_t slotTableOffset, const uint32_t meshIndex, bool& outMoved)
		{
			const StaticMeshRenderResource* mesh{ instance.mesh };
			MeshletInstanceGpu record{};
			static_assert(sizeof(record.model) == sizeof(Matrix44f));
			std::memcpy(record.model, &instance.transform, sizeof(record.model));
			// Per-Instance Random の種を列 0 の w(アフィンでは常に 0 = 空き欄)へ生のビットで載せる。シェーダの
			// LoadMeshletInstance が取り出して w を 0 に戻す(MaterialObjectContext.md §3.2)。
			record.model[3] = std::bit_cast<float>(instance.randomSeed);
			record.meshIndex = meshIndex;

			float minScale{ 0.0f };
			float maxScale{ 0.0f };
			ColumnScaleRange(record.model, minScale, maxScale);
			// bit0 = 非一様スケール: コーン軸が歪む=カリングが誤爆するので、シェーダ側でコーン判定を省略させる。
			record.flags = (maxScale > minScale * 1.01f) ? 0x1u : 0x0u;
			// bit1 = ミラー(負の行列式): 巻き順が画面上で反転する。コーン判定を省略し、ラスタは
			// インデックス順を入れ替えて CullMode::Back / SW の面積符号判定と整合させる。
			{
				const float* c0{ &record.model[0] };
				const float* c1{ &record.model[4] };
				const float* c2{ &record.model[8] };
				const float det{
					c0[0] * (c1[1] * c2[2] - c1[2] * c2[1])
					- c0[1] * (c1[0] * c2[2] - c1[2] * c2[0])
					+ c0[2] * (c1[0] * c2[1] - c1[1] * c2[0]) };
				if (det < 0.0f)
				{
					record.flags |= 0x2u;
				}
			}
			// bit2 = 今フレーム transform が変化(velocity 対象)。レガシー velocity 提出と同一条件。
			outMoved = instance.prevValid
				&& std::memcmp(&instance.transform, &instance.prevTransform, sizeof(Matrix44f)) != 0;
			if (outMoved)
			{
				record.flags |= 0x4u;
			}

			// bit3 = スキン(変形)。cooked meshlet 球/cone はバインドポーズで焼かれており嘘になるため、
			// シェーダは per-meshlet 判定を素通し(インスタンス球=毎フレーム更新済みの swept 境界だけで
			// カリング)+cone 無効。頂点は毎フレーム変わる=常に velocity 対象(bit2)。
			if (instance.skinnedVertexSrv != 0)
			{
				record.flags |= 0x8u | 0x4u;
				outMoved = true; // 境界は専用のメッシュレコード(BuildOwnedMeshRecord)
			}

			// bit4 = Masked スロットを含む(情報。影はスロット単位で分担するので、カリングでインスタンスごとは除外しない =
			// Docs/Design/MeshletShadowMasked.md §3.1)。
			for (const MeshMaterialBinding& binding : instance.slotMaterials)
			{
				if (binding.masked)
				{
					record.flags |= 0x10u;
					break;
				}
			}

			// bit5 = 植生の風(Foliage.md M4)。頂点バッファに植生ストリームを持つ静的メッシュ。全消費者が同じ変位を
			// 評価するので cooked 球は「風の最大変位ぶん」だけカリングで膨らませる(FoliageWindBoundsSlack)。
			// 毎フレーム頂点が動く = 常に velocity 対象(bit2。スキンと同じ self-refresh)。
			if (instance.skinnedVertexSrv == 0 && instance.vertexBufferOverrideSrv == 0 && mesh->HasFoliageWind())
			{
				record.flags |= 0x20u | 0x4u;
				outMoved = true;
			}

			// 非スキンの頂点差し替え(地形ノード等の GPU 生成頂点)は flags を変えない(静的ジオメトリ扱い)。
			// 頂点バッファと球は専用のメッシュレコード(BuildOwnedMeshRecord)。
			// 前フレームの override VB あり(海洋等の毎フレーム GPU 生成頂点)= 頂点が動く = velocity 対象。
			// prev 位置は BuildPrevRecord の prevVertexBufferSrv から読まれる(スキンと同機構)。
			if (instance.skinnedVertexSrv == 0 && instance.overridePrevVertexSrv != 0)
			{
				record.flags |= 0x4u;
				outMoved = true;
			}
			// GPU ピッキング: メッシュレット経路は ID 再ラスタ(depth EQUAL)が LOD 簡約/変換式差で成立しない
			// ため、VisBuffer payload → instance → pickingId の直引きで解決する(抽出 CS が読む)。
			record.pickingId = instance.pickingId;
			record.slotTableOffset = slotTableOffset;
			return record;
		}
	}

	void MeshletScene::Update(const MeshFeature& meshes)
	{
		MeshFeature::MeshletDirtyQueues& queues{ meshes.MeshletDirty() };

		// ---- 解放を先に(スロットが再利用可能になる)。released のハンドルは slot_map から消えている。 ----
		for (const MeshHandle handle : queues.released)
		{
			ReleaseHandleSlot(RawHandle(handle));
		}
		queues.released.clear();

		// ---- moved(bit2)の self-refresh: 前回 moved を立てたスロットを再適用する。EndFrame 後は
		//      transform==prev になっているので自然に消灯し、prev レコードも現行値へ追従する。
		//      連続で動いているインスタンスは feature の dirty 側にも入っている(dedupe で 1 回)。 ----
		std::vector<uint32_t> movedSlots{ std::move(_movedSlots) };
		_movedSlots.clear();

		std::unordered_set<uint64_t> applied{};
		const auto applyHandle = [&](const MeshHandle handle)
		{
			if (!applied.insert(RawHandle(handle)).second)
			{
				return; // 同フレーム内の重複通知(SetTransform 複数回等)は 1 回に
			}
			const MeshInstance* instance{ meshes.TryGetInstance(handle) };
			if (instance == nullptr)
			{
				return; // dirty 積み後に released(解放側で処理済み)
			}
			if (!MeshletPathSupported(*instance))
			{
				// 経路から外れた(結線が無効化された等)。スロットがあれば空きへ戻す。
				ReleaseHandleSlot(RawHandle(handle));
				return;
			}
			ApplyInstance(handle, *instance);
		};

		for (const MeshHandle handle : queues.dirty)
		{
			applyHandle(handle);
		}
		queues.dirty.clear();
		for (const uint32_t slot : movedSlots)
		{
			if (slot < _slotMeta.size() && _slotMeta[slot].live && !_slotMeta[slot].gpuRange)
			{
				applyHandle(std::bit_cast<MeshHandle>(_slotMeta[slot].handleRaw));
			}
		}
	}

	GpuInstanceRange MeshletScene::AcquireGpuInstanceRange(const StaticMeshRenderResource& mesh,
		const Span<const MeshMaterialBinding> slotMaterials, const uint32_t count, const uint32_t pickingId,
		GpuInstanceRangeTemplate& outTemplate, const float* boundsCenterRadiusOverride)
	{
		GpuInstanceRange range{};
		if (count == 0 || !mesh.HasMeshlets() || slotMaterials.empty())
		{
			return range;
		}
		const uint32_t reservation{ ComputeReservation(mesh) };
		// 予約容量は 64bit で数える(焼き込み配置は 1 レコード = LOD0 全メッシュレットを予約するため、
		// count × reservation が uint32 を容易に越える)。上限を越える範囲は丸ごと拒否する = 描かれないだけで、
		// カリング系バッファ(capacity × 数バイト/ビュー)の確保失敗やカウンタの桁あふれには至らない。
		const uint64_t requested{ static_cast<uint64_t>(reservation) * count };
		if (_reservedMeshletTotal + requested > kMaxVisibleMeshletCapacity)
		{
			if (!_capacityWarned)
			{
				_capacityWarned = true;
				ZEN_LOG(LogMeshletScene, Warning,
					u8"[MeshletScene] GPU 直書き範囲を拒否: 予約 {Requested}(= {Count} × {Reservation})で上限 {Limit} を超える(現在 {Total})",
					requested, count, reservation, kMaxVisibleMeshletCapacity, _reservedMeshletTotal);
			}
			return range;
		}
		size_t slotCountSize{ slotMaterials.size() };
		for (const SubMesh& subMesh : mesh.SubMeshes())
		{
			slotCountSize = (std::max)(slotCountSize, static_cast<size_t>(subMesh.materialSlot) + 1);
		}
		const uint32_t slotCount{ static_cast<uint32_t>(slotCountSize) };

		// スロットテーブル(範囲で 1 組)。バケット参照は CPU インスタンスと同じ台帳で数える。
		const uint32_t slotTableOffset{ AllocateSlotTable(slotCount) };
		bool hasMasked{ false };
		for (uint32_t i = 0; i < slotCount; ++i)
		{
			const MeshMaterialBinding& binding{ i < slotMaterials.size() ? slotMaterials[i] : slotMaterials[0] };
			hasMasked = hasMasked || binding.masked;
			_slots.Set(slotTableOffset + i, SlotGpu{
				.paramOffset = binding.paramOffset,
				.bucketWord = AcquireSlotBucketWord(binding),
			});
			_slotTextures.Set(slotTableOffset + i, SlotDebugTexture(binding));
			_slotUvDensity.Set(slotTableOffset + i, SlotDebugUvDensity(mesh, i));
		}

		// 連続スロットは空きブロック表から first-fit で取る(無ければ末尾追記)。CPU の個別スロットと同じ配列・同じ台帳
		// なので同じ slot を二重に配らない。再利用ブロックもメタ/レコードをここで全て初期化し直す。
		const uint32_t baseSlot{ AllocateSlotBlock(count) };
		for (uint32_t i = 0; i < count; ++i)
		{
			SlotMeta meta{};
			meta.live = true;
			meta.gpuRange = true;
			meta.reservation = reservation;
			meta.slotTableOffset = slotTableOffset;
			meta.slotTableCount = (i == 0) ? slotCount : 0u; // 解放時のテーブル返却は先頭だけが担う
			_slotMeta[baseSlot + i] = meta;
			_instances.Set(baseSlot + i, MeshletInstanceGpu{});
			_prevTransforms.Set(baseSlot + i, MeshletInstancePrevGpu{});
			LogSlotChange(baseSlot + i);
		}
		AddReservation(requested);

		// メッシュレコード: 境界の差し替え(インポスタ = quad に木の球)があれば範囲専用、無ければメッシュと共有。
		uint32_t meshIndex{ 0 };
		if (boundsCenterRadiusOverride != nullptr)
		{
			MeshletMeshGpu owned{ BuildMeshRecord(mesh) };
			_maxHierarchyDepth = (std::max)(_maxHierarchyDepth, mesh.MeshletHierarchyDepth());
			std::memcpy(owned.boundsCenterRadius, boundsCenterRadiusOverride, sizeof(owned.boundsCenterRadius));
			meshIndex = AcquireOwnedMeshRecord(owned);
		}
		else
		{
			meshIndex = AcquireSharedMeshRecord(mesh);
		}
		_slotMeta[baseSlot].meshIndex = meshIndex; // 解放は先頭が担う(スロットテーブルと同じ)

		range.baseSlot = baseSlot;
		range.meshIndex = meshIndex;
		range.count = count;
		range.slotTableOffset = slotTableOffset;
		range.reservationPerInstance = reservation;

		// レコードの共通欄(BuildInstanceRecord のメッシュ由来部分と同じ)。
		const Vector3f center{ (mesh.BoundsMin() + mesh.BoundsMax()) * 0.5f };
		const Vector3f extent{ (mesh.BoundsMax() - mesh.BoundsMin()) * 0.5f };
		outTemplate.boundsCenterRadius[0] = center.GetX();
		outTemplate.boundsCenterRadius[1] = center.GetY();
		outTemplate.boundsCenterRadius[2] = center.GetZ();
		outTemplate.boundsCenterRadius[3] = std::sqrt(
			extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ())
			+ mesh.BoundsQuantizationSlack();
		outTemplate.cullInfoOffsetBytes = mesh.MeshletCullInfoOffsetBytes();
		outTemplate.totalMeshletCount = mesh.MeshletCount();
		outTemplate.vertexBufferSrv = mesh.VertexSrv();
		outTemplate.meshletBufferSrv = mesh.MeshletSrv();
		outTemplate.lodCount = static_cast<uint32_t>(mesh.MeshletLods().size());
		outTemplate.lodsOffsetBytes = mesh.MeshletLodsOffsetBytes();
		outTemplate.verticesOffsetBytes = mesh.MeshletVerticesOffsetBytes();
		outTemplate.trianglesOffsetBytes = mesh.MeshletTrianglesOffsetBytes();
		if (boundsCenterRadiusOverride != nullptr)
		{
			std::memcpy(outTemplate.boundsCenterRadius, boundsCenterRadiusOverride, sizeof(outTemplate.boundsCenterRadius));
		}
		outTemplate.slotTableOffset = slotTableOffset;
		outTemplate.pickingId = pickingId;
		outTemplate.meshIndex = meshIndex;
		// bit4 = Masked スロットを含む / bit5 = 植生の風(+bit2 = 常に moved)。一様スケール・非鏡映は生成側の契約。
		outTemplate.baseFlags = (hasMasked ? 0x10u : 0u) | (mesh.HasFoliageWind() ? (0x20u | 0x4u) : 0u);
		return range;
	}

	void MeshletScene::ReleaseGpuInstanceRange(const GpuInstanceRange& range)
	{
		if (!range.IsValid() || range.baseSlot + range.count > _slotMeta.size())
		{
			return;
		}
		// 二重解放の保険: 先頭が「この範囲の生存メンバ」でなければ何もしない(解放済みブロックが別の範囲/CPU
		// インスタンスへ再利用されている場合に、他人のスロットを消さない)。
		const SlotMeta& first{ _slotMeta[range.baseSlot] };
		if (!first.gpuRange || !first.live || first.slotTableOffset != range.slotTableOffset || first.slotTableCount == 0)
		{
			return;
		}
		// スロットテーブル(先頭が持つ)を返却: バケット参照を戻し番兵化、範囲を空きへ。
		{
			for (uint32_t i = 0; i < first.slotTableCount; ++i)
			{
				const uint32_t tableIndex{ first.slotTableOffset + i };
				if (tableIndex < _slots.Count())
				{
					ReleaseBucket(SlotBucketIndex(_slots.At(tableIndex).bucketWord));
					_slots.Set(tableIndex, SlotGpu{ .paramOffset = 0, .bucketWord = kSlotBucketUnused });
					_slotTextures.Set(tableIndex, MeshletSlotTexturesGpu{}); _slotUvDensity.Set(tableIndex, MeshletSlotEstimateGpu{});
				}
			}
			_freeSlotTableRanges.push_back(SlotTableRange{ first.slotTableOffset, first.slotTableCount });
		}
		ReleaseMeshRecord(first.meshIndex);
		// メンバを空きへ(全ゼロレコード = totalMeshletCount 0 で CsInstanceCull が素通り)。空きブロック表への返却は
		// 全メンバを無効化した後にまとめて行う(返却は末尾縮小で _slotMeta を縮め得るため、走査中に返さない)。
		uint32_t runStart{ 0 };
		uint32_t runCount{ 0 };
		std::vector<SlotBlock> freedRuns{};
		for (uint32_t i = 0; i < range.count; ++i)
		{
			const uint32_t slot{ range.baseSlot + i };
			SlotMeta& meta{ _slotMeta[slot] };
			if (!meta.gpuRange || !meta.live || meta.slotTableOffset != range.slotTableOffset)
			{
				if (runCount > 0)
				{
					freedRuns.push_back(SlotBlock{ runStart, runCount });
					runCount = 0;
				}
				continue; // 二重解放/範囲外の保険
			}
			_reservedMeshletTotal -= (std::min)(_reservedMeshletTotal, static_cast<uint64_t>(meta.reservation));
			meta = SlotMeta{};
			_instances.Set(slot, MeshletInstanceGpu{});
			_prevTransforms.Set(slot, MeshletInstancePrevGpu{});
			LogSlotChange(slot);
			if (runCount == 0)
			{
				runStart = slot;
			}
			++runCount;
		}
		if (runCount > 0)
		{
			freedRuns.push_back(SlotBlock{ runStart, runCount });
		}
		for (const SlotBlock& run : freedRuns)
		{
			ReturnSlotBlock(run.offset, run.count);
		}
	}

	uint32_t MeshletScene::AllocateSlotBlock(const uint32_t count)
	{
		// first-fit(offset 昇順なので低い index から埋まる = 到着順の関数で決定的)。
		for (size_t i = 0; i < _freeSlotBlocks.size(); ++i)
		{
			SlotBlock& block{ _freeSlotBlocks[i] };
			if (block.count >= count)
			{
				const uint32_t offset{ block.offset };
				block.offset += count;
				block.count -= count;
				if (block.count == 0)
				{
					_freeSlotBlocks.erase(_freeSlotBlocks.begin() + static_cast<std::ptrdiff_t>(i));
				}
				return offset;
			}
		}
		// 末尾に接する空きブロックは ReturnSlotBlock が常に縮めて消すので、ここでは素直に末尾へ追記する。
		const uint32_t offset{ static_cast<uint32_t>(_slotMeta.size()) };
		_slotMeta.resize(static_cast<size_t>(offset) + count);
		return offset;
	}

	void MeshletScene::ReturnSlotBlock(const uint32_t offset, const uint32_t count)
	{
		if (count == 0)
		{
			return;
		}
		const auto it{ std::lower_bound(_freeSlotBlocks.begin(), _freeSlotBlocks.end(), offset,
			[](const SlotBlock& block, const uint32_t value) { return block.offset < value; }) };
		const size_t index{ static_cast<size_t>(it - _freeSlotBlocks.begin()) };
		_freeSlotBlocks.insert(it, SlotBlock{ offset, count });
		// 後ろと合体
		if (index + 1 < _freeSlotBlocks.size()
			&& _freeSlotBlocks[index].offset + _freeSlotBlocks[index].count == _freeSlotBlocks[index + 1].offset)
		{
			_freeSlotBlocks[index].count += _freeSlotBlocks[index + 1].count;
			_freeSlotBlocks.erase(_freeSlotBlocks.begin() + static_cast<std::ptrdiff_t>(index + 1));
		}
		// 前と合体
		if (index > 0
			&& _freeSlotBlocks[index - 1].offset + _freeSlotBlocks[index - 1].count == _freeSlotBlocks[index].offset)
		{
			_freeSlotBlocks[index - 1].count += _freeSlotBlocks[index].count;
			_freeSlotBlocks.erase(_freeSlotBlocks.begin() + static_cast<std::ptrdiff_t>(index));
		}
		// 末尾に接したら台帳を縮める(レコード配列は high water のまま = 全ゼロの空きスロットとして残る)。
		const SlotBlock last{ _freeSlotBlocks.back() };
		if (static_cast<size_t>(last.offset) + last.count == _slotMeta.size())
		{
			_slotMeta.resize(last.offset);
			_freeSlotBlocks.pop_back();
		}
	}

	void MeshletScene::AddReservation(const uint64_t amount)
	{
		_reservedMeshletTotal += amount;
		if (_reservedMeshletTotal > kMaxVisibleMeshletCapacity && !_capacityWarned)
		{
			_capacityWarned = true;
			ZEN_LOG(LogMeshletScene, Warning,
				u8"[MeshletScene] 予約メッシュレット数 {Total} が上限 {Limit} を超過(容量は上限で頭打ち・超過分は描かれない)",
				_reservedMeshletTotal, kMaxVisibleMeshletCapacity);
		}
	}

	void MeshletScene::FlushUploads(RenderGraph& graph)
	{
		if (_meshes.Count() == 0)
		{
			_meshes.Set(0, MeshletMeshGpu{}); // 0 番(空き)は常にある = 全ゼロのインスタンスが読んでよい有効な SRV
		}
		_instances.Flush(graph);
		_meshes.Flush(graph);
		_prevTransforms.Flush(graph);
		_slots.Flush(graph);
		_slotTextures.Flush(graph);
		_slotUvDensity.Flush(graph);
		_wind.Flush(graph);
	}

	void MeshletScene::SetFoliageWind(const FoliageWindParams& params)
	{
		FoliageWindGpu gpu{};
		const float length{ std::sqrt(params.direction[0] * params.direction[0]
			+ params.direction[1] * params.direction[1] + params.direction[2] * params.direction[2]) };
		const float inv{ length > 1e-6f ? 1.0f / length : 0.0f };
		gpu.direction[0] = length > 1e-6f ? params.direction[0] * inv : 1.0f;
		gpu.direction[1] = params.direction[1] * inv;
		gpu.direction[2] = params.direction[2] * inv;
		gpu.speed = params.speed;
		gpu.time = params.time;
		gpu.prevTime = params.prevTime;
		gpu.gust = params.gust;
		gpu.strength = params.strength;
		_wind.Set(0, gpu);
		_windAmplitudeBound = params.strength > 0.0f ? params.strength * (1.0f + std::fabs(params.gust)) : 0.0f;
	}

	void MeshletScene::ApplyInstance(const MeshHandle handle, const MeshInstance& instance)
	{
		const uint32_t reservation{ ComputeReservation(*instance.mesh) };
		const uint32_t slotCount{ ComputeSlotCount(instance) };
		const uint32_t slot{ ResolveSlot(handle, reservation, slotCount) };
		SlotMeta& meta{ _slotMeta[slot] };
		meta.meshIndex = ResolveMeshRecord(meta.meshIndex, instance);

		bool moved{ false };
		const MeshletInstanceGpu record{ BuildInstanceRecord(instance, meta.slotTableOffset, meta.meshIndex, moved) };
		if (moved)
		{
			// 立てたスロットを覚えておき、次の Update で self-refresh して消灯する(EndFrame 後は
			// transform==prev になる。feature からの追加通知は不要)。
			_movedSlots.push_back(slot);
		}
		WriteSlotTable(meta, instance);
		_instances.Set(slot, record);
		_prevTransforms.Set(slot, BuildPrevRecord(instance));
		// 影のキャッシュ(Docs/Design/ShadowCache.md §4.1): 形が毎フレーム変わりうるものは常に動的。
		bool shadowVolatile{ instance.skinnedVertexSrv != 0 || instance.vertexBufferOverrideSrv != 0
			|| instance.overridePrevVertexSrv != 0 };
		for (const MeshMaterialBinding& binding : instance.slotMaterials)
		{
			shadowVolatile = shadowVolatile || (binding.masked && (binding.rtSurfaceContextReads & kRtSurfaceReadTime) != 0);
		}
		meta.shadowVolatile = shadowVolatile;
		LogSlotChange(slot);
	}

	void MeshletScene::LogSlotChange(const uint32_t slot)
	{
		_changeLog.push_back(slot);
		if (_changeLog.size() > _changeLogLimit)
		{
			// 古い半分を捨てる(読み落とした消費者は ReadChanges が false = 全部を数え直す)。
			const size_t drop{ _changeLog.size() / 2 };
			_changeLog.erase(_changeLog.begin(), _changeLog.begin() + static_cast<std::ptrdiff_t>(drop));
			_changeLogBase += drop;
		}
	}

	bool MeshletScene::TryGetShadowCacheSlot(const uint32_t slot, MeshletShadowCacheSlot& out) const
	{
		out = MeshletShadowCacheSlot{};
		if (slot >= _slotMeta.size() || !_slotMeta[slot].live)
		{
			return false;
		}
		const SlotMeta& meta{ _slotMeta[slot] };
		if (meta.gpuRange)
		{
			// GPU 直書き範囲(植生の散布・インポスタ): 形が主カメラの距離で変わる = 常に動的。境界は使わない。
			out.volatileShape = true;
			return true;
		}
		const MeshletInstanceGpu& record{ _instances.At(slot) };
		if (record.meshIndex == 0 || meta.meshIndex >= _meshes.Count())
		{
			return false;
		}
		// transform のハッシュ(FNV-1a。ビット列で比べる = 同じ値なら同じ)。
		uint64_t key{ 14695981039346656037ull };
		const auto* modelBytes{ reinterpret_cast<const unsigned char*>(record.model) };
		for (size_t i = 0; i < sizeof(record.model); ++i)
		{
			key = (key ^ modelBytes[i]) * 1099511628211ull;
		}
		out.transformKey = key;
		constexpr uint32_t kFlagSkinned{ 0x8u };
		constexpr uint32_t kFlagHasMasked{ 0x10u };
		constexpr uint32_t kFlagFoliageWind{ 0x20u };
		const MeshRecordEntry* const entry{ meta.meshIndex < _meshEntries.size() ? &_meshEntries[meta.meshIndex] : nullptr };
		// 専用のメッシュレコード(スキン・頂点の差し替え)は頂点がインスタンスごと = 常に動的。
		out.volatileShape = meta.shadowVolatile || (record.flags & (kFlagSkinned | kFlagFoliageWind)) != 0
			|| entry == nullptr || entry->mesh == nullptr;
		out.masked = (record.flags & kFlagHasMasked) != 0;
		if (entry != nullptr && entry->mesh != nullptr && entry->mesh->IsPaged())
		{
			out.streamIndex = entry->mesh->StreamingHandle().index;
		}
		// ワールドの AABB = |M| × ローカルの半分の大きさ(中心は M × 中心)。model は列優先(m[c * 4 + r])。
		const MeshletMeshGpu& mesh{ _meshes.At(meta.meshIndex) };
		const float* m{ record.model };
		for (uint32_t r = 0; r < 3; ++r)
		{
			const float center{ m[0 * 4 + r] * mesh.aabbCenter[0] + m[1 * 4 + r] * mesh.aabbCenter[1]
				+ m[2 * 4 + r] * mesh.aabbCenter[2] + m[3 * 4 + r] };
			const float extent{ std::fabs(m[0 * 4 + r]) * mesh.aabbExtent[0] + std::fabs(m[1 * 4 + r]) * mesh.aabbExtent[1]
				+ std::fabs(m[2 * 4 + r]) * mesh.aabbExtent[2] };
			out.aabbMin[r] = center - extent;
			out.aabbMax[r] = center + extent;
		}
		return true;
	}

	void MeshletScene::ReleaseHandleSlot(const uint64_t handleRaw)
	{
		const auto it{ _handleToSlot.find(handleRaw) };
		if (it != _handleToSlot.end())
		{
			FreeSlot(it->second);
			_handleToSlot.erase(it);
		}
	}

	uint32_t MeshletScene::ResolveSlot(const MeshHandle handle, const uint32_t reservation, const uint32_t slotCount)
	{
		uint32_t slot{ kInvalidSlot };
		if (const auto it{ _handleToSlot.find(RawHandle(handle)) }; it != _handleToSlot.end())
		{
			slot = it->second;
			SlotMeta& meta{ _slotMeta[slot] };
			if (meta.live && (meta.reservation != reservation || meta.slotTableCount != slotCount))
			{
				// SetMesh でメッシュが変わった等 = 形状 realloc。スロット index 自体は再利用する
				// (index 安定 = 深度タイ勝者もフレーム間安定)。
				FreeSlot(slot, false); // 空きブロック表へ戻さず、この index のまま取り直す
			}
		}
		if (slot == kInvalidSlot)
		{
			slot = AllocateSlotBlock(1);
			_slotMeta[slot] = SlotMeta{};
			_handleToSlot[RawHandle(handle)] = slot;
		}
		SlotMeta& meta{ _slotMeta[slot] };
		if (!meta.live)
		{
			meta.handleRaw = RawHandle(handle);
			meta.reservation = reservation;
			meta.slotTableOffset = AllocateSlotTable(slotCount);
			meta.slotTableCount = slotCount;
			meta.live = true;
			meta.gpuRange = false;
			AddReservation(reservation);
		}
		return slot;
	}

	void MeshletScene::WriteSlotTable(const SlotMeta& meta, const MeshInstance& instance)
	{
		// 旧エントリのバケット参照を戻してから新エントリで取り直す(in-place 更新。
		// 未初期化/解放済み領域は番兵 bucketWord=0xFFFFFFFF を ReleaseBucket が無視する)。
		for (uint32_t i = 0; i < meta.slotTableCount; ++i)
		{
			const uint32_t tableIndex{ meta.slotTableOffset + i };
			if (tableIndex < _slots.Count())
			{
				ReleaseBucket(SlotBucketIndex(_slots.At(tableIndex).bucketWord));
			}
		}
		for (uint32_t i = 0; i < meta.slotTableCount; ++i)
		{
			const MeshMaterialBinding& binding{ i < instance.slotMaterials.size()
				? instance.slotMaterials[i]
				: instance.slotMaterials.front() };
			_slots.Set(meta.slotTableOffset + i, SlotGpu{
				.paramOffset = binding.paramOffset,
				.bucketWord = AcquireSlotBucketWord(binding),
			});
			_slotTextures.Set(meta.slotTableOffset + i, SlotDebugTexture(binding));
			_slotUvDensity.Set(meta.slotTableOffset + i, instance.mesh != nullptr ? SlotDebugUvDensity(*instance.mesh, i) : MeshletSlotEstimateGpu{});
		}
	}

	void MeshletScene::FreeSlot(const uint32_t slot, const bool returnToFreeList)
	{
		SlotMeta& meta{ _slotMeta[slot] };
		ZEN_CHECK(meta.live);
		// バケット参照を戻す(スロットテーブルの CPU ミラーから旧バケット index を引く)。
		for (uint32_t i = 0; i < meta.slotTableCount; ++i)
		{
			const uint32_t tableIndex{ meta.slotTableOffset + i };
			if (tableIndex < _slots.Count())
			{
				ReleaseBucket(SlotBucketIndex(_slots.At(tableIndex).bucketWord));
				// 未使用エントリはバケット語を**番兵(0xFFFFFFFF)**にする。ゼロだと「bucket 0 への実参照」と
				// 区別できず、範囲再利用時の参照巻き戻しが bucket 0 を誤って減算する(ReleaseBucket は範囲外を無視)。
				_slots.Set(tableIndex, SlotGpu{ .paramOffset = 0, .bucketWord = kSlotBucketUnused });
					_slotTextures.Set(tableIndex, MeshletSlotTexturesGpu{}); _slotUvDensity.Set(tableIndex, MeshletSlotEstimateGpu{});
			}
		}
		_freeSlotTableRanges.push_back(SlotTableRange{ meta.slotTableOffset, meta.slotTableCount });
		_reservedMeshletTotal -= (std::min)(_reservedMeshletTotal, static_cast<uint64_t>(meta.reservation));
		ReleaseMeshRecord(meta.meshIndex);
		meta.meshIndex = 0;
		meta.live = false;
		meta.reservation = 0;
		meta.slotTableCount = 0;
		// **空きスロットは全ゼロレコード**(totalMeshletCount==0)。CsInstanceCull が最初にガードして
		// 不可視マーカーを書く = 以降のパスから完全に見えない(garbage SRV を読まない)。
		_instances.Set(slot, MeshletInstanceGpu{});
		_prevTransforms.Set(slot, MeshletInstancePrevGpu{});
		LogSlotChange(slot);
		if (returnToFreeList)
		{
			ReturnSlotBlock(slot, 1); // 末尾縮小で _slotMeta が縮み得る = meta 参照はこれ以降使わない
		}
	}

	const MeshletInstanceGpu* MeshletScene::FindInstanceRecord(const MeshHandle handle) const
	{
		const auto it{ _handleToSlot.find(RawHandle(handle)) };
		return it != _handleToSlot.end() && it->second < _instances.Count() ? &_instances.At(it->second) : nullptr;
	}

	uint32_t MeshletScene::AcquireSharedMeshRecord(const StaticMeshRenderResource& mesh)
	{
		if (const auto it{ _sharedMeshRecords.find(&mesh) }; it != _sharedMeshRecords.end())
		{
			MeshRecordEntry& entry{ _meshEntries[it->second] };
			if (entry.serial == mesh.Serial())
			{
				++entry.refCount;
				return it->second;
			}
			// 同じアドレスに別の世代(作り直し)。古い記録は残りの参照が返すまで生かし、表の引き先だけ新しい記録へ移す。
		}
		const uint32_t index{ AcquireOwnedMeshRecord(BuildMeshRecord(mesh)) };
		_maxHierarchyDepth = (std::max)(_maxHierarchyDepth, mesh.MeshletHierarchyDepth());
		_meshEntries[index].mesh = &mesh;
		_meshEntries[index].serial = mesh.Serial();
		_sharedMeshRecords[&mesh] = index;
		return index;
	}

	uint32_t MeshletScene::AcquireOwnedMeshRecord(const MeshletMeshGpu& record)
	{
		if (_meshEntries.empty())
		{
			_meshEntries.resize(1); // 0 番 = 空き(配らない)
			_meshes.Set(0, MeshletMeshGpu{});
		}
		uint32_t index{ 0 };
		if (!_freeMeshIndices.empty())
		{
			index = _freeMeshIndices.back();
			_freeMeshIndices.pop_back();
		}
		else
		{
			index = static_cast<uint32_t>(_meshEntries.size());
			_meshEntries.emplace_back();
		}
		_meshEntries[index] = MeshRecordEntry{ .mesh = nullptr, .serial = 0, .refCount = 1 };
		_meshes.Set(index, record);
		++_liveMeshRecords;
		return index;
	}

	void MeshletScene::ReleaseMeshRecord(const uint32_t index)
	{
		if (index == 0 || index >= _meshEntries.size() || _meshEntries[index].refCount == 0)
		{
			return;
		}
		MeshRecordEntry& entry{ _meshEntries[index] };
		if (--entry.refCount > 0)
		{
			return;
		}
		if (entry.mesh != nullptr)
		{
			// 引き先がこの記録のときだけ外す(作り直しで新しい記録へ移っていれば触らない)。
			if (const auto it{ _sharedMeshRecords.find(entry.mesh) }; it != _sharedMeshRecords.end() && it->second == index)
			{
				_sharedMeshRecords.erase(it);
			}
		}
		entry = MeshRecordEntry{};
		// 全ゼロへ戻す。同じフレームで番号を再利用しても、記録の書き込みとそれを指すインスタンスの書き込みは同じ
		// アップロード(FlushUploads)で GPU に届く = 読み手は新旧の混ざった組を見ない(インスタンススロットの再利用と同じ)。
		_meshes.Set(index, MeshletMeshGpu{});
		_freeMeshIndices.push_back(index);
		--_liveMeshRecords;
	}

	uint32_t MeshletScene::ResolveMeshRecord(const uint32_t current, const MeshInstance& instance)
	{
		const bool currentOwned{ current != 0 && current < _meshEntries.size() && _meshEntries[current].mesh == nullptr };
		if (NeedsOwnedMeshRecord(instance))
		{
			const MeshletMeshGpu record{ BuildOwnedMeshRecord(instance) };
			if (currentOwned)
			{
				_meshes.Set(current, record); // 専用は書き直すだけ(スキンの境界は毎フレーム変わる)
				return current;
			}
			ReleaseMeshRecord(current);
			return AcquireOwnedMeshRecord(record);
		}
		const StaticMeshRenderResource& mesh{ *instance.mesh };
		if (!currentOwned && current != 0 && current < _meshEntries.size()
			&& _meshEntries[current].mesh == &mesh && _meshEntries[current].serial == mesh.Serial())
		{
			return current; // 同じメッシュの共有の記録のまま
		}
		const uint32_t next{ AcquireSharedMeshRecord(mesh) }; // 先に取る(同じ記録なら参照 0 を経由しない)
		ReleaseMeshRecord(current);
		return next;
	}

	uint32_t MeshletScene::AllocateSlotTable(const uint32_t count)
	{
		// first-fit(スロットテーブルは 1〜数エントリの小片。合体はしない=断片は同サイズ再利用で回る)。
		for (size_t i = 0; i < _freeSlotTableRanges.size(); ++i)
		{
			if (_freeSlotTableRanges[i].count >= count)
			{
				const uint32_t offset{ _freeSlotTableRanges[i].offset };
				_freeSlotTableRanges[i].offset += count;
				_freeSlotTableRanges[i].count -= count;
				if (_freeSlotTableRanges[i].count == 0)
				{
					_freeSlotTableRanges[i] = _freeSlotTableRanges.back();
					_freeSlotTableRanges.pop_back();
				}
				return offset;
			}
		}
		const uint32_t offset{ _slotTableHighWater };
		_slotTableHighWater += count;
		return offset;
	}

	uint32_t MeshletScene::AcquireBucket(const rhi::PipelineHandle pipeline,
		const rhi::PipelineHandle maskedRasterPipeline, const rhi::PipelineHandle maskedShadowPipeline,
		const bool twoSided, const uint32_t materialInfo)
	{
		// 生存バケットの一致 → 参照追加。バケット同一性は resolve PSO(= マテリアルソース)× 両面フラグ × 影の Masked PSO の有無
		// (同一ソースで片面/両面が混在し得る = TwoSided はソースに焼かれない product フラグ)。
		// 影の PSO の有無を同一性に含める理由: 同じソースハッシュでも cook の新旧で有無が違いうる(SourceHash は生成ソースの
		// ハッシュで成果物の有無を含まない)。上書きで揃えると、後から登録された binding で影の担当(GPU か CPU の packet か)が
		// 変わり、CPU 側の判定(binding の PSO の有無)とずれて影が欠ける / 二重になる(Docs/Design/MeshletShadowMasked.md §3.3)。
		// masked ラスタ PSO は同じマテリアル由来なので常に一致する(念のため上書きで揃える)。
		const uint8_t twoSidedFlag{ twoSided ? uint8_t{ 1 } : uint8_t{ 0 } };
		const bool hasShadow{ maskedShadowPipeline.IsValid() };
		for (size_t i = 0; i < _resolveBuckets.size(); ++i)
		{
			if (_bucketRefCounts[i] > 0 && _resolveBuckets[i] == pipeline && _twoSidedBuckets[i] == twoSidedFlag
				&& _maskedShadowBuckets[i].IsValid() == hasShadow)
			{
				++_bucketRefCounts[i];
				_maskedRasterBuckets[i] = maskedRasterPipeline;
				_maskedShadowBuckets[i] = maskedShadowPipeline;
				_bucketMaterialInfo[i] = materialInfo; // 同一 PSO = 同一マテリアルソース = 同じ値で上書き
				return static_cast<uint32_t>(i);
			}
		}
		// 死にバケット(無効化済み)の index を再利用 → 無ければ追記。
		for (size_t i = 0; i < _resolveBuckets.size(); ++i)
		{
			if (_bucketRefCounts[i] == 0)
			{
				_resolveBuckets[i] = pipeline;
				_maskedRasterBuckets[i] = maskedRasterPipeline;
				_maskedShadowBuckets[i] = maskedShadowPipeline;
				_twoSidedBuckets[i] = twoSidedFlag;
				_bucketMaterialInfo[i] = materialInfo;
				_bucketRefCounts[i] = 1;
				return static_cast<uint32_t>(i);
			}
		}
		_resolveBuckets.push_back(pipeline);
		_maskedRasterBuckets.push_back(maskedRasterPipeline);
		_maskedShadowBuckets.push_back(maskedShadowPipeline);
		_twoSidedBuckets.push_back(twoSidedFlag);
		_bucketMaterialInfo.push_back(materialInfo);
		_bucketRefCounts.push_back(1);
		return static_cast<uint32_t>(_resolveBuckets.size() - 1);
	}

	uint32_t MeshletScene::AcquireSlotBucketWord(const MeshMaterialBinding& binding)
	{
		const bool masked{ binding.masked && binding.visBufferMaskPipeline.IsValid() };
		const uint32_t bucket{ AcquireBucket(binding.resolvePipeline,
			masked ? binding.visBufferMaskPipeline : rhi::PipelineHandle{},
			masked ? binding.meshletShadowMaskPipeline : rhi::PipelineHandle{}, binding.twoSided,
			PackBucketMaterialInfo(binding.shaderCostDwords, binding.rtDefaultMaterialLayout)) };
		return PackSlotBucketWord(bucket, masked, binding.twoSided);
	}

	void MeshletScene::ReleaseBucket(const uint32_t index)
	{
		if (index >= _bucketRefCounts.size() || _bucketRefCounts[index] == 0)
		{
			return; // ゼロ埋めスロットテーブル(bucketWord=0 で ref 済みでない)の保険
		}
		if (--_bucketRefCounts[index] == 0)
		{
			// PSO はホットリロードで破棄され得る。dangling を draw しないよう無効化する
			// (リゾルブパスは無効ハンドルをスキップ。index は後続の新規マテリアルが再利用)。
			_resolveBuckets[index] = rhi::PipelineHandle{};
			_maskedRasterBuckets[index] = rhi::PipelineHandle{};
			_maskedShadowBuckets[index] = rhi::PipelineHandle{};
			_twoSidedBuckets[index] = 0;
			_bucketMaterialInfo[index] = 0;
		}
	}
}
