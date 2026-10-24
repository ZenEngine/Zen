#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnRenderer/TerrainGenerationRef.h>
#include <ZnTerrainCook/BrushApply.h> // TerrainBrushParams / TerrainBrushStamp(純関数の型。cook と共有)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	class ShaderLibrary;
	class PsoCache;
	class RenderGraph;
	class TerrainFeature;

	/**
	* ブラシの円のプレビュー(エディタ実機。TerrainBrushSubsystem が毎フレーム置き、SceneOverlay の
	* TerrainBrushRingPass が地表へ描く)。中心・半径はスタンプと同じ値。translation = 地形 entity の平行移動。
	*/
	struct TerrainBrushPreview final
	{
		bool enabled{ false };
		float centerX{ 0.0f };
		float centerZ{ 0.0f };
		float radius{ 0.0f };
		float innerRadius{ 0.0f };
		float color[4]{ 0.92f, 0.92f, 0.92f, 1.0f };
		Vector3f translation{ 0.0f, 0.0f, 0.0f };
	};

	/** 合成済み高さの非同期読み戻しの結果(セクタ 1 つ・float32 257²・地形ローカルの m)。 */
	struct TerrainComposedReadback final
	{
		uint32_t sectorX{ 0 };
		uint32_t sectorZ{ 0 };
		std::vector<float> heights{};
	};

	/**
	* 地形の**編集セッション**(ProceduralLandscape.md §3 L1-b)。エディタ実機で編集レイヤー(Paint 層 1 枚)を
	* GPU 上で合成し、cooked ノードテクスチャ(高さ R16 / WorldData Slope・Curvature R8)を**その場で上書き**する。
	* cook と同じ純関数(EditLayerCompose / WorldDataBuild / DownsampleTerrainNode)を GPU に写しているので、
	* 保存 → 再 cook の結果とバイト一致する(RendererTests TerrainEditGpuTest が固定)。
	*
	* 持ち物(LOD0 セクタごと): base R32F(取り込み高さ m = product の物理 chunk)/ delta R16_SINT(Paint 層)/
	* composed R32F(合成結果)。dirty セクタだけ (1) 合成 → (2) WorldData 再計算 → (3) 祖先ノードを 2:1 間引き
	* → (4) TerrainFeature::MarkNodeDirty(頂点再生成・地表再合成)。cooked product / ResTerrain は触らない
	* (保存は delta を読み戻して C# の EditLayer bulk へ)。物理の更新は Engine 側(ReadbackComposed)。
	*/
	class ZNRENDERER_API TerrainEditSession final
	{
	public:
		TerrainEditSession(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
			TerrainFeature& terrainFeature);
		~TerrainEditSession();
		TerrainEditSession(const TerrainEditSession&) = delete;
		TerrainEditSession& operator=(const TerrainEditSession&) = delete;

		/**
		* セッション開始。lod0Heights = LOD0 セクタを record 採番順(z 外側 x 内側)に連結した float32 257²
		* (= product の物理 chunk)。heightAlpha/heightUnit = Paint 層のパラメータ。
		*/
		[[nodiscard]] bool Begin(const TerrainRenderResource& terrain, Span<const float> lod0Heights,
			float heightAlpha, float heightUnit);
		/** 世代を保持して開始(通常経路)。セッションが生きている間その世代は破棄されない(ResourceGenerationSwap.md §2.6)。 */
		[[nodiscard]] bool Begin(TerrainGenerationRef hold, Span<const float> lod0Heights,
			float heightAlpha, float heightUnit);
		void End();
		[[nodiscard]] bool IsActive() const noexcept { return _terrain != nullptr; }
		[[nodiscard]] const TerrainRenderResource* Terrain() const noexcept { return _terrain; }

		/** Paint 層の差分をセクタ丸ごと書く(int16 257²。読み戻した bulk の復元/テスト用)。dirty になる。 */
		void UploadDelta(uint32_t sectorX, uint32_t sectorZ, Span<const int16_t> delta);
		/**
		* セッション開始時点で既に Paint 層に入っていた差分 D0 を登録する。cooked(= Begin に渡した高さ)は既に D0 を
		* 含んで合成済みなので、base := cooked − alpha·unit·D0 に戻してから delta = D0 を置く(二重適用を防ぐ)。
		* 合成の float 演算順の関係で cooked と 1 ulp 違い得るが、保存される delta は正確で、cook は source + delta から
		* 作り直すので最終結果は変わらない。ストローク前に 1 回だけ呼ぶ(以後は UploadDelta)。
		*/
		void SetInitialDelta(uint32_t sectorX, uint32_t sectorZ, Span<const int16_t> delta);
		/**
		* セッション外の層の変化を base に足す(ProceduralLandscape.md §8.2 (e))。高さ合成は加算なので、層 A が変わったら
		* その寄与の差 α_A·u_A·(後 − 前)(m・float32 257²)を足せば表示が追従する。穴(≥ 3e38)には足さない。
		* 補正は SetInitialDelta と別に積算する(initial の再適用で消えない・二重に引かれない)。dirty + touched になる
		* (次の読み戻しで物理/CPU 高さも追従)。
		*/
		void AdjustBase(uint32_t sectorX, uint32_t sectorZ, Span<const float> offsets);
		/** セクタを dirty にする(次の AddPasses で合成〜間引きまで走る)。 */
		void MarkSectorDirty(uint32_t sectorX, uint32_t sectorZ);

		/**
		* ブラシストロークを積む(ワールド XZ のスタンプ列。terrainTranslation = entity の平行移動)。
		* 影響するセクタを求めて次の AddPasses でブラシ CS(Passes/TerrainBrushApply)→ 合成〜間引きを走らせる。
		* 1 回の呼び出しは 32 スタンプまで(超過分は無視 = 呼び側が分割する)。
		*/
		void ApplyStroke(const TerrainBrushParams& params, Span<const TerrainBrushStamp> stamps, const Vector3f& terrainTranslation);
		/**
		* ストロークの開始(押した瞬間。ProceduralLandscape.md §13.13 蓄積上限)。以後の ApplyStroke で初めて触るセクタは
		* ブラシ CS の先頭で差分を strokeStart(セクタごとの R16_SINT)へ写し、buildup > 0 の Raise/Lower はそこから ±buildup に収める。
		*/
		void BeginStroke();
		/**
		* ブラシのマスク画像(u8 グレースケール。§13.13 形 = Alpha/Pattern)。セッションをまたいで保持する(Begin/End で消えない)。
		* 空 = マスク無し(形が Alpha/Pattern でも重み 1)。
		*/
		void SetBrushMask(Span<const uint8_t> data, uint32_t width, uint32_t height);
		[[nodiscard]] bool HasBrushMask() const noexcept { return _maskTexture.IsValid(); }
		/** ストローク開始以降に触ったセクタ(保存/物理更新の対象)。ClearTouched で消す。 */
		[[nodiscard]] Span<const uint32_t> TouchedSectors() const noexcept { return Span<const uint32_t>{ _touchedSectors.data(), _touchedSectors.size() }; }
		void ClearTouched() { _touchedSectors.clear(); }
		[[nodiscard]] bool HasDirty() const noexcept { return !_dirtySectors.empty(); }

		/**
		* dirty セクタの合成・WorldData・祖先間引きを積み、TerrainFeature に dirty を伝える。
		* 状態(composed の初期化済み)はグラフが**実行されたとき**に確定する(AddPostExecute)。
		* 注意: ノードテクスチャが SRV 状態へ戻るのはグラフ終端なので、同じグラフの後続パスが raw index で
		* ノードテクスチャを読むグラフには積まないこと(描画フレームからは ExecutePending を使う)。
		*/
		void AddPasses(RenderGraph& graph);
		/**
		* 描画フレーム用: 積むものがあれば**専用のグラフ**に AddPasses して即提出する(同じ Graphics キューへ先に
		* 積むので、後から記録される view グラフの頂点生成/リゾルブ/散布が raw index で読むノードテクスチャは
		* 提出順で SrvPixel に戻っている)。無ければ no-op。
		*/
		void ExecutePending();

		/** 合成済み高さ(float32 257²)の同期読み戻し(物理更新・保存用)。 */
		[[nodiscard]] bool ReadbackComposed(uint32_t sectorX, uint32_t sectorZ, std::vector<float>& out);
		/** Paint 層差分(int16 257²)の同期読み戻し(保存用)。 */
		[[nodiscard]] bool ReadbackDelta(uint32_t sectorX, uint32_t sectorZ, std::vector<int16_t>& out);
		/**
		* 合成済み高さの**非同期**読み戻しを出す(CPU は待たない = ドラッグ中に毎フレーム呼べる)。コピーはこの時点までに
		* 提出済みの GPU 作業の後に走る(= 1〜2 フレーム前までのスタンプを含む)。同じセクタが未完了なら何もしない(false)。
		* 用途 = ドラッグ中のカーソルの当たり(CPU 高さ)を盛った面へ追従させる。確定値は従来どおり ReadbackComposed。
		*/
		bool RequestComposedReadbackAsync(uint32_t sectorX, uint32_t sectorZ);
		/** 完了した非同期読み戻しを out へ足す(完了していないものは残す)。捨てた要求の結果は出さない。 */
		void CollectComposedReadbacks(std::vector<TerrainComposedReadback>& out);
		/**
		* 未完了の非同期読み戻しの結果を捨てる(ストロークの確定・Undo の上書きの後に、古い高さで CPU 高さを戻さない)。
		* バッファは GPU の完了後に解放する。
		*/
		void DiscardComposedReadbacks();
		[[nodiscard]] size_t PendingComposedReadbacks() const noexcept { return _asyncReadbacks.size(); }

		/** ブラシの円のプレビューを置く(毎フレーム。enabled=false で消す)。 */
		void SetBrushPreview(const TerrainBrushPreview& preview);
		[[nodiscard]] const TerrainBrushPreview& BrushPreview() const noexcept { return _brushPreview; }
		/** プレビューを描くための WorldData(entity の平行移動込み)。セッションが無い/WorldData が無ければ false。 */
		[[nodiscard]] bool BrushPreviewWorldData(TerrainWorldDataGpu& out) const;

		[[nodiscard]] uint32_t SectorsX() const noexcept { return _sectorsX; }
		[[nodiscard]] uint32_t SectorsZ() const noexcept { return _sectorsZ; }

	private:
		struct Sector final
		{
			rhi::TextureHandle base{};
			rhi::TextureHandle delta{};
			rhi::TextureHandle composed{};
			rhi::TextureHandle strokeStart{}; // ストローク開始時の差分(蓄積上限の基準。§13.13)
			uint32_t baseSrv{ 0xFFFFFFFFu };
			uint32_t deltaSrv{ 0xFFFFFFFFu };
			uint32_t composedSrv{ 0xFFFFFFFFu };
			bool composedInitialized{ false }; // 合成を含むグラフが実行済み(import の現在状態 = SrvPixel。初回 Undefined)
			bool strokeStartInitialized{ false }; // strokeStart に書いたグラフが実行済み(同上)
			bool deltaUploaded{ false };
			bool strokeSnapshotted{ false };    // 今のストロークで strokeStart へ写す要求を積んだ
		};
		struct PendingStroke final
		{
			TerrainBrushParams params{};
			std::vector<TerrainBrushStamp> stamps{};
			Vector3f translation{ 0.0f, 0.0f, 0.0f };
			std::vector<uint32_t> sectors{};
			std::vector<uint8_t> snapshot{}; // sectors と同じ並び: 1 = このディスパッチで strokeStart を写す
		};
		void AddBrushPasses(RenderGraph& graph, std::unordered_map<uint32_t, RGTextureHandle>& deltaHandles,
			std::unordered_map<uint32_t, RGTextureHandle>& composedHandles);
		/** composed の import(グラフ内で 1 回だけ。初回合成前は Undefined から)。 */
		[[nodiscard]] RGTextureHandle ImportComposed(RenderGraph& graph, std::unordered_map<uint32_t, RGTextureHandle>& handles, uint32_t sector);
		[[nodiscard]] bool UploadDeltaTexture(uint32_t sectorX, uint32_t sectorZ, Span<const int16_t> delta); // delta テクスチャ書き + dirty(touched は呼び手)
		[[nodiscard]] Sector* SectorAt(int32_t sx, int32_t sz) noexcept;
		[[nodiscard]] std::vector<std::byte> ReadbackTexture(rhi::TextureHandle texture, uint32_t bytesPerPixel);
		/** テクスチャ → readback バッファのコピーを専用グラフで提出する(待たない)。 */
		struct TextureReadback final
		{
			rhi::BufferHandle buffer{};
			uint32_t width{ 0 };
			uint32_t height{ 0 };
			uint32_t rowPitch{ 0 };
			rhi::SyncPoint sync{};
		};
		/** slice = 配列テクスチャ(ノード層)の 1 スライス。セッションの 2D テクスチャは 0。 */
		[[nodiscard]] TextureReadback IssueTextureReadback(rhi::TextureHandle texture, uint32_t slice = 0);
		/** 完了済みの readback バッファを詰めて取り出し、バッファを解放する。 */
		[[nodiscard]] std::vector<std::byte> TakeTextureReadback(const TextureReadback& readback, uint32_t bytesPerPixel);
		struct AsyncComposedReadback final
		{
			uint32_t sector{ 0 };
			TextureReadback readback{};
			bool discarded{ false };
		};
		std::vector<AsyncComposedReadback> _asyncReadbacks{};
		/** 未完了の非同期読み戻しを全部待って解放する(セクタのテクスチャを壊す前)。 */
		void DrainComposedReadbacks();
		void DestroySectors();

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		TerrainFeature& _terrainFeature;
		rhi::PipelineHandle _composePipeline{};
		rhi::PipelineHandle _downsamplePipeline{};
		rhi::PipelineHandle _worldDataPipeline{};
		rhi::PipelineHandle _brushPipeline{};
		std::vector<PendingStroke> _pendingStrokes{};
		std::vector<uint32_t> _touchedSectors{};
		rhi::BufferHandle _slopeThresholds{};
		uint32_t _slopeThresholdsSrv{ 0xFFFFFFFFu };
		const TerrainRenderResource* _terrain{ nullptr };
		TerrainGenerationRef _hold{}; // 使っている世代の保持(空 = 所有者管理)
		std::vector<Sector> _sectors{};
		std::vector<uint32_t> _dirtySectors{}; // sz * sectorsX + sx
		uint32_t _sectorsX{ 0 };
		uint32_t _sectorsZ{ 0 };
		float _heightAlpha{ 1.0f };
		float _heightUnit{ 0.01f };
		std::vector<float> _lod0Heights{}; // Begin に渡された cooked 高さ(SetInitialDelta の base 再計算用)
		TerrainBrushPreview _brushPreview{};
		std::vector<float> _base{};        // lod0 − α·u·D0(SetInitialDelta で確定。全セクタ連結)
		std::vector<float> _baseAdjust{};  // AdjustBase の累積(全セクタ連結)。GPU の base = _base + _baseAdjust
		void UploadBase(size_t sectorOrdinal);
		rhi::TextureHandle _maskTexture{};  // ブラシのマスク(R8_UNORM。セッションをまたいで保持)
		uint32_t _maskSrv{ 0xFFFFFFFFu };
		uint32_t _maskWidth{ 0 };
		uint32_t _maskHeight{ 0 };
		void DestroyMask();
	};
}
