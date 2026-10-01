#pragma once
#include "ShadowDrawSupport.h" // ShadowPipelineSet
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class PointLightFeature;
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;
	class SpotLightFeature;
	struct MeshletShadowContext;

	/** ローカルライトシャドウ(スポット/ポイント)の設定。旧: ShadowRenderer 内の散在リテラル。 */
	struct LocalShadowSettings final
	{
		uint32_t spotResolution{ 1024 };       // スポット影マップ 1 枚の解像度
		uint32_t pointResolution{ 512 };       // ポイント距離マップ 1 面の解像度
		float spotNearZ{ 0.05f };              // スポット透視の near
		float pointNearZ{ 0.05f };             // ポイント面透視の near
		float slopeScaledDepthBias{ 2.5f };    // depth-only PSO の slope-scaled バイアス(CSM と同値)
		int32_t depthBias{ 32 };               // depth-only PSO の定数バイアス(CSM と同値)
		float spotNormalOffset{ 0.02f };       // スポット PCF の受光点法線オフセット(ワールド)
		float pointBias{ 0.01f };              // ポイント影の比較バイアス(正規化距離。range 比 1%)
	};

	/** ローカルライトシャドウの出力(スポット=先頭 kMaxShadowedSpots 灯、ポイント=先頭 1 灯)。 */
	struct LocalShadowOutput final
	{
		static constexpr uint32_t kMaxShadowedSpots{ 4 };
		static constexpr uint32_t kPointFaces{ 6 };
		Matrix44f spotMatrices[kMaxShadowedSpots]{};      // world→スポット clip(透視・標準 Z)
		RGTextureHandle spotMaps[kMaxShadowedSpots]{};    // 影マップ(D32)
		uint32_t spotCount{ 0 };
		RGTextureHandle pointMaps[kPointFaces]{};         // 正規化距離マップ(R16F。+X,-X,+Y,-Y,+Z,-Z)
		bool pointEnabled{ false };
	};

	/**
	* スポット/ポイントのシャドウパスを積む(CSM の CascadedShadowRenderer とは独立)。
	* シャドウを落とすライトは feature 側で casters-first に詰められており、先頭 N 灯だけ影マップを作る
	* (シェーダは「シャドウスロット == ライト index」で参照する)。
	*/
	class LocalShadowRenderer final
	{
	public:
		LocalShadowRenderer(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~LocalShadowRenderer();

		LocalShadowRenderer(const LocalShadowRenderer&) = delete;
		LocalShadowRenderer& operator=(const LocalShadowRenderer&) = delete;

		/** 構成値(解像度・バイアスは PSO / シャドウマップと結びつくので生成後は変えない。外からは読み取りのみ)。 */
		[[nodiscard]] const LocalShadowSettings& Settings() const noexcept { return _settings; }

		/**
		* meshlet != nullptr でメッシュレット GPU 駆動の追記描画(透視 LOD カリング → 同一パス内 dispatch)。
		* maskedDistancePackets = ShadowDistance リスト(Masked マテリアルのみ。距離マップパスが
		* per-material の距離 PSO で描く。ShadowDepth リストの Masked packet は距離パスではスキップ)。
		*/
		[[nodiscard]] LocalShadowOutput AddPasses(RenderGraph& graph,
			const SpotLightFeature* spotLights, const PointLightFeature* pointLights,
			Span<const DrawPacket> packets, const MeshletShadowContext* meshlet = nullptr,
			Span<const DrawPacket> maskedDistancePackets = {});

	private:
		rhi::Device& _device;
		ShadowPipelineSet _depthPipelines{};    // depth-only(スポット)。面の扱い 3 種(ShadowDrawSupport.h)
		ShadowPipelineSet _distancePipelines{}; // 距離マップ(ポイントの 6 面。R16F + D32)。面の扱い 3 種
		LocalShadowSettings _settings{};
	};
}
