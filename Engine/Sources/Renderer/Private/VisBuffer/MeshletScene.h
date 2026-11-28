#pragma once
#include <ZnRenderer/GpuSceneArray.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/MeshletSceneTypes.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	class RenderGraph;
	class MeshStreamer;

	/**
	* 影のキャッシュ(Docs/Design/ShadowCache.md §4.1)がスロットを静的 / 動的に分けるための情報(MeshletScene::TryGetShadowCacheSlot)。
	* volatileShape = 形が毎フレーム変わりうる(スキン・植生の風・頂点の差し替え・GPU 直書き範囲・Time を読む Masked)= 常に動的。
	*/
	struct MeshletShadowCacheSlot final
	{
		float aabbMin[3]{};  // ワールドの AABB(未変形メッシュの AABB × transform)
		float aabbMax[3]{};
		uint64_t transformKey{ 0 };          // transform(列 4 本)のハッシュ。変われば「動いた」(境界が同じでも)
		uint32_t streamIndex{ 0xFFFFFFFFu }; // ページ化メッシュの登録番号(MeshStreamingHandle::index。0xFFFFFFFF = ページ化でない)
		bool volatileShape{ false };
		bool masked{ false };                // Masked のスロットを含む(マスクの値・テクスチャで形が変わる)
	};

	/**
	* メッシュレット GPU 駆動のインスタンスレコード(80B・シェーダ MeshletGpuScene.slang の LoadMeshletInstance と 1:1)。
	* 個体の値だけを持ち、メッシュの値はメッシュレコードの表(MeshletMeshGpu)を meshIndex で引く
	* (Docs/Design/MaterialObjectContext.md §3.1 M1)。model は Matrix44f のカラムメジャーそのまま。
	* **全ゼロ = 空きスロット**(meshIndex 0 = 表の全ゼロの記録 = totalMeshletCount 0 を CsInstanceCull がガードする)。
	* maxScale は保存しない(シェーダが列の長さから出す)。
	*/
	struct MeshletInstanceGpu final
	{
		float model[16];             // byte 0  : Matrix44f(列 4 本)
		uint32_t meshIndex;          // byte 64 : メッシュレコードの番号(0 = 空き)
		uint32_t pickingId;          // byte 68 : GPU ピッキング ID(0 = 対象外。VisBuffer payload から直引きする)
		uint32_t flags;              // byte 72 : bit0=非一様スケール bit1=ミラー bit2=moved bit3=スキン bit4=hasMasked
		uint32_t slotTableOffset;    // byte 76 : スロットテーブル(要素 index)。materialSlot を足して引く
	};
	static_assert(sizeof(MeshletInstanceGpu) == 80);

	/**
	* メッシュレコード(80B・シェーダ MeshletGpuScene.slang と 1:1)。同じメッシュ(リソースの世代)を使う全インスタンスで 1 つ。
	* スキン・頂点差し替え(地形・海のノード)のインスタンスは自分用の記録を 1 つ持つ(頂点バッファと境界がインスタンスごと)。
	* 表の 0 番は全ゼロ(空き)。
	*/
	struct MeshletMeshGpu final
	{
		float boundsCenterRadius[4]{}; // byte 0  : ローカル球(カリング。スキン = 毎フレームの swept 境界)
		float aabbCenter[3]{};         // byte 16 : ローカル AABB の中心(未変形メッシュ。Object Bounds)
		uint32_t cullInfoOffsetBytes{ 0 }; // byte 28 : クラスタ LOD DAG。0 = DAG 無し
		float aabbExtent[3]{};         // byte 32 : ローカル AABB の半分の大きさ
		uint32_t totalMeshletCount{ 0 };   // byte 44 : 全クラスタ数。0 = 空き
		uint32_t vertexBufferSrv{ 0 };     // byte 48
		uint32_t meshletBufferSrv{ 0 };
		uint32_t lodCount{ 0 };
		uint32_t lodsOffsetBytes{ 0 };
		uint32_t verticesOffsetBytes{ 0 }; // byte 64
		uint32_t trianglesOffsetBytes{ 0 };
		// byte 72: 階層カリングの木(メッシュレット SRV からの相対バイト。0 = 木なし。MeshletHierarchyCull.md §2.1)。
		// 凍結契約の共有ローダは読まない(カリングのシェーダだけが生で読む)。
		uint32_t hierarchyOffsetBytes{ 0 };
		uint32_t reserved{ 0 };
	};
	static_assert(sizeof(MeshletMeshGpu) == 80);

	/**
	* 前フレームの transform(80B・MeshletInstanceGpu と同 index の並列配列)。occlusion カリングは
	* 「前フレーム HZB × 前フレーム行列 × **前フレーム位置**」で判定する(動体対応。二相オクルージョンの
	* 原典 [Haar & Aaltonen 2015] "GPU-Driven Rendering Pipelines" の相1と同じ空間の閉じ方)。
	* 別配列にするのは、MeshletInstanceGpu(128B)が cook 済み resolve DXIL と共有する凍結契約だから。
	*/
	struct MeshletInstancePrevGpu final
	{
		float model[16];      // byte 0  : 前フレーム Matrix44f(prevValid=false は現 transform で代用)
		float maxScale{ 0 };  // byte 64 : 前フレーム列の最大長(球半径の換算)
		// byte 68: スキンの前フレーム頂点バッファ(0 = 非スキン)。velocity がスキン時の prev 位置を
		// これで読む(cur とヘッダ=格子は同一)。旧パディング領域への追加=サイズ 80B 不変で
		// エンジンシェーダ(MeshletGpuScene/MeshletVelocity.slang)再ビルドのみ・cook 資産に影響なし。
		uint32_t prevVertexBufferSrv{ 0 };
		float _pad[2]{};
	};
	static_assert(sizeof(MeshletInstancePrevGpu) == 80);

	/**
	* 植生の風(Foliage.md M4)。32B・シェーダ FoliageWindGpu(ZnShaders.Scene.FoliageWind)と 1:1。
	* フレームに 1 レコード(index 0)。全メッシュレット消費者が同じ値を読む = 変位が経路間で一致する。
	*/
	struct FoliageWindGpu final
	{
		float direction[3]{ 1.0f, 0.0f, 0.0f }; // ワールド(正規化)
		float speed{ 1.0f };
		float time{ 0.0f };
		float prevTime{ 0.0f };
		float gust{ 0.5f };
		float strength{ 0.0f }; // 0 = 無風(シェーダは早期 return)
	};
	static_assert(sizeof(FoliageWindGpu) == 32);

	/** 風の CPU 側パラメータ(RenderPipeline が毎フレーム渡す。将来は Engine の風コンポーネントが真実)。 */
	struct FoliageWindParams final
	{
		float direction[3]{ 1.0f, 0.0f, 0.0f };
		float speed{ 1.0f };
		float time{ 0.0f };
		/** このビューの履歴画像を描いたときの time(動きベクトルの前フレームの形。呼び出し側がビューごとに持つ)。 */
		float prevTime{ 0.0f };
		float gust{ 0.5f };
		float strength{ 1.0f };
	};

	/**
	* メッシュレット対応インスタンスの**永続 GPU シーン**(DEFAULT ヒープ常駐+差分更新。
	* レコードは永続配置で、変わったスロットだけを書き戻す)。旧: 毎フレーム全再構築+Upload ヒープ直読み。
	*
	* - スロットは**永続**(フリーリスト再利用)。空きスロットは全ゼロレコード(totalMeshletCount==0)で
	*   シェーダがガードする。InstanceCount() は穴込みの high water(シェーダの走査上限)。
	* - 差分は MeshFeature の dirty キュー(Acquire/SetTransform/SetMesh/SetPickingId/Release)を
	*   Update が消費して CPU ミラーへ適用し、FlushUploads が CopyBuffer パスとして graph へ積む。
	*   **FlushUploads は読みパス(カリング等)より前に、フレーム 1 回呼ぶこと**(RenderPipeline が呼ぶ)。
	* - moved フラグ(velocity)の消灯は self-refresh: moved を立てたスロットを覚えておき、次の Update で
	*   再適用する(EndFrame 後は transform==prev になり自然に消える。feature 側の追加通知は不要)。
	* - スロット割り当ては到着順で決定的(フリーリスト再利用も含めイベント履歴の関数)= 深度タイの
	*   勝者が静的シーンでフレーム間安定、の設計を維持する。
	*/
	/**
	* スロットごとの、テクスチャストリーミングの見積もりの入力(デバッグビュー用。DebugView.slang が同じ並びで読む。32 B)。
	* uvDensity = cook の UV0 の密度(0 = 不明)。箱 = 見積もりが距離を測る箱(サブメッシュが自分の箱を持てばその箱、無ければメッシュ全体。
	* 物体空間)。boxValid = 0 なら箱なし。
	*/
	/** スロットごとの、マテリアルのストリーミング対象のテクスチャの SRV 番号(デバッグビュー用。8 枚ぶん・無い所は 0xFFFFFFFF。32 B)。 */
	struct MeshletSlotTexturesGpu final
	{
		uint32_t srvs[8]{ 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu };
	};
	static_assert(sizeof(MeshletSlotTexturesGpu) == 32);

	struct MeshletSlotEstimateGpu final
	{
		float uvDensity{ 0.0f };
		float boxCenter[3]{};
		float boxHalfExtent[3]{};
		uint32_t boxValid{ 0 };
	};
	static_assert(sizeof(MeshletSlotEstimateGpu) == 32);

	class ZNRENDERER_API MeshletScene final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"MeshletScene" };

		/** streamer = メッシュのページストリーミング(null = ページ化メッシュは根の切り口だけで描く。例: 植生の焼き込み用の小さなシーン)。 */
		explicit MeshletScene(rhi::Device& device, MeshStreamer* streamer = nullptr)
			: _device{ device }
			, _streamer{ streamer }
			, _instances{ device, u8"MeshletSceneInstances" }
			, _meshes{ device, u8"MeshletSceneMeshes" }
			, _prevTransforms{ device, u8"MeshletScenePrevTransforms" }
			, _slots{ device, u8"MeshletSceneSlotTable" }
			, _slotTextures{ device, u8"MeshletSceneSlotTexture" }
			, _slotUvDensity{ device, u8"MeshletSceneSlotUvDensity" }
			, _wind{ device, u8"MeshletSceneFoliageWind" } {}

		/**
		* 植生の風を今フレームの値に更新する(Update/FlushUploads より前に、描画するビューごと)。prevTime は
		* 呼び出し側(CollectDrawLists)が渡す「そのビューの履歴を描いたときの time」(velocity が前フレームの変位を
		* 同じ式で再評価するため。シーンで 1 つの「前回呼び出し」では複数ビュー・描画の飛びで履歴と食い違う)。
		*/
		void SetFoliageWind(const FoliageWindParams& params);
		/**
		* 風の振幅 |強さ × (1 + ガスト·sin)| の上界(シェーダ FoliageWindAmplitudeBound と同じ式。0 = 無風 / 未設定)。
		* カリングが植生の境界を広げる量と、法錐を無効にするかの入力(MeshletRevision.md A2 / A3)。
		* 前フレームの形(velocity・相1 の遮蔽)も今フレームの強さ・ガストで評価されるので、今の値だけで足りる。
		*/
		[[nodiscard]] float FoliageWindAmplitudeBound() const noexcept { return _windAmplitudeBound; }
		/** 風レコード(32B)の raw SRV(0xFFFFFFFF = 未設定 = シェーダは無風)。Srv() は毎フレーム pull する規約。 */
		[[nodiscard]] uint32_t FoliageWindSrv() const noexcept
		{
			return _wind.Count() > 0 ? _wind.Srv() : 0xFFFFFFFFu;
		}

		/**
		* 八面体インポスタ(Foliage.md M6)のビルボード基準: メインビューのカメラ位置とアトラス分割。全メッシュレット
		* 消費者(HW/SW ラスタ・リゾルブ)が同じ値で quad を正対させる(影/プローブビューもメインカメラ基準 = v1)。
		* viewsPerAxis 0 = インポスタ無し(頂点フックは素通り)。フレーム 1 回、パス構築より前に。
		*/
		void SetImpostorView(const Vector3f& cameraPos, uint32_t viewsPerAxis) noexcept
		{
			_impostorCameraPos = cameraPos;
			_impostorViewsPerAxis = viewsPerAxis;
		}
		[[nodiscard]] const Vector3f& ImpostorCameraPos() const noexcept { return _impostorCameraPos; }
		[[nodiscard]] uint32_t ImpostorViewsPerAxis() const noexcept { return _impostorViewsPerAxis; }

		/** メッシュのページストリーミング(null 可)。カリングが常駐表・要求の印を、GBuffer が使用 / 要求リストを使う。 */
		[[nodiscard]] MeshStreamer* Streamer() const noexcept { return _streamer; }

		/** MeshFeature の差分キューを消費して CPU ミラーへ適用する(冪等: 2 回目はキュー空)。 */
		void Update(const MeshFeature& meshes);

		/** ステージ済み差分の GPU コピーを graph へ積む(差分ゼロなら何も積まない)。読みパスより前に。 */
		void FlushUploads(RenderGraph& graph);

		/**
		* **GPU 直書きのスロット範囲**(Foliage.md M7 第 2 版)。count 個の連続スロットを予約し、レコードの
		* メッシュ由来の共通欄(outTemplate)を返す。以後この範囲のレコードは**GPU の生成 compute が毎フレーム書く**
		* (CPU ミラーは全ゼロのまま。配列の再確保/全量アップロードで範囲がゼロに戻っても次フレームで復元される
		* = 生成は毎フレーム全セルを書き直す契約)。スロットテーブル(materialSlot → paramOffset/bucket)は
		* 範囲で 1 組を CPU が持ち、レコードは全員それを参照する。予約容量は count × 予約数(可視リスト/args)。
		*/
		/** boundsCenterRadiusOverride: 範囲の境界球を差し替える(インポスタ = quad に木の球)。範囲専用のメッシュレコードになる。 */
		[[nodiscard]] GpuInstanceRange AcquireGpuInstanceRange(const StaticMeshRenderResource& mesh,
			Span<const MeshMaterialBinding> slotMaterials, uint32_t count, uint32_t pickingId,
			GpuInstanceRangeTemplate& outTemplate, const float* boundsCenterRadiusOverride = nullptr);
		/**
		* 範囲を解放する(レコードはゼロ = 空き。スロットは空きブロック表へ戻り、範囲/CPU インスタンスの双方が再利用する)。
		* 予約容量が kMaxVisibleMeshletCapacity を超える要求は Acquire が拒否する(無効範囲を返す = 描かれない)。
		*/
		void ReleaseGpuInstanceRange(const GpuInstanceRange& range);

		/**
		* スロットの変化の記録(影のキャッシュの無効化。Docs/Design/ShadowCache.md §4.1)。適用・解放・GPU 直書き範囲の取得 / 解放の
		* たびにスロット番号を 1 件積む(同じスロットが何度も載りうる)。番号は単調な通し番号(ChangeSequence)で、消費者は
		* 前回読んだ位置から ReadChanges で読む。古い記録は上限を超えると捨てる(false = 読み落とし = 消費者は全部を数え直す)。
		*/
		[[nodiscard]] uint64_t ChangeSequence() const noexcept { return _changeLogBase + _changeLog.size(); }
		[[nodiscard]] bool ReadChanges(uint64_t fromSequence, Span<const uint32_t>& outSlots) const noexcept
		{
			if (fromSequence < _changeLogBase || fromSequence > ChangeSequence())
			{
				outSlots = {};
				return false;
			}
			const size_t offset{ static_cast<size_t>(fromSequence - _changeLogBase) };
			outSlots = Span<const uint32_t>{ _changeLog.data() + offset, _changeLog.size() - offset };
			return true;
		}
		/** 変化の記録の上限(超えたら古い半分を捨てる)。テストが小さくして読み落としの経路を踏む。 */
		void SetChangeLogLimitForTest(const size_t limit) noexcept { _changeLogLimit = (std::max)(limit, size_t{ 2 }); }
		/** スロットの影のキャッシュの情報。生存していない(空き)スロットは false。 */
		[[nodiscard]] bool TryGetShadowCacheSlot(uint32_t slot, MeshletShadowCacheSlot& out) const;
		/** スロットの Masked のマテリアルのパラメータブロック(paramOffset)を列挙する(影のキャッシュがブロックの版を見る)。 */
		template<typename TFunc>
		void ForEachMaskedParamOffset(const uint32_t slot, TFunc&& func) const
		{
			if (slot >= _slotMeta.size() || !_slotMeta[slot].live)
			{
				return;
			}
			const SlotMeta& meta{ _slotMeta[slot] };
			for (uint32_t i = 0; i < meta.slotTableCount; ++i)
			{
				const uint32_t tableIndex{ meta.slotTableOffset + i };
				if (tableIndex < _slots.Count())
				{
					const SlotGpu& entry{ _slots.At(tableIndex) };
					if (entry.bucketWord != kSlotBucketUnused && (entry.bucketWord & kSlotBucketMasked) != 0)
					{
						func(entry.paramOffset);
					}
				}
			}
		}

		/** 穴込みの high water(シェーダの走査上限。空きスロットはシェーダ側ガードで空回り)。 */
		[[nodiscard]] uint32_t InstanceCount() const noexcept { return _instances.Count(); }
		[[nodiscard]] uint32_t InstancesSrv() const noexcept { return _instances.Srv(); }
		/** メッシュレコードの表(MeshletMeshGpu 80B)。インスタンスを読むシェーダは InstancesSrv と組で渡す。 */
		[[nodiscard]] uint32_t MeshesSrv() const noexcept { return _meshes.Srv(); }
		/** handle のインスタンスレコードの CPU ミラー(経路に無ければ null。テスト・デバッグ用)。 */
		[[nodiscard]] const MeshletInstanceGpu* FindInstanceRecord(MeshHandle handle) const;
		/** スロットのインスタンスレコードの CPU ミラー(slot < InstanceCount()。テスト・デバッグ用)。 */
		[[nodiscard]] const MeshletInstanceGpu& InstanceRecordAt(const uint32_t slot) const { return _instances.At(slot); }
		/** メッシュレコードの CPU ミラー(GPU と Flush 済みなら一致。テスト・デバッグ用)。 */
		[[nodiscard]] const MeshletMeshGpu& MeshRecord(const uint32_t index) const { return _meshes.At(index); }
		/** 共有のメッシュレコードのメッシュ(専用の記録・空き・範囲外は null。stats.Meshlet の可視リストの書き出し用)。 */
		[[nodiscard]] const StaticMeshRenderResource* MeshRecordResource(const uint32_t index) const
		{
			return index < _meshEntries.size() && _meshEntries[index].refCount > 0 ? _meshEntries[index].mesh : nullptr;
		}
		/** メッシュレコードの表の high water(空きを含む)。 */
		[[nodiscard]] uint32_t MeshRecordCount() const noexcept { return static_cast<uint32_t>(_meshEntries.size()); }
		/** 表の生存数(0 番の空きを除く。テスト・統計用)。 */
		[[nodiscard]] uint32_t LiveMeshRecordCount() const noexcept { return _liveMeshRecords; }
		/** 前フレーム transform 配列(80B/instance)。occlusion カリングの前フレーム空間判定用。 */
		[[nodiscard]] uint32_t PrevTransformsSrv() const noexcept { return _prevTransforms.Srv(); }
		/** スロットテーブル(uint2 = {パラメータブロック offset bytes, バケット index})。リゾルブが引く。 */
		[[nodiscard]] uint32_t SlotsSrv() const noexcept { return _slots.Srv(); }
		/**
		* スロットテーブルと同じ index で引く「そのスロットのマテリアルの先頭テクスチャ(慣例でアルベド)の bindless SRV」
		* (4B/要素。0xFFFFFFFF = テクスチャなし)。テクスチャストリーミングのデバッグ表示専用で、描画は読まない。
		*/
		[[nodiscard]] uint32_t SlotTexturesSrv() const noexcept { return _slotTextures.Srv(); }
		/**
		* MeshFeature のインスタンス(ハンドルを持つもの)が使っている GPU スロットを列挙する: fn(スロット番号, ハンドルの生の値)。
		* GPU が書く範囲(植生など。ハンドルが無い)と空きスロットは呼ばない。
		*/
		template <typename Fn>
		void ForEachHandleSlot(Fn&& fn) const
		{
			for (size_t slot{ 0 }; slot < _slotMeta.size(); ++slot)
			{
				const SlotMeta& meta{ _slotMeta[slot] };
				if (meta.live && !meta.gpuRange && meta.handleRaw != 0)
				{
					fn(static_cast<uint32_t>(slot), meta.handleRaw);
				}
			}
		}
		/** スロットごとの見積もりの入力(MeshletSlotEstimateGpu 32B。スロットテーブルと同じ index)。MeshUvDensity / PrimitiveDistance ビュー用。 */
		[[nodiscard]] uint32_t SlotUvDensitySrv() const noexcept { return _slotUvDensity.Srv(); }

		/**
		* 永続バッファの **グラフ追跡ハンドル**(1 グラフ 1 import。GpuSceneArray::TrackedHandle)。
		* シェーダは bindless index(上の *Srv())で直読みするが、**async compute のカリング**は upload copy
		* との順序を RenderGraph に張らせる必要がある = 読みパスが `builder.Read(handle, SrvCompute)` で
		* 宣言する(宣言なし = wait edge なし = 並走する compute が書き込み途中のレコードを読む)。
		* 論理的に非破壊(追跡状態の登録のみ)なので const。
		*/
		[[nodiscard]] RGBufferHandle InstancesHandle(RenderGraph& graph) const { return _instances.TrackedHandle(graph); }
		/** メッシュレコードの表の追跡ハンドル(InstancesHandle と同じ規約。async compute の読みは両方を宣言する)。 */
		[[nodiscard]] RGBufferHandle MeshesHandle(RenderGraph& graph) const { return _meshes.TrackedHandle(graph); }
		[[nodiscard]] RGBufferHandle PrevTransformsHandle(RenderGraph& graph) const { return _prevTransforms.TrackedHandle(graph); }
		[[nodiscard]] RGBufferHandle SlotsHandle(RenderGraph& graph) const { return _slots.TrackedHandle(graph); }

		/**
		* リゾルブバケット(ユニークな resolve PSO の集合)。index は永続(スロットテーブルが参照)。
		* 参照が 0 になったバケットは**無効ハンドル**になり(ホットリロードで PSO が破棄され得るため
		* dangling を draw しない)、後続の新規マテリアルが index を再利用する。リゾルブパスは
		* 無効ハンドルをスキップする(既存挙動)。
		*/
		[[nodiscard]] Span<const rhi::PipelineHandle> ResolveBuckets() const noexcept
		{
			return Span<const rhi::PipelineHandle>{ _resolveBuckets.data(), _resolveBuckets.size() };
		}

		/**
		* バケット別のマテリアル情報(ShaderComplexity / TexelDensity デバッグビュー専用。描画は読まない)。
		* index = スロットテーブルのバケット index(SlotBucketIndex)。パックは:
		*   bit 0..23 = cook 済み G-Buffer PS の DXIL dword 数(0 = エンジン組み込み/既定マテリアル)
		*   bit 24    = パラメータブロックが既定レイアウト(GpuMaterial 32B)= アルベド index を読める
		* 専用 GPU バッファを持たず DebugViewPass のパス定数へ先頭 32 バケット分だけ載せる(デバッグ表示専用の制限)。
		*/
		[[nodiscard]] Span<const uint32_t> BucketMaterialInfo() const noexcept
		{
			return Span<const uint32_t>{ _bucketMaterialInfo.data(), _bucketMaterialInfo.size() };
		}

		/** BucketMaterialInfo のパック(シェーダ側 DebugView.slang の復号と対で変更すること)。 */
		[[nodiscard]] static constexpr uint32_t PackBucketMaterialInfo(
			const uint32_t shaderCostDwords, const bool defaultLayout) noexcept
		{
			const uint32_t cost{ shaderCostDwords > 0xFFFFFFu ? 0xFFFFFFu : shaderCostDwords };
			return cost | (defaultLayout ? (1u << 24) : 0u);
		}

		/**
		* バケットと並列の masked ラスタ PSO(エンジン MS + cook 産マスク評価 PS のメッシュ PSO)。
		* 無効 = opaque バケット。VisBufferPass が有効バケットだけバケット毎 DispatchMeshIndirect する。
		*/
		[[nodiscard]] Span<const rhi::PipelineHandle> MaskedRasterBuckets() const noexcept
		{
			return Span<const rhi::PipelineHandle>{ _maskedRasterBuckets.data(), _maskedRasterBuckets.size() };
		}

		/**
		* バケットと並列のメッシュレット影の Masked PSO(MaterialVertexPath::MeshletShadowMask)。無効 = opaque バケット、
		* または Masked でも影の PSO が無い(そのスロットの影は CPU 側が従来経路の packet で描く)。
		* MeshletShadowPass の深度の経路が有効バケットだけバケット毎 DispatchMeshIndirect する(Docs/Design/MeshletShadowMasked.md)。
		*/
		[[nodiscard]] Span<const rhi::PipelineHandle> MaskedShadowBuckets() const noexcept
		{
			return Span<const rhi::PipelineHandle>{ _maskedShadowBuckets.data(), _maskedShadowBuckets.size() };
		}

		/**
		* スロットテーブルのバケット語(SlotGpu::bucketWord。シェーダ MeshletGpuScene.slang の
		* MeshletSlotBucket / MeshletSlotBucketHasFlag と対で変更すること):
		*   bit 0..23 = バケット index(0xFFFFFF = 未使用)
		*   bit 24    = masked(opaque ラスタはスキップし、バケット毎のマスク評価 PS が描く。SW/hybrid は HW へ強制)
		*   bit 25    = TwoSided(opaque ラスタは cull None の別 dispatch が描く。SW は背面を巻き順反転で描く)
		* フラグはバケットの性質だがスロット側に焼く = ラスタ/カリングは既に読んでいるスロットレコード 1 回で
		* 判定でき、バケット数に上限が無い(かつての 32bit バケットマスクはバケット 32 以降を黙って opaque/片面に落とした)。
		* 全体 0xFFFFFFFF = 未使用番兵(フラグも立って見えるので判定側は必ず番兵を先に除く)。
		*/
		static constexpr uint32_t kSlotBucketIndexMask{ 0x00FFFFFFu };
		static constexpr uint32_t kSlotBucketMasked{ 1u << 24 };
		static constexpr uint32_t kSlotBucketTwoSided{ 1u << 25 };
		static constexpr uint32_t kSlotBucketUnused{ 0xFFFFFFFFu };

		[[nodiscard]] static constexpr uint32_t PackSlotBucketWord(
			const uint32_t bucket, const bool masked, const bool twoSided) noexcept
		{
			return (bucket & kSlotBucketIndexMask) | (masked ? kSlotBucketMasked : 0u) | (twoSided ? kSlotBucketTwoSided : 0u);
		}
		[[nodiscard]] static constexpr uint32_t SlotBucketIndex(const uint32_t word) noexcept
		{
			return word & kSlotBucketIndexMask;
		}

		/** 生存バケットに masked が 1 つでもあるか(false なら opaque 経路は masked 判定ごと省く = 追加コストゼロ)。 */
		[[nodiscard]] bool HasMaskedBuckets() const noexcept
		{
			for (size_t i = 0; i < _maskedRasterBuckets.size(); ++i)
			{
				if (_bucketRefCounts[i] > 0 && _maskedRasterBuckets[i].IsValid())
				{
					return true;
				}
			}
			return false;
		}
		/**
		* 生存バケットのうち masked ラスタ PSO が有効なものの数 = VisBufferRaster が opaque の起動に加えて出すバケット毎の
		* DispatchMeshIndirect の本数(VisBufferPass::CollectMaskedBuckets と同じ条件)。stats.Meshlet のログ用。描画側は
		* HasMaskedBuckets / MaskedRasterBuckets を使う。
		*/
		[[nodiscard]] uint32_t MaskedBucketCount() const noexcept
		{
			uint32_t count{ 0 };
			for (size_t i = 0; i < _maskedRasterBuckets.size(); ++i)
			{
				count += (_bucketRefCounts[i] > 0 && _maskedRasterBuckets[i].IsValid()) ? 1u : 0u;
			}
			return count;
		}
		/** 生存バケット(参照 > 0)の数。stats.Meshlet のログ用(masked の数を全体に対して読むため)。 */
		[[nodiscard]] uint32_t LiveBucketCount() const noexcept
		{
			uint32_t count{ 0 };
			for (const uint32_t refCount : _bucketRefCounts)
			{
				count += refCount > 0 ? 1u : 0u;
			}
			return count;
		}
		/** 生存バケットに TwoSided が 1 つでもあるか(Foliage.md M1。false なら cull None の別 dispatch を出さない)。 */
		[[nodiscard]] bool HasTwoSidedBuckets() const noexcept
		{
			for (size_t i = 0; i < _twoSidedBuckets.size(); ++i)
			{
				if (_bucketRefCounts[i] > 0 && _twoSidedBuckets[i] != 0)
				{
					return true;
				}
			}
			return false;
		}
		/** バケット bucket は TwoSided か(リゾルブのバケット毎定数 gResolveTwoSided)。範囲外 = false。 */
		[[nodiscard]] bool IsTwoSidedBucket(const uint32_t bucket) const noexcept
		{
			return bucket < _twoSidedBuckets.size() && _bucketRefCounts[bucket] > 0 && _twoSidedBuckets[bucket] != 0;
		}
		/**
		* 可視リスト/args の容量上限(カリング系の一時バッファは capacity × 数バイトをビュー毎に確保する)。
		* 超過分のスロットはシェーダの端数ガード(slot >= capacity)で描かれない。GPU 直書き範囲はこの上限を
		* 超える要求自体を拒否し、CPU インスタンスの合計が超えた場合は公開値だけを丸める(警告は 1 回)。
		*/
		static constexpr uint32_t kMaxVisibleMeshletCapacity{ 1u << 23 };

		/**
		* 登録されたメッシュの階層カリングの木の最大の深さ(根 = 0)。段ごとの走査(MeshletHierarchyCull.md §8.1)が積む段数 = これ + 1。
		* 単調に増える(メッシュを外しても下げない。段が余るだけで結果は変わらない)。
		*/
		[[nodiscard]] uint32_t MaxHierarchyDepth() const noexcept { return _maxHierarchyDepth; }

		/** 可視リスト/args の容量(生存インスタンスの予約数合計。差分で増減。kMaxVisibleMeshletCapacity で頭打ち)。 */
		[[nodiscard]] uint32_t VisibleMeshletCapacity() const noexcept
		{
			return static_cast<uint32_t>((std::min)(_reservedMeshletTotal, static_cast<uint64_t>(kMaxVisibleMeshletCapacity)));
		}

	private:
		/** スロットテーブル 1 要素(8B・シェーダの raw ロードと 1:1)。bucketWord は PackSlotBucketWord。 */
		struct SlotGpu final
		{
			uint32_t paramOffset{ 0 };
			uint32_t bucketWord{ 0 };
		};
		static_assert(sizeof(SlotGpu) == 8);

		/** 永続スロットの CPU メタデータ(解放・バケット参照の巻き戻しに必要な情報)。 */
		struct SlotMeta final
		{
			uint64_t handleRaw{ 0 };      // 所有ハンドル(moved self-refresh の逆引き)
			uint32_t reservation{ 0 };    // capacity への寄与
			uint32_t slotTableOffset{ 0 };
			uint32_t slotTableCount{ 0 };
			uint32_t meshIndex{ 0 };      // メッシュレコード(0 = 無し。GPU 範囲は先頭だけが持つ)
			bool live{ false };
			bool gpuRange{ false };       // GPU 直書き範囲の一員(FreeSlot/self-refresh の対象外)
			bool shadowVolatile{ false }; // 影のキャッシュで常に動的(頂点の差し替え・Time を読む Masked。ApplyInstance が決める)
		};

		/** メッシュレコードの CPU 台帳(表と同じ index)。共有の記録は (メッシュ, 世代) で引く。 */
		struct MeshRecordEntry final
		{
			const StaticMeshRenderResource* mesh{ nullptr }; // 共有の記録のキー(専用は null)
			uint64_t serial{ 0 };
			uint32_t refCount{ 0 };
		};

		struct SlotTableRange final
		{
			uint32_t offset;
			uint32_t count;
		};

		/** 空きスロットの連続ブロック(offset 昇順・隣接は合体済み)。 */
		struct SlotBlock final
		{
			uint32_t offset;
			uint32_t count;
		};

		void ApplyInstance(MeshHandle handle, const MeshInstance& instance);
		/** 共有のメッシュレコードを取る(参照 +1。無ければ作る)。 */
		[[nodiscard]] uint32_t AcquireSharedMeshRecord(const StaticMeshRenderResource& mesh);
		/** 専用のメッシュレコード(参照 1)を取って record を書く。 */
		[[nodiscard]] uint32_t AcquireOwnedMeshRecord(const MeshletMeshGpu& record);
		/** 参照 -1。0 になったら全ゼロへ戻して番号を空きへ(0 番・範囲外は無視)。 */
		void ReleaseMeshRecord(uint32_t index);
		/** スロットのメッシュレコードを instance に合わせる(共有 / 専用の切り替え・専用の書き直し)。 */
		[[nodiscard]] uint32_t ResolveMeshRecord(uint32_t current, const MeshInstance& instance);
		/** handle にスロットがあれば解放して map から外す(released / 経路離脱の共通経路)。 */
		void ReleaseHandleSlot(uint64_t handleRaw);
		/** 永続スロットの解決: 新規 alloc / 形状(予約数・slot 数)が変わったら同 index で realloc。 */
		[[nodiscard]] uint32_t ResolveSlot(MeshHandle handle, uint32_t reservation, uint32_t slotCount);
		/** スロットテーブルを in-place 更新(旧エントリのバケット参照を戻してから取り直す)。 */
		void WriteSlotTable(const SlotMeta& meta, const MeshInstance& instance);
		/** returnToFreeList=false は同 index で取り直す realloc 用(空きブロック表へ戻さない)。 */
		void FreeSlot(uint32_t slot, bool returnToFreeList = true);
		/** count 個の連続空きスロットを取る(first-fit → 無ければ末尾追記。末尾に接する空きは返却時に縮めて消してある)。 */
		[[nodiscard]] uint32_t AllocateSlotBlock(uint32_t count);
		/** 連続スロットを空きブロック表へ戻す(隣接合体。末尾に接したら _slotMeta を縮める)。 */
		void ReturnSlotBlock(uint32_t offset, uint32_t count);
		/** 予約数の加算(uint64 で数え、公開容量の上限超過を 1 回だけ警告する)。 */
		void AddReservation(uint64_t amount);
		[[nodiscard]] uint32_t AllocateSlotTable(uint32_t count);
		[[nodiscard]] uint32_t AcquireBucket(rhi::PipelineHandle pipeline, rhi::PipelineHandle maskedRasterPipeline,
			rhi::PipelineHandle maskedShadowPipeline, bool twoSided, uint32_t materialInfo);
		void ReleaseBucket(uint32_t index);
		/** binding のバケットを取り(参照 +1)、スロットテーブルへ書くバケット語(index + masked/TwoSided)を返す。 */
		[[nodiscard]] uint32_t AcquireSlotBucketWord(const MeshMaterialBinding& binding);

		rhi::Device& _device;
		MeshStreamer* _streamer{ nullptr };
		TGpuSceneArray<MeshletInstanceGpu> _instances;
		TGpuSceneArray<MeshletMeshGpu> _meshes;       // メッシュレコードの表(0 番 = 空き)
		std::vector<MeshRecordEntry> _meshEntries{};  // _meshes と同じ index の台帳
		std::vector<uint32_t> _freeMeshIndices{};
		std::unordered_map<const StaticMeshRenderResource*, uint32_t> _sharedMeshRecords{}; // メッシュ → index(世代は台帳で照合)
		uint32_t _liveMeshRecords{ 0 };
		TGpuSceneArray<MeshletInstancePrevGpu> _prevTransforms;
		TGpuSceneArray<SlotGpu> _slots;
		TGpuSceneArray<MeshletSlotTexturesGpu> _slotTextures; // _slots と同じ index(SlotTexturesSrv)
		TGpuSceneArray<MeshletSlotEstimateGpu> _slotUvDensity; // _slots と同じ index(SlotUvDensitySrv)
		TGpuSceneArray<FoliageWindGpu> _wind; // 1 レコード(植生の風)
		float _windAmplitudeBound{ 0.0f };
		Vector3f _impostorCameraPos{ 0.0f, 0.0f, 0.0f }; // インポスタのビルボード基準(メインカメラ)
		uint32_t _impostorViewsPerAxis{ 0 };

		std::unordered_map<uint64_t, uint32_t> _handleToSlot{}; // MeshHandle(raw) → 永続スロット
		std::vector<SlotMeta> _slotMeta{};
		std::vector<SlotBlock> _freeSlotBlocks{}; // 空きスロット(単一/範囲の共通台帳。同じ slot を二重に配らない)
		std::vector<uint32_t> _bucketMaterialInfo{};       // バケット並列。デバッグビュー専用(描画は読まない)
		std::vector<SlotTableRange> _freeSlotTableRanges{}; // first-fit(要素数は小さい前提・合体なし)
		uint32_t _slotTableHighWater{ 0 };

		std::vector<rhi::PipelineHandle> _resolveBuckets{};
		std::vector<rhi::PipelineHandle> _maskedRasterBuckets{}; // 並列配列(無効 = opaque バケット)
		std::vector<rhi::PipelineHandle> _maskedShadowBuckets{}; // 並列配列(無効 = opaque / 影の PSO 無し)
		std::vector<uint8_t> _twoSidedBuckets{};                 // 並列配列(1 = TwoSided バケット)
		std::vector<uint32_t> _bucketRefCounts{};

		std::vector<uint32_t> _movedSlots{}; // moved(bit2)を立てたスロット(次 Update で self-refresh)
		/** スロットの変化を 1 件積む(ChangeSequence)。上限を超えたら古い半分を捨てる。 */
		void LogSlotChange(uint32_t slot);
		std::vector<uint32_t> _changeLog{};  // 変化したスロット(_changeLogBase からの通し番号)
		uint64_t _changeLogBase{ 0 };
		size_t _changeLogLimit{ size_t{ 1 } << 20 };
		uint64_t _reservedMeshletTotal{ 0 }; // 生存スロットの予約数合計(桁あふれしないよう 64bit)
		bool _capacityWarned{ false };
		uint32_t _maxHierarchyDepth{ 0 }; // 登録されたメッシュの木の最大の深さ(単調増加)
	};
}
