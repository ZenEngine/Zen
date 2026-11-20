#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/GpuSceneArray.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;
	class PsoCache;
	class GpuUploadManager;

	/** palette 1 joint ぶん(row-major 3x4。Skinning.slang の 48B レコードと 1:1)。 */
	struct SkinningPaletteRecord final
	{
		float rows[12];
	};
	static_assert(sizeof(SkinningPaletteRecord) == 48);

	/** スキンインスタンス(スキン済み VB ×2 ping-pong の所有単位)。 */
	struct SkinnedInstance final
	{
		const SkinnedMeshRenderResource* source{ nullptr }; // 非所有(RenderMeshSystem が所有)
		rhi::BufferHandle skinnedVb[2]{}; // 各: 32B ヘッダ + 頂点容量×16B(UAV|SRV)
		uint32_t vertexCount{ 0 };        // バッファ容量(全 LOD の最大頂点数=切替で再確保しない)
		uint32_t lodVertexCount{ 0 };     // 現 LOD の dispatch 頂点数(≦ vertexCount)
		uint32_t lodIndex{ 0 };           // 現在の離散 LOD(0 = 最詳細。SetLod で切替)
		uint32_t paletteOffset{ 0 };      // _palettes 内の先頭 joint index
		uint32_t jointCount{ 0 };         // 現 LOD の skin joint 数
		uint32_t paletteCapacity{ 0 };    // palette 区画の確保数(全 LOD の最大 joint 数)
		// dst 量子化窓(各スロットのヘッダと同値)。Acquire で両スロット=cook の quantBounds。
		// SetFrameBounds が毎フレーム cur スロットだけ張り替える(prev は自分のヘッダを保持した
		// ままなので velocity のデコードは壊れない)。
		float quantBias[2][3]{};
		float quantStep[2]{ 0.0f, 0.0f };
		uint8_t curIndex{ 0 };            // ping-pong(BeginFrame で flip)
		bool firstFrame{ true };          // prev 未確定 = prev として cur を提出する(LOD 切替でも立て直す)
		bool paletteValid{ false };       // SetPalette 済み(未設定はバインドポーズ=identity で埋め済み)
		bool palettePosed{ false };       // palette 区画にポーズが入っている(SetPalette で立ち、ClearPalette で落ちる)
		// レイトレースの BLAS(AcquireRayTracingBlas が初めて求められたときに作る。更新可能 = 毎フレーム refit)。
		// LOD 切替で頂点数・インデックスが変わるので作り直す。
		rhi::AccelStructHandle rayTracingBlas{};
		uint32_t rayTracingBlasLod{ 0 };
		bool rayTracingBlasBuilt{ false }; // 1 回目のビルドを要求済み(以後は refit)
	};
	using SkinningHandle = dod::slot_map_key64<SkinnedInstance>;

	class MeshFeature;          // ZnRenderer/MeshFeature.h
	class RenderMeshSystem;     // ZnRenderer/RenderMeshSystem.h
	struct MeshInstance;
	using MeshHandle = dod::slot_map_key64<MeshInstance>; // MeshFeature.h と同じ別名
	struct MeshMaterialBinding; // ZnRenderer/MeshFeature.h
	struct RenderAssetKey;      // ZnRenderer/RenderAssetKey.h

	/**
	* コンピュートスキニング(pre-skinning cache)の feature。per-instance のスキン済み頂点バッファ
	* (ソースと同一 16B パック+32B ヘッダ)×2 と palette 配列を所有し、SkinningPass(CS)を積む。
	*
	* **フレームグローバル契約**(RenderPipeline::Render は view ごとに呼ばれる):
	*  - `AddPasses(graph, frameIndex)` は同一 frameIndex での再呼び出しを no-op にする =
	*    そのシーンをそのフレームで最初に描く RenderGraph だけが flip+dispatch する。
	*    後続 view / プローブキャプチャの graph は完成済み SRV を読むだけ。
	*  - 複数 RenderGraph 間の順序は**同一 Graphics キューへの submit 順(FIFO)**が保証する。
	*    async compute 化する場合はフェンス設計が必要(現状は同一キュー前提)。
	*/
	class ZNRENDERER_API SkinningFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"SkinningFeature" };

		SkinningFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache);
		~SkinningFeature();
		SkinningFeature(const SkinningFeature&) = delete;
		SkinningFeature& operator=(const SkinningFeature&) = delete;

		/** インスタンス確保(VB×2 生成+ヘッダ書き込み+palette を bind=identity 相当で初期化)。 */
		[[nodiscard]] SkinningHandle Acquire(const SkinnedMeshRenderResource* source);
		void Release(SkinningHandle handle);

		/**
		* フレーム冒頭に 1 回だけ ping-pong を flip する(同 frameIndex の再呼び出しは no-op)。
		* binder の SyncSkinnedPoses が GetFrameState を読む**前**に呼ぶこと(描画より前=CPU 側)。
		*/
		void BeginFrame(uint64_t frameIndex);

		/** palette(row-major 3x4 × jointCount)を設定する(毎フレーム。単位は m・シーングローバル)。 */
		void SetPalette(SkinningHandle handle, Span<const SkinningPaletteRecord> palette);
		/**
		* palette を「変形なし」(identity)へ戻す。ポーズの供給が無いフレームに呼ぶ(SetPalette は永続なので、戻さないと
		* 最後のポーズで固まる)。既に変形なしなら何もしない = 毎フレーム呼んでよい。区画全体(全 LOD の最大 joint 数)を戻す。
		*/
		void ClearPalette(SkinningHandle handle);

		/**
		* 今フレームのポーズ境界(ローカル球)から cur バッファの dst 量子化窓を張り直す
		* (BeginFrame 後・AddPasses 前 = binder の UpdateSkinnedFrames が毎フレーム呼ぶ)。
		* cook の quantBounds は自 FBX のクリップしか sweep できない — 別 FBX のクリップや root 移動で
		* ポーズが cook AABB の外へ出ると clamp(メッシュが境界面へ張り付く)になるため、窓を追従させる。
		* 窓が前フレームと同一ならヘッダ再アップロードはしない。ヘッダは GpuUploadManager 経由なので、
		* **今フレームの描画 submit より前に Flush される位置**から呼ぶこと(遅れると CS の書き込み(新窓)と
		* ヘッダ(旧窓)が 1 フレーム食い違い、メッシュが 2 フレーム前との境界差ぶんずれる)。
		*/
		void SetFrameBounds(SkinningHandle handle, const Vector3f& centerLocal, float radiusLocal);

		/**
		* 離散 LOD の切替(SkinnedMeshLod.md)。skin joint 集合と dispatch 頂点数が変わる。
		* 切替フレームは prev が別 LOD の頂点なので firstFrame に戻す(velocity ゼロ=1 フレームだけ)。
		* palette は呼び出し側(binder)が同フレーム内に新 LOD の組で SetPalette し直す契約。
		*/
		void SetLod(SkinningHandle handle, uint32_t lodIndex);

		/** フレームで最初のグラフだけが実処理(palette Flush+全インスタンス dispatch)。 */
		void AddPasses(RenderGraph& graph, uint64_t frameIndex);

		/** 現フレームの cur/prev SRV(BeginFrame 後に有効。MeshFeature::SetSkinnedFrameState へ渡す)。 */
		struct FrameState final
		{
			uint32_t curSrv{ 0 };
			uint32_t prevSrv{ 0 };
		};
		[[nodiscard]] FrameState GetFrameState(SkinningHandle handle) const;

		[[nodiscard]] bool IsEmpty() const noexcept { return _instances.empty(); }

		/** インスタンスの読み取り(テスト用。無効ハンドルは null)。 */
		[[nodiscard]] const SkinnedInstance* GetInstance(SkinningHandle handle) const { return _instances.get(handle); }

		//--- コマンド(RenderCommandList。§7-7)の宛先。**ゲーム側(結線層)の入口はこれと、毎フレームの入力(ApplySkinFrame)だけ** ---
		/**
		* スキンメッシュ 1 件の状態(作る / 資産の差し替え / 材質 / 姿勢)。無ければ作り、あれば置き換える。描画物 1 つ =
		* MeshFeature のインスタンス(表示ジオメトリ)+ この Feature のインスタンス(スキン済みの頂点)。両方をここで作り / 外す。
		* 資産はキーで指す(資産の表の FindSkinned で引く)。適用の直後の表示とスキニングは LOD0。毎フレームの値(ポーズ・境界・
		* LOD)は SkinFrameUpdate(入力)が同じ ID で運ぶ。materials は全 LOD で共有。
		*/
		void SetSkinnedMesh(SkinnedMeshObjectId id, const RenderAssetKey& mesh, std::vector<MeshMaterialBinding> materials,
			const Matrix44f& transform, uint32_t pickingId, uint32_t randomSeed);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveSkinnedMesh(SkinnedMeshObjectId id);
		/** 選択中のスキンメッシュの一覧を入れ替える(差分ではない。無い ID は飛ばす)。 */
		void SetSkinnedMeshSelection(std::vector<SkinnedMeshObjectId> selection);
		/** 表示ジオメトリを置く Feature と、資産の表(どちらも非所有)。コマンドの適用が使う。RenderScene が作る時に渡す。 */
		void BindScene(MeshFeature& meshes, const RenderMeshSystem& meshSystem) noexcept
		{
			_meshes = &meshes;
			_meshSystem = &meshSystem;
		}
		/** packet 経路の描画物のハンドルを引く(ApplySkinFrame が ID から辿る)。無い ID / 旧世代は false。 */
		[[nodiscard]] bool TryGetObject(SkinnedMeshObjectId id, MeshHandle& outMesh, SkinningHandle& outSkinning) const noexcept;
		/** packet 経路で作られて生きているスキンメッシュの数(テスト・診断用)。 */
		[[nodiscard]] size_t ObjectCount() const noexcept { return _objects.Count(); }

		/** レイトレース用の今フレームの BLAS(RayTracingScene が毎フレーム 1 回求める)。 */
		struct RayTracingBlas final
		{
			rhi::AccelStructHandle blas{};   // 無効 = このフレームは載せない(非対応・無効ハンドル・生成失敗)
			bool needsBuild{ false };        // true = 初回ビルド(BuildBlas)、false = refit(UpdateBlas)
			rhi::BufferHandle vertexBuffer{}; // 今フレームのスキン済み頂点(cur)。ビルド/refit の頂点の差し替え先
			/** BLAS の snorm 生値(s/32767)→ ローカル位置(cur の量子化窓)。TLAS のインスタンス変換に合成する。 */
			Matrix44f dequantTransform{ Matrix44f::Identity };
		};
		/**
		* このインスタンスの BLAS を返す(無ければ mesh のトポロジ(インデックス・submesh)で更新可能な BLAS を作る)。
		* mesh は今の LOD の表示ジオメトリ(MeshInstance::mesh)。頂点は今フレームのスキン済み頂点で、
		* ビルド/refit はスキニングのパスより後(同じキューの後続パス)で記録すること。
		*/
		[[nodiscard]] RayTracingBlas AcquireRayTracingBlas(SkinningHandle handle, const StaticMeshRenderResource& mesh);

	private:
		/** packet 経路のスキンメッシュ 1 つが持つ内部ハンドル。 */
		struct SkinnedObject final
		{
			MeshHandle mesh{};
			SkinningHandle skinning{};
		};
		RenderObjectTable<SkinnedMeshObjectId, SkinnedObject> _objects{}; // RenderObjectId → ハンドル
		MeshFeature* _meshes{ nullptr };                // 表示ジオメトリを置く Feature(非所有)
		const RenderMeshSystem* _meshSystem{ nullptr }; // 資産の表(非所有)

		void ReleaseBuffers(SkinnedInstance& instance);

		/** overflow readback リング 1 スロットの管理(提出フレームを記録し、N フレーム後に読む)。 */
		struct OverflowSlot final
		{
			uint64_t frameIndex{ 0 };
			bool armed{ false };
		};

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		rhi::PipelineHandle _pipeline{};
		TGpuSceneArray<SkinningPaletteRecord> _palettes;
		rhi::BufferHandle _overflowCounter{};  // uint 1 個(量子化範囲超過の頂点数。毎フレーム読み戻してクリア)
		rhi::BufferHandle _overflowReadback{}; // 4B × MaxFramesInFlight リング(BeginFrame の poll が読む)
		rhi::BufferHandle _overflowZero{};     // counter クリア用のゼロ定数(コピー元)
		OverflowSlot _overflowSlots[rhi::MaxFramesInFlight]{};
		uint32_t _lastOverflowCount{ 0 };      // エッジトリガ警告用(継続中はスパムしない)
		dod::slot_map<SkinnedInstance> _instances{};
		uint32_t _paletteHighWater{ 0 }; // 単純 bump(解放は再利用しない。キャラ数規模では十分 @TODO 圧縮)
		uint64_t _lastBeginFrame{ ~0ull };
		uint64_t _lastPassFrame{ ~0ull };
	};
}
