#include <ZnRenderer/RiverFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Console/Console.h>
#include <mutex>
#include <string>
#include <ZnCore/Tasks/TaskSystem.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <limits>

namespace zen
{
	/** 流れの焼き 1 回分(ワーカーが結果を書き、done を立てる。feature が消えてもジョブは自分の入力を持つので安全)。 */
	struct RiverFlowBakeJob final
	{
		RiverFlowDomain domain{};
		std::vector<RiverRibbonSample> samples{};
		std::atomic<bool> cancel{ false };
		std::atomic<bool> done{ false };
		RiverFlowTexture texture{};
		uint32_t steps{ 0 };
		uint32_t fluidCells{ 0 };
		bool unstable{ false };
		float meanFoam{ 0.0f }, shearActive{ 0.0f }, steepActive{ 0.0f }, maxShear{ 0.0f }, maxSteep{ 0.0f };
		double milliseconds{ 0.0 };
		TaskHandle task{};

		void Run()
		{
			const auto start{ std::chrono::steady_clock::now() };
			const RiverFlowBakeSettings& settings{ RiverFeature::FlowBakeSettings() };
			const RiverFlowField field{ SolveRiverFlow(domain, settings, &cancel) };
			if (!field.cancelled && !field.Empty())
			{
				texture = ResampleRiverFlow(domain, field, Span<const RiverRibbonSample>{ samples.data(), samples.size() }, settings);
			}
			steps = field.steps;
			fluidCells = field.fluidCells;
			unstable = field.unstable;
			meanFoam = field.meanFoam;
			shearActive = field.shearActive;
			steepActive = field.steepActive;
			maxShear = field.maxShear;
			maxSteep = field.maxSteep;
			milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
			done.store(true, std::memory_order_release);
		}
	};

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRiver, Info, All);

		// 焼きの入力をファイルへ書く(診断: 実地形の入力をテスト RiverFlowBake.DumpedDomain で再現する)。
		// 有効な間は焼きのたびに上書き(地形の掘り込みで焼き直した最後の入力が残る)。off で止める。
		std::mutex g_domainDumpMutex{};
		std::u8string g_domainDumpPath{};
		ConsoleCommand g_cmdDumpFlowDomain{
			u8"r.River.DumpFlowDomain",
			u8"川の流れの焼きの入力(格子・水面・川底・断面列)を焼きのたびにファイルへ上書きする。 r.River.DumpFlowDomain <path|off>",
			[](Span<const StringView> args)
			{
				const std::lock_guard lock{ g_domainDumpMutex };
				if (args.empty() || args[0] == StringView{ u8"off" })
				{
					g_domainDumpPath.clear();
					ZEN_LOG(LogRiver, Info, u8"焼きの入力の書き出しを止めました");
					return;
				}
				g_domainDumpPath.assign(args[0].data(), args[0].size());
				ZEN_LOG(LogRiver, Info, u8"焼きの入力を書き出します(焼きのたびに上書き): {Path}", args[0]);
			}
		};

		[[nodiscard]] bool SameSamples(const std::vector<RiverRibbonSample>& a, Span<const RiverRibbonSample> b)
		{
			if (a.size() != b.size())
			{
				return false;
			}
			for (size_t i = 0; i < a.size(); ++i)
			{
				if (std::memcmp(&a[i], &b[i], sizeof(RiverRibbonSample)) != 0)
				{
					return false;
				}
			}
			return true;
		}
	}

	RiverProfile RiverFeature::BuildProfile(const Span<const RiverRibbonSample> samples, const Span<const RiverJunctionFoam> junctions,
		const float startWhite, const float endWhite)
	{
		RiverProfile profile{};
		if (samples.size() < 2)
		{
			return profile;
		}
		const float length{ samples[samples.size() - 1].distance };
		if (!(length > 0.0f))
		{
			return profile;
		}
		constexpr float kSpacing{ 0.5f };
		constexpr uint32_t kMaxCount{ 4096 };
		const uint32_t count{ std::clamp(static_cast<uint32_t>(std::ceil(length / kSpacing)) + 1u, 2u, kMaxCount) };
		const float spacing{ length / static_cast<float>(count - 1) };
		const auto smoothstep{ [](const float e0, const float e1, const float x)
		{
			const float t{ std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f) };
			return t * t * (3.0f - 2.0f * t);
		} };

		// 等間隔の水面高さ(断面の間は線形)。
		std::vector<float> y(count);
		size_t segment{ 0 };
		float halfWidthSum{ 0.0f };
		for (const RiverRibbonSample& sample : samples)
		{
			halfWidthSum += sample.halfWidth;
		}
		const float averageHalfWidth{ halfWidthSum / static_cast<float>(samples.size()) };
		for (uint32_t g = 0; g < count; ++g)
		{
			const float d{ static_cast<float>(g) * spacing };
			while (segment + 2 < samples.size() && samples[segment + 1].distance < d)
			{
				++segment;
			}
			const RiverRibbonSample& a{ samples[segment] };
			const RiverRibbonSample& b{ samples[segment + 1] };
			const float t{ std::clamp((d - a.distance) / (std::max)(b.distance - a.distance, 1.0e-4f), 0.0f, 1.0f) };
			y[g] = a.position.GetY() + (b.position.GetY() - a.position.GetY()) * t;
		}

		// 勾配(±1 m の差分。流れの向きに下る = 正)と落水の強さ。
		const int32_t k{ (std::max)(1, static_cast<int32_t>(std::lround(1.0f / spacing))) };
		std::vector<float> slope(count);
		std::vector<float> fall(count);
		for (uint32_t g = 0; g < count; ++g)
		{
			const int32_t lo{ (std::max)(static_cast<int32_t>(g) - k, 0) };
			const int32_t hi{ (std::min)(static_cast<int32_t>(g) + k, static_cast<int32_t>(count) - 1) };
			slope[g] = (y[static_cast<size_t>(lo)] - y[static_cast<size_t>(hi)]) / (static_cast<float>(hi - lo) * spacing);
			fall[g] = smoothstep(0.2f, 0.6f, slope[g]);
		}

		// 白波: 段差の下の跳水(落水の後ろ jumpLength で消える。落水の上そのものは PS が落水として扱う)。
		const float jumpLength{ (std::max)(3.0f, 3.0f * averageHalfWidth) };
		const int32_t jumpWindow{ static_cast<int32_t>(std::ceil(jumpLength / spacing)) };
		const float endZone{ (std::max)(3.0f, 2.0f * averageHalfWidth) };
		profile.length = length;
		profile.count = count;
		profile.texels.resize(static_cast<size_t>(count) * 2);
		for (uint32_t g = 0; g < count; ++g)
		{
			float jump{ 0.0f };
			for (int32_t j = (std::max)(0, static_cast<int32_t>(g) - jumpWindow); j < static_cast<int32_t>(g); ++j)
			{
				const float behind{ static_cast<float>(static_cast<int32_t>(g) - j) * spacing };
				jump = (std::max)(jump, fall[static_cast<size_t>(j)] * (1.0f - behind / jumpLength));
			}
			float white{ jump * (1.0f - fall[g]) };
			const float d{ static_cast<float>(g) * spacing };
			for (const RiverJunctionFoam& junction : junctions)
			{
				// 合流: 流れ込む幅の半分だけ上流から立ち上がり、下流へ max(2 × 幅, 4 m) で消える。
				const float relative{ d - junction.distance };
				const float rise{ 0.5f * (std::max)(junction.width, 0.5f) };
				const float mix{ (std::max)(2.0f * junction.width, 4.0f) };
				if (relative > -rise && relative < mix)
				{
					const float w{ relative < 0.0f ? smoothstep(-rise, 0.0f, relative) : 1.0f - relative / mix };
					white = (std::max)(white, junction.strength * w);
				}
			}
			if (startWhite > 0.0f && d < endZone)
			{
				white = (std::max)(white, startWhite * (1.0f - d / endZone));
			}
			if (endWhite > 0.0f && length - d < endZone)
			{
				white = (std::max)(white, endWhite * (1.0f - (length - d) / endZone));
			}
			profile.texels[static_cast<size_t>(g) * 2 + 0] = slope[g];
			profile.texels[static_cast<size_t>(g) * 2 + 1] = std::clamp(white, 0.0f, 1.0f);
		}
		return profile;
	}

	bool RiverFeature::FindRibbonPoint(const Span<const RiverRibbonSample> into, const float x, const float y, const float z,
		float& outDistance, float& outSurfaceY)
	{
		bool found{ false };
		float best{ std::numeric_limits<float>::infinity() };
		for (size_t i = 0; i + 1 < into.size(); ++i)
		{
			const RiverRibbonSample& a{ into[i] };
			const RiverRibbonSample& b{ into[i + 1] };
			const float ax{ a.position.GetX() }, az{ a.position.GetZ() };
			const float sx{ b.position.GetX() - ax }, sz{ b.position.GetZ() - az };
			const float length2{ sx * sx + sz * sz };
			const float t{ length2 > 1.0e-8f ? std::clamp(((x - ax) * sx + (z - az) * sz) / length2, 0.0f, 1.0f) : 0.0f };
			const float dx{ x - (ax + sx * t) }, dz{ z - (az + sz * t) };
			const float lateral{ std::sqrt(dx * dx + dz * dz) };
			const float half{ a.halfWidth + (b.halfWidth - a.halfWidth) * t };
			const float surface{ a.position.GetY() + (b.position.GetY() - a.position.GetY()) * t };
			if (lateral <= half * 1.02f && std::fabs(y - surface) < 3.0f && lateral < best)
			{
				best = lateral;
				outDistance = a.distance + (b.distance - a.distance) * t;
				outSurfaceY = surface;
				found = true;
			}
		}
		return found;
	}

	void RiverFeature::UpdateJunctions()
	{
		// 同期点(Acquire / SetRibbon / Release = binder の同期)から呼ぶ。描画パケットが帯を参照している途中(UploadParams)で
		// 帯を作り直すと、そのフレームの描画が解放済みのバッファを引く。
		struct Result final
		{
			RiverInstance* instance{ nullptr };
			std::vector<float> cap{};
			std::vector<RiverJunctionFoam> foams{};
			float startWhite{ 0.0f };
			float endWhite{ 0.0f };
		};
		std::vector<Result> results{};
		for (RiverInstance& instance : _instances)
		{
			Result result{};
			result.instance = &instance;
			results.push_back(std::move(result)); // cap は合流があるときだけ作る(空 = 沈めない)
		}
		for (size_t a = 0; a < results.size(); ++a)
		{
			const std::vector<RiverRibbonSample>& from{ results[a].instance->samples };
			if (from.size() < 2)
			{
				continue;
			}
			for (size_t b = 0; b < results.size(); ++b)
			{
				const std::vector<RiverRibbonSample>& into{ results[b].instance->samples };
				if (a == b || into.size() < 2)
				{
					continue;
				}
				const Span<const RiverRibbonSample> intoSpan{ into.data(), into.size() };
				for (int32_t end = 0; end < 2; ++end)
				{
					// 端(終点 = 流れ込む / 始点 = 分かれ出る)が into の水面の中 = 合流。
					const RiverRibbonSample& tip{ end == 1 ? from.back() : from.front() };
					float junctionDistance{};
					float surfaceY{};
					if (!FindRibbonPoint(intoSpan, tip.position.GetX(), tip.position.GetY(), tip.position.GetZ(), junctionDistance, surfaceY))
					{
						continue;
					}
					// into の中にある断面を端から内へ沈める(into の水面の下 = into が上に描かれる)。
					const int32_t count{ static_cast<int32_t>(from.size()) };
					for (int32_t n = 0; n < count; ++n)
					{
						const int32_t i{ end == 1 ? count - 1 - n : n };
						const RiverRibbonSample& s{ from[static_cast<size_t>(i)] };
						float d{}, sy{};
						if (!FindRibbonPoint(intoSpan, s.position.GetX(), s.position.GetY(), s.position.GetZ(), d, sy))
						{
							break;
						}
						std::vector<float>& caps{ results[a].cap };
						if (caps.empty())
						{
							caps.assign(from.size(), std::numeric_limits<float>::quiet_NaN());
						}
						float& cap{ caps[static_cast<size_t>(i)] };
						cap = std::isnan(cap) ? sy - kJunctionSink : (std::min)(cap, sy - kJunctionSink);
					}
					(end == 1 ? results[a].endWhite : results[a].startWhite) = 0.6f;
					RiverJunctionFoam foam{};
					foam.distance = junctionDistance;
					foam.width = 2.0f * tip.halfWidth;
					results[b].foams.push_back(foam);
				}
			}
		}
		const auto sameCaps{ [](const std::vector<float>& x, const std::vector<float>& y)
		{
			if (x.size() != y.size())
			{
				return false;
			}
			for (size_t i = 0; i < x.size(); ++i)
			{
				if (std::isnan(x[i]) != std::isnan(y[i]) || (!std::isnan(x[i]) && x[i] != y[i]))
				{
					return false;
				}
			}
			return true;
		} };
		for (Result& result : results)
		{
			RiverInstance& instance{ *result.instance };
			if (sameCaps(instance.surfaceCap, result.cap) && instance.junctionFoams == result.foams
				&& instance.startWhite == result.startWhite && instance.endWhite == result.endWhite)
			{
				continue;
			}
			instance.surfaceCap = std::move(result.cap);
			instance.junctionFoams = std::move(result.foams);
			instance.startWhite = result.startWhite;
			instance.endWhite = result.endWhite;
			RebuildMesh(instance);
		}
	}

	RenderMeshData RiverFeature::BuildRibbon(const Span<const RiverRibbonSample> samples)
	{
		RenderMeshData data{};
		if (samples.size() < 2)
		{
			return data;
		}
		constexpr uint32_t kAcross{ kAcrossSegments + 1 };
		const uint32_t sections{ static_cast<uint32_t>(samples.size()) };
		data.vertices.resize(static_cast<size_t>(sections) * kAcross);
		data.indices.reserve(static_cast<size_t>(sections - 1) * kAcrossSegments * 6);
		float boundsMin[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
		float boundsMax[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		for (uint32_t s = 0; s < sections; ++s)
		{
			const RiverRibbonSample& sample{ samples[s] };
			// 流向(XZ)を正規化。退化(0)は前の断面の向き、それも無ければ +X。
			float fx{ sample.flowDir.GetX() }, fz{ sample.flowDir.GetZ() };
			float len{ std::sqrt(fx * fx + fz * fz) };
			if (len < 1.0e-6f)
			{
				if (s > 0)
				{
					const StaticMeshVertex& prev{ data.vertices[static_cast<size_t>(s - 1) * kAcross] };
					fx = prev.tangent[0];
					fz = prev.tangent[2];
				}
				else
				{
					fx = 1.0f;
					fz = 0.0f;
				}
				len = std::sqrt(fx * fx + fz * fz);
				if (len < 1.0e-6f) { fx = 1.0f; fz = 0.0f; len = 1.0f; }
			}
			fx /= len;
			fz /= len;
			// right = Y × flow = (flow.z, 0, −flow.x)。flow × right = +Y = 地形格子と同じ巻きで表が上。
			const float rx{ fz }, rz{ -fx };
			const float cx{ sample.position.GetX() }, cy{ sample.position.GetY() }, cz{ sample.position.GetZ() };
			const float half{ (std::max)(sample.halfWidth, 0.0f) };
			// 面の法線 = 流れの向きの水面の勾配で傾ける(段差・滝で「上向き」のままだと、下から見上げたとき裏面扱いで反転して
			// 泡が真っ黒になる = 実機で踏んだ)。勾配は前後の断面の差分(流れの向きに下る = 正)。
			const uint32_t prevIndex{ s > 0 ? s - 1 : s };
			const uint32_t nextIndex{ s + 1 < sections ? s + 1 : s };
			const float run{ samples[nextIndex].distance - samples[prevIndex].distance };
			const float slope{ run > 1.0e-3f ? (samples[prevIndex].position.GetY() - samples[nextIndex].position.GetY()) / run : 0.0f };
			const float nx{ slope * fx }, nz{ slope * fz };
			const float nLength{ std::sqrt(nx * nx + 1.0f + nz * nz) };
			for (uint32_t a = 0; a < kAcross; ++a)
			{
				const float u{ -1.0f + 2.0f * static_cast<float>(a) / static_cast<float>(kAcrossSegments) };
				StaticMeshVertex& v{ data.vertices[static_cast<size_t>(s) * kAcross + a] };
				v.position[0] = cx + rx * (u * half);
				v.position[1] = cy;
				v.position[2] = cz + rz * (u * half);
				v.normal[0] = nx / nLength;
				v.normal[1] = 1.0f / nLength;
				v.normal[2] = nz / nLength;
				v.uv[0] = u;
				v.uv[1] = sample.distance;
				v.tangent[0] = fx;
				v.tangent[1] = 0.0f;
				v.tangent[2] = fz;
				v.tangent[3] = 1.0f;
				for (int k = 0; k < 3; ++k)
				{
					boundsMin[k] = (std::min)(boundsMin[k], v.position[k]);
					boundsMax[k] = (std::max)(boundsMax[k], v.position[k]);
				}
			}
		}
		// ---- 岸の濡れ帯(水の頂点の後ろ。全断面が帯を持つときだけ)----
		bool hasBank{ true };
		for (uint32_t s = 0; s < sections; ++s)
		{
			hasBank = hasBank && samples[s].bankWidth > 0.0f;
		}
		constexpr uint32_t kBank{ RiverRibbonSample::kBankVertices };
		const uint32_t bankBase{ static_cast<uint32_t>(data.vertices.size()) };
		if (hasBank)
		{
			data.vertices.resize(data.vertices.size() + static_cast<size_t>(sections) * 2 * kBank);
			for (uint32_t s = 0; s < sections; ++s)
			{
				const RiverRibbonSample& sample{ samples[s] };
				const StaticMeshVertex& waterCenter{ data.vertices[static_cast<size_t>(s) * kAcross + kAcrossSegments / 2] };
				const float fx{ waterCenter.tangent[0] }, fz{ waterCenter.tangent[2] };
				const float rx{ fz }, rz{ -fx };
				const float waterY{ sample.position.GetY() };
				const float inner{ (std::max)(sample.halfWidth - sample.bankInset, 0.0f) };
				for (uint32_t side = 0; side < 2; ++side)
				{
					const float sign{ side == 0 ? -1.0f : 1.0f };
					for (uint32_t b = 0; b < kBank; ++b)
					{
						const float t{ static_cast<float>(b) / static_cast<float>(kBank - 1) };
						const float offset{ inner + (sample.halfWidth + sample.bankWidth - inner) * t };
						StaticMeshVertex& v{ data.vertices[bankBase + (static_cast<size_t>(s) * 2 + side) * kBank + b] };
						const float y{ sample.bankHeights[side][b] };
						v.position[0] = sample.position.GetX() + rx * sign * offset;
						v.position[1] = y;
						v.position[2] = sample.position.GetZ() + rz * sign * offset;
						v.normal[0] = 0.0f;
						v.normal[1] = 1.0f;
						v.normal[2] = 0.0f;
						// 濡れ: 水面からの高さ(kBankWetHeight で 0)× 水際からの距離(外縁で 0)。水面下は 1。
						const float aboveWater{ y - waterY };
						const float byHeight{ std::clamp(1.0f - aboveWater / kBankWetHeight, 0.0f, 1.0f) };
						const float byDistance{ std::clamp(1.0f - (offset - sample.halfWidth) / (std::max)(sample.bankWidth, 1.0e-3f), 0.0f, 1.0f) };
						v.uv[0] = sign * (2.0f + t);
						v.uv[1] = byHeight * byDistance;
						v.tangent[0] = fx;
						v.tangent[1] = 0.0f;
						v.tangent[2] = fz;
						v.tangent[3] = 1.0f;
						for (int k = 0; k < 3; ++k)
						{
							boundsMin[k] = (std::min)(boundsMin[k], v.position[k]);
							boundsMax[k] = (std::max)(boundsMax[k], v.position[k]);
						}
					}
				}
			}
		}

		for (uint32_t s = 0; s + 1 < sections; ++s)
		{
			for (uint32_t a = 0; a < kAcrossSegments; ++a)
			{
				// i0 = (across a, section s)、i1 = +across(= +x 側)、i2 = +section(= 流向 = +z 側)。
				// (i0, i2, i3) / (i0, i3, i1) = 地形格子(GridTopology)と同じ巻き = 表が +Y。
				const uint32_t i0{ s * kAcross + a };
				const uint32_t i1{ i0 + 1 };
				const uint32_t i2{ i0 + kAcross };
				const uint32_t i3{ i2 + 1 };
				data.indices.push_back(i0);
				data.indices.push_back(i2);
				data.indices.push_back(i3);
				data.indices.push_back(i0);
				data.indices.push_back(i3);
				data.indices.push_back(i1);
			}
			if (!hasBank)
			{
				continue;
			}
			for (uint32_t side = 0; side < 2; ++side)
			{
				for (uint32_t b = 0; b + 1 < kBank; ++b)
				{
					// 右(+right)側は内 → 外 = +x と同じ向き = 水と同じ巻き。左側は内 → 外が −x = 巻きを反転。
					const uint32_t i0{ bankBase + (s * 2 + side) * kBank + b };
					const uint32_t i1{ i0 + 1 };
					const uint32_t i2{ i0 + 2 * kBank };
					const uint32_t i3{ i2 + 1 };
					if (side == 1)
					{
						data.indices.push_back(i0); data.indices.push_back(i2); data.indices.push_back(i3);
						data.indices.push_back(i0); data.indices.push_back(i3); data.indices.push_back(i1);
					}
					else
					{
						data.indices.push_back(i0); data.indices.push_back(i3); data.indices.push_back(i2);
						data.indices.push_back(i0); data.indices.push_back(i1); data.indices.push_back(i3);
					}
				}
			}
		}
		// 量子化の範囲(位置 int16。高さは断面で一定なので Y の範囲が 0 でもよいが、step が 0 にならないよう少し持つ)。
		for (int k = 0; k < 3; ++k)
		{
			if (boundsMax[k] - boundsMin[k] < 0.01f)
			{
				boundsMin[k] -= 0.5f;
				boundsMax[k] += 0.5f;
			}
		}
		data.boundsMin = Vector3f{ boundsMin[0], boundsMin[1], boundsMin[2] };
		data.boundsMax = Vector3f{ boundsMax[0], boundsMax[1], boundsMax[2] };
		StaticMeshSubMesh subMesh{};
		subMesh.firstIndex = 0;
		subMesh.indexCount = static_cast<uint32_t>(data.indices.size());
		subMesh.materialSlot = 0;
		data.subMeshes.push_back(subMesh);
		return data;
	}

	std::vector<uint8_t> RiverFeature::GenerateFoamPattern(const uint32_t size)
	{
		std::vector<uint8_t> pixels(static_cast<size_t>(size) * size, 0);
		if (size == 0)
		{
			return pixels;
		}
		// 格子点の乱数(周期 period で巻く = 継ぎ目なし)。
		const auto hash{ [](uint32_t x, uint32_t y, const uint32_t seed) {
			uint32_t h{ x * 0x8DA6B343u ^ y * 0xD8163841u ^ seed * 0xCB1AB31Fu };
			h ^= h >> 13;
			h *= 0x5BD1E995u;
			h ^= h >> 15;
			return h;
		} };
		const auto unit{ [](const uint32_t h) { return static_cast<float>(h & 0xFFFFFFu) / 16777215.0f; } };
		const auto wrap{ [](const int32_t v, const int32_t period) { return static_cast<uint32_t>(((v % period) + period) % period); } };
		// Worley(セル中心までの距離の 1 番目と 2 番目。セル幅で正規化)。
		const auto worley{ [&](const float u, const float v, const int32_t period, const uint32_t seed, float& f1, float& f2, float& nearestRandom) {
			const float x{ u * static_cast<float>(period) }, y{ v * static_cast<float>(period) };
			const int32_t cx{ static_cast<int32_t>(std::floor(x)) }, cy{ static_cast<int32_t>(std::floor(y)) };
			f1 = f2 = 1.0e9f;
			for (int32_t dy = -1; dy <= 1; ++dy)
			{
				for (int32_t dx = -1; dx <= 1; ++dx)
				{
					const uint32_t h{ hash(wrap(cx + dx, period), wrap(cy + dy, period), seed) };
					const float px{ static_cast<float>(cx + dx) + 0.15f + 0.7f * unit(h) };
					const float py{ static_cast<float>(cy + dy) + 0.15f + 0.7f * unit(h * 0x27D4EB2Du + 1u) };
					const float d{ std::hypot(px - x, py - y) };
					if (d < f1) { f2 = f1; f1 = d; nearestRandom = unit(h * 0x165667B1u + 7u); } else if (d < f2) { f2 = d; }
				}
			}
		} };
		// 値ノイズ(周期 period。smoothstep 補間)。
		const auto valueNoise{ [&](const float u, const float v, const int32_t period, const uint32_t seed) {
			const float x{ u * static_cast<float>(period) }, y{ v * static_cast<float>(period) };
			const int32_t ix{ static_cast<int32_t>(std::floor(x)) }, iy{ static_cast<int32_t>(std::floor(y)) };
			float fx{ x - static_cast<float>(ix) }, fy{ y - static_cast<float>(iy) };
			fx = fx * fx * (3.0f - 2.0f * fx);
			fy = fy * fy * (3.0f - 2.0f * fy);
			const auto at{ [&](const int32_t ox, const int32_t oy) { return unit(hash(wrap(ix + ox, period), wrap(iy + oy, period), seed)); } };
			const float a{ at(0, 0) }, b{ at(1, 0) }, c{ at(0, 1) }, d{ at(1, 1) };
			return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fy;
		} };
		const auto smooth{ [](const float e0, const float e1, const float x) {
			const float t{ std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f) };
			return t * t * (3.0f - 2.0f * t);
		} };
		for (uint32_t y = 0; y < size; ++y)
		{
			for (uint32_t x = 0; x < size; ++x)
			{
				const float u{ (static_cast<float>(x) + 0.5f) / static_cast<float>(size) };
				const float v{ (static_cast<float>(y) + 0.5f) / static_cast<float>(size) };
				float bigF1{}, bigF2{}, bigR{}, midF1{}, midF2{}, midR{}, smallF1{}, smallF2{}, smallR{};
				worley(u, v, 7, 11u, bigF1, bigF2, bigR);        // 大きな泡の穴(大きさはセルごとに違う・半数は穴なし)
				worley(u, v, 16, 13u, midF1, midF2, midR);       // 中くらいの穴
				worley(u, v, 29, 23u, smallF1, smallF2, smallR); // 細かい泡と泡の間の膜
				const float patch{ smooth(0.25f, 0.6f, 0.6f * valueNoise(u, v, 4, 5u) + 0.4f * valueNoise(u, v, 9, 7u)) };
				const float bigRadius{ bigR < 0.5f ? 0.0f : 0.1f + 0.35f * (bigR - 0.5f) * 2.0f };
				const float midRadius{ midR < 0.4f ? 0.0f : 0.08f + 0.22f * (midR - 0.4f) / 0.6f };
				const float hole{ (std::max)(1.0f - smooth(bigRadius * 0.6f, bigRadius + 1.0e-3f, bigF1),
					1.0f - smooth(midRadius * 0.5f, midRadius + 1.0e-3f, midF1)) };
				const float film{ 1.0f - smooth(0.0f, 0.1f, smallF2 - smallF1) };
				const float value{ patch * (0.85f + 0.15f * film) * (1.0f - 0.9f * hole) };
				pixels[static_cast<size_t>(y) * size + x] = static_cast<uint8_t>(std::clamp(value, 0.0f, 1.0f) * 255.0f + 0.5f);
			}
		}
		return pixels;
	}

	RiverFeature::RiverFeature(rhi::Device& device, GpuUploadManager& uploads, ShaderLibrary& shaders, PsoCache& /*psoCache*/,
		MaterialShaderCache& materialShaders, MaterialSystem& materials, MeshFeature& meshFeature)
		: _device{ device }
		, _uploads{ uploads }
		, _materials{ materials }
		, _meshFeature{ meshFeature }
	{
		_forwardPipeline = materialShaders.GetOrCreate("zen-river-forward",
			shaders.GetBytecode("Passes.RiverForward", "PsRiverForward"), MaterialVertexPath::WaterForward,
			shaders.GetBytecode("Passes.RiverForward", "VsRiverWater"));

		rhi::BufferDesc bufferDesc{};
		bufferDesc.sizeInBytes = kParamsBufferBytes;
		bufferDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		bufferDesc.memory = rhi::MemoryAccess::GpuOnly;
		bufferDesc.debugName = u8"RiverParams";
		_paramsBuffer = _device.CreateBuffer(bufferDesc);
		_paramsSrv = _device.GetSrvIndex(_paramsBuffer);

		// 泡テクスチャ(mip 付き。遠くは mip が模様を平均 = ちらつかない)。全川で共有。
		{
			std::vector<uint8_t> level{ GenerateFoamPattern(kFoamTextureSize) };
			uint32_t mipCount{ 1 };
			for (uint32_t s{ kFoamTextureSize }; s > 1; s >>= 1) { ++mipCount; }
			rhi::TextureCreateDesc desc{};
			desc.width = kFoamTextureSize;
			desc.height = kFoamTextureSize;
			desc.format = rhi::TextureFormat::R8_Unorm;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.numMipLevels = static_cast<uint8_t>(mipCount);
			desc.debugName = u8"RiverFoam";
			_foamTexture = _device.CreateTexture(desc);
			if (_foamTexture.IsValid())
			{
				_foamSrv = _device.GetSrvIndex(_foamTexture);
				uint32_t size{ kFoamTextureSize };
				for (uint32_t mip{ 0 }; mip < mipCount; ++mip)
				{
					_uploads.UploadTexture(_foamTexture, mip, 0, Span<const std::byte>{
						reinterpret_cast<const std::byte*>(level.data()), level.size() });
					if (size == 1)
					{
						break;
					}
					const uint32_t next{ size / 2 };
					std::vector<uint8_t> down(static_cast<size_t>(next) * next);
					for (uint32_t y{ 0 }; y < next; ++y)
					{
						for (uint32_t x{ 0 }; x < next; ++x)
						{
							const auto at{ [&](const uint32_t sx, const uint32_t sy) { return static_cast<uint32_t>(level[static_cast<size_t>(sy) * size + sx]); } };
							down[static_cast<size_t>(y) * next + x] = static_cast<uint8_t>(
								(at(2 * x, 2 * y) + at(2 * x + 1, 2 * y) + at(2 * x, 2 * y + 1) + at(2 * x + 1, 2 * y + 1) + 2) / 4);
						}
					}
					level.swap(down);
					size = next;
				}
			}
		}

		// スロットブロックは全部ここで登録する(海と同じ理由: Flush 後の追記になるとそのフレームの PS が magic 不一致)。
		_slotParamOffsets.reserve(kMaxRivers);
		_slotUsed.assign(kMaxRivers, false);
		for (uint32_t slotIndex{ 0 }; slotIndex < kMaxRivers; ++slotIndex)
		{
			WaterSlotParamsGpu params{};
			params.slot = slotIndex;
			params.paramsSrv = _paramsSrv;
			params.magic = kRiverSlotMagic;
			_slotParamOffsets.push_back(_materials.RegisterBlock(
				Span<const std::byte>{ reinterpret_cast<const std::byte*>(&params), sizeof(params) }));
		}
	}

	RiverFeature::~RiverFeature()
	{
		for (RiverInstance& instance : _instances)
		{
			CancelFlowBake(instance);
			ReleaseMesh(instance);
			ReleaseFlowTexture(instance);
			ReleaseProfile(instance);
		}
		if (_paramsBuffer.IsValid())
		{
			_device.DestroyBuffer(_paramsBuffer);
		}
		if (_foamTexture.IsValid())
		{
			_uploads.CancelPendingTexture(_foamTexture);
			_device.DestroyTexture(_foamTexture);
		}
		if (_displacementTexture.IsValid())
		{
			_device.DestroyTexture(_displacementTexture);
		}
	}

	uint32_t RiverFeature::AcquireSlot()
	{
		for (uint32_t i = 0; i < kMaxRivers; ++i)
		{
			if (!_slotUsed[i])
			{
				_slotUsed[i] = true;
				return i;
			}
		}
		return 0xFFFFFFFFu;
	}

	const RiverFlowBakeSettings& RiverFeature::FlowBakeSettings() noexcept
	{
		static const RiverFlowBakeSettings settings{};
		return settings;
	}

	RiverHandle RiverFeature::Acquire(const RiverSettings& settings, const Span<const RiverRibbonSample> samples, const uint32_t pickingId,
		RiverFlowDomain flowDomain)
	{
		const uint32_t slot{ AcquireSlot() };
		if (slot == 0xFFFFFFFFu)
		{
			ZEN_LOG(LogRiver, Warning, u8"川の予算({Max} 本)を超えたので描画しません", kMaxRivers);
			return RiverHandle{};
		}
		RiverInstance instance{};
		instance.settings = settings;
		instance.samples.assign(samples.begin(), samples.end());
		instance.slot = slot;
		instance.pickingId = pickingId;
		const RiverHandle handle{ _instances.emplace(std::move(instance)) };
		if (RiverInstance* stored{ _instances.get(handle) })
		{
			RebuildMesh(*stored);
			RequestFlowBake(*stored, std::move(flowDomain));
		}
		UpdateJunctions();
		return handle;
	}

	void RiverFeature::SetSettings(const RiverHandle handle, const RiverSettings& settings)
	{
		if (RiverInstance* instance{ _instances.get(handle) })
		{
			instance->settings = settings; // パラメータはヘッダ upload(毎グラフ)で届く = メッシュは触らない
		}
	}

	void RiverFeature::SetRibbon(const RiverHandle handle, const Span<const RiverRibbonSample> samples, RiverFlowDomain flowDomain)
	{
		RiverInstance* instance{ _instances.get(handle) };
		if (instance == nullptr)
		{
			return;
		}
		if (!SameSamples(instance->samples, samples))
		{
			instance->samples.assign(samples.begin(), samples.end());
			RebuildMesh(*instance);
			UpdateJunctions();
		}
		// 帯が同じでも川底(岩を盛った等)が変われば焼き直す。指紋が同じなら何もしない。
		RequestFlowBake(*instance, std::move(flowDomain));
	}

	void RiverFeature::SetSelected(const RiverHandle handle, const bool selected)
	{
		if (RiverInstance* instance{ _instances.get(handle) })
		{
			instance->selected = selected;
			_meshFeature.SetSelected(instance->mesh, selected);
		}
	}

	void RiverFeature::Release(const RiverHandle handle)
	{
		if (RiverInstance* instance{ _instances.get(handle) })
		{
			CancelFlowBake(*instance);
			ReleaseMesh(*instance);
			ReleaseFlowTexture(*instance);
			ReleaseProfile(*instance);
			if (instance->slot < kMaxRivers)
			{
				_slotUsed[instance->slot] = false;
			}
			_instances.erase(handle);
			UpdateJunctions(); // 受け側 / 流れ込む側の沈め・白波を外す
		}
	}

	void RiverFeature::ReleaseMesh(RiverInstance& instance)
	{
		_meshFeature.ReleaseMesh(instance.mesh);
		instance.mesh = MeshHandle{};
		if (instance.resourceValid)
		{
			// 同じフレームに作り直す(Acquire 直後の合流の反映など)と、作ったばかりの帯の転送が未実行のまま残る = 破棄した
			// バッファへ転送が走る。テクスチャ(CancelPendingTexture)と同じく先に取り消す。
			for (const rhi::BufferHandle buffer : { instance.resource.VertexBuffer(), instance.resource.IndexBuffer(), instance.resource.MeshletBuffer() })
			{
				if (buffer.IsValid())
				{
					_uploads.CancelPendingBuffer(buffer);
				}
			}
			instance.resource.Destroy(_device);
			instance.resourceValid = false;
		}
	}

	rhi::TextureHandle RiverFeature::AcquireDisplacementTarget()
	{
		if (!_displacementTexture.IsValid())
		{
			rhi::TextureCreateDesc desc{};
			desc.width = WaterDisplacementWindow::kResolution;
			desc.height = WaterDisplacementWindow::kResolution;
			desc.format = rhi::TextureFormat::R16G16_Float; // R = 高さ m / G = 泡の濃度
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::RenderTarget;
			desc.debugName = u8"WaterDisplacement";
			_displacementTexture = _device.CreateTexture(desc);
			_displacementSrv = _displacementTexture.IsValid() ? _device.GetSrvIndex(_displacementTexture) : 0xFFFFFFFFu;
			_displacementAccess = rhi::PipelineAccess::Undefined;
		}
		return _displacementTexture;
	}

	void RiverFeature::SetEnabled(const bool enabled)
	{
		if (enabled == _enabled)
		{
			return;
		}
		_enabled = enabled;
		for (RiverInstance& instance : _instances)
		{
			if (enabled)
			{
				RebuildMesh(instance);
			}
			else
			{
				ReleaseMesh(instance);
			}
		}
	}

	void RiverFeature::RebuildMesh(RiverInstance& instance)
	{
		// 先に古い帯を外す(参照中の GPU バッファは RHI の遅延破棄に任せる = 海のトポロジ差し替えと同じ)。
		ReleaseMesh(instance);
		if (!_enabled)
		{
			return; // r.River 0: 帯は作らない(SetEnabled(true) で作る)
		}
		UploadProfile(instance);
		// 合流(§13): 他の川の中にある端の断面を、その川の水面の下へ沈めてから帯にする(水面の勾配の表は沈める前の高さ)。
		std::vector<RiverRibbonSample> capped{};
		Span<const RiverRibbonSample> ribbon{ instance.samples.data(), instance.samples.size() };
		if (instance.surfaceCap.size() == instance.samples.size())
		{
			for (size_t i = 0; i < instance.samples.size(); ++i)
			{
				const float cap{ instance.surfaceCap[i] };
				if (!std::isnan(cap) && instance.samples[i].position.GetY() > cap)
				{
					if (capped.empty())
					{
						capped.assign(instance.samples.begin(), instance.samples.end());
					}
					capped[i].position.SetY(cap);
				}
			}
			if (!capped.empty())
			{
				ribbon = Span<const RiverRibbonSample>{ capped.data(), capped.size() };
			}
		}
		const RenderMeshData data{ BuildRibbon(ribbon) };
		// 頂点間隔の最大(縦 = 断面の間隔・横 = 水面幅 / 分割)。FBM 波のうちこれの 4 倍より長い波長だけ頂点を変位させる。
		instance.vertexSpacing = 0.25f;
		for (size_t i = 0; i < instance.samples.size(); ++i)
		{
			const RiverRibbonSample& sample{ instance.samples[i] };
			instance.vertexSpacing = (std::max)(instance.vertexSpacing, 2.0f * sample.halfWidth / static_cast<float>(kAcrossSegments));
			if (i > 0)
			{
				instance.vertexSpacing = (std::max)(instance.vertexSpacing, sample.distance - instance.samples[i - 1].distance);
			}
		}
		if (data.vertices.empty() || data.indices.empty())
		{
			return;
		}
		instance.resource = StaticMeshRenderResource::Create(_device, _uploads, data, u8"RiverRibbon");
		instance.resourceValid = instance.resource.IsValid();
		if (!instance.resourceValid)
		{
			return;
		}
		MeshMaterialBinding binding{};
		binding.water = true;
		binding.waterVertexDisplacement = true; // VsRiverWater の FBM 波(影の受光面の印も同じ変位で描く)
		binding.forwardPipeline = _forwardPipeline;
		binding.paramOffset = _slotParamOffsets[instance.slot];
		std::vector<MeshMaterialBinding> slots{ binding };
		instance.mesh = _meshFeature.AcquireMesh(instance.resource, std::move(slots), Matrix44f::Identity);
		_meshFeature.SetPickingId(instance.mesh, instance.pickingId);
		_meshFeature.SetSelected(instance.mesh, instance.selected);
	}

	void RiverFeature::RequestFlowBake(RiverInstance& instance, RiverFlowDomain&& domain)
	{
		if (domain.Empty())
		{
			return; // 入力なし = 今の流れ(あれば)のまま
		}
		const uint64_t hash{ domain.Hash() };
		if (hash == instance.flowHash)
		{
			return;
		}
		CancelFlowBake(instance); // 古い入力の焼きは捨てる(走っていれば 32 ステップ以内に抜ける)
		instance.flowHash = hash;
		{
			const std::lock_guard lock{ g_domainDumpMutex };
			if (!g_domainDumpPath.empty())
			{
				const bool saved{ SaveRiverFlowDomain(g_domainDumpPath.c_str(), domain,
					Span<const RiverRibbonSample>{ instance.samples.data(), instance.samples.size() }) };
				ZEN_LOG(LogRiver, Info, u8"焼きの入力を書きました: {Path} ok={Ok}", StringView{ g_domainDumpPath.data(), g_domainDumpPath.size() },
					saved ? 1 : 0);
			}
		}
		auto job{ std::make_shared<RiverFlowBakeJob>() };
		job->domain = std::move(domain);
		job->samples = instance.samples;
		instance.bake = job;
		if (_tasks != nullptr)
		{
			job->task = _tasks->Launch(TaskDesc{ .name = u8"RiverFlowBake" }, [job]() { job->Run(); });
		}
		else
		{
			job->Run();
		}
	}

	void RiverFeature::CancelFlowBake(RiverInstance& instance)
	{
		if (instance.bake)
		{
			instance.bake->cancel.store(true, std::memory_order_relaxed);
			instance.bake.reset();
		}
		instance.flowHash = 0;
	}

	void RiverFeature::UploadProfile(RiverInstance& instance)
	{
		ReleaseProfile(instance);
		const RiverProfile profile{ BuildProfile(Span<const RiverRibbonSample>{ instance.samples.data(), instance.samples.size() },
			Span<const RiverJunctionFoam>{ instance.junctionFoams.data(), instance.junctionFoams.size() }, instance.startWhite, instance.endWhite) };
		if (profile.Empty())
		{
			return;
		}
		rhi::TextureCreateDesc desc{};
		desc.width = profile.count;
		desc.height = 1;
		desc.format = rhi::TextureFormat::R32G32_Float;
		desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		desc.debugName = u8"RiverProfile";
		instance.profileTexture = _device.CreateTexture(desc);
		if (!instance.profileTexture.IsValid())
		{
			return;
		}
		instance.profileSrv = _device.GetSrvIndex(instance.profileTexture);
		instance.profileInvLength = 1.0f / profile.length;
		_uploads.UploadTexture(instance.profileTexture, 0, 0, Span<const std::byte>{
			reinterpret_cast<const std::byte*>(profile.texels.data()), profile.texels.size() * sizeof(float) });
	}

	void RiverFeature::ReleaseProfile(RiverInstance& instance)
	{
		if (instance.profileTexture.IsValid())
		{
			_uploads.CancelPendingTexture(instance.profileTexture);
			_device.DestroyTexture(instance.profileTexture);
		}
		instance.profileTexture = {};
		instance.profileSrv = 0xFFFFFFFFu;
		instance.profileInvLength = 0.0f;
	}

	void RiverFeature::ReleaseFlowTexture(RiverInstance& instance)
	{
		if (instance.flowTexture.IsValid())
		{
			_uploads.CancelPendingTexture(instance.flowTexture);
			_device.DestroyTexture(instance.flowTexture);
		}
		instance.flowTexture = {};
		instance.flowSrv = 0xFFFFFFFFu;
		if (instance.elevationTexture.IsValid())
		{
			_uploads.CancelPendingTexture(instance.elevationTexture);
			_device.DestroyTexture(instance.elevationTexture);
		}
		instance.elevationTexture = {};
		instance.elevationSrv = 0xFFFFFFFFu;
	}

	void RiverFeature::PumpFlowBakes()
	{
		for (RiverInstance& instance : _instances)
		{
			if (!instance.bake || !instance.bake->done.load(std::memory_order_acquire))
			{
				continue;
			}
			const std::shared_ptr<RiverFlowBakeJob> job{ std::move(instance.bake) };
			instance.bake.reset();
			const RiverFlowTexture& texture{ job->texture };
			ZEN_LOG(LogRiver, Info, u8"River flow bake: {Cells} cells x {Steps} steps -> {Columns}x{Rows} ({Ms} ms) unstable={Unstable}"
				u8" foam mean={Foam} shear>min={Shear} (max {MaxShear}/m) steep>min={Steep} (max {MaxSteep})",
				job->fluidCells, job->steps, texture.columns, texture.rows, static_cast<uint32_t>(job->milliseconds), job->unstable ? 1 : 0,
				job->meanFoam, job->shearActive, job->maxShear, job->steepActive, job->maxSteep);
			if (texture.Empty())
			{
				continue; // 流体セルなし = 解析の流れのまま
			}
			ReleaseFlowTexture(instance);
			rhi::TextureCreateDesc desc{};
			desc.width = texture.columns;
			desc.height = texture.rows;
			desc.format = rhi::TextureFormat::R32G32B32A32_Float;
			desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
			desc.debugName = u8"RiverFlow";
			instance.flowTexture = _device.CreateTexture(desc);
			if (!instance.flowTexture.IsValid())
			{
				continue;
			}
			instance.flowSrv = _device.GetSrvIndex(instance.flowTexture);
			instance.flowUScale = texture.uScale;
			instance.flowVScale = texture.vScale;
			instance.flowVBias = texture.vBias;
			_uploads.UploadTexture(instance.flowTexture, 0, 0, Span<const std::byte>{
				reinterpret_cast<const std::byte*>(texture.texels.data()), texture.texels.size() * sizeof(float) });
			if (texture.elevation.size() == static_cast<size_t>(texture.columns) * texture.rows)
			{
				rhi::TextureCreateDesc elevationDesc{ desc };
				elevationDesc.format = rhi::TextureFormat::R32_Float;
				elevationDesc.debugName = u8"RiverElevation";
				instance.elevationTexture = _device.CreateTexture(elevationDesc);
				if (instance.elevationTexture.IsValid())
				{
					instance.elevationSrv = _device.GetSrvIndex(instance.elevationTexture);
					_uploads.UploadTexture(instance.elevationTexture, 0, 0, Span<const std::byte>{
						reinterpret_cast<const std::byte*>(texture.elevation.data()), texture.elevation.size() * sizeof(float) });
				}
			}
		}
	}

	void RiverFeature::WaitForFlowBakes()
	{
		for (RiverInstance& instance : _instances)
		{
			if (instance.bake && instance.bake->task.IsValid())
			{
				instance.bake->task.Wait();
			}
		}
		PumpFlowBakes();
	}

	bool RiverFeature::HasFlowTexture(const RiverHandle handle) const
	{
		const RiverInstance* instance{ _instances.get(handle) };
		return instance != nullptr && instance->flowSrv != 0xFFFFFFFFu;
	}

	void RiverFeature::UploadParams()
	{
		if (_instances.empty())
		{
			return;
		}
		PumpFlowBakes();
		std::byte bytes[kParamsBufferBytes]{};
		WaterShadingHeaderGpu header{};
		// FFT の SRV は無効(川は SampleOceanSurface を呼ばない)。forward 入力は海と同じ。
		header.derivsSrv0 = header.derivsSrv1 = header.derivsSrv2 = header.derivsSrv3 = 0xFFFFFFFFu;
		header.displacementSrv0 = header.displacementSrv1 = header.displacementSrv2 = header.displacementSrv3 = 0xFFFFFFFFu;
		header.foamSrv = 0xFFFFFFFFu;
		header.invPatch0 = header.invPatch1 = header.invPatch2 = header.invPatch3 = 1.0f;
		header.patch0 = 1.0f;
		header.simResolution = 1.0f;
		header.simResolution3 = 1.0f;
		header.slotCount = kMaxRivers;
		header.debugView = 0;
		header.sceneColorCopySrv = _forwardInputs.sceneColorCopySrv;
		header.sceneDepthCopySrv = _forwardInputs.sceneDepthCopySrv;
		header.dirLightBufferSrv = _forwardInputs.dirLightBufferSrv;
		header.dirLightCount = _forwardInputs.dirLightCount;
		header.reserved0 = 0xFFFFFFFFu;
		header.prefilteredEnvSrv = _forwardInputs.prefilteredEnvSrv;
		header.envBrdfLutSrv = _forwardInputs.envBrdfLutSrv;
		header.prefilteredMipCount = _forwardInputs.prefilteredMipCount;
		header.cameraNear = _forwardInputs.cameraNear;
		header.refractionStrength = 1.0f;
		header.absorptionScale = 1.0f;
		header.sssStrength = 1.0f;
		header.materialParamOffset = 0xFFFFFFFFu;
		header.sunTransmittance[0] = _forwardInputs.sunTransmittance[0];
		header.sunTransmittance[1] = _forwardInputs.sunTransmittance[1];
		header.sunTransmittance[2] = _forwardInputs.sunTransmittance[2];
		header.foamCoverage = 1.0f;
		header.foamInvCoverage = 1.0f;
		header.foamThreshold = 1.0f;
		header.foamSoftness = 1.0f;
		header.foamInvHeightBound = 0.0f; // crest = 0.5(平均)固定
		header.foamValid = 0;
		header.orthoFar = _forwardInputs.orthoFar;
		header.orthoRange = _forwardInputs.orthoRange;
		header.fogVolumeSrv = _forwardInputs.fogVolumeSrv;
		header.fogMaxDistance = _forwardInputs.fogMaxDistance;
		header.windDirX = 1.0f;
		header.windDirZ = 0.0f;
		header.foamSharpen = 1.0f;
		header.foamCrestBias = 0.0f;
		std::memcpy(bytes, &header, sizeof(header));
		for (const RiverInstance& instance : _instances)
		{
			if (instance.slot >= kMaxRivers)
			{
				continue;
			}
			const RiverSettings& s{ instance.settings };
			RiverParamsGpu params{};
			params.scatterR = s.scatterColor[0];
			params.scatterG = s.scatterColor[1];
			params.scatterB = s.scatterColor[2];
			params.roughness = s.roughness;
			params.absorptionR = s.absorption[0];
			params.absorptionG = s.absorption[1];
			params.absorptionB = s.absorption[2];
			params.flowSpeed = s.flowSpeed;
			params.rippleScale = s.rippleScale;
			params.rippleStrength = s.rippleStrength;
			params.foamBankWidth = s.foamBankWidth;
			params.foamStrength = s.foamStrength;
			params.refractionStrength = s.refractionStrength;
			params.sssStrength = s.sssStrength;
			params.rapidsSpeed = s.rapidsSpeed;
			params.flowSrv = _flowBakeEnabled ? instance.flowSrv : 0xFFFFFFFFu;
			params.flowUScale = instance.flowUScale;
			params.flowVScale = instance.flowVScale;
			params.flowVBias = instance.flowVBias;
			params.debugView = _debugView;
			params.foamTextureSrv = _foamSrv;
			params.foamTileMeters = kFoamTileMeters;
			params.vertexSpacing = instance.vertexSpacing;
			params.profileFlags = _profileFlags;
			params.elevationSrv = _flowBakeEnabled ? instance.elevationSrv : 0xFFFFFFFFu;
			params.displacementSrv = _displacementValid ? _displacementSrv : 0xFFFFFFFFu;
			params.profileSrv = instance.profileSrv;
			params.profileInvLength = instance.profileInvLength;
			params.causticsStrength = s.causticsStrength;
			params.displacementOriginX = _displacementWindow.originX;
			params.displacementOriginZ = _displacementWindow.originZ;
			params.displacementInvSize = 1.0f / (std::max)(_displacementWindow.sizeMeters, 1.0e-3f);
			std::memcpy(bytes + sizeof(WaterShadingHeaderGpu) + static_cast<size_t>(instance.slot) * sizeof(RiverParamsGpu), &params, sizeof(params));
		}
		_uploads.UploadBuffer(_paramsBuffer, 0, Span<const std::byte>{ bytes, sizeof(bytes) });
	}
}
