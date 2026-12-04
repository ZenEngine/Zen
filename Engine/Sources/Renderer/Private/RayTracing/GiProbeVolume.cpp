#include "GiProbeVolume.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Matrix44.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/ProbeBake.CsProbeVolumeBake.g.h>
#include <Passes/GiProbeDebug.PsGiProbeDebug.g.h>
#include <utility>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogProbeBake, Info, All);

		// コンソール要求は**世代カウンタ**(bool の一発フラグではない)。ボリュームはシーンごとに 1 つあるので、
		// フラグだと最初に読んだシーン(= たまたま最初に描かれた viewport のシーン)だけが焼いてしまう。
		// カウンタなら各ボリュームが自分の消化済み世代と比べて 1 回ずつ取り込む = 描画順に依存しない。
		std::atomic<uint64_t> GBakeRequestGeneration{ 0 };
		std::atomic<uint64_t> GClearRequestGeneration{ 0 };
		std::atomic<float> GBakeRequestSpacing{ 1.0f };

		ConsoleCommand GCmdProbeVolumeBake{
			u8"gi.bakevolume",
			u8"適応プローブボリューム(ブリック方式)をレイトレースベイクし、空間変化する拡散 GI を適用する。"
			u8"ジオメトリ近傍ほど高密度。 gi.bakevolume [最小間隔m=1.0]",
			[](Span<const StringView> args)
			{
				float spacing{ 1.0f };
				if (!args.empty())
				{
					float parsed{ 0.0f };
					const char* first{ AsChar(args[0].data()) };
					const auto result{ std::from_chars(first, first + args[0].size(), parsed) };
					if (result.ec == std::errc{} && parsed > 0.05f)
					{
						spacing = parsed;
					}
				}
				GBakeRequestSpacing.store(spacing, std::memory_order_relaxed);
				GBakeRequestGeneration.fetch_add(1, std::memory_order_relaxed);
			}
		};
		// 動的更新(Docs/Design/DynamicGlobalIlluminationPlan.md D1・D4・D5・D7)。数値は初期値で、計測で決め直す。
		CVarInt GCVarGiDynamic{ u8"r.GI.Dynamic", 0,
			u8"GI プローブの動的更新: 0=Off(gi.bakevolume の静的ベイクだけ) 1=On(毎フレーム少しずつ更新し続け、ライト・形状の変化へ追従する)" };
		CVarInt GCVarGiDynamicProbesPerFrame{ u8"r.GI.Dynamic.ProbesPerFrame", 256,
			u8"動的更新: 1 フレームに更新するプローブ数の上限(2〜16384。全プローブを 総数÷これ フレームで一巡する)" };
		CVarInt GCVarGiDynamicRaysPerProbe{ u8"r.GI.Dynamic.RaysPerProbe", 64,
			u8"動的更新: 1 プローブ 1 回の更新で撃つレイ数(64 の倍数へ切り上げ。64 / 128 / 256)" };
		CVarFloat GCVarGiDynamicHysteresis{ u8"r.GI.Dynamic.Hysteresis", 0.1f,
			u8"動的更新: SH・validity・空可視率の指数移動平均の係数の下限(1 = 履歴なし。小さいほど安定し、追従は遅くなる)" };
		CVarFloat GCVarGiDynamicMomentBlend{ u8"r.GI.Dynamic.MomentBlend", 0.25f,
			u8"動的更新: 距離モーメントの 2 回目以降の観測を混ぜる係数" };
		CVarInt GCVarGiDynamicWarmup{ u8"r.GI.Dynamic.WarmupUpdates", 8,
			u8"動的更新: プローブの準備度が 1 になる更新回数(それまでは消費側が空 SH と連続に混ぜる)" };
		CVarFloat GCVarGiDynamicMinSpacing{ u8"r.GI.Dynamic.MinSpacing", 1.0f,
			u8"動的更新: 配置の最小プローブ間隔 m(動的更新を始めるときに使う。変更は gi.clearprobe で作り直すと効く)" };

		ConsoleCommand GCmdProbeClear{
			u8"gi.clearprobe",
			u8"ベイク済みプローブボリュームを破棄して空 SH アンビエントへ戻す",
			[](Span<const StringView>) { GClearRequestGeneration.fetch_add(1, std::memory_order_relaxed); }
		};
	}

	bool GiProbeVolume::PollBakeRequest(float& outMinSpacing) noexcept
	{
		const uint64_t generation{ GBakeRequestGeneration.load(std::memory_order_relaxed) };
		if (generation == _consumedBakeRequest)
		{
			return false;
		}
		_consumedBakeRequest = generation;
		outMinSpacing = GBakeRequestSpacing.load(std::memory_order_relaxed);
		return true;
	}

	bool GiProbeVolume::PollClearRequest() noexcept
	{
		const uint64_t generation{ GClearRequestGeneration.load(std::memory_order_relaxed) };
		if (generation == _consumedClearRequest)
		{
			return false;
		}
		_consumedClearRequest = generation;
		return true;
	}

	GiProbeVolume::GiProbeVolume(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
		, _consumedBakeRequest{ GBakeRequestGeneration.load(std::memory_order_relaxed) }
		, _consumedClearRequest{ GClearRequestGeneration.load(std::memory_order_relaxed) }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.ProbeBake", "CsProbeVolumeBake");
		desc.debugName = u8"ProbeVolumeBakePipeline";
		_volumePipeline = psoCache.GetOrCreate(desc);
		desc.computeShader = shaders.GetBytecode("Passes.ProbeBake", "CsProbeVolumeClear");
		desc.debugName = u8"ProbeVolumeClearPipeline";
		_clearPipeline = psoCache.GetOrCreate(desc);
		desc.computeShader = shaders.GetBytecode("Passes.ProbeBake", "CsProbeVolumeUpdate");
		desc.debugName = u8"ProbeVolumeUpdatePipeline";
		_updatePipeline = psoCache.GetOrCreate(desc);
		desc.computeShader = shaders.GetBytecode("Passes.ProbeBake", "CsProbeVolumeCommit");
		desc.debugName = u8"ProbeVolumeCommitPipeline";
		_commitPipeline = psoCache.GetOrCreate(desc);

		// デバッグ球(viewport.giprobes)。HDR シーンカラーへ不透明で描く。シーン深度を深度ターゲットに
		// 固定機能の GREATER テスト+書き込み(reverse-Z)=シーンとの遮蔽と球同士の前後の両方が正しくなる。
		{
			rhi::GraphicsPipelineDesc debugDesc{};
			debugDesc.vertexShader = shaders.GetBytecode("Passes.GiProbeDebug", "VsGiProbeDebug");
			debugDesc.pixelShader = shaders.GetBytecode("Passes.GiProbeDebug", "PsGiProbeDebug");
			debugDesc.topology = rhi::PrimitiveTopology::TriangleList;
			debugDesc.raster.cullMode = rhi::CullMode::None;
			debugDesc.depthStencil.depthTestEnable = true;
			debugDesc.depthStencil.depthWriteEnable = true;
			debugDesc.depthStencil.depthCompareOp = rhi::CompareOp::Greater; // reverse-Z
			debugDesc.numColorTargets = 1;
			debugDesc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
			debugDesc.depthFormat = rhi::TextureFormat::D32_Float;
			debugDesc.debugName = u8"GiProbeDebugPipeline";
			_debugSpheresPipeline = psoCache.GetOrCreate(debugDesc);
		}
	}

	GiProbeVolume::~GiProbeVolume()
	{
		for (rhi::BufferHandle& pool : _pools)
		{
			if (pool.IsValid()) { _device.DestroyBuffer(pool); }
		}
		if (_staging.IsValid()) { _device.DestroyBuffer(_staging); }
	}

	uint32_t GiProbeVolume::PoolSrv() const
	{
		return _device.GetSrvIndex(_pools[_poolFront]);
	}

	void GiProbeVolume::RequestVolumeBake(Span<const GeometryBounds> bounds, float minSpacing)
	{
		minSpacing = (minSpacing > 0.05f) ? minSpacing : 1.0f;
		if (bounds.empty())
		{
			ZEN_LOG(LogProbeBake, Warning, u8"[GI] gi.bakevolume: ジオメトリが無いためスキップ");
			return;
		}

		// ---- 全体範囲 = 全インスタンス AABB の合併 + 余白。 ----
		Vector3f boundsMin{ bounds[0].min };
		Vector3f boundsMax{ bounds[0].max };
		for (const GeometryBounds& b : bounds)
		{
			boundsMin = Vector3f{ (std::min)(boundsMin.GetX(), b.min.GetX()),
				(std::min)(boundsMin.GetY(), b.min.GetY()), (std::min)(boundsMin.GetZ(), b.min.GetZ()) };
			boundsMax = Vector3f{ (std::max)(boundsMax.GetX(), b.max.GetX()),
				(std::max)(boundsMax.GetY(), b.max.GetY()), (std::max)(boundsMax.GetZ(), b.max.GetZ()) };
		}
		const Vector3f pad{ 2.0f, 2.0f, 2.0f };
		boundsMin = boundsMin - pad;
		boundsMax = boundsMax + pad;
		const float size[3]{
			(std::max)(boundsMax.GetX() - boundsMin.GetX(), 0.1f),
			(std::max)(boundsMax.GetY() - boundsMin.GetY(), 0.1f),
			(std::max)(boundsMax.GetZ() - boundsMin.GetZ(), 0.1f) };

		// ---- 適応レイアウト構築。総プローブ数が上限を超えたら最小間隔を広げて再試行。 ----
		std::vector<uint32_t> indexGrid;
		std::vector<BrickMeta> bricks;
		uint32_t counts[3]{};
		uint32_t levelBrickCounts[3]{};
		constexpr uint32_t kMaxLayoutAttempts{ 8 };
		for (uint32_t attempt{ 0 }; attempt < kMaxLayoutAttempts; ++attempt)
		{
			const float cellSize{ 3.0f * minSpacing }; // インデックスセル = L0 ブリック 1 個ぶん
			for (uint32_t axis{ 0 }; axis < 3; ++axis)
			{
				const uint32_t n{ static_cast<uint32_t>(std::ceil(size[axis] / cellSize)) };
				counts[axis] = (std::min)((std::max)(n, 1u), kMaxIndexCellsPerAxis);
			}
			const uint32_t nx{ counts[0] };
			const uint32_t ny{ counts[1] };
			const uint32_t nz{ counts[2] };
			const uint32_t cellTotal{ nx * ny * nz };
			const auto cellIndex = [nx, ny](uint32_t x, uint32_t y, uint32_t z) noexcept
			{
				return x + nx * (y + ny * z);
			};

			// 占有: 各インスタンスのワールド AABB が重なるセルを全部マーク(ジオメトリのある空間=最密 L0)。
			std::vector<uint8_t> distance(cellTotal, 0xFF);
			std::vector<uint32_t> bfsQueue;
			bfsQueue.reserve(cellTotal);
			const auto toCell = [&](float v, float origin, uint32_t count) noexcept
			{
				const float local{ (v - origin) / cellSize };
				return (std::min)(static_cast<uint32_t>((std::max)(local, 0.0f)), count - 1u);
			};
			for (const GeometryBounds& b : bounds)
			{
				const uint32_t x0{ toCell(b.min.GetX(), boundsMin.GetX(), nx) };
				const uint32_t x1{ toCell(b.max.GetX(), boundsMin.GetX(), nx) };
				const uint32_t y0{ toCell(b.min.GetY(), boundsMin.GetY(), ny) };
				const uint32_t y1{ toCell(b.max.GetY(), boundsMin.GetY(), ny) };
				const uint32_t z0{ toCell(b.min.GetZ(), boundsMin.GetZ(), nz) };
				const uint32_t z1{ toCell(b.max.GetZ(), boundsMin.GetZ(), nz) };
				for (uint32_t cz{ z0 }; cz <= z1; ++cz)
				{
					for (uint32_t cy{ y0 }; cy <= y1; ++cy)
					{
						for (uint32_t cx{ x0 }; cx <= x1; ++cx)
						{
							const uint32_t c{ cellIndex(cx, cy, cz) };
							if (distance[c] != 0)
							{
								distance[c] = 0;
								bfsQueue.push_back(c);
							}
						}
					}
				}
			}

			// チェビシェフ距離の BFS(26 近傍)。細分レベルの判定に使う(4 以上は不要なので打ち切り)。
			for (size_t head{ 0 }; head < bfsQueue.size(); ++head)
			{
				const uint32_t c{ bfsQueue[head] };
				const uint8_t d{ distance[c] };
				if (d >= 4)
				{
					continue;
				}
				const uint32_t cx{ c % nx };
				const uint32_t cy{ (c / nx) % ny };
				const uint32_t cz{ c / (nx * ny) };
				for (int32_t dz{ -1 }; dz <= 1; ++dz)
				{
					for (int32_t dy{ -1 }; dy <= 1; ++dy)
					{
						for (int32_t dx{ -1 }; dx <= 1; ++dx)
						{
							if (dx == 0 && dy == 0 && dz == 0)
							{
								continue;
							}
							const int32_t tx{ static_cast<int32_t>(cx) + dx };
							const int32_t ty{ static_cast<int32_t>(cy) + dy };
							const int32_t tz{ static_cast<int32_t>(cz) + dz };
							if (tx < 0 || ty < 0 || tz < 0
								|| tx >= static_cast<int32_t>(nx) || ty >= static_cast<int32_t>(ny) || tz >= static_cast<int32_t>(nz))
							{
								continue;
							}
							const uint32_t t{ cellIndex(static_cast<uint32_t>(tx), static_cast<uint32_t>(ty), static_cast<uint32_t>(tz)) };
							if (distance[t] > d + 1)
							{
								distance[t] = static_cast<uint8_t>(d + 1);
								bfsQueue.push_back(t);
							}
						}
					}
				}
			}

			// レベル: 占有セル=L0(最密)、近傍(距離1..2)=L1、それ以遠=L2(最疎)。
			// ブリック配置: L0=セルごと、L1=3³ セルブロック、L2=9³ セルブロックに 1 個。
			// どのセルも必ず 1 個のブリック(自分の細分レベル)を指す。
			indexGrid.assign(cellTotal, kInvalidCell);
			bricks.clear();
			levelBrickCounts[0] = levelBrickCounts[1] = levelBrickCounts[2] = 0;
			const uint32_t blocks1X{ (nx + 2) / 3 };
			const uint32_t blocks1Y{ (ny + 2) / 3 };
			const uint32_t blocks2X{ (nx + 8) / 9 };
			const uint32_t blocks2Y{ (ny + 8) / 9 };
			std::vector<uint32_t> blockBrick1(blocks1X * blocks1Y * ((nz + 2) / 3), kInvalidCell);
			std::vector<uint32_t> blockBrick2(blocks2X * blocks2Y * ((nz + 8) / 9), kInvalidCell);
			for (uint32_t cz{ 0 }; cz < nz; ++cz)
			{
				for (uint32_t cy{ 0 }; cy < ny; ++cy)
				{
					for (uint32_t cx{ 0 }; cx < nx; ++cx)
					{
						const uint32_t c{ cellIndex(cx, cy, cz) };
						const uint8_t d{ distance[c] };
						const uint32_t level{ d == 0 ? 0u : (d <= 2 ? 1u : 2u) };
						uint32_t brickIndex{ kInvalidCell };
						if (level == 0)
						{
							brickIndex = static_cast<uint32_t>(bricks.size());
							BrickMeta meta{};
							meta.origin[0] = boundsMin.GetX() + static_cast<float>(cx) * cellSize;
							meta.origin[1] = boundsMin.GetY() + static_cast<float>(cy) * cellSize;
							meta.origin[2] = boundsMin.GetZ() + static_cast<float>(cz) * cellSize;
							meta.spacing = minSpacing;
							bricks.push_back(meta);
							++levelBrickCounts[0];
						}
						else if (level == 1)
						{
							const uint32_t block{ (cx / 3) + blocks1X * ((cy / 3) + blocks1Y * (cz / 3)) };
							if (blockBrick1[block] == kInvalidCell)
							{
								blockBrick1[block] = static_cast<uint32_t>(bricks.size());
								BrickMeta meta{};
								meta.origin[0] = boundsMin.GetX() + static_cast<float>((cx / 3) * 3) * cellSize;
								meta.origin[1] = boundsMin.GetY() + static_cast<float>((cy / 3) * 3) * cellSize;
								meta.origin[2] = boundsMin.GetZ() + static_cast<float>((cz / 3) * 3) * cellSize;
								meta.spacing = minSpacing * 3.0f;
								bricks.push_back(meta);
								++levelBrickCounts[1];
							}
							brickIndex = blockBrick1[block];
						}
						else
						{
							const uint32_t block{ (cx / 9) + blocks2X * ((cy / 9) + blocks2Y * (cz / 9)) };
							if (blockBrick2[block] == kInvalidCell)
							{
								blockBrick2[block] = static_cast<uint32_t>(bricks.size());
								BrickMeta meta{};
								meta.origin[0] = boundsMin.GetX() + static_cast<float>((cx / 9) * 9) * cellSize;
								meta.origin[1] = boundsMin.GetY() + static_cast<float>((cy / 9) * 9) * cellSize;
								meta.origin[2] = boundsMin.GetZ() + static_cast<float>((cz / 9) * 9) * cellSize;
								meta.spacing = minSpacing * 9.0f;
								bricks.push_back(meta);
								++levelBrickCounts[2];
							}
							brickIndex = blockBrick2[block];
						}
						indexGrid[c] = (brickIndex << 2) | level;
					}
				}
			}

			if (static_cast<uint64_t>(bricks.size()) * kProbesPerBrick <= kMaxTotalProbes)
			{
				break;
			}
			if (attempt + 1 == kMaxLayoutAttempts)
			{
				break; // これ以上は試さない。minSpacing は最後に構築した配置のまま(下で上限超過として拒否する)
			}
			minSpacing *= 1.5f; // 密度過多 → 最小間隔を広げて再構築
		}

		const uint32_t totalProbes{ static_cast<uint32_t>(bricks.size()) * kProbesPerBrick };

		// ---- 上限超過 / 被覆不足の明示。どちらも黙って通すと「焼いたのに見えない/効かない」になる。 ----
		// セル数は軸あたり kMaxIndexCellsPerAxis で頭打ちなので、シーンが十分大きいと最小間隔をいくら
		// 広げてもセル数が減らない = 上のリトライは収束できない。その場合ここで気づけるようにする。
		if (totalProbes > kMaxTotalProbes)
		{
			// 上限を超える配置は採用しない(上限超過のプールを確保しない)。それまでの配置と焼き上がりはそのまま残す。
			ZEN_LOG(LogProbeBake, Warning,
				u8"[GI] gi.bakevolume を拒否: プローブ数 {Total} が上限 {Limit} を超えます(最小間隔を {Spacing}m まで広げても"
				u8" セル数が {Cx}x{Cy}x{Cz} で頭打ち)。範囲を狭めるか、最小間隔を大きく指定してください。これまでの焼き上がりは変えていません",
				totalProbes, kMaxTotalProbes, minSpacing, counts[0], counts[1], counts[2]);
			return;
		}
		const float coverage[3]{
			static_cast<float>(counts[0]) * 3.0f * minSpacing,
			static_cast<float>(counts[1]) * 3.0f * minSpacing,
			static_cast<float>(counts[2]) * 3.0f * minSpacing };
		if (coverage[0] < size[0] || coverage[1] < size[1] || coverage[2] < size[2])
		{
			// 格子は boundsMin(全インスタンス AABB の合併の最小角)から張るので、被覆が足りないと
			// 「隅だけ焼けて、カメラのいる場所には 1 個もプローブが無い」状態になる。
			ZEN_LOG(LogProbeBake, Warning,
				u8"[GI] ボリュームがシーン全体を覆えていません: シーン {Sx}x{Sy}x{Sz}m に対し被覆は"
				u8" {Cx}x{Cy}x{Cz}m(原点 ({Ox}, {Oy}, {Oz}) から)。範囲外にはプローブが無く、"
				u8" デバッグ球も GI も出ません。地形/海のような巨大インスタンスが範囲を広げていないか確認してください",
				size[0], size[1], size[2], coverage[0], coverage[1], coverage[2],
				boundsMin.GetX(), boundsMin.GetY(), boundsMin.GetZ());
		}

		// 同一レイアウトの再ベイクなら front を生かしたまま(照明は旧結果で継続)、hit の間接光源にも
		// 使う=多バウンス収束。レイアウトが変わる場合は front も無効(完了まで空 SH フォールバック)。
		// 同一 = インデックス格子と全ブリックの中身まで一致(原点・セル数・ブリック数が同じでも、中のジオメトリ分布が変われば
		// ブリックの位置・間隔が変わる。そのとき旧プールを新しい配置として読むと、別の場所の SH・距離を使ってしまう)。
		const bool sameLayout{ _volumeReady
			&& _cellCounts[0] == counts[0] && _cellCounts[1] == counts[1] && _cellCounts[2] == counts[2]
			&& _minSpacing == minSpacing
			&& _gridOrigin.GetX() == boundsMin.GetX() && _gridOrigin.GetY() == boundsMin.GetY()
			&& _gridOrigin.GetZ() == boundsMin.GetZ()
			&& _indexGrid == indexGrid
			&& _bricks.size() == bricks.size()
			&& std::memcmp(_bricks.data(), bricks.data(), bricks.size() * sizeof(BrickMeta)) == 0 };

		_indexGrid = std::move(indexGrid);
		_bricks = std::move(bricks);
		_gridOrigin = boundsMin;
		_cellSize = 3.0f * minSpacing;
		_minSpacing = minSpacing;
		_cellCounts[0] = counts[0];
		_cellCounts[1] = counts[1];
		_cellCounts[2] = counts[2];
		_totalProbes = totalProbes;
		_nextProbe = 0;
		_sweepsRemaining = kBounceSweeps;
		_volumeBaking = true;
		_volumeReady = sameLayout;
		_dynamic = false; // 静的ベイクへ切り替え(動的の履歴は引き継がない。StartDynamic はこの後で動的へ切り替え直す)
		_dynamicCleared = false;
		++_layoutGeneration;

		// プール(ピンポン 2 面)を容量不足なら作り直す(各プローブ数×160B)。
		if (!_pools[0].IsValid() || _poolCapacityProbes < _totalProbes)
		{
			for (rhi::BufferHandle& pool : _pools)
			{
				if (pool.IsValid()) { _device.DestroyBuffer(pool); }
			}
			_poolCapacityProbes = _totalProbes;
			rhi::BufferDesc poolDesc{};
			poolDesc.sizeInBytes = static_cast<uint64_t>(_poolCapacityProbes) * kProbeStrideBytes;
			poolDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
			poolDesc.memory = rhi::MemoryAccess::GpuOnly;
			poolDesc.debugName = u8"ProbeVolumePoolA";
			_pools[0] = _device.CreateBuffer(poolDesc);
			poolDesc.debugName = u8"ProbeVolumePoolB";
			_pools[1] = _device.CreateBuffer(poolDesc);
			_volumeReady = false; // 作り直し=front の中身も消えた
			_poolSweepDone[0] = false;
			_poolSweepDone[1] = false;
		}

		ZEN_LOG(LogProbeBake, Info,
			u8"[GI] 適応ボリュームベイク開始: origin=({X}, {Y}, {Z}) 最小間隔={Spacing} セル={Cx}x{Cy}x{Cz}"
			u8" ブリック={Bricks}(L0={L0} L1={L1} L2={L2}) プローブ={Total}({PerFrame}/frame)",
			_gridOrigin.GetX(), _gridOrigin.GetY(), _gridOrigin.GetZ(), minSpacing,
			counts[0], counts[1], counts[2],
			static_cast<uint32_t>(_bricks.size()), levelBrickCounts[0], levelBrickCounts[1], levelBrickCounts[2],
			_totalProbes, kProbesPerFrame);
	}

	void GiProbeVolume::PrepareFrame()
	{
		ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::GiPrepareFrame, "GiProbeVolume::PrepareFrame");
		_frameDataValid = false;
		if (_bricks.empty() || _indexGrid.empty())
		{
			return;
		}

		const uint64_t indexBytes{ _indexGrid.size() * sizeof(uint32_t) };
		const rhi::TransientAllocation indexAllocation{ _device.AllocateTransient(indexBytes, 16) };
		std::memcpy(indexAllocation.cpuAddress, _indexGrid.data(), indexBytes);
		_frameIndexGridSrv = indexAllocation.srvIndex;
		_frameIndexGridOffset = indexAllocation.offsetInBytes;

		const uint64_t metaBytes{ _bricks.size() * sizeof(BrickMeta) };
		const rhi::TransientAllocation metaAllocation{ _device.AllocateTransient(metaBytes, 16) };
		std::memcpy(metaAllocation.cpuAddress, _bricks.data(), metaBytes);
		_frameBrickMetaSrv = metaAllocation.srvIndex;
		_frameBrickMetaOffset = metaAllocation.offsetInBytes;

		_frameDataValid = true;
	}

	void GiProbeVolume::FillTraceConstants(shadergen::gProbeBakeCB& constants, const RayTracingScene& rtScene,
		const uint32_t skyCubeSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance, const LocalLights& localLights)
	{
		constants.tlasIndex = rtScene.TlasSrv();
		constants.shadeTableIndex = rtScene.ShadeTableSrv();
		constants.shadeTableOffset = rtScene.ShadeTableOffsetBytes();
		constants.skyCubeIndex = skyCubeSrv;
		constants.maxRayDistance = 500.0f;
		constants.probeTotalCount = _totalProbes;
		constants.brickMetaIndex = _frameBrickMetaSrv;
		constants.brickMetaOffset = _frameBrickMetaOffset;
		constants.sunDirection = sunDirection;
		constants.sunIlluminance = sunIlluminance;
		constants.gridOriginWs = _gridOrigin;
		constants.cellSizeWs = _cellSize;
		constants.gridCountX = _cellCounts[0];
		constants.gridCountY = _cellCounts[1];
		constants.gridCountZ = _cellCounts[2];
		constants.indexGridIndex = _frameIndexGridSrv;
		constants.indexGridOffset = _frameIndexGridOffset;
		constants.stagingIndex = 0xFFFFFFFFu;
		// 点光源・スポットライト: 合計 kMaxLocalLightsPerHit 件まで(点を先に取り、残りをスポットへ)。超過は黙って切らずに知らせる。
		constants.pointLightBufferIndex = localLights.pointBufferSrv;
		constants.pointLightCount = (std::min)(localLights.pointCount, kMaxLocalLightsPerHit);
		constants.spotLightBufferIndex = localLights.spotBufferSrv;
		constants.spotLightCount = (std::min)(localLights.spotCount, kMaxLocalLightsPerHit - constants.pointLightCount);
		const bool lightsTruncated{ constants.pointLightCount != localLights.pointCount
			|| constants.spotLightCount != localLights.spotCount };
		if (lightsTruncated && !_lightLimitLogged)
		{
			ZEN_LOG(LogProbeBake, Warning,
				u8"[GI] ヒット面を照らすライトが上限 {Limit} 件を超えています(点 {Points} + スポット {Spots})。"
				u8" 超えた分の間接光は入りません(点 {UsedPoints} + スポット {UsedSpots} 件だけ評価)",
				kMaxLocalLightsPerHit, localLights.pointCount, localLights.spotCount,
				constants.pointLightCount, constants.spotLightCount);
		}
		_lightLimitLogged = lightsTruncated;
	}

	bool GiProbeVolume::DynamicRequested() noexcept
	{
		return GCVarGiDynamic.Get() != 0;
	}

	float GiProbeVolume::DynamicMinSpacing() noexcept
	{
		return GCVarGiDynamicMinSpacing.Get();
	}

	namespace
	{
		/** 1 フレームの更新プローブ数(下限 2。Docs/Design/DynamicGlobalIlluminationPlan.md D7)。 */
		[[nodiscard]] uint32_t DynamicProbesPerFrame(const uint32_t totalProbes) noexcept
		{
			// 上限: 更新は 1 グループ = 1 プローブで Dispatch する。D3D12 の 1 次元あたりのグループ数の上限(65,535)より十分小さく取る
			// (総プローブ数の上限は 65,536 なので、総数だけで頭打ちにすると上限を 1 つ超えうる)。ステージングも 416 B × これで決まる。
			constexpr uint32_t kMaxProbesPerFrame{ 16384 };
			const uint32_t requested{ static_cast<uint32_t>((std::max)(GCVarGiDynamicProbesPerFrame.Get(), 2)) };
			return (std::min)((std::min)(requested, kMaxProbesPerFrame), totalProbes);
		}
	}

	void GiProbeVolume::StartDynamic(const Span<const GeometryBounds> bounds, const float minSpacing)
	{
		// 配置の構築は静的ベイクと同じ(RequestVolumeBake)。採用されたかは配置世代で分かる(ジオメトリ無し・上限超過では進まない)。
		const uint64_t generationBefore{ _layoutGeneration };
		RequestVolumeBake(bounds, minSpacing);
		if (_layoutGeneration == generationBefore)
		{
			return;
		}
		_volumeBaking = false;
		_sweepsRemaining = 0;
		_volumeReady = false; // 正本のゼロ埋めを積むまで消費側へ出さない
		_poolFront = 0;
		_poolSweepDone[0] = false;
		_poolSweepDone[1] = false;
		_nextProbe = 0;
		_dynamic = true;
		_dynamicCleared = false;
		_dynamicCycleFrames = (_totalProbes + DynamicProbesPerFrame(_totalProbes) - 1) / DynamicProbesPerFrame(_totalProbes);
		ZEN_LOG(LogProbeBake, Info,
			u8"[GI] 動的更新を開始: プローブ={Total} / 1 フレーム {PerFrame} 個({Cycle} フレームで一巡)/ {Rays} レイ/プローブ",
			_totalProbes, DynamicProbesPerFrame(_totalProbes), DynamicCycleFrames(),
			(static_cast<uint32_t>((std::max)(GCVarGiDynamicRaysPerProbe.Get(), 1)) + 63u) / 64u * 64u);
	}

	void GiProbeVolume::AddDynamicUpdatePasses(RenderGraph& graph, const RayTracingScene& rtScene, const MaterialBufferRef& materials,
		const uint32_t skyCubeSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance, const LocalLights& localLights)
	{
		if (!_dynamic || !rtScene.IsReady() || !_clearPipeline.IsValid() || !_updatePipeline.IsValid() || !_commitPipeline.IsValid()
			|| !_pools[0].IsValid() || !_frameDataValid || _totalProbes == 0)
		{
			return; // RT シーン/フレームデータが ready になるフレームまで持ち越す
		}

		if (!_dynamicCleared)
		{
			// 確保した直後のメモリは不定(プールは非ゼロ初期化)。必ずゼロで埋めてから読む: ゼロのレコード = 更新回数 0・準備度 0。
			shadergen::gProbeBakeCB clearConstants{};
			clearConstants.poolUavIndex = _device.GetUavIndex(_pools[0]);
			clearConstants.probeTotalCount = _totalProbes;
			struct ProbeVolumeClearPassData final {};
			(void)graph.AddComputePass<ProbeVolumeClearPassData>(
				u8"ProbeVolumeClear",
				[&](ComputePassBuilder& builder, ProbeVolumeClearPassData&)
				{
					builder.SideEffect(); // 正本は永続バッファ(グラフ外リソース)
				},
				[device = &_device, pipeline = _clearPipeline, clearConstants, groups = (_totalProbes + 63u) / 64u](
					const RenderGraphRegistry&, const ProbeVolumeClearPassData&, rhi::CommandContext& commandContext)
				{
					commandContext.Barrier(rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::UavCompute);
					commandContext.SetPipeline(pipeline);
					UploadPassConstants(*device, commandContext, clearConstants);
					commandContext.Dispatch(groups, 1, 1);
					commandContext.Barrier(rhi::PipelineAccess::UavCompute,
						rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute);
				});
			_dynamicCleared = true;
			_volumeReady = true; // 以後、消費側は正本を読める(このフレームの消費はゼロ埋めの後 = 準備度 0 = 寄与なし)
			return;
		}

		const uint32_t taskCount{ DynamicProbesPerFrame(_totalProbes) };
		_dynamicCycleFrames = (_totalProbes + taskCount - 1) / taskCount;
		if (!_staging.IsValid() || _stagingCapacityProbes < taskCount)
		{
			if (_staging.IsValid()) { _device.DestroyBuffer(_staging); }
			_stagingCapacityProbes = taskCount;
			rhi::BufferDesc stagingDesc{};
			stagingDesc.sizeInBytes = static_cast<uint64_t>(_stagingCapacityProbes) * kProbeStrideBytes;
			stagingDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
			stagingDesc.memory = rhi::MemoryAccess::GpuOnly;
			stagingDesc.debugName = u8"ProbeVolumeStaging";
			_staging = _device.CreateBuffer(stagingDesc);
		}

		// 更新: 正本(前フレームまでの状態)を SRV で読み、生の結果をステージングへ書く。同じディスパッチで正本は書かない。
		shadergen::gProbeBakeCB updateConstants{};
		FillTraceConstants(updateConstants, rtScene, skyCubeSrv, sunDirection, sunIlluminance, localLights);
		updateConstants.poolUavIndex = 0xFFFFFFFFu;
		updateConstants.fallbackPoolIndex = _device.GetSrvIndex(_pools[0]);
		updateConstants.stagingIndex = _device.GetUavIndex(_staging);
		updateConstants.raysPerThread = (static_cast<uint32_t>((std::max)(GCVarGiDynamicRaysPerProbe.Get(), 1)) + 63u) / 64u;
		updateConstants.firstProbeIndex = _nextProbe;
		updateConstants.taskCount = taskCount;
		// 反映: ステージングを SRV で読み、正本の前の値と混ぜて書く。
		shadergen::gProbeBakeCB commitConstants{};
		commitConstants.poolUavIndex = _device.GetUavIndex(_pools[0]);
		commitConstants.stagingIndex = _device.GetSrvIndex(_staging);
		commitConstants.probeTotalCount = _totalProbes;
		commitConstants.taskCount = taskCount;
		commitConstants.hysteresisMin = (std::min)((std::max)(GCVarGiDynamicHysteresis.Get(), 0.001f), 1.0f);
		commitConstants.momentBlend = (std::min)((std::max)(GCVarGiDynamicMomentBlend.Get(), 0.001f), 1.0f);
		commitConstants.warmupUpdates = static_cast<uint32_t>((std::max)(GCVarGiDynamicWarmup.Get(), 1));

		struct ProbeVolumeUpdatePassData final
		{
			uint32_t materialParamsIndex{ 0xFFFFFFFFu };
		};
		(void)graph.AddComputePass<ProbeVolumeUpdatePassData>(
			u8"ProbeVolumeDynamicUpdate",
			[&](ComputePassBuilder& builder, ProbeVolumeUpdatePassData& passData)
			{
				builder.SideEffect(); // 正本・ステージングは永続バッファ(グラフ外リソース)
				if (materials.handle.IsValid())
				{
					passData.materialParamsIndex = DeclareMaterialBufferRead(builder, materials);
				}
			},
			[device = &_device, updatePipeline = _updatePipeline, commitPipeline = _commitPipeline,
				updateConstants, commitConstants, taskCount](
				const RenderGraphRegistry&, const ProbeVolumeUpdatePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gProbeBakeCB traceConstants{ updateConstants };
				traceConstants.materialParamsIndex = passData.materialParamsIndex;
				// 前フレームまでの読み(SRV)と直列化してから、ステージングを UAV で書く。
				commandContext.Barrier(rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::UavCompute);
				commandContext.SetPipeline(updatePipeline);
				UploadPassConstants(*device, commandContext, traceConstants);
				commandContext.Dispatch(taskCount, 1, 1); // 1 グループ = 1 プローブ
				// ステージングの書き込みを確定してから、反映が正本を UAV で読み書きする。
				commandContext.Barrier(rhi::PipelineAccess::UavCompute, rhi::PipelineAccess::UavCompute | rhi::PipelineAccess::SrvCompute);
				commandContext.SetPipeline(commitPipeline);
				UploadPassConstants(*device, commandContext, commitConstants);
				commandContext.Dispatch((taskCount + 63u) / 64u, 1, 1);
				commandContext.Barrier(rhi::PipelineAccess::UavCompute,
					rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute);
			});

		_nextProbe = (_nextProbe + taskCount) % _totalProbes;
		++_dynamicUpdateFrames;
	}

	void GiProbeVolume::AddVolumePass(RenderGraph& graph, const RayTracingScene& rtScene, const MaterialBufferRef& materials,
		uint32_t skyCubeSrv, const Vector3f& sunDirection, const Vector3f& sunIlluminance,
		const LocalLights& localLights)
	{
		if (!_volumeBaking || !rtScene.IsReady() || !_volumePipeline.IsValid()
			|| !_pools[0].IsValid() || !_frameDataValid)
		{
			return; // 要求は RT シーン/フレームデータが ready になるフレームまで持ち越す
		}
		const uint32_t backIndex{ 1u - _poolFront };

		const uint32_t probesThisFrame{ (std::min)(kProbesPerFrame, _totalProbes - _nextProbe) };

		shadergen::gProbeBakeCB constants{};
		FillTraceConstants(constants, rtScene, skyCubeSrv, sunDirection, sunIlluminance, localLights);
		constants.poolUavIndex = _device.GetUavIndex(_pools[backIndex]);
		constants.raysPerThread = 64; // 256 スレッド × 64 = 16384 レイ/プローブ
		constants.firstProbeIndex = _nextProbe;
		// 前回ボリューム(front)が同一レイアウトで有効なら hit の間接光源に=多バウンス収束。
		constants.fallbackPoolIndex = _volumeReady
			? _device.GetSrvIndex(_pools[_poolFront]) : 0xFFFFFFFFu;

		struct ProbeVolumeBakePassData final
		{
			uint32_t materialParamsIndex{ 0xFFFFFFFFu };
		};
		(void)graph.AddComputePass<ProbeVolumeBakePassData>(
			u8"ProbeVolumeBake",
			[&](ComputePassBuilder& builder, ProbeVolumeBakePassData& passData)
			{
				builder.SideEffect(); // プールは永続バッファ(グラフ外リソース)
				// ヒットの所在はマテリアルバッファを bindless 直読み: MaterialSystem::Flush の copy との順序を宣言する。
				if (materials.handle.IsValid())
				{
					passData.materialParamsIndex = DeclareMaterialBufferRead(builder, materials);
				}
			},
			[device = &_device, pipeline = _volumePipeline, constants, probesThisFrame](
				const RenderGraphRegistry&, const ProbeVolumeBakePassData& passData, rhi::CommandContext& commandContext)
			{
				shadergen::gProbeBakeCB passConstants{ constants };
				passConstants.materialParamsIndex = passData.materialParamsIndex;
				// 前フレームまでの読み(SRV)と直列化してから UAV へ書く。
				commandContext.Barrier(rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::UavCompute);
				commandContext.SetPipeline(pipeline);
				UploadPassConstants(*device, commandContext, passConstants);
				commandContext.Dispatch(probesThisFrame, 1, 1); // 1 グループ = 1 プローブ
				commandContext.Barrier(rhi::PipelineAccess::UavCompute,
					rhi::PipelineAccess::SrvPixel | rhi::PipelineAccess::SrvCompute);
			});

		_nextProbe += probesThisFrame;
		if (_nextProbe >= _totalProbes)
		{
			_poolFront = backIndex; // 完成した back を消費側へスワップ
			_poolSweepDone[backIndex] = true;
			_volumeReady = true;
			--_sweepsRemaining;
			if (_sweepsRemaining > 0)
			{
				// 次スイープ: 今完成した front をヒット面の間接光源にして焼き直す(=多バウンス)。
				_nextProbe = 0;
				ZEN_LOG(LogProbeBake, Info,
					u8"[GI] バウンススイープ完了({Remaining} 回残り): {Total} probes(次スイープはこの結果を間接光源に使用)",
					_sweepsRemaining, _totalProbes);
			}
			else
			{
				_volumeBaking = false;
				ZEN_LOG(LogProbeBake, Info,
					u8"[GI] 適応ボリュームベイク完了: {Total} probes × {Sweeps} バウンス(拡散アンビエントへ適用。gi.clearprobe で解除)",
					_totalProbes, kBounceSweeps);
			}
		}
	}

	RGTextureHandle GiProbeVolume::AddDebugSpheresPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view, const uint32_t exposureStateSrv, const float manualExposure)
	{
		if (!_pools[0].IsValid() || _totalProbes == 0 || !_debugSpheresPipeline.IsValid() || !_frameDataValid)
		{
			// 「viewport.giprobes を 1 にしたのに何も出ない」を無言にしない(どの前提が欠けたかを 1 回だけ出す)。
			if (!_debugSkipLogged)
			{
				_debugSkipLogged = true;
				ZEN_LOG(LogProbeBake, Warning,
					u8"[GI] viewport.giprobes: デバッグ球を描けません(プール={Pool} プローブ数={Probes}"
					u8" PSO={Pso} フレームデータ={Frame})。gi.bakevolume 実行前ならこれが正常です",
					_pools[0].IsValid() ? 1 : 0, _totalProbes,
					_debugSpheresPipeline.IsValid() ? 1 : 0, _frameDataValid ? 1 : 0);
			}
			return sceneColor; // 一度も gi.bakevolume していない
		}
		_debugSkipLogged = false;

		// カメラ基底。ビルボードと可視半球法線に使う。
		const Vector3f cameraRight{ view.GetCameraRight() };
		const Vector3f cameraUp{ view.GetCameraUp() };
		const Vector3f cameraBack{ CameraBackFromWorldToView(view.GetWorldToView()) }; // ビュー +Z = 視線の逆

		shadergen::gGiProbeDebugCB constants{};
		constants.brickMetaIndex = _frameBrickMetaSrv;
		constants.brickMetaOffset = _frameBrickMetaOffset;
		// ベイク中は書き込み中の back(進捗が見える)、完了後は front を表示する。
		const uint32_t shownPool{ _volumeBaking ? (1u - _poolFront) : _poolFront };
		constants.poolIndex = _device.GetSrvIndex(_pools[shownPool]);
		// まだ焼いていないプローブは描かない。プールは 0 埋めなので描くと validity 0 =「壁の中」の赤球に
		// 見えてしまい、進捗ではなく不具合に見える。ベイクは index 昇順なので先頭 _nextProbe 個が焼けている
		// (前スイープの中身を持つ面はその限りではなく全部有効)。
		const uint32_t drawProbeCount{ (_volumeBaking && !_poolSweepDone[shownPool]) ? _nextProbe : _totalProbes };
		if (drawProbeCount == 0)
		{
			return sceneColor; // ベイク開始直後(まだ 1 個も焼けていない)
		}
		constants.exposureBufferIndex = exposureStateSrv;
		constants.manualExposure = manualExposure;
		constants.radiusScale = 0.12f; // 半径 = ブリックのプローブ間隔 × 12%(格子として読める大きさ)
		constants.cameraRightWs = cameraRight;
		constants.cameraUpWs = cameraUp;
		constants.cameraBackWs = cameraBack;

		struct ProbeDebugPassData final
		{
			RGTextureHandle depth{};
			RGTextureHandle output{};
		};
		const ProbeDebugPassData& pass{ graph.AddRasterPass<ProbeDebugPassData>(
			u8"GiProbeDebug",
			[&](RasterPassBuilder& builder, ProbeDebugPassData& passData)
			{
				// シーン深度を Load でターゲットに(デバッグ球の深度も書く=球同士の遮蔽が正しくなる。
				// readOnly の UseDepthTarget は未完成機能のため write 宣言=VelocityPass と同じ規約)。
				passData.depth = builder.UseDepthTarget(graph.CreateDSV(sceneDepth), rhi::DepthStencilTargetAction::Load_Store);
				passData.output = builder.UseColorTarget(graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
			},
			[device = &_device, pipeline = _debugSpheresPipeline, viewConstantsVa = view.GetViewConstants(),
				constants, probeCount = drawProbeCount](
				const RenderGraphRegistry&, const ProbeDebugPassData&, rhi::CommandContext& commandContext)
			{
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(viewProj)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(probeCount * 6, 1, 0, 0); // 6 頂点 × プローブ数のビルボード
			}) };
		return pass.output;
	}
}
