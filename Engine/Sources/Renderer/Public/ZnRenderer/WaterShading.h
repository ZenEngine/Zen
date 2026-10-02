#pragma once
#include <cstddef>
#include <cstdint>

/**
* 水(海 OceanFeature・川 RiverFeature)の共有 GPU 形式(Docs/Design/Ocean.md §2・River.md §2-6)。
* params バッファ = 先頭の WaterShadingHeaderGpu(544B)+ feature ごとの表(海 = ノードのスロット表・川 = RiverParams)。
* PS はプッシュ定数のマテリアル params から WaterSlotParamsGpu(slot・params の SRV・magic)を読み、magic で種類を確かめる。
*/
namespace zen
{
	/**
	* 水(海・川)の params バッファ先頭の設定ヘッダ(544B。ZnShaders.Shading.WaterShading の WaterShadingHeader と 1:1)。
	* 海専用の欄(FFT カスケードの SRV・foam クリップマップ・傾き分散表)も並ぶ = 川は無効値で埋める。
	*/
	struct WaterShadingHeaderGpu final
	{
		uint32_t derivsSrv0;
		uint32_t derivsSrv1;
		uint32_t derivsSrv2;
		uint32_t foamSrv;
		uint32_t displacementSrv0;
		uint32_t displacementSrv1;
		uint32_t displacementSrv2;
		uint32_t debugView;      // 0 通常 / 1 変位 / 2 foam
		float invPatch0;
		float invPatch1;
		float invPatch2;
		float patch0;
		float deepColorR;
		float deepColorG;
		float deepColorB;
		float roughness;
		float foamRoughness;
		float simResolution;     // N(PS が読んだ mip の復元 = 傾き分散表の引き)
		uint32_t slotCount;
		float oceanY;
		// ---- forward(半透明)用。0xFFFFFFFF = 無効(各機能がフォールバック)----
		uint32_t sceneColorCopySrv;
		uint32_t sceneDepthCopySrv;
		uint32_t dirLightBufferSrv;
		uint32_t dirLightCount;
		uint32_t reserved0;           // 予約(旧 skyShSrv。環境光の拡散は b2 の LightingPassConstants から読む = 遅延と同じ経路。544B 維持)
		uint32_t prefilteredEnvSrv;
		uint32_t envBrdfLutSrv;
		uint32_t prefilteredMipCount;
		float cameraNear;
		float refractionStrength;
		float absorptionScale;
		float sssStrength;
		uint32_t materialParamOffset; // SingleLayerWater マテリアルのパラメータブロック(0xFFFFFFFF = 組み込み既定)
		float sunTransmittance[3];    // 太陽方向の大気透過率(CPU 積分。大気なし = 1)
		// ---- foam クリップマップ(ワールド固定窓。窓外は合成 Jacobian の瞬時値へフォールバック)----
		float foamOriginX;
		float foamOriginZ;
		float foamCoverage;
		float foamInvCoverage;
		float foamThreshold;
		float foamSoftness;
		float foamInvHeightBound;
		uint32_t foamValid;
		// ---- 正射影ビューの線形 reverse-Z 復元(viewZ = orthoFar - depth·orthoRange。range ≤ 0 = 透視)----
		float orthoFar;
		float orthoRange;
		uint32_t fogVolumeSrv;   // Volumetric Fog の積分済みボリューム(永続 3D。0xFFFFFFFF = フォグなし)
		float fogMaxDistance;
		// ---- カスケード 3(うねり)+ 風向(異方性 roughness の接線枝)----
		uint32_t derivsSrv3;
		uint32_t displacementSrv3;
		float invPatch3;
		float windDirX;
		float windDirZ;
		float simResolution3;    // カスケード 3(うねり)の N(N/4。PS の mip 復元用)
		float foamSharpen;       // 泡の発生式の指数(OceanSimulation::kFoamSharpen。蓄積 CS と同値)
		float foamCrestBias;     // 泡の crest 重みの下駄(OceanSimulation::kFoamCrestBias。蓄積 CS と同値)
		// ---- 未解像傾き分散表(カスケード c の mip m。index = c*10 + m。4 カスケード×10 = 40 → float4×10)。
		//      along = 風向の枝 / across = 直交(鏡面の異方性 GGX へ)----
		float slopeResidualAlong[40];
		float slopeResidualAcross[40];
	};
	static_assert(sizeof(WaterShadingHeaderGpu) == 544);
	// Slang WaterShadingHeader とのバイト一致(並び替えを sizeof だけでは検出できない)。
	static_assert(offsetof(WaterShadingHeaderGpu, oceanY) == 76);
	static_assert(offsetof(WaterShadingHeaderGpu, materialParamOffset) == 128);
	static_assert(offsetof(WaterShadingHeaderGpu, sunTransmittance) == 132);
	static_assert(offsetof(WaterShadingHeaderGpu, foamOriginX) == 144);
	static_assert(offsetof(WaterShadingHeaderGpu, orthoFar) == 176);
	static_assert(offsetof(WaterShadingHeaderGpu, derivsSrv3) == 192);
	static_assert(offsetof(WaterShadingHeaderGpu, slopeResidualAlong) == 224);
	static_assert(offsetof(WaterShadingHeaderGpu, slopeResidualAcross) == 384);

	/** 半透明 forward の外部入力(RenderPipeline が毎フレーム供給。SRV は永続 = packet 確定後も安定)。 */
	struct WaterForwardInputs final
	{
		uint32_t sceneColorCopySrv{ 0xFFFFFFFFu };
		uint32_t sceneDepthCopySrv{ 0xFFFFFFFFu };
		uint32_t dirLightBufferSrv{ 0xFFFFFFFFu };
		uint32_t dirLightCount{ 0 };
		uint32_t prefilteredEnvSrv{ 0xFFFFFFFFu };
		uint32_t envBrdfLutSrv{ 0xFFFFFFFFu };
		uint32_t prefilteredMipCount{ 1 };
		float cameraNear{ 0.1f };
		float sunTransmittance[3]{ 1.0f, 1.0f, 1.0f }; // 太陽方向の大気透過率(スカイ大気が無ければ 1)
		float orthoFar{ 0.0f };   // 正射影ビュー: viewZ = orthoFar - depth·orthoRange(orthoRange ≤ 0 = 透視)
		float orthoRange{ 0.0f };
		uint32_t fogVolumeSrv{ 0xFFFFFFFFu }; // Volumetric Fog の積分済みボリューム(無効 = フォグなし)
		float fogMaxDistance{ 0.0f };
	};

	/** スロット別パラメータブロック(32B。WaterSlotParams と 1:1。MaterialSystem に 1 回だけ登録)。
	* magic は誤バインド検出(水マテリアルを通常メッシュへ貼った場合に PS が診断マゼンタへ倒れる)。 */
	struct WaterSlotParamsGpu final
	{
		uint32_t slot;
		uint32_t paramsSrv;
		uint32_t magic;               // 種類(海 kOceanSlotMagic 'OCEA' / 川 RiverFeature::kRiverSlotMagic 'RIVR')
		uint32_t _pad[5];
	};
	static_assert(sizeof(WaterSlotParamsGpu) == 32);

	/**
	* 水面変位バッファ(River.md §11)の窓 = カメラ中心の世界 XZ の正方形。変位パーティクル(Effect の Renderer Kind =
	* WaterDisplacement)をここへ描き、水のシェーダが読む。原点はテクセル格子に揃える(カメラが動いても模様が泳がない)。
	*/
	struct WaterDisplacementWindow final
	{
		static constexpr uint32_t kResolution{ 512 };
		static constexpr float kSizeMeters{ 48.0f }; // テクセル 9.4 cm

		float originX{ 0.0f }; // (-x, -z) 角(ワールド m)
		float originZ{ 0.0f };
		float sizeMeters{ kSizeMeters };

		/** カメラ位置から窓を決める(テクセルに揃える)。 */
		[[nodiscard]] static WaterDisplacementWindow Around(const float cameraX, const float cameraZ) noexcept
		{
			const float texel{ kSizeMeters / static_cast<float>(kResolution) };
			WaterDisplacementWindow window{};
			window.originX = static_cast<float>(static_cast<int64_t>((cameraX - 0.5f * kSizeMeters) / texel
				- ((cameraX - 0.5f * kSizeMeters) < 0.0f ? 1.0f : 0.0f))) * texel;
			window.originZ = static_cast<float>(static_cast<int64_t>((cameraZ - 0.5f * kSizeMeters) / texel
				- ((cameraZ - 0.5f * kSizeMeters) < 0.0f ? 1.0f : 0.0f))) * texel;
			return window;
		}
	};
}
