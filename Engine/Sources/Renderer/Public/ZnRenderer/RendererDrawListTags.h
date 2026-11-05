#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/DrawList.h>

namespace zen
{
	/**
	* Renderer モジュールが registry から払い出す draw list タグ(定義は TranslucentPass.cpp)。
	* RenderCore の標準タグ(DrawListTags 名前空間の GBuffer 等)と同じ名前空間で公開する =
	* 呼び出し側の表記を揃えつつ、タグの追加はこのモジュール内で完結する(registry の設計意図)。
	*/
	namespace DrawListTags
	{
		/**
		* 半透明 forward(TranslucencyPass.md)。提出 = MeshFeature(将来 EffectFeature)、
		* 消費 = TranslucentPass(スカイ/雲の後・TAA 前の HDR 段)。
		* sortKey = MakeTranslucentSortKey(遠→手前+安定 ID)。PSO(premultiplied・depth read-only)は
		* packet が運ぶ(MeshMaterialBinding::forwardPipeline)。
		*/
		extern ZNRENDERER_API const DrawListTag Translucent;
		/**
		* DOF / モーションブラーの後に合成する半透明(分離半透明。TranslucencyPass.md §10)。提出 = MeshFeature / EffectFeature
		* (マテリアルの Composite After DOF = product flags bit3)、消費 = TranslucentPass::AddSeparateLayerPass(Translucent と同じ位置で
		* 別の層へ描く)。sortKey は Translucent と同じ。PSO は層用のブレンド(alpha = 透過率の蓄積)、b1 は unjittered の per-view 定数。
		*/
		extern ZNRENDERER_API const DrawListTag TranslucentAfterDof;
		/**
		* 水面 forward(Ocean.md)。提出 = MeshFeature(MeshMaterialBinding::water)、消費 = WaterPass
		* (スカイ/雲の後・半透明の前)。深度 + velocity を書く準不透明で、CSM/雲影/クラスタライトを b2 で受ける。
		*/
		extern ZNRENDERER_API const DrawListTag Water;
		/**
		* 影の受光面の印(r.Shadow.Meshlet.Occlusion 2。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。深度に無い受光面
		* (半透明・水面のサブメッシュ)を、受光面の再投影の格子へ主ビューのラスタで印すための洗い済み packet(PSO 無効。
		* push 定数 = MeshPushConstants、b1 = 主ビュー)。提出 = MeshFeature、消費 = CascadedShadowRenderer の受光面の印のパス。
		* sortKey = 頂点の経路(ShadowReceiverPacketKind)。
		*/
		extern ZNRENDERER_API const DrawListTag ShadowReceiver;
	}

	/** DrawListTags::ShadowReceiver の packet の sortKey = 印の VS の種類。 */
	namespace ShadowReceiverPacketKind
	{
		/** 頂点バッファの位置 × gModel(半透明・海・水のマテリアル。海の変位は頂点生成 CS が頂点バッファへ書き済み)。 */
		inline constexpr uint64_t Mesh{ 0 };
		/** 水の VS が頂点を変位させる(川の FBM 波。MeshMaterialBinding::waterVertexDisplacement)。 */
		inline constexpr uint64_t WaterDisplaced{ 1 };
	}
}
