#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MaterialSystem.h> // MaterialBufferRef(TexelDensity のテクスチャ実寸読み)
#include <ZnRenderer/TerrainRenderResource.h> // TerrainWorldDataGpu(地形 WorldData ビュー)
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/** バッファ可視化モード。シェーダ側 DebugView.slang の kDebugView* と値を一致させること。 */
	enum class DebugViewMode : int32_t
	{
		None = 0,
		Albedo,
		Normal,
		Roughness,
		Metallic,
		Depth,
		Ssao,
		SceneColorHdr,
		RtAlbedo,   // 8: カメラレイの RayQuery(TLAS/シェーディングテーブル検証)
		RtNormal,   // 9: レイヒットの幾何法線
		RtInstance, // 10: エントリ index の色分け(インスタンス/ジオメトリ境界)
		AmbientSh,  // 11: 現在の拡散アンビエント SH(gi.bakeprobe 前後の比較)
		Hzb,        // 12: 深度ピラミッド(Hi-Z)。GPU オクルージョンカリングの土台の確認用
		Meshlet,    // 13: VisBuffer のメッシュレット分割(要 r.VisBuffer 1)。ラスタが何を書いたかが直接見える
		PipelineAttribution, // 14: どのジオメトリ経路が各画素を描いたか(緑=VisBuffer/メッシュレット 赤=レガシー)
		// ---- マイクロポリゴン(MPH)デバッグビュー(要 r.VisBuffer 1。VisBuffer payload から復元) ----
		TriangleDensity,     // 15: 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満)
		ClusterLod,          // 16: クラスタ LOD 段(cullInfo.lodError の log2 バンド)
		RasterClass,         // 17: SW/HW ラスタ帰属(hybrid の slotClass)
		Overdraw,            // 18: 画素あたりのラスタ回数(HW 経路の PS カウンタ)
		Unlit,               // 19: ライティング無し(ジオメトリ=アルベド、背景=空の HDR に露出のみ)
		// ---- シェーディング/ライティングの内訳(ViewMode 21-29 と 1:1) ----
		ShadingModel,        // 20: G-Buffer0 alpha のシェーディングモデル(灰=既定 赤=肌SSS 緑=植生 青=クリアコート)
		WorldPosition,       // 21: 深度から復元したワールド座標(1m グリッドの色帯)
		Velocity,            // 22: 速度バッファ(色相=向き・明度=大きさ)
		LightComplexity,     // 23: クラスタあたりのローカルライト件数ヒートマップ
		Luminance,           // 24: 露出後輝度の false color(EV 段)
		NumericCheck,        // 25: SceneColor の NaN / Inf / 負値の検出
		Ssr,                 // 26: SSR term
		VolumetricFog,       // 27: フォグの inscatter/透過率
		SssDiffuse,          // 28: 肌の拡散放射照度
		// ---- アセット/マテリアルの同定(VisBuffer 経路のみ。ViewMode 34-37 と 1:1) ----
		MaterialId,          // 29: マテリアル同一性(paramOffset)のハッシュ色
		ObjectId,            // 30: インスタンス同一性(pickingId)のハッシュ色
		TexelDensity,        // 31: テクセル密度(1px あたりのテクセル数)
		ShaderComplexity,    // 32: マテリアル PS のコスト熱図(cook 済み DXIL 長)
		// ---- 地形 ----
		TerrainWorldData,    // 33: 地形 WorldData 層の熱図オーバーレイ(深度 → ワールド XZ → WorldData サンプラ。Lit に重ねる)
		// ---- テクスチャストリーミング ----
		TextureStreaming,    // 34: 要る mip(三角形の UV 密度)と常駐 mip(常駐下限 mip 表)の比較
		// ---- G-Buffer3(ViewMode 40-41 と 1:1)----
		Emissive,            // 35: エミッシブ / Unlit の色(露出のみ)
		MaterialAo,          // 36: マテリアル AO
		// ---- 肌 SSS(ViewMode 42-43 と 1:1)----
		SssProfile,          // 37: プロファイルの枠番号の色分け(明度 = Subsurface Scale)
		SssThickness,        // 38: 太陽の透過に使った厚み(ライティングが分離バッファへ厚みを書く)
		// ---- テクスチャストリーミングの見積もりの検証(ViewMode 44)----
		MeshUvDensity,       // 39: cook の UV0 の密度(スロットごと)と、画素の三角形の実際の UV0 の密度の比較
		PrimitiveDistance,   // 40: 見積もりの距離(スロットの箱の一番近い点まで)と、画素の三角形までの実際の距離の比較

		Count
	};

	/** RT 検証のモード(TLAS / シェーディング表を読む = RT の消費者。PsDebugViewRt で描く)。 */
	[[nodiscard]] constexpr bool DebugViewModeUsesRayTracing(const DebugViewMode mode) noexcept
	{
		return mode == DebugViewMode::RtAlbedo || mode == DebugViewMode::RtNormal || mode == DebugViewMode::RtInstance;
	}

	/** VisBuffer 系のモード(payload の復号が要る)。DebugViewPass が VisBuffer を Read 宣言するモードの集合。 */
	[[nodiscard]] constexpr bool DebugViewModeUsesVisBuffer(const DebugViewMode mode) noexcept
	{
		return mode == DebugViewMode::Meshlet || mode == DebugViewMode::PipelineAttribution
			|| mode == DebugViewMode::TriangleDensity || mode == DebugViewMode::ClusterLod
			|| mode == DebugViewMode::RasterClass || mode == DebugViewMode::MaterialId
			|| mode == DebugViewMode::ObjectId || mode == DebugViewMode::TexelDensity
			|| mode == DebugViewMode::ShaderComplexity || mode == DebugViewMode::TextureStreaming
			|| mode == DebugViewMode::MeshUvDensity || mode == DebugViewMode::PrimitiveDistance;
	}

	/**
	* LightComplexity モードが画素+深度からクラスタ index を引くためのグリッド情報
	* (ClusteredLightGrid の写像パラメータの写し。DebugViewPass は Lighting の私有型に依存しない)。
	*/
	struct ClusterGridInfo final
	{
		uint32_t gridX{ 0 };
		uint32_t gridY{ 0 };
		uint32_t gridZ{ 0 };
		uint32_t tileSizePx{ 0 };
		uint32_t maxLightsPerCluster{ 0 };
		float zNear{ 0.0f };
		float zFar{ 0.0f };
	};

	/** DebugViewPass::AddPass へ渡す可視化対象のハンドル束(RenderPipeline がその場で詰める)。 */
	struct DebugViewInputs final
	{
		RGTextureHandle albedo{};        // G-Buffer0
		RGTextureHandle normal{};        // G-Buffer1(oct 法線)
		RGTextureHandle rm{};            // G-Buffer2(roughness/metallic)
		RGTextureHandle emissive{};      // G-Buffer3(エミッシブ + マテリアル AO。Emissive / MaterialAo モード)
		RGTextureHandle depth{};         // 深度(reverse-Z)
		RGTextureHandle ssao{};          // SSAO AO term(R8_Uint)
		RGTextureHandle sceneColorHdr{}; // HDR シーンカラー
		RGBufferHandle autoExposureState{}; // 自動露出状態バッファ(SceneColorHdr / AmbientSh の表示露出。無効 = マニュアル露出)
		RGTextureHandle hzb{};           // 深度ピラミッド(Hzb モード。無効 = 未生成)
		uint32_t hzbMip{ 0 };            // Hzb モードで表示する mip レベル
		RGTextureHandle visBuffer{};     // VisBuffer(R32_UINT。Meshlet モード。無効 = r.VisBuffer 0 か VisBuffer 経路に入らなかった)
		// Meshlet モードの GPU 側実値オーバーレイ(S2H 印字)。「args は非ゼロなのに 1 画素も出ない」を
		// CPU 経由の推測ではなく **シェーダが読んだ値そのもの**で切り分けるための入力。
		RGBufferHandle meshletCounters{};    // [0]=可視インスタンス数 [4]=合計スロット数(= DrawIndirect count)
		RGBufferHandle meshletDispatchArgs{}; // uint3 = D3D12_DISPATCH_MESH_ARGUMENTS(グループ数 = 合計スロット数)
		RGBufferHandle meshletVisibleList{}; // uint2 {instanceIndex, meshletIndex}
		RGBufferHandle meshletOccludedFlags{}; // per-slot occluded フラグ(debug 赤塗り。無効 = debug off)
		RGBufferHandle meshletSlotClass{};     // hybrid の密 slotClass(RasterClass モード。無効 = 非 hybrid)
		bool swRasterAll{ false };             // 全 SW ラスタ(r.VisBuffer.SwRaster 1)。RasterClass は masked 以外を SW 色にする
		RGBufferHandle overdraw{};             // 画素毎ラスタ回数(uint × w×h。Overdraw モード。無効 = 未計上)
		uint32_t meshletInstancesSrv{ 0xFFFFFFFFu }; // MeshletInstanceGpu 配列(128B)。グラフ外 = bindless index 直渡し
		uint32_t meshletMeshesSrv{ 0xFFFFFFFFu };    // メッシュレコードの表(MeshletMeshGpu 80B)
		// ---- グラフ外リソース(bindless index 直渡し) ----
		uint32_t tlasSrv{ 0xFFFFFFFFu };        // RT モード用(無効 = RT シーン未構築)
		uint32_t shadeTableSrv{ 0xFFFFFFFFu };
		uint32_t shadeTableOffset{ 0 };
		uint32_t ambientShSrv{ 0xFFFFFFFFu };   // AmbientSh モード用(baked or 空)
		// ---- シェーディング内訳ビュー(20-28)の追加入力(無効 = その段が走っていない) ----
		RGTextureHandle velocity{};      // Velocity モード(RG16F。TAA/水パスが書く)
		RGTextureHandle ssr{};           // Ssr モード(rgb=放射輝度 a=信頼度)
		RGTextureHandle sssDiffuse{};    // SssDiffuse モード(肌の拡散放射照度)
		RGBufferHandle clusterLightCount{}; // LightComplexity モード(per-cluster ライト件数)
		ClusterGridInfo clusterGrid{};   // 同上: 画素+深度 → クラスタ index の写像パラメータ
		uint32_t fogVolumeSrv{ 0xFFFFFFFFu }; // VolumetricFog モード: 積分済み froxel(永続 3D。グラフ外)
		float fogMaxDistance{ 0.0f };
		// ---- アセット同定ビュー(29-32)----
		uint32_t meshletSlotsSrv{ 0xFFFFFFFFu }; // スロットテーブル(8B {paramOffset, bucketIndex})の raw SRV
		uint32_t meshletSlotUvDensitySrv{ 0xFFFFFFFFu }; // スロットごとの見積もりの入力(MeshletSlotEstimateGpu 32B。MeshUvDensity / PrimitiveDistance ビュー用)
		uint32_t meshletSlotTexturesSrv{ 0xFFFFFFFFu }; // スロットごとの先頭テクスチャ SRV(4B。TextureStreaming ビュー用)
		/**
		* バケット別のマテリアル情報(ShaderComplexity / TexelDensity が引く)。index = slotTable の
		* バケット index。デバッグビュー専用なので先頭 32 バケットだけ定数へ直接載せる(専用 GPU バッファを
		* 持たない。33 個目以降のバケットは情報なし = 0 扱いで表示される。描画の正しさには関与しない)。値は MeshletScene::BucketMaterialInfo と同形式:
		*   bit 0..23 = cook 済み PS DXIL の dword 数(0 = エンジン組み込み/既定マテリアル)
		*   bit 24    = パラメータブロックが既定レイアウト(GpuMaterial 32B)= アルベド index を読める
		*/
		static constexpr uint32_t kMaxBuckets{ 32 };
		const uint32_t* bucketMaterialInfo{ nullptr }; // nullptr = 情報なし(全バケット 0 扱い)
		uint32_t bucketCount{ 0 };
		/**
		* マテリアルパラメータバッファ(TexelDensity がアルベドテクスチャの実寸を読むのに使う)。
		* 既定レイアウトのバケットだけが読まれる(生成マテリアルはブロックレイアウト不定)。
		*/
		MaterialBufferRef materials{};
		// ---- 地形 WorldData(33)----
		/** 最初の地形の WorldData 参照(無効 = 地形なし → 通常の Lit のまま)。ノードテクスチャは bindless(グラフ外)。 */
		TerrainWorldDataGpu terrainWorldData{};
		uint32_t terrainWorldDataSlot{ 10 }; // 0..15(TerrainWorldDataSlot。既定 Paint0)
	};

	/**
	* バッファ可視化(デバッグビュー)のフルスクリーンパス。per-view の表示モード
	* (RenderViewSettings.viewMode。RenderPipeline が毎フレーム DebugViewMode へ写像する)で切り替え、
	* 選択バッファを表示用 LDR へ変換して返す。
	* 可視化中は最終出力へ寄与しないパス(ライティング/スカイ/トーンマップ等)が RenderGraph の
	* 参照カウントカリングで自動的に消えるため、専用の分岐は不要。
	*/
	class ZNRENDERER_API DebugViewPass final
	{
	public:
		DebugViewPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~DebugViewPass();

		DebugViewPass(const DebugViewPass&) = delete;
		DebugViewPass& operator=(const DebugViewPass&) = delete;

		/**
		* 可視化パスを graph へ積み、LDR 出力(B8G8R8A8)のハンドルを返す。mode は None/Count 以外であること。
		* RT モード(RtAlbedo/RtNormal/RtInstance)はカメラレイ復元用に view の invViewProj/cameraPos を使う。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, const DebugViewInputs& inputs,
			uint32_t width, uint32_t height, DebugViewMode mode, float exposure, float nearPlane, RenderView& view);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::PipelineHandle _rtPipeline{}; // RayQuery 入り(DXR 対応デバイスのみ生成。無効なら RT モードは基本 PSO へ)
	};
}
