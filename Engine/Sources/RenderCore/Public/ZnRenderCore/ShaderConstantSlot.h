#pragma once
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <iterator>

namespace zen
{
	/**
	* グローバルルートシグネチャの構成(=レンダラのバインディング規約)の単一の真実。
	* RHI は Device 抽象(機構)であり、構成は本ヘッダが所有して DeviceDesc::rootSignature で注入する。
	*
	* シェーダー側 register と C++ 側 API の対応は以下で固定:
	*   - b0: ルート32bit定数(per-draw/dispatch 専用。パスパラメータには使わない)
	*   - b1: View — per-view 定数(PerView.slang)。SetShaderConstants(ctx, View, va) で供給
	*   - b2: Pass — per-pass 定数(XxxPassConstants)。SetShaderConstants(ctx, Pass, va) で供給
	*
	* ZenShaderCompiler が生成する .g.h は、シェーダーが宣言した register と
	* この対応がずれていないかを static_assert で検証する(GetShaderConstantRegister 参照)。
	*/
	enum class ShaderConstantSlot : uint32_t
	{
		View = 0,
		Pass,

		Count
	};

	[[nodiscard]] constexpr uint32_t GetShaderConstantRegister(ShaderConstantSlot slot)
	{
		switch (slot)
		{
		case ShaderConstantSlot::View: return 1; // b1
		case ShaderConstantSlot::Pass: return 2; // b2
		default:                       return 0xFFFFFFFFu;
		}
	}

	/** ルート定数の最大サイズ(DWORD単位)。全PSOで共通の固定値。
	* 36 = MeshVelocity の push(gModel+gPrevModel+VB index 等 = 136B)が収まる最小 4 の倍数。
	* ルートシグネチャ予算(rhi::MaxRootSignatureDwords=64)内: 36 + ルート CBV 2 本(2×2)= 40。 */
	inline constexpr uint32_t MaxPushConstantDwords = 36;

	/**
	* ルートシグネチャに焼き込む静的サンプラー。
	* シェーダ側では s0〜s7 に対応する。
	*/
	enum class StaticSampler : uint8_t
	{
		PointClamp = 0,  // s0
		PointWrap,       // s1
		LinearClamp,     // s2
		LinearWrap,      // s3
		AnisoClamp,      // s4
		AnisoWrap,       // s5
		ShadowCmp,       // s6(比較サンプラ LessEqual・境界=白。シャドウマップの PCF 用)
		LinearMirror,    // s7(マテリアルの per-texture アドレスモード Mirror 用)

		Count
	};

	// ShadowCmp: シャドウマップの PCF 用比較サンプラ。標準 Z(近=0)なので LessEqual、
	// マップ外は白(=遮蔽なし)にフォールバックする border。
	inline constexpr rhi::StaticSamplerDesc GlobalStaticSamplers[]
	{
		{ .shaderRegister = 0, .filter = rhi::StaticSamplerFilter::Point,            .address = rhi::StaticSamplerAddress::Clamp },       // PointClamp
		{ .shaderRegister = 1, .filter = rhi::StaticSamplerFilter::Point,            .address = rhi::StaticSamplerAddress::Wrap },        // PointWrap
		{ .shaderRegister = 2, .filter = rhi::StaticSamplerFilter::Linear,           .address = rhi::StaticSamplerAddress::Clamp },       // LinearClamp
		{ .shaderRegister = 3, .filter = rhi::StaticSamplerFilter::Linear,           .address = rhi::StaticSamplerAddress::Wrap },        // LinearWrap
		{ .shaderRegister = 4, .filter = rhi::StaticSamplerFilter::Aniso,            .address = rhi::StaticSamplerAddress::Clamp },       // AnisoClamp
		{ .shaderRegister = 5, .filter = rhi::StaticSamplerFilter::Aniso,            .address = rhi::StaticSamplerAddress::Wrap },        // AnisoWrap
		{ .shaderRegister = 6, .filter = rhi::StaticSamplerFilter::ComparisonLinear, .address = rhi::StaticSamplerAddress::BorderWhite }, // ShadowCmp
		{ .shaderRegister = 7, .filter = rhi::StaticSamplerFilter::Linear,           .address = rhi::StaticSamplerAddress::Mirror },      // LinearMirror
	};
	static_assert(std::size(GlobalStaticSamplers) == static_cast<size_t>(StaticSampler::Count));

	/** DeviceDesc::rootSignature に渡す構成。 */
	[[nodiscard]] inline rhi::GlobalRootSignatureDesc MakeGlobalRootSignatureDesc()
	{
		return rhi::GlobalRootSignatureDesc
		{
			.pushConstantDwords = MaxPushConstantDwords,
			.rootCbvCount = static_cast<uint32_t>(ShaderConstantSlot::Count),
			.staticSamplers = GlobalStaticSamplers
		};
	}

	/** ルートCBV(View/Pass)をGPU VAで設定する糖衣。 */
	template<typename TCommandContext>
	inline void SetShaderConstants(TCommandContext& context, ShaderConstantSlot slot, rhi::GpuVirtualAddress va)
	{
		context.SetRootConstantBuffer(static_cast<uint32_t>(slot), va);
	}
}
