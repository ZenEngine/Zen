#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		/** レイと球の最近交差距離(Common.slang RaySphereIntersectNearest と同式。交差なし = -1)。 */
		float RaySphereNearest(const double ox, const double oy, const double oz, const double dx, const double dy, const double dz, const double radius) noexcept
		{
			const double b{ 2.0 * (dx * ox + dy * oy + dz * oz) };
			const double c{ ox * ox + oy * oy + oz * oz - radius * radius };
			const double delta{ b * b - 4.0 * c };
			if (delta < 0.0)
			{
				return -1.0f;
			}
			const double root{ std::sqrt(delta) };
			const double sol0{ (-b - root) * 0.5 };
			const double sol1{ (-b + root) * 0.5 };
			if (sol0 < 0.0 && sol1 < 0.0)
			{
				return -1.0f;
			}
			if (sol0 < 0.0)
			{
				return static_cast<float>((std::max)(0.0, sol1));
			}
			if (sol1 < 0.0)
			{
				return static_cast<float>((std::max)(0.0, sol0));
			}
			return static_cast<float>((std::max)(0.0, (std::min)(sol0, sol1)));
		}
	}

	Vector3f SkyAtmosphereFeature::ComputeSunTransmittance(const SkyAtmosphereParams& params,
		const Vector3f& sunDirectionWorld, const float altitudeKm) noexcept
	{
		const float len{ sunDirectionWorld.Length() };
		if (len < 1e-6f)
		{
			return Vector3f{ 1.0f, 1.0f, 1.0f };
		}
		// スカイ空間 = Z-up(world Y → sky Z)。受光点は惑星中心から bottomRadius + 海抜。
		const double dirZ{ sunDirectionWorld.GetY() / len };
		const double dirX{ sunDirectionWorld.GetX() / len };
		const double dirY{ -sunDirectionWorld.GetZ() / len };
		const double bottom{ params.bottomRadiusKm };
		const double top{ params.topRadiusKm };
		const double height{ bottom + (std::max)(static_cast<double>(altitudeKm), 0.001) };
		// 地平線: 太陽が地面に隠れると 0(±0.5° で滑らかに)。
		const double horizonCos{ -std::sqrt((std::max)(height * height - bottom * bottom, 0.0)) / height };
		const double horizonFade{ std::clamp((dirZ - horizonCos + 0.0087) / 0.0175, 0.0, 1.0) };
		if (horizonFade <= 0.0)
		{
			return Vector3f{ 0.0f, 0.0f, 0.0f };
		}
		// 光学的深さの積分(IntegrateOpticalDepth と同じ 40 サンプル・sampleSegmentT 0.3)。
		const float tTop{ RaySphereNearest(0.0, 0.0, height, dirX, dirY, dirZ, top) };
		if (tTop <= 0.0f)
		{
			return Vector3f{ 1.0f, 1.0f, 1.0f };
		}
		const double rayleighExp{ -1.0 / params.rayleighScaleHeightKm };
		const double mieExp{ -1.0 / params.mieScaleHeightKm };
		double optical[3]{};
		const double sampleCount{ 40.0 };
		double t{ 0.0 };
		for (double sample = 0.0; sample < sampleCount; sample += 1.0)
		{
			const double newT{ tTop * (sample + 0.3) / sampleCount };
			const double dt{ newT - t };
			t = newT;
			const double px{ dirX * t };
			const double py{ dirY * t };
			const double pz{ height + dirZ * t };
			const double viewHeight{ std::sqrt(px * px + py * py + pz * pz) - bottom };
			const double densityMie{ std::exp(mieExp * viewHeight) };
			const double densityRay{ std::exp(rayleighExp * viewHeight) };
			// オゾン: 25km まで線形増加 → 以降線形減少(RenderPipeline の absorptionDensity と同じ係数)。
			const double densityOzo{ std::clamp(viewHeight < 25.0
				? viewHeight / 15.0 - 2.0 / 3.0
				: -viewHeight / 15.0 + 8.0 / 3.0, 0.0, 1.0) };
			for (int i{ 0 }; i < 3; ++i)
			{
				const double extinction{ densityMie * params.mieExtinction[i] + densityRay * params.rayleighScattering[i]
					+ densityOzo * params.absorptionExtinction[i] };
				optical[i] += extinction * dt;
			}
		}
		return Vector3f{
			static_cast<float>(std::exp(-optical[0]) * horizonFade),
			static_cast<float>(std::exp(-optical[1]) * horizonFade),
			static_cast<float>(std::exp(-optical[2]) * horizonFade) };
	}

	SkyAtmosphereFeature::SkyAtmosphereFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		// LUT 生成はすべて CS(Sky*.slang)。PSO はここで一度だけ作る。
		const auto makeComputePipeline = [&](const char* shaderName, const char* entryPoint, const char8_t* debugName)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode(shaderName, entryPoint);
			desc.debugName = debugName;
			return psoCache.GetOrCreate(desc);
		};
		_transmittanceLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyTransmittanceLut", "CsSkyTransmittanceLut", u8"SkyTransmittanceLutPipeline");
		_multiScatteringLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyMultiScatteringLut", "CsSkyMultiScatteringLut", u8"SkyMultiScatteringLutPipeline");
		_skyViewLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyViewLut", "CsSkyViewLut", u8"SkyViewLutPipeline");
		_aerialPerspectiveLutPipeline = makeComputePipeline("ZnShaders.SkyAtmosphere.SkyAerialPerspectiveLut", "CsSkyAerialPerspectiveLut", u8"SkyAerialPerspectiveLutPipeline");

		// スカイ最終描画: フルスクリーン、深度なし、HDR シーンカラー(RGBA16F)へ premultiplied alpha で合成
		// (シェーダ出力 = float4(輝度, 1-平均透過率)。SrcBlend=One, DestBlend=InvSrcAlpha)。
		rhi::GraphicsPipelineDesc desc{};
		desc.vertexShader = shaders.GetBytecode("ZnShaders.SkyAtmosphere.SkyRayMarching", "VsSkyRayMarching");
		desc.pixelShader = shaders.GetBytecode("ZnShaders.SkyAtmosphere.SkyRayMarching", "PsSkyRayMarching");
		desc.topology = rhi::PrimitiveTopology::TriangleList;
		desc.raster.cullMode = rhi::CullMode::None;
		desc.depthStencil.depthTestEnable = false;
		desc.depthStencil.depthWriteEnable = false;
		desc.numColorTargets = 1;
		desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
		desc.depthFormat = rhi::TextureFormat::Undefined;
		desc.blend[0].blendEnable = true;
		desc.blend[0].srcColor = rhi::BlendFactor::One;
		desc.blend[0].dstColor = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].colorOp = rhi::BlendOp::Add;
		desc.blend[0].srcAlpha = rhi::BlendFactor::One;
		desc.blend[0].dstAlpha = rhi::BlendFactor::InvSrcAlpha;
		desc.blend[0].alphaOp = rhi::BlendOp::Add;
		desc.debugName = u8"SkyRayMarchingPipeline";
		_rayMarchingPipeline = psoCache.GetOrCreate(desc);
	}

	SkyAtmosphereFeature::~SkyAtmosphereFeature()
	{
		if (_multiScatteringLut.IsValid()) { _device.DestroyTexture(_multiScatteringLut); }
		if (_transmittanceLut.IsValid()) { _device.DestroyTexture(_transmittanceLut); }
	}

	void SkyAtmosphereFeature::EnsureStaticLutTextures() const
	{
		const auto create{ [&](const uint32_t width, const uint32_t height, const char8_t* name)
		{
			rhi::TextureCreateDesc desc{};
			desc.width = width;
			desc.height = height;
			desc.format = rhi::TextureFormat::R16G16B16A16_Float;
			desc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
			desc.debugName = name;
			return _device.CreateTexture(desc);
		} };
		if (!_transmittanceLut.IsValid())
		{
			_transmittanceLut = create(kTransmittanceLutWidth, kTransmittanceLutHeight, u8"SkyTransmittanceLut");
		}
		if (!_multiScatteringLut.IsValid())
		{
			_multiScatteringLut = create(kMultiScatteringLutRes, kMultiScatteringLutRes, u8"SkyMultiScatteringLut");
		}
	}

	bool SkyAtmosphereFeature::StaticLutsUpToDate(const Span<const std::byte> key) const noexcept
	{
		return _staticLutsInitialized && _staticLutKey.size() == key.size()
			&& std::memcmp(_staticLutKey.data(), key.data(), key.size()) == 0;
	}

	uint64_t SkyAtmosphereFeature::BeginStaticLutBuild(const Span<const std::byte> key) const
	{
		_pendingStaticLutKey.assign(key.begin(), key.end());
		return ++_pendingStaticLutGeneration;
	}

	void SkyAtmosphereFeature::CommitStaticLuts(const uint64_t generation) const noexcept
	{
		// 書き込みは実行された = テクスチャは定常状態(最終アクセス SrvCompute)にある。内容が最新の要求と一致するのは、
		// この構築が最後に積まれたものであるときだけ(後から別の key で積まれていれば、その実行を待つ)。
		_staticLutsInitialized = true;
		++_staticLutBuildCount;
		if (generation == _pendingStaticLutGeneration)
		{
			_staticLutKey = _pendingStaticLutKey;
		}
		else
		{
			_staticLutKey.clear();
		}
	}

	void SkyAtmosphereFeature::SetParameters(const SkyAtmosphereParams& params) noexcept
	{
		_params = params;
		_active = true;
	}

	void SkyAtmosphereFeature::ClearParameters() noexcept
	{
		_params = SkyAtmosphereParams{};
		_active = false;
	}
}
