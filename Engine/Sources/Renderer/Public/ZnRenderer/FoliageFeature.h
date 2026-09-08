#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshFeature.h> // MeshMaterialBinding / MeshHandle
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/MeshletSceneTypes.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class GpuUploadManager;
	class ShaderLibrary;
	class PsoCache;
	class MeshletScene;
	class MeshletCullPass;
	class VisBufferPass;
	class VisBufferResolvePass;
	class MaterialShaderCache;
	class MaterialSystem;
	class RenderGraph;

	/** 八面体インポスタのアトラス分割(N×N 視線方向。上半球の hemi-octahedral 写像)。 */
	inline constexpr uint32_t kFoliageImpostorViewsPerAxis{ 8 };
	/** 1 視線方向のタイル(画素)。アトラスは (N·tile)²。 */
	inline constexpr uint32_t kFoliageImpostorTileSize{ 128 };

	/** 散布 1 件の宣言(Foliage.md M7 第 2 版 = GPU 生成)。結線層(FoliageScatterRenderBinder)が作る。 */
	struct FoliageScatterDesc final
	{
		const StaticMeshRenderResource* mesh{ nullptr };
		std::vector<MeshMaterialBinding> slotMaterials{};
		Vector3f center{ 0.0f, 0.0f, 0.0f };
		float radius{ 30.0f };
		float density{ 2.0f };     // 本 / 100 m²
		uint32_t seed{ 1 };
		float minScale{ 0.8f };
		float maxScale{ 1.2f };
		bool randomYaw{ true };
		float slopeLimitDegrees{ 35.0f };
		float sinkDepth{ 0.05f };
		uint32_t maxInstances{ 4096 };
		uint32_t pickingId{ 0 };
		/**
		* 高さ場(R32F 正方格子・行優先 size×size)。空 = 平面(center.y)。穴は FLT_MAX。
		* テクセル (i,j) の中心ワールド座標 = (heightOriginX + i·heightTexelSize, heightOriginZ + j·heightTexelSize)。
		*/
		std::vector<float> heights{};
		uint32_t heightSize{ 0 };
		float heightOriginX{ 0.0f };
		float heightOriginZ{ 0.0f };
		float heightTexelSize{ 1.0f };
		/** 距離フェード: cullDistance(m。0 = 無し)を超えたら置かず、その内側 fadeWidth でディザフェード。 */
		float cullDistance{ 0.0f };
		float fadeWidth{ 10.0f };
		/** カメラ追従の生成円(m。0 = 散布円全体を静的に生成)。>0 なら格子はカメラ中心で毎フレーム動く。 */
		float generationRadius{ 0.0f };
		/** 密度マップ(bindless SRV。0xFFFFFFFF = 無し)。散布正方 [center±radius]² を [0,1]² に写し R = 採用確率。 */
		uint32_t densitySrv{ 0xFFFFFFFFu };
		uint32_t densityWidth{ 0 };
		uint32_t densityHeight{ 0 };
		/** 風のプロファイル(M8): 強さ/速さの倍率(フラグ bit 16..31 に 8bit で載る。1.0 = 既定)。 */
		float windStrengthScale{ 1.0f };
		float windSpeedScale{ 1.0f };
		/**
		* 八面体インポスタ(M6): impostorDistance(m。0 = 使わない)より遠い個体は unit quad のビルボード
		* (第 2 範囲)で描き、±impostorFadeWidth/2 の帯でメッシュと補完ディザで入れ替える。アトラスは同じ
		* メッシュを共有し、初回は数フレームかけて焼く(焼き上がるまではメッシュで描く)。
		*/
		float impostorDistance{ 0.0f };
		float impostorFadeWidth{ 10.0f };
		/**
		* ペイント植生(元バッファモード): {x, y, z, yaw, scale} × N。非空なら格子生成の代わりにこの列を
		* そのまま置く(セル index = 要素 index)。距離フェードと風スケールは同じ規則で掛かる。
		*/
		std::vector<float> instanceData{};
	};

	struct FoliageScatterHandle final
	{
		uint32_t index{ 0xFFFFFFFFu };
		[[nodiscard]] bool IsValid() const noexcept { return index != 0xFFFFFFFFu; }
	};

	/** 八面体アトラスのセル中心 → 視線方向(木ローカル・上半球)。シェーダ HemiOctDecode と同一。 */
	[[nodiscard]] ZNRENDERER_API Vector3f FoliageImpostorCellDirection(uint32_t cellX, uint32_t cellY, uint32_t viewsPerAxis);
	/**
	* 焼き込みビューの viewProj(正射影・reverse-Z)。カメラは center + dir·2r から center を見る。
	* 板の直径 = 2r が丁度 [-1,1] に写る(= 描画側 ApplyImpostorVertex の板の大きさと一致)。
	*/
	[[nodiscard]] ZNRENDERER_API Matrix44f FoliageImpostorViewProj(const Vector3f& center, float radius, const Vector3f& dir);

	/**
	* 植生散布(GPU 生成)。散布 1 件 = MeshletScene のスロット範囲 1 つ(AcquireGpuInstanceRange)で、毎フレーム
	* compute(CsFoliageScatterGen)が範囲の全スロットへ 128B レコードを直接書く。CPU には個体が存在しない
	* (Horizon 型)。生成は (seed, ワールド格子セル) のハッシュだけの関数 = CPU 参照実装とビット一致。
	* 選択(エディタ)は pickingId の集合として持ち、選択アウトラインは VisBuffer から同 ID の画素をマスクする。
	* インポスタ(M6)は同じ散布に第 2 範囲(unit quad)を足し、生成 CS が距離でメッシュ/quad に書き分ける。
	*/
	class ZNRENDERER_API FoliageFeature final
	{
	public:
		/** materialShaders/materials は無しでも動く(インポスタ無効 = テスト/ヘッドレス)。 */
		FoliageFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& psoCache,
			MaterialShaderCache* materialShaders = nullptr, MaterialSystem* materials = nullptr);
		~FoliageFeature();
		FoliageFeature(const FoliageFeature&) = delete;
		FoliageFeature& operator=(const FoliageFeature&) = delete;

		/** 散布を登録し、MeshletScene にスロット範囲を予約する。desc.mesh は非所有(呼び側が寿命を保証)。 */
		[[nodiscard]] FoliageScatterHandle Acquire(MeshletScene& scene, const FoliageScatterDesc& desc);
		void Release(MeshletScene& scene, FoliageScatterHandle handle);
		void ReleaseAll(MeshletScene& scene);

		/** 選択(アウトライン用)。pickingId 単位。 */
		void SetSelected(FoliageScatterHandle handle, bool selected);
		void ClearSelection();
		[[nodiscard]] Span<const uint32_t> SelectedPickingIds() const noexcept
		{
			return Span<const uint32_t>{ _selectedPickingIds.data(), _selectedPickingIds.size() };
		}

		/**
		* 全散布の生成 compute を graph へ積む(MeshletScene::FlushUploads の後・カリングの前。フレーム 1 回)。
		* cameraPos = メインビューのカメラ(距離フェード/カメラ追従格子/インポスタ切替の基準)。
		* 未焼きのインポスタアトラスがあれば、その焼き込み(1 フレーム 16 視線方向)も先に積む。
		*/
		void AddGeneratePasses(RenderGraph& graph, MeshletScene& scene, const Vector3f& cameraPos);

		[[nodiscard]] uint32_t ScatterCount() const noexcept { return _liveCount; }
		/** 散布のセル数(= 予約スロット数)。無効ハンドルは 0。 */
		[[nodiscard]] uint32_t CellCount(FoliageScatterHandle handle) const noexcept;
		/** インポスタ範囲の先頭スロット(無ければ 0xFFFFFFFF)。テスト用。 */
		[[nodiscard]] uint32_t ImpostorBaseSlot(FoliageScatterHandle handle) const noexcept;
		/** この散布のアトラスが焼き上がっているか(インポスタ無しは false)。 */
		[[nodiscard]] bool ImpostorReady(FoliageScatterHandle handle) const noexcept;
		/** インポスタ用 unit quad(テスト用。インポスタ無効時は無効リソース)。 */
		[[nodiscard]] const StaticMeshRenderResource& ImpostorQuad() const noexcept { return _quad; }

	private:
		struct ImpostorAtlas final
		{
			const StaticMeshRenderResource* mesh{ nullptr };
			std::vector<MeshMaterialBinding> slotMaterials{};
			rhi::TextureHandle albedo{};
			rhi::TextureHandle normal{};
			uint32_t paramOffset{ 0 };       // ImpostorParams(16B)のマテリアルブロック
			float boundsCenter[3]{ 0.0f, 0.0f, 0.0f };
			float boundsRadius{ 1.0f };
			uint32_t bakedViews{ 0 };        // 焼き済み視線方向数(N² で完成)
			bool bakeActive{ false };        // 焼き用シーンにメッシュを置いている
			bool written{ false };           // アトラスへ 1 度でも書いた(RG import の現在状態)
			MeshHandle bakeMesh{};
			uint32_t refCount{ 0 };
		};

		struct Scatter final
		{
			bool live{ false };
			bool selected{ false };
			uint32_t baseSlot{ 0 };
			uint32_t cellCount{ 0 };
			uint32_t cellsPerSide{ 0 };
			int32_t firstCellX{ 0 };
			int32_t firstCellZ{ 0 };
			float cellSize{ 1.0f };
			FoliageScatterDesc desc{};      // heights/instanceData は GPU 化後に空にする
			TextureRenderResource heightTexture{};
			rhi::BufferHandle sourceBuffer{}; // ペイント植生の元バッファ(Upload 常駐)
			uint32_t sourceSrv{ 0xFFFFFFFFu };
			uint32_t flagsExtra{ 0 };         // 風スケール(bit 16..31)
			GpuInstanceRangeTemplate record{}; // メッシュ範囲のレコード欄(生成 CS の定数へ転写)
			GpuInstanceRange range{};
			// インポスタ(第 2 範囲)。atlasIndex = 0xFFFFFFFF なら無し。
			uint32_t atlasIndex{ 0xFFFFFFFFu };
			GpuInstanceRangeTemplate impostorRecord{};
			GpuInstanceRange impostorRange{};
		};

		void RebuildSelectedIds();
		[[nodiscard]] uint32_t AcquireAtlas(const StaticMeshRenderResource& mesh,
			const std::vector<MeshMaterialBinding>& slots, const GpuInstanceRangeTemplate& meshRecord);
		void ReleaseAtlas(uint32_t index);
		void EnsureBakePasses();
		void AddBakePasses(RenderGraph& graph);

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		MaterialShaderCache* _materialShaders{ nullptr };
		MaterialSystem* _materials{ nullptr };
		rhi::PipelineHandle _generatePipeline{};
		rhi::PipelineHandle _bakeCopyPipeline{};
		rhi::PipelineHandle _impostorMaskPipeline{};
		rhi::PipelineHandle _impostorResolvePipeline{};
		rhi::PipelineHandle _impostorLegacyPipeline{};
		StaticMeshRenderResource _quad{};
		std::vector<Scatter> _scatters{};
		std::vector<ImpostorAtlas> _atlases{};
		std::vector<uint32_t> _selectedPickingIds{};
		uint32_t _liveCount{ 0 };
		// 焼き込み用の独立シーン(木 1 本を恒等変換で置き、正射影で N² 方向から VisBuffer 経路を回す)。
		std::unique_ptr<MeshFeature> _bakeMeshes{};
		std::unique_ptr<MeshletScene> _bakeScene{};
		std::unique_ptr<MeshletCullPass> _bakeCull{};
		std::unique_ptr<VisBufferPass> _bakeRaster{};
		std::unique_ptr<VisBufferResolvePass> _bakeResolve{};
		ShaderLibrary& _shaders;
		PsoCache& _psoCache;
	};
}
