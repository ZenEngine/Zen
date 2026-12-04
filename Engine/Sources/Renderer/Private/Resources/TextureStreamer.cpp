#include <ZnRenderer/TextureStreamer.h>
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TextureRenderResource.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Hal/Platform.h> // ZEN_NOINLINE
#include <ZnCore/Math/Frustum.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <offsetAllocator.hpp>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <queue>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTextureStreaming, Info, All);

	namespace
	{
		CVarBool GCVarStreamingEnabled(u8"r.Streaming.Enabled", true,
			u8"テクスチャストリーミング(要る mip だけ常駐させる)。0 = 全 mip を求めるポリシー(同じ非同期の経路で全テクスチャの"
			u8"全 mip を読み、落とさない)。切り替えは即座に効く");
		// 既定 0(2026-11-28。それまで −0.5 = 常に半段細かい側へ)。Venice c01・異方性 8 で常駐 232 → 143 MB。
		// 画の差(ベースカラーの表示・8/255 超の画素)は、不足のほぼ無い設定の画に対して 0.07%(−0.5 は 0.01%、+0.5 は 0.56%)。
		// 厳しい基準(GPU の mip 選択が要る mip の切り捨て > 常駐 mip)では、画面の端を中心に 6% の画素が 1 段未満足りない
		// (トライリニアの細かい側の mip が無い)。それを避けたいときは −0.5。VideoMemoryBudget.md §8.5。
		CVarFloat GCVarStreamingMipBias(u8"r.Streaming.MipBias", 0.0f,
			u8"要求 mip の補正(負 = 細かい側へ。既定 0)。-0.5 = 端数を四捨五入で細かい側へ(見積もりは箱の一番近い点までの距離と"
			u8"cook 時の UV 密度で出す。画面の端・面の手前の縁で 1 段未満足りなくなることがある。それを避けたいとき)");
		CVarFloat GCVarStreamingHiddenScale(u8"r.Streaming.HiddenScale", 0.5f,
			u8"視錐台の外にあるインスタンスの要求に掛ける倍率(画面上の大きさ)。0.5 = 1 段粗く要求する(振り向いたときに備える先読み)。"
			u8"1 = 見えているかを見ない。0 にはしない(要求が無くなり、振り向いた瞬間に最小の mip が写る)。下限 0.0625(4 段)");
		CVarBool GCVarStreamingTrackRequesters(u8"r.Streaming.TrackRequesters", false,
			u8"診断: テクスチャごとに、一番細かい要求を出したインスタンス(メッシュ・距離・UV 密度・視錐台の内外)を記録して "
			u8"gpu.memdump の textures[].requester に出す。見積もりをもう 1 回逐次で回すので、調べるときだけ 1 にする");
		CVarInt GCVarStreamingDropDelayFrames(u8"r.Streaming.DropDelayFrames", 90,
			u8"要求が常駐より粗い状態がこのフレーム数続いたら mip を 1 段ずつ落とす(振り向き等での出し入れを防ぐ)。"
			u8"プール上限があり r.Streaming.DropCachedMips が 0 の間は使わない(場所が要るまで落とさない)");
		CVarBool GCVarStreamingDropCachedMips(u8"r.Streaming.DropCachedMips", false,
			u8"0(既定)= 要らなくなった mip を、プール上限(r.Streaming.PoolSizeMB)に空きがある間は落とさずに残す(キャッシュ。"
			u8"振り向き・行き来で読み直さない)。場所が要るときに、要らなくなってから長いものから落とす。OS の VRAM 予算を超えたら残さない。"
			u8"1 = 残さない(r.Streaming.DropDelayFrames 後に落とす)= 常駐が「今要る量」になる。見積もりの精度を測るとき・比較用");
		CVarFloat GCVarStreamingMaxUploadMB(u8"r.Streaming.MaxUploadMBPerFrame", 32.0f,
			u8"1 フレームに読み込む mip の合計上限[MB]");
		CVarFloat GCVarStreamingPoolSizeMB(u8"r.Streaming.PoolSizeMB", 1000.0f,
			u8"ストリーミングで常駐させるタイルの上限[MB](固定の予算。VRAM の量では変えない)。要求の合計が上限を超えたら、削って得られる量が"
			u8"大きく失う細かさが小さいものから目標 mip を粗くして収める(常駐要求が守る mip は粗くしない)。0 = 上限なし(OS の VRAM 予算にだけ従う)");
		CVarInt GCVarStreamingFramesForFullUpdate(u8"r.Streaming.FramesForFullUpdate", 5,
			u8"メッシュのインスタンスの見積もり(AccumulateView)を何フレームに分けて一巡するか(1〜8)。N なら 1 フレームにインスタンスの 1/N だけを"
			u8"見積もり、各インスタンスの要求は N フレームぶん残る(CPU 時間が 1/N・カメラが動いてから要求が変わるまで最大 N フレーム遅れる)。"
			u8"1 = 毎フレーム全部。r.Streaming.TrackRequesters 1 の間は 1 として動く(診断は全インスタンスを見る)");
		CVarBool GCVarStreamingLimitPoolSizeToVram(u8"r.Streaming.LimitPoolSizeToVRAM", false,
			u8"1 = テクスチャのプールの上限を VRAM の空きに合わせて絞る: 実効の上限 = r.Streaming.PoolSizeMB と"
			u8"「OS の VRAM 予算 − ストリーミング以外の使用量 − 余裕 256 MB」の小さい方(VRAM の少ない機種・重い場面で、キャッシュが"
			u8"予算を超えるまで溜まって一斉に落ちるのを防ぐ。絞られるとテクスチャは粗くなる)。0(既定)= r.Streaming.PoolSizeMB だけ");
		// r.Streaming.LimitPoolSizeToVRAM で OS の予算から残す余裕(他の処理の使用量がフレームごとに揺れても、すぐには予算を超えない量)。
		constexpr uint64_t kOsBudgetMarginBytes{ 256ull * 1024ull * 1024ull };
		CVarInt GCVarStreamingForceTopMip(u8"r.Streaming.ForceTopMip", -1,
			u8"診断: 全テクスチャの要求をこの mip に固定する(-1 = 無効。0 = 全部最高解像度)");
		// 統計(既定 0): N フレームごとに 1 行(N = 1 で毎フレーム)。予算超過・常駐 / 追い出し待ち / 転送中の量・読み込み / 落とす / 戻すの数・
		// 30 フレーム以内に上げ下げが反転した mip の数(行ったり来たり)。ShadowCache.md §14.4。
		CVarInt GCVarStatsTextureStreaming(u8"stats.TextureStreaming", 0,
			u8"テクスチャストリーミングの出し入れの統計を N フレームごとにログへ出す(1 = 毎フレーム。0 = Off)");
		constexpr uint64_t kFlipWindowFrames{ 30 };
		CVarInt GCVarStreamingEstimateMode(u8"r.Streaming.EstimateMode", 1,
			u8"見積もり(AccumulateView)の実装: 1 = 密な番号の表 + チャンク並列(テクスチャごとに ppu の最大を残し mip を 1 回求める)、"
			u8"0 = 従来の逐次(要求ごとに表を引いて mip を求める)。結果は同じ(比較・計測用の切り替え)");

		constexpr uint32_t kIdleHeapReleaseFrames{ 300 };

		// MipForPixelsPerUv が ppu の下限として使う値(これ以下の ppu は全て同じ mip)。
		constexpr float kMinPixelsPerUvUnit{ 1.0e-3f };

		//------------------------------------------------------------------
		// 見積もりの式(逐次の ForEachViewTexture と並列の AccumulateViewDense が同じ関数を通る = ppu は同じ値)。
		// エンジンは /fp:fast なので、同じ式でもインライン展開先ごとに丸めが変わりうる。両経路が同じ機械語を通るよう、
		// 式の関数(と MipForPixelsPerUv)はインライン展開しない(呼び出しはインスタンス・サブメッシュごとに 1 回 = 安い)。
		//------------------------------------------------------------------

		/** view ごとの定数。 */
		struct ViewEstimate final
		{
			float pixelsPerUnitAtUnitDistance{ 0.0f }; // 画面上の 1 ワールド単位 = 距離 1 のとき何ピクセルか
			bool orthographic{ false };
			Vector3f camera{};
			// 視錐台の外のインスタンスに掛ける倍率(r.Streaming.HiddenScale)。1 以上なら視錐台を見ない(frustum は使わない)。
			float hiddenScale{ 1.0f };
			Frustum frustum{};
		};

		[[nodiscard]] ZEN_NOINLINE ViewEstimate MakeViewEstimate(const RenderView& view) noexcept
		{
			// 画面上の 1 ワールド単位 = 距離 1 のとき何ピクセルか(透視は ÷距離。正射影は距離によらない)。
			// 視錐台はジッタ無しの行列から(TAA のジッタで境界のインスタンスがフレームごとに出入りしないように)。
			return ViewEstimate{
				.pixelsPerUnitAtUnitDistance = 0.5f * static_cast<float>(view.GetOutputHeight()) * ProjectionScaleY(view.GetViewToClip()),
				.orthographic = view.IsOrthographic(),
				.camera = view.GetCameraPosition(),
				.hiddenScale = std::clamp(GCVarStreamingHiddenScale.Get(), 0.0625f, 1.0f),
				.frustum = Frustum::FromViewProjection<DepthConvention::Reversed>(view.GetUnjitteredViewProj()) };
		}

		/**
		* インスタンスの箱(ローカルの箱を行列で置いたもの)が視錐台に掛かるか。ワールドの軸平行の箱へ広げて判定する(保守的 =
		* 掛かっていないのに「見えている」と答えることはあるが、逆は無い)。遮蔽(他の物の裏)は見ない。
		*/
		[[nodiscard]] bool IntersectsFrustum(const Frustum& frustum, const BoxSphereBounds& localBounds, const Matrix44f& localToWorld) noexcept
		{
			const Vector4f center4{ localToWorld * Vector4f{ localBounds.center.GetX(), localBounds.center.GetY(), localBounds.center.GetZ(), 1.0f } };
			Vector3f halfExtent{ Vector3f::Zero };
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				const Vector4f column{ localToWorld.GetColumn(axis) };
				const float extent{ localBounds.boxHalfExtent[axis] };
				halfExtent += Vector3f{ Math::Abs(column.GetX()), Math::Abs(column.GetY()), Math::Abs(column.GetZ()) } * extent;
			}
			return frustum.Intersects(Vector3f{ center4.GetX(), center4.GetY(), center4.GetZ() }, halfExtent);
		}

		/** インスタンスごとの値(サブメッシュの ppu の材料)。 */
		struct InstanceEstimate final
		{
			float pixelsPerWorldUnit{ 0.0f };
			float maxScale{ 0.0f };
			float fallbackPixelsPerUvUnit{ 0.0f };
			float distance{ 0.0f };   // 診断用(箱までの距離。下限を掛けた後)
			bool inFrustum{ true };   // 診断用
			bool occluded{ false };   // 入力: インスタンスの箱が Hi-Z に隠れている(視錐台の外と同じ倍率で粗くする)
		};

		/** occludedInstanceBits(bit = MeshHandle の index)でインスタンスが「箱が隠れている」になっているか。範囲外・空 = いいえ。 */
		[[nodiscard]] bool IsInstanceOccluded(const Span<const uint64_t> bits, const uint32_t instanceIndex) noexcept
		{
			const size_t word{ instanceIndex >> 6 };
			return word < bits.size() && (bits[word] & (1ull << (instanceIndex & 63u))) != 0;
		}

		/**
		* 箱 1 つ(インスタンス全体か、サブメッシュ 1 つ)の距離から画面上の大きさを出す。false = 要求しない(大きさ 0)。
		* bounds はメッシュのローカルの箱、maxScale はインスタンスの最大の拡大率。
		*/
		[[nodiscard]] ZEN_NOINLINE bool EstimateBox(const ViewEstimate& view, const BoxSphereBounds& bounds, const Matrix44f& transform,
			const float maxScale, const bool occluded, InstanceEstimate& out) noexcept
		{
			const float radius{ bounds.sphereRadius * maxScale };
			if (radius <= 0.0f)
			{
				return false;
			}
			// 最も近い点までの距離(内側にいれば極近 = 最高解像度を要求)。**箱**(メッシュのローカルの箱をインスタンスの行列で置いたもの)で
			// 測る: 球(中心までの距離 − 半径)だと、壁・床・建物のような細長いメッシュはカメラが球の内側に入り、離れていても最高解像度を
			// 要求し続ける(2026-11-28 の Venice の実測で、近い面でも 1〜2 段の過剰の一因)。
			const float distance{ (std::max)(DistanceToOrientedBox(bounds, transform, view.camera), 0.05f) };
			out.pixelsPerWorldUnit = view.orthographic ? view.pixelsPerUnitAtUnitDistance : view.pixelsPerUnitAtUnitDistance / distance;
			// 視錐台の外は切り捨てず、粗く要求する(既定 0.5 倍 = 1 段)。振り向いた直後に写るのは「1 段粗い」までで、そこから 1 段だけ
			// 読めば追いつく。外のインスタンスも映り込み(反射・影のアルファ)では読まれるので、要求を 0 にはしない。
			// 複数のビューはテクスチャごとに最大を取るので、どれか 1 つのビューで見えていれば細かい側が残る。
			out.distance = distance;
			out.inFrustum = true;
			out.occluded = occluded;
			if (view.hiddenScale < 1.0f)
			{
				// 視錐台の外と、視錐台の内側で遮蔽されている(箱が Hi-Z に隠れている)は同じ扱い(倍率は 1 回だけ)。
				out.inFrustum = IntersectsFrustum(view.frustum, bounds, transform);
				if (!out.inFrustum || occluded)
				{
					out.pixelsPerWorldUnit *= view.hiddenScale;
				}
			}
			out.maxScale = maxScale;
			// UV 密度が不明なときの近似: UV の 1 単位がメッシュ全体(直径)に広がると仮定する。タイリング(UV > 1)なら
			// 実際より細かい mip を要求する側(= 安全側)に倒れ、アトラス(UV の一部だけ)は粗く見積もりうる(MipBias で補う)。
			out.fallbackPixelsPerUvUnit = out.pixelsPerWorldUnit * radius * 2.0f;
			return true;
		}

		/** インスタンス全体(メッシュの箱)の見積もり。false = 要求しない(メッシュ無し・大きさ 0)。 */
		[[nodiscard]] ZEN_NOINLINE bool EstimateInstance(const ViewEstimate& view, const MeshInstance& instance, const bool occluded,
			InstanceEstimate& out) noexcept
		{
			if (instance.mesh == nullptr)
			{
				return false;
			}
			float maxScale{ 0.0f };
			for (int32_t column{ 0 }; column < 3; ++column)
			{
				const Vector4f axis{ instance.transform.GetColumn(column) };
				maxScale = (std::max)(maxScale, Vector3f{ axis.GetX(), axis.GetY(), axis.GetZ() }.Length());
			}
			return EstimateBox(view, instance.mesh->Bounds(), instance.transform, maxScale, occluded, out);
		}

		/** テクスチャを読む UV の出どころ(MaterialProductTexture::uvSetMask)→ SubMeshEstimate::pixelsPerUvUnit の番号。 */
		inline constexpr uint32_t kUvClassUv0{ 0 };
		inline constexpr uint32_t kUvClassUv1{ 1 };
		inline constexpr uint32_t kUvClassAny{ 2 }; // 両方 / メッシュの UV でない / 不明 = 両方を満たす側(密度の低い方)
		inline constexpr uint32_t kUvClassCount{ 3 };
		[[nodiscard]] constexpr uint32_t UvClassOf(const uint8_t uvSetMask) noexcept
		{
			return uvSetMask == 1u ? kUvClassUv0 : (uvSetMask == 2u ? kUvClassUv1 : kUvClassAny);
		}

		/** サブメッシュ 1 つの見積もり(テクスチャを読む UV ごとの「画面上の UV 1 単位のピクセル数」)。 */
		struct SubMeshEstimate final
		{
			float pixelsPerUvUnit[kUvClassCount]{};
			float density[kUvClassCount]{}; // 診断用(使った密度。0 = 不明 = 直径の近似)
			float distance{ 0.0f };         // 診断用
			bool inFrustum{ true };         // 診断用
			bool occluded{ false };         // 診断用
		};

		/**
		* 「画面上の UV 1 単位のピクセル数」。cook 時の UV 密度(物体空間 1 単位あたりの UV 単位)があれば
		* 「UV 1 単位 = 1/密度 物体単位 = maxScale/密度 ワールド単位」で画面上の大きさが決まる(非一様スケールは最大軸で見る =
		* 細かい側へ倒す)。密度が不明(0)なら直径の近似。マテリアル内の UV の倍率(タイリング係数)はまだ見ない。
		*/
		[[nodiscard]] ZEN_NOINLINE float PixelsPerUvForDensity(const InstanceEstimate& box, const float density) noexcept
		{
			return density > 0.0f ? box.pixelsPerWorldUnit * box.maxScale / density : box.fallbackPixelsPerUvUnit;
		}

		/**
		* サブメッシュの見積もり。距離と視錐台は、サブメッシュが自分の箱を持てばその箱で、無ければインスタンス全体の箱で取る
		* (大きなメッシュの近い端に、遠い部分のテクスチャが引っ張られない)。密度はテクスチャを読む UV ごと: UV0 だけで読むテクスチャは
		* UV0 の密度、UV1 だけなら UV1 の密度(メッシュに無ければ UV0)、それ以外は低い方。false = 要求しない(箱の大きさ 0)。
		*/
		[[nodiscard]] ZEN_NOINLINE bool EstimateSubMesh(const ViewEstimate& view, const MeshInstance& instance, const InstanceEstimate& whole,
			const SubMesh& subMesh, SubMeshEstimate& out) noexcept
		{
			InstanceEstimate own{};
			const InstanceEstimate* box{ &whole };
			if (subMesh.hasBounds)
			{
				if (!EstimateBox(view, subMesh.bounds, instance.transform, whole.maxScale, whole.occluded, own))
				{
					return false;
				}
				box = &own;
			}
			const float uv0{ subMesh.uvDensity };
			const float uv1{ subMesh.uv1Density };
			// 両方が正 → 低い方。片方だけ正 → その値。両方 0 → 0(不明)。0 は「不明」なので正の値を上書きしない。
			const float any{ uv0 > 0.0f && uv1 > 0.0f ? (std::min)(uv0, uv1) : (uv0 > 0.0f ? uv0 : uv1) };
			out.density[kUvClassUv0] = uv0 > 0.0f ? uv0 : any;
			out.density[kUvClassUv1] = uv1 > 0.0f ? uv1 : any;
			out.density[kUvClassAny] = any;
			for (uint32_t uvClass{ 0 }; uvClass < kUvClassCount; ++uvClass)
			{
				out.pixelsPerUvUnit[uvClass] = PixelsPerUvForDensity(*box, out.density[uvClass]);
			}
			out.distance = box->distance;
			out.inFrustum = box->inFrustum;
			out.occluded = whole.occluded;
			return true;
		}

		/**
		* テクスチャごとに最大を取る値(AccumulateViewDense。NaN 以外)。MipForPixelsPerUv は max(ppu, kMinPixelsPerUvUnit) で読むので
		* 先に同じ式で丸める(同じ値を渡す = 同じ mip。以後 0 を「要求なし」の印に使える)。NaN はここへ来ない(別の印で数え、
		* MipForPixelsPerUv(NaN) をそのまま使う。NaN の mip は整数への変換に依る = ビルドの作りで決まるので、値を決め打ちしない)。
		*/
		[[nodiscard]] float RequestKey(const float pixelsPerUvUnit) noexcept
		{
			return (std::max)(pixelsPerUvUnit, kMinPixelsPerUvUnit);
		}

		/** NaN か(ビットで見る。/fp:fast では x != x や isnan が畳まれうる)。 */
		[[nodiscard]] bool IsNanBits(const float value) noexcept
		{
			return (std::bit_cast<uint32_t>(value) & 0x7FFFFFFFu) > 0x7F800000u;
		}

		/** 有限か(NaN でも無限大でもない。同じ理由でビットで見る)。 */
		[[nodiscard]] bool IsFiniteBits(const float value) noexcept
		{
			return (std::bit_cast<uint32_t>(value) & 0x7F800000u) != 0x7F800000u;
		}

		// プール上限で読めないものがあるとき、目標より細かい常駐を追い出しの遅延より早く落としてよい最短の待ち[フレーム]。
		// 1 フレームだけ境をまたいだものを落とさない(常駐が上限を超えているときは待たない)。
		constexpr uint32_t kPoolPressureMinWaitFrames{ 8 };
		// 上限に空きが無いときに、1 フレームで落とすテクスチャの数の上限(1 枚につき 1 段)。
		constexpr size_t kMaxPoolEvictionsPerFrame{ 64 };
	}

	bool TextureStreamer::IsEnabled() noexcept
	{
		return GCVarStreamingEnabled.Get();
	}

	TextureStreamer::TextureStreamer(rhi::Device& device, GpuUploadManager& uploads)
		: _device{ device }
		, _uploads{ uploads }
	{
		// 常駐下限 mip 表: bindless SRV index ごとに 1 バイト。GpuOnly は非ゼロ初期化なので全体を 0 で書く(= クランプなし)。
		// 後半(kTailMipTableOffset から)= mip tail の先頭の表(影の Masked のクランプ用。ShadowCache.md §14.2)。
		_minMipTable.assign(static_cast<size_t>(kTailMipTableOffset) + rhi::BindlessResourceCapacity, 0u);
		_denseBySrv.assign(rhi::BindlessResourceCapacity, kNoDense);
		_minMipBuffer = _device.CreateBuffer(rhi::BufferDesc{
			.sizeInBytes = kTailMipTableOffset + rhi::BindlessResourceCapacity,
			.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
			.memory = rhi::MemoryAccess::GpuOnly,
			.debugName = u8"TextureStreamingMinMip" });
		ZEN_ASSERT(_minMipBuffer.IsValid());
		_uploads.UploadBuffer(_minMipBuffer, 0,
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(_minMipTable.data()), _minMipTable.size() });
		_device.BindWellKnownBufferSrv(rhi::WellKnownSrv::TextureMinMip, _minMipBuffer);
	}

	TextureStreamer::~TextureStreamer()
	{
		for (auto& [srv, entry] : _entries)
		{
			_uploads.CancelPendingTexture(entry.texture); // 積み残しのコピーが破棄済みハンドルを指さないように
			_device.DestroyTexture(entry.texture);         // RHI が GPU 完了まで遅延する
		}
		_denseEntries.clear();
		_entries.clear();
		for (const TileHeap& heap : _heaps)
		{
			if (heap.heap.IsValid())
			{
				_device.DestroyHeap(heap.heap);
			}
		}
		_device.BindWellKnownBufferSrv(rhi::WellKnownSrv::TextureMinMip, rhi::BufferHandle{});
		_uploads.CancelPendingBuffer(_minMipBuffer);
		_device.DestroyBuffer(_minMipBuffer);
	}

	uint8_t TextureStreamer::FirstPackedMip(const Entry& entry) const noexcept
	{
		return entry.tiling.numStandardMips;
	}

	//----------------------------------------------------------------------
	// 生成・登録
	//----------------------------------------------------------------------

	TextureStreamer::Created TextureStreamer::TryCreate(const CreateDesc& desc)
	{
		if (desc.mipCount < 2 || desc.mipCount > rhi::MaxReservedTextureMips
			|| TextureMipByteSize(desc.format, desc.width, desc.height) == 0)
		{
			return {};
		}

		// mip ごとの大きさと、ピクセル列(firstMip 以降)の中の位置を求める(届いた mip が揃っていなければ対象外)。
		// firstMip > 0(ピクセルを持たない / 一部だけの資産)は、足りない mip を mipSource から読めることが前提。
		if (desc.firstMip > desc.mipCount || (desc.firstMip > 0 && !desc.mipSource))
		{
			return {};
		}
		Entry entry{};
		size_t offset{ 0 };
		uint32_t w{ desc.width };
		uint32_t h{ desc.height };
		for (uint32_t mip{ 0 }; mip < desc.mipCount; ++mip)
		{
			const size_t bytes{ TextureMipByteSize(desc.format, w, h) };
			if (bytes == 0)
			{
				return {};
			}
			entry.mipBytes[mip] = bytes;
			if (mip >= desc.firstMip)
			{
				if (offset + bytes > desc.pixels.size())
				{
					return {};
				}
				entry.mipOffsets[mip] = offset;
				offset += bytes;
			}
			w = (std::max)(1u, w / 2u);
			h = (std::max)(1u, h / 2u);
		}

		rhi::TextureCreateDesc textureDesc{};
		textureDesc.width = desc.width;
		textureDesc.height = desc.height;
		textureDesc.numMipLevels = static_cast<uint8_t>(desc.mipCount);
		textureDesc.format = desc.format;
		textureDesc.srgb = desc.srgb;
		textureDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		textureDesc.debugName = desc.debugName;
		const rhi::TextureHandle texture{ _device.CreateReservedTexture(textureDesc) };
		if (!texture.IsValid())
		{
			return {};
		}
		const rhi::ReservedTextureTiling& tiling{ _device.GetReservedTextureTiling(texture) };
		if (tiling.numStandardMips == 0 || tiling.packedTileCount == 0
			|| static_cast<uint32_t>(tiling.numStandardMips) + tiling.numPackedMips != desc.mipCount)
		{
			// 全 mip が mip tail(1 タイル未満)= 出し入れする余地が無い。通常テクスチャのほうが小さい。
			// mip tail が無い(最小 mip まで個別タイル)= 常駐の最低線が作れない。どちらも通常テクスチャにする。
			_device.DestroyTexture(texture);
			return {};
		}

		entry.texture = texture;
		entry.srvIndex = _device.GetSrvIndex(texture);
		if (desc.debugName != nullptr)
		{
			entry.name = String{ desc.debugName };
		}
		entry.assetId = desc.assetId;
		entry.width = desc.width;
		entry.height = desc.height;
		entry.format = desc.format;
		entry.mipCount = static_cast<uint8_t>(desc.mipCount);
		entry.tiling = tiling;
		entry.residentTop = FirstPackedMip(entry);
		entry.mipSource = desc.mipSource;
		// 初期常駐 = mip tail(GPU のタイリングが決める)。ピクセル列がそれを含むか。
		const bool tailProvided{ desc.firstMip <= entry.residentTop };
		if (!tailProvided && !entry.mipSource)
		{
			_device.DestroyTexture(texture);
			return {}; // 読み出し口も無い = 作れない
		}
		if (entry.mipSource)
		{
			// 細かい mip は後から読む = CPU には何も残さない(mip tail も作成時に書いたら要らない)。
			entry.pixels.clear();
		}
		else
		{
			entry.pixels.assign(desc.pixels.begin(), desc.pixels.begin() + static_cast<std::ptrdiff_t>(offset));
		}
		ZEN_ASSERT(entry.srvIndex < rhi::BindlessResourceCapacity);

		// mip tail を常駐させる(以後ずっと。最低限の見た目の保証)。タイルは今マップし、中身は下で書く。
		entry.tailTiles = AllocateTiles(tiling.packedTileCount);
		if (!entry.tailTiles.IsValid())
		{
			_device.DestroyTexture(texture);
			return {};
		}
		MapTiles(texture, 0, /*tail*/ true, entry.tailTiles);
		if (tailProvided)
		{
			// mip tail の中身をコピーキューで書く。このテクスチャはこの後すぐ(同じフレームの描画で)読まれうるので、
			// ここだけは描画キューをコピー完了に待たせる(作成時の 1 回だけ。以後の mip は待たせない)。
			std::vector<CopyItem> copies{};
			for (uint32_t mip{ entry.residentTop }; mip < entry.mipCount; ++mip)
			{
				// mipOffsets はピクセル列(desc.pixels = firstMip 以降)の中の位置。mip tail は全て firstMip 以降。
				copies.push_back(CopyItem{ .texture = texture, .mip = static_cast<uint8_t>(mip),
					.data = Span<const std::byte>{ desc.pixels.data() + entry.mipOffsets[mip], entry.mipBytes[mip] } });
			}
			const rhi::SyncPoint copied{ SubmitCopies(copies) };
			if (copied.IsValid())
			{
				_device.GetQueue(rhi::CommandQueueType::Graphics).WaitGpu(copied);
			}
			entry.tailReady = true;
		}
		// 書けていない mip tail は BeginFrame が取り出し口から非同期に読む(LoadPendingTails)。それまで表示できない。
		SetMinMip(entry.srvIndex, static_cast<uint8_t>(entry.residentTop | kMinMipStreamedFlag));
		SetTableByte(kTailMipTableOffset + entry.srvIndex, FirstPackedMip(entry));

		const Created created{ .texture = texture, .srvIndex = entry.srvIndex };
		const auto [inserted, added]{ _entries.emplace(entry.srvIndex, std::move(entry)) };
		if (added)
		{
			// 見積もりの密な番号(bindless の先頭は固定番号の予約なので、番号は kNoDense に届かない)。
			ZEN_ASSERT(_denseEntries.size() < kNoDense);
			_denseBySrv[created.srvIndex] = static_cast<uint16_t>(_denseEntries.size());
			_denseEntries.push_back(&inserted->second);
		}
		return created;
	}

	bool TextureStreamer::IsStreamed(const uint32_t srvIndex) const noexcept
	{
		return _entries.contains(srvIndex);
	}

	bool TextureStreamer::IsDisplayable(const uint32_t srvIndex) const noexcept
	{
		const auto it{ _entries.find(srvIndex) };
		return it == _entries.end() || it->second.tailReady;
	}

	bool TextureStreamer::HasFailed(const uint32_t srvIndex) const noexcept
	{
		const auto it{ _entries.find(srvIndex) };
		return it != _entries.end() && it->second.tailFailed;
	}

	std::vector<uint32_t> TextureStreamer::TakeDisplayChanges()
	{
		std::vector<uint32_t> changes{};
		changes.swap(_displayChanges);
		return changes;
	}

	void TextureStreamer::LoadPendingTails(std::vector<CopyItem>& copies, std::vector<Entry*>& started)
	{
		for (auto& [srv, entry] : _entries)
		{
			if (entry.tailReady || entry.tailInFlight || entry.tailFailed || !entry.mipSource)
			{
				continue;
			}
			// mip tail の全 mip が読み終わっているか(取り出し口は読み終えた mip を ReleaseMip まで持つ = 毎フレーム聞いてよい)。
			const size_t firstCopy{ copies.size() };
			bool ready{ true };
			bool failed{ false };
			for (uint32_t mip{ FirstPackedMip(entry) }; mip < entry.mipCount; ++mip)
			{
				Span<const std::byte> data{};
				const MipAcquireResult result{ entry.mipSource->TryAcquireMip(mip, data) };
				if (result == MipAcquireResult::Failed || (result == MipAcquireResult::Ready && data.size() != entry.mipBytes[mip]))
				{
					failed = true;
					break;
				}
				if (result == MipAcquireResult::Pending)
				{
					ready = false; // 残りの mip も読み込みを始めておく(次のフレームにまとめて揃う)
					continue;
				}
				copies.push_back(CopyItem{ .texture = entry.texture, .mip = static_cast<uint8_t>(mip), .data = data });
			}
			if (failed || !ready)
			{
				copies.resize(firstCopy);
			}
			if (failed)
			{
				// 以後も表示できない(資産の再ロードまで)。全 mip が読めない = 要求も全て失敗。
				entry.tailFailed = true;
				entry.loadableTop = entry.mipCount;
				FailRequests(entry, static_cast<uint8_t>(entry.mipCount - 1), TextureResidencyFailure::ReadFailed);
				_displayChanges.push_back(srv);
				ZEN_LOG(LogTextureStreaming, Error, u8"テクスチャ(srv {Srv})の mip tail を読めません(表示できません)", srv);
				continue;
			}
			if (ready)
			{
				entry.tailInFlight = true;
				started.push_back(&entry);
			}
		}
	}

	//----------------------------------------------------------------------
	// 常駐要求
	//----------------------------------------------------------------------

	uint64_t TextureStreamer::RequiredBytes(const Entry& entry, const uint8_t top) const noexcept
	{
		uint64_t bytes{ 0 };
		for (uint32_t mip{ top }; mip < FirstPackedMip(entry); ++mip)
		{
			bytes += static_cast<uint64_t>(entry.tiling.MipTileCount(mip)) * rhi::ReservedTileSizeInBytes;
		}
		return bytes;
	}

	uint64_t TextureStreamer::PoolCapWithinOsBudget(const uint64_t poolCap, const rhi::VideoMemoryStatus& memory, const uint64_t tileHeapBytes,
		const uint64_t marginBytes) noexcept
	{
		if (poolCap == 0 || !memory.IsKnown())
		{
			return poolCap;
		}
		const uint64_t others{ memory.usageBytes > tileHeapBytes ? memory.usageBytes - tileHeapBytes : 0 };
		const uint64_t reserved{ others + marginBytes };
		// 余地が無いときも 0(= 上限なし)にはしない: 1 タイルぶんを残す(目標は全部 mip tail まで粗くなる)。
		const uint64_t room{ memory.budgetBytes > reserved ? memory.budgetBytes - reserved : 0 };
		return (std::min)(poolCap, (std::max)(room, uint64_t{ rhi::ReservedTileSizeInBytes }));
	}

	uint64_t TextureStreamer::ResidencyBudgetBytes() const noexcept
	{
		// mip tail は要求と無関係に常駐するので、予算から先に引く。
		uint64_t tailBytes{ 0 };
		for (const auto& [srv, entry] : _entries)
		{
			tailBytes += static_cast<uint64_t>(entry.tailTiles.TileCount()) * rhi::ReservedTileSizeInBytes;
		}
		// プール上限(指定があれば)と OS の予算の、小さい方。上限を指定しても OS の状態は見る(VRAM の少ない機種で、
		// 上限いっぱいまで受け入れて OS の予算を超えたままにしない)。
		uint64_t poolCap{ static_cast<uint64_t>((std::max)(GCVarStreamingPoolSizeMB.Get(), 0.0f) * 1024.0f * 1024.0f) };
		// r.Streaming.LimitPoolSizeToVRAM: 決定(BeginFrame)が使う絞った上限と同じ値で受け入れる。設定の上限のまま受け入れると、
		// 受け入れた分(上限を見ずに読む)だけで絞った上限を超え、決定が残りの全テクスチャを mip tail まで粗くする。
		if (poolCap != 0 && _osPoolCapBytes != UINT64_MAX)
		{
			poolCap = (std::min)(poolCap, _osPoolCapBytes);
		}
		const uint64_t poolBudget{ poolCap == 0 ? UINT64_MAX : (poolCap > tailBytes ? poolCap - tailBytes : 0) };
		const rhi::VideoMemoryStatus& memory{ _device.GetVideoMemoryStatus() };
		if (!memory.IsKnown())
		{
			return poolBudget;
		}
		// ストリーミング以外の使用量 = プロセスの使用量 − タイルヒープ(タイルヒープはストリーマが出し入れする分)。
		uint64_t tileHeapBytes{ 0 };
		for (const TileHeap& heap : _heaps)
		{
			if (heap.heap.IsValid())
			{
				tileHeapBytes += static_cast<uint64_t>(heap.tileCount) * rhi::ReservedTileSizeInBytes;
			}
		}
		const uint64_t others{ memory.usageBytes > tileHeapBytes ? memory.usageBytes - tileHeapBytes : 0 };
		const uint64_t osBudget{ memory.budgetBytes > others + tailBytes ? memory.budgetBytes - others - tailBytes : 0 };
		return (std::min)(poolBudget, osBudget);
	}

	TextureResidencyRequest TextureStreamer::RequestResidency(const uint32_t srvIndex, const uint8_t finestMip)
	{
		const TextureResidencyRequest request{ _nextResidencyId++ };
		ResidencyRecord record{ .srvIndex = srvIndex, .finestMip = finestMip };
		const auto it{ _entries.find(srvIndex) };
		if (srvIndex == rhi::InvalidBindlessIndex)
		{
			record.state = TextureResidencyState::Failed;
			record.failure = TextureResidencyFailure::InvalidTexture;
		}
		else if (it == _entries.end())
		{
			record.state = TextureResidencyState::Ready; // ストリーミング対象外 = 通常テクスチャ(全 mip 常駐)
		}
		else
		{
			Entry& entry{ it->second };
			const uint8_t firstPacked{ FirstPackedMip(entry) };
			const uint8_t wanted{ (std::min)(finestMip, firstPacked) }; // mip tail 以上は常に常駐
			if (wanted < entry.loadableTop)
			{
				record.state = TextureResidencyState::Failed;
				record.failure = TextureResidencyFailure::ReadFailed; // 既に読めないと分かっている mip
			}
			else
			{
				// 受け入れ判定: この要求で守る範囲が広がる分(既に守っている範囲は数えない)が予算に入るか。
				const uint8_t currentTop{ entry.requiredTop == 0xFF ? firstPacked : entry.requiredTop };
				const uint8_t newTop{ (std::min)(currentTop, wanted) };
				const uint64_t added{ RequiredBytes(entry, newTop) - RequiredBytes(entry, currentTop) };
				const uint64_t budget{ ResidencyBudgetBytes() };
				if (added > 0 && (_committedBytes + added > budget))
				{
					record.state = TextureResidencyState::Failed;
					record.failure = TextureResidencyFailure::OverBudget;
					ZEN_LOG(LogTextureStreaming, Warning,
						u8"テクスチャ(srv {Srv})の mip {Mip} までの常駐要求を受け入れられません(予算超過: 受け入れ済み {Committed} MB + "
						u8"{Added} MB > 予算 {Budget} MB)", srvIndex, finestMip,
						static_cast<double>(_committedBytes) / (1024.0 * 1024.0), static_cast<double>(added) / (1024.0 * 1024.0),
						static_cast<double>(budget) / (1024.0 * 1024.0));
				}
				else
				{
					_residency.emplace(request.id, record);
					RecomputeRequired(entry);
					// 既に揃っている(常駐は転送完了を見てから数えている)なら即座に Ready。
					if (entry.tailReady && entry.residentTop <= wanted)
					{
						_residency[request.id].state = TextureResidencyState::Ready;
					}
					return request;
				}
			}
		}
		_residency.emplace(request.id, record);
		return request;
	}

	void TextureStreamer::ReleaseResidency(const TextureResidencyRequest request)
	{
		const auto it{ _residency.find(request.id) };
		if (it == _residency.end())
		{
			return;
		}
		const uint32_t srv{ it->second.srvIndex };
		_residency.erase(it);
		if (const auto entry{ _entries.find(srv) }; entry != _entries.end())
		{
			RecomputeRequired(entry->second);
		}
	}

	TextureResidencyState TextureStreamer::GetResidencyState(const TextureResidencyRequest request) const noexcept
	{
		const auto it{ _residency.find(request.id) };
		return it != _residency.end() ? it->second.state : TextureResidencyState::Failed;
	}

	TextureResidencyFailure TextureStreamer::GetResidencyFailure(const TextureResidencyRequest request) const noexcept
	{
		const auto it{ _residency.find(request.id) };
		return it != _residency.end() ? it->second.failure : TextureResidencyFailure::InvalidTexture;
	}

	uint32_t TextureStreamer::GetResidencySrv(const TextureResidencyRequest request) const noexcept
	{
		const auto it{ _residency.find(request.id) };
		return it != _residency.end() ? it->second.srvIndex : rhi::InvalidBindlessIndex;
	}

	std::vector<TextureResidencyRequest> TextureStreamer::TakeResidencyChanges()
	{
		std::vector<TextureResidencyRequest> changes{};
		changes.swap(_residencyChanges);
		return changes;
	}

	void TextureStreamer::RecomputeRequired(Entry& entry)
	{
		const uint8_t firstPacked{ FirstPackedMip(entry) };
		uint8_t top{ 0xFF };
		for (const auto& [id, record] : _residency)
		{
			if (record.srvIndex == entry.srvIndex && record.state != TextureResidencyState::Failed)
			{
				top = (std::min)(top, (std::min)(record.finestMip, firstPacked));
			}
		}
		if (top == firstPacked)
		{
			top = 0xFF; // mip tail だけ = 守るものが無い
		}
		const uint64_t before{ entry.requiredTop == 0xFF ? 0 : RequiredBytes(entry, entry.requiredTop) };
		const uint64_t after{ top == 0xFF ? 0 : RequiredBytes(entry, top) };
		_committedBytes = _committedBytes - before + after;
		entry.requiredTop = top;
	}

	void TextureStreamer::FailRequests(Entry& entry, const uint8_t mip, const TextureResidencyFailure failure)
	{
		bool changed{ false };
		for (auto& [id, record] : _residency)
		{
			if (record.srvIndex == entry.srvIndex && record.state == TextureResidencyState::Pending && record.finestMip <= mip)
			{
				record.state = TextureResidencyState::Failed;
				record.failure = failure;
				_residencyChanges.push_back(TextureResidencyRequest{ id });
				changed = true;
			}
		}
		if (changed)
		{
			ZEN_LOG(LogTextureStreaming, Warning, u8"テクスチャ(srv {Srv})の mip {Mip} を常駐させられないため、常駐要求を失敗にしました(理由 {Reason})",
				entry.srvIndex, mip, static_cast<uint32_t>(failure));
			RecomputeRequired(entry);
		}
	}

	void TextureStreamer::UpdateReadyRequests()
	{
		for (auto& [id, record] : _residency)
		{
			if (record.state != TextureResidencyState::Pending)
			{
				continue;
			}
			const auto it{ _entries.find(record.srvIndex) };
			if (it != _entries.end() && it->second.tailReady
				&& it->second.residentTop <= (std::min)(record.finestMip, FirstPackedMip(it->second)))
			{
				record.state = TextureResidencyState::Ready;
				_residencyChanges.push_back(TextureResidencyRequest{ id });
			}
		}
	}

	void TextureStreamer::Release(const rhi::TextureHandle texture)
	{
		for (auto it{ _entries.begin() }; it != _entries.end(); ++it)
		{
			Entry& entry{ it->second };
			if (!(entry.texture == texture))
			{
				continue;
			}
			// タイルは GPU 完了後に解放する(テクスチャごと破棄するのでアンマップは要らない)。
			const uint64_t frame{ _device.FrameCount() };
			for (uint32_t mip{ 0 }; mip < rhi::MaxReservedTextureMips; ++mip)
			{
				if (entry.mipTiles[mip].IsValid())
				{
					_pendingReleases.push_back(PendingRelease{ .tiles = entry.mipTiles[mip], .frame = frame });
				}
			}
			if (entry.tailTiles.IsValid())
			{
				_pendingReleases.push_back(PendingRelease{ .tail = true, .tiles = entry.tailTiles, .frame = frame,
					.hasCopySync = entry.tailInFlight && entry.tailSync.IsValid(), .copySync = entry.tailSync });
			}
			if (entry.inFlightTiles.IsValid())
			{
				// 転送中の mip: コピーキューの完了も待ってからタイルを返す。
				_pendingReleases.push_back(PendingRelease{ .tiles = entry.inFlightTiles, .frame = frame,
					.hasCopySync = true, .copySync = entry.inFlightSync });
			}
			for (PendingRelease& pending : _pendingReleases)
			{
				if (pending.texture == texture)
				{
					pending.texture = rhi::TextureHandle{};
				}
			}
			SetMinMip(entry.srvIndex, 0);
			SetTableByte(kTailMipTableOffset + entry.srvIndex, 0);
			// 生きている常駐要求: 揃う前なら明示的に失敗(記録は呼び出し側が返すまで残す)。守っていたバイトは返す。
			for (auto& [id, record] : _residency)
			{
				if (record.srvIndex == entry.srvIndex && record.state != TextureResidencyState::Failed)
				{
					if (record.state == TextureResidencyState::Pending)
					{
						_residencyChanges.push_back(TextureResidencyRequest{ id });
					}
					record.state = TextureResidencyState::Failed;
					record.failure = TextureResidencyFailure::TextureReleased;
				}
			}
			if (entry.requiredTop != 0xFF)
			{
				_committedBytes -= RequiredBytes(entry, entry.requiredTop);
			}
			_uploads.CancelPendingTexture(texture); // 積み残しの mip アップロード(同フレームの読み込み)を取り消す
			_device.DestroyTexture(texture);
			RemoveDense(entry.srvIndex); // erase の前(密な番号の表が Entry* を持っている)
			_entries.erase(it);
			return;
		}
		ZEN_ASSERT_NOENTRY(); // 登録されていないテクスチャ
	}

	//----------------------------------------------------------------------
	// 要求(見積もり)
	//----------------------------------------------------------------------

	// インライン展開しない: 見積もりの両経路(と診断・テスト)が同じ機械語で mip を求める(/fp:fast の丸めの違いを持ち込まない)。
	ZEN_NOINLINE uint8_t TextureStreamer::MipForPixelsPerUv(const uint32_t width, const uint32_t height, const uint32_t mipCount,
		const float pixelsPerUvUnit, const float mipBias) noexcept
	{
		const float size{ static_cast<float>((std::max)(width, height)) };
		const float mipF{ std::log2(size / (std::max)(pixelsPerUvUnit, kMinPixelsPerUvUnit)) + mipBias };
		return static_cast<uint8_t>(std::clamp(static_cast<int32_t>(std::floor(mipF)), 0, static_cast<int32_t>(mipCount) - 1));
	}

	uint8_t TextureStreamer::MipForScreenSize(const Entry& entry, const float pixelsPerUvUnit) const noexcept
	{
		return MipForPixelsPerUv(entry.width, entry.height, entry.mipCount, pixelsPerUvUnit, GCVarStreamingMipBias.Get());
	}

	void TextureStreamer::RequestByScreenSize(const uint32_t srvIndex, const float pixelsPerUvUnit)
	{
		const auto it{ _entries.find(srvIndex) };
		if (it == _entries.end())
		{
			return;
		}
		Entry& entry{ it->second };
		entry.requestedTop = (std::min)(entry.requestedTop, MipForScreenSize(entry, pixelsPerUvUnit));
		// NaN は入れない(/fp:fast では比較の向きに頼れないのでビットで見る。並列の経路と同じ扱い)。
		if (!IsNanBits(pixelsPerUvUnit) && pixelsPerUvUnit > entry.requestedPpu)
		{
			entry.requestedPpu = pixelsPerUvUnit;
		}
	}

	void TextureStreamer::AccumulateView(const RenderView& view, const MeshFeature& meshes, const Span<const uint64_t> occludedInstanceBits)
	{
		ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::StreamAccumulate, "TextureStreamer::AccumulateView");
		{
			// 診断: 見積もりに使ったビュー(呼び出しはビューごとに逐次 = 所有スレッド。下の早期 return より前に積む)。
			const Vector3f camera{ view.GetCameraPosition() };
			_viewsThisFrame.push_back(ViewInfo{ .width = view.GetWidth(), .height = view.GetHeight(),
				.outputWidth = view.GetOutputWidth(), .outputHeight = view.GetOutputHeight(),
				.cameraX = camera.GetX(), .cameraY = camera.GetY(), .cameraZ = camera.GetZ(),
				.projectionScaleY = view.GetProjectionScaleY(), .orthographic = view.IsOrthographic() });
		}
		if (GCVarStreamingTrackRequesters.Get())
		{
			TrackRequesters(view, meshes, occludedInstanceBits);
		}
		if (GCVarStreamingEstimateMode.Get() != 0)
		{
			AccumulateViewDense(view, meshes, occludedInstanceBits);
			return;
		}
		// 従来の逐次(比較・計測用): 要求ごとに表を引いて mip を求め、最小を取る。区画の扱いは並列の経路と同じ。
		const float mipBias{ GCVarStreamingMipBias.Get() };
		const uint32_t slice{ _estimateSlice };
		ForEachViewTexture(view, meshes, occludedInstanceBits, _estimateSliceCount, slice,
			[this, slice, mipBias](const uint32_t srv, const float pixelsPerUvUnit)
			{
				if (const auto it{ _entries.find(srv) }; it != _entries.end())
				{
					RequestIntoSlice(it->second, slice, pixelsPerUvUnit, mipBias);
				}
			});
	}

	void TextureStreamer::RequestIntoSlice(Entry& entry, const uint32_t slice, const float pixelsPerUvUnit, const float mipBias) noexcept
	{
		entry.sliceTop[slice] = (std::min)(entry.sliceTop[slice],
			MipForPixelsPerUv(entry.width, entry.height, entry.mipCount, pixelsPerUvUnit, mipBias));
		// NaN は入れない(/fp:fast では比較の向きに頼れないのでビットで見る。RequestByScreenSize と同じ扱い)。
		if (!IsNanBits(pixelsPerUvUnit) && pixelsPerUvUnit > entry.slicePpu[slice])
		{
			entry.slicePpu[slice] = pixelsPerUvUnit;
		}
	}

	void TextureStreamer::AccumulateDecals(const RenderView& view, const DecalFeature& decals)
	{
		if (_entries.empty() || view.GetHeight() == 0 || decals.DecalCount() == 0)
		{
			return;
		}
		const ViewEstimate viewEstimate{ MakeViewEstimate(view) };
		for (const auto& item : decals.Entries().items())
		{
			const DecalDesc& desc{ item.second.get().desc };
			if (desc.streamingTextureCount == 0 || !desc.outsidePipeline.IsValid())
			{
				continue; // テクスチャを読まない・描かれない(マテリアル未解決)
			}
			// 箱はローカルで原点中心・半分の大きさ halfExtents。向きと位置だけの行列で置く(拡大なし)。
			BoxSphereBounds bounds{};
			bounds.boxHalfExtent = desc.halfExtents;
			bounds.sphereRadius = desc.halfExtents.Length();
			const Matrix44f transform{ Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, desc.rotation, desc.position) };
			InstanceEstimate estimate{};
			if (!EstimateBox(viewEstimate, bounds, transform, 1.0f, false, estimate))
			{
				continue;
			}
			// デカールの UV は箱の幅(ローカル X)と高さ(ローカル Y)に 0..1 で広がる(投影はローカル −Z)。
			const float uvWorldSize{ 2.0f * (std::max)(desc.halfExtents.GetX(), desc.halfExtents.GetY()) };
			const float pixelsPerUvUnit{ estimate.pixelsPerWorldUnit * uvWorldSize };
			for (uint32_t index{ 0 }; index < desc.streamingTextureCount; ++index)
			{
				RequestByScreenSize(desc.streamingTextureSrvs[index], pixelsPerUvUnit * desc.streamingTextureInvUvScales[index]);
			}
		}
	}

	// 診断: 見積もりと同じ式(EstimateInstance / SubMeshPixelsPerUv)をもう 1 回逐次で回し、テクスチャごとに一番大きい要求の出どころを残す。
	void TextureStreamer::TrackRequesters(const RenderView& view, const MeshFeature& meshes, const Span<const uint64_t> occludedInstanceBits)
	{
		if (_entries.empty() || view.GetHeight() == 0)
		{
			return;
		}
		const uint32_t viewIndex{ static_cast<uint32_t>(_viewsThisFrame.size()) - 1u };
		const ViewEstimate viewEstimate{ MakeViewEstimate(view) };
		for (const auto& item : meshes.Instances().items())
		{
			const MeshInstance& instance{ item.second.get() };
			InstanceEstimate estimate{};
			if (!EstimateInstance(viewEstimate, instance, IsInstanceOccluded(occludedInstanceBits, MeshHandle::toIndex(item.first)), estimate))
			{
				continue;
			}
			const BoxSphereBounds bounds{ instance.mesh->Bounds() };
			const std::vector<SubMesh>& subMeshes{ instance.mesh->SubMeshes() };
			for (size_t subMeshIndex{ 0 }; subMeshIndex < subMeshes.size(); ++subMeshIndex)
			{
				const SubMesh& subMesh{ subMeshes[subMeshIndex] };
				if (subMesh.materialSlot >= instance.slotMaterials.size())
				{
					continue;
				}
				const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
				SubMeshEstimate subEstimate{};
				if (!EstimateSubMesh(viewEstimate, instance, estimate, subMesh, subEstimate))
				{
					continue;
				}
				const BoxSphereBounds subBounds{ subMesh.hasBounds ? subMesh.bounds : bounds };
				const Vector4f subCenter{ instance.transform
					* Vector4f{ subBounds.center.GetX(), subBounds.center.GetY(), subBounds.center.GetZ(), 1.0f } };
				for (uint32_t index{ 0 }; index < binding.streamingTextureCount; ++index)
				{
					const uint32_t uvClass{ UvClassOf(binding.streamingTextureUvMasks[index]) };
					const float pixelsPerUvUnit{ subEstimate.pixelsPerUvUnit[uvClass] * binding.streamingTextureInvUvScales[index] };
					if (!IsFiniteBits(pixelsPerUvUnit))
					{
						continue; // 壊れた変換など(NaN / 無限大)は診断に残さない(比較が常に偽になり居座る・JSON に書けない)
					}
					RequesterInfo& info{ _requestersThisFrame[binding.streamingTextureSrvs[index]] };
					++info.requestCount;
					info.inFrustumCount += subEstimate.inFrustum ? 1u : 0u;
					if (info.valid && !(pixelsPerUvUnit > info.pixelsPerUvUnit))
					{
						continue;
					}
					info.valid = true;
					info.meshAssetId = instance.mesh->AssetId();
					info.viewIndex = viewIndex;
					info.subMesh = static_cast<uint32_t>(subMeshIndex);
					info.materialSlot = subMesh.materialSlot;
					info.worldX = subCenter.GetX();
					info.worldY = subCenter.GetY();
					info.worldZ = subCenter.GetZ();
					info.boxSizeX = subBounds.boxHalfExtent.GetX() * 2.0f;
					info.boxSizeY = subBounds.boxHalfExtent.GetY() * 2.0f;
					info.boxSizeZ = subBounds.boxHalfExtent.GetZ() * 2.0f;
					info.maxScale = estimate.maxScale;
					info.distance = subEstimate.distance;
					info.uvDensity = subEstimate.density[uvClass];
					info.uvSetMask = binding.streamingTextureUvMasks[index];
					info.uvScale = 1.0f / binding.streamingTextureInvUvScales[index];
					info.subMeshBox = subMesh.hasBounds;
					info.pixelsPerUvUnit = pixelsPerUvUnit;
					info.inFrustum = subEstimate.inFrustum;
					info.occluded = subEstimate.occluded;
				}
			}
		}
	}

	void TextureStreamer::AccumulateViewDense(const RenderView& view, const MeshFeature& meshes, const Span<const uint64_t> occludedInstanceBits)
	{
		const size_t textureCount{ _denseEntries.size() };
		if (textureCount == 0 || view.GetHeight() == 0)
		{
			return;
		}
		const ViewEstimate viewEstimate{ MakeViewEstimate(view) };

		// 区画(r.Streaming.FramesForFullUpdate): 今のフレームは「インスタンスの番号 % 区画数 == 区画」のインスタンスだけを見積もる。
		// slot_map はページ式でインデックス分割できないため、走査順を固定した一覧を区画ごとに作って使い回す(インスタンスの増減か
		// 区画数の変更があったときだけ作り直す。44,000 個の場面で、毎フレーム数え直すと見積もり本体より高くついた)。
		const uint32_t sliceCount{ (std::max)(_estimateSliceCount, 1u) };
		const uint32_t slice{ _estimateSlice };
		if (_estimateListFeature != &meshes || _estimateListVersion != meshes.InstanceSetVersion() || _estimateListSliceCount != sliceCount)
		{
			ZEN_PROFILE_ZONE_NAMED("TextureStreamer::AccumulateView.BuildLists");
			for (std::vector<EstimateRef>& list : _estimateSliceInstances)
			{
				list.clear();
			}
			for (const auto& item : meshes.Instances().items())
			{
				const uint32_t handleIndex{ static_cast<uint32_t>(MeshHandle::toIndex(item.first)) };
				_estimateSliceInstances[handleIndex % sliceCount].push_back(EstimateRef{ .instance = &item.second.get(), .handleIndex = handleIndex });
			}
			_estimateListFeature = &meshes;
			_estimateListVersion = meshes.InstanceSetVersion();
			_estimateListSliceCount = sliceCount;
		}
#if ZEN_ENABLE_ASSERT
		{
			// 使い回している一覧が今の集合と同じ大きさか(版を進め忘れた増減の経路を拾う。一覧は解放済みのインスタンスを指しうる)。
			size_t listed{ 0 };
			for (const std::vector<EstimateRef>& list : _estimateSliceInstances)
			{
				listed += list.size();
			}
			ZEN_ASSERT(listed == meshes.Instances().size());
		}
#endif
		const std::vector<EstimateRef>& sliceInstances{ _estimateSliceInstances[slice] };
		const size_t count{ sliceInstances.size() };
		if (count == 0)
		{
			return;
		}

		// チャンク数(CollectDrawPackets と同じ規則)。TaskSystem 未設定・少数インスタンス・ワーカー上(ネスト)では 1 = 逐次。
		size_t chunkCount{ 1 };
		if (_taskSystem != nullptr && !TaskSystem::IsWorkerThread())
		{
			constexpr size_t kMinInstancesPerChunk{ 64 }; // 1 チャンクの最低粒度(タスク発行コストの回収ライン)
			const size_t maxChunks{ (std::max)(static_cast<size_t>(_taskSystem->GetWorkerCount()), size_t{ 1 }) };
			chunkCount = std::clamp<size_t>(count / kMinInstancesPerChunk, size_t{ 1 }, maxChunks);
		}
		const size_t perChunk{ (count + chunkCount - 1) / chunkCount };
		chunkCount = (count + perChunk - 1) / perChunk; // 空のチャンクを作らない
		_estimateScratch.resize(chunkCount * textureCount);
		_estimateNanScratch.resize(chunkCount * textureCount);

		// チャンクごとに「テクスチャ(密な番号)ごとの ppu の最大」と「NaN の要求があったか」を作る。ワーカーが書くのは自分の
		// 区画だけで、読むのは描画中に変わらないもの(インスタンス・メッシュ・密な番号の表)だけ。
		const uint16_t* const denseBySrv{ _denseBySrv.data() };
		const uint32_t srvCapacity{ static_cast<uint32_t>(_denseBySrv.size()) };
		float* const scratch{ _estimateScratch.data() };
		uint8_t* const nanScratch{ _estimateNanScratch.data() };
		const EstimateRef* const instances{ sliceInstances.data() };
		const auto gather = [&viewEstimate, denseBySrv, srvCapacity, scratch, nanScratch, instances, occludedInstanceBits, textureCount](
			const size_t chunk, const size_t rangeBegin, const size_t rangeEnd)
		{
			ZEN_PROFILE_ZONE_NAMED("TextureStreamer::AccumulateView.Gather");
			float* const maxKey{ scratch + chunk * textureCount };
			uint8_t* const nanSeen{ nanScratch + chunk * textureCount };
			std::fill_n(maxKey, textureCount, 0.0f); // 0 = 要求なし(RequestKey は kMinPixelsPerUvUnit 以上)
			std::fill_n(nanSeen, textureCount, uint8_t{ 0 });
			for (size_t index{ rangeBegin }; index < rangeEnd; ++index)
			{
				const MeshInstance& instance{ *instances[index].instance };
				InstanceEstimate estimate{};
				// 遮蔽のビットは読むだけ(ワーカーから同時に読んでよい)。メッシュが無いインスタンスは見積もらない。
				if (instance.mesh == nullptr
					|| !EstimateInstance(viewEstimate, instance, IsInstanceOccluded(occludedInstanceBits, instances[index].handleIndex), estimate))
				{
					continue;
				}
				for (const SubMesh& subMesh : instance.mesh->SubMeshes())
				{
					if (subMesh.materialSlot >= instance.slotMaterials.size())
					{
						continue;
					}
					const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
					const uint32_t textureRefs{ (std::min)(static_cast<uint32_t>(binding.streamingTextureCount),
						MeshMaterialBinding::kMaxStreamingTextures) };
					if (textureRefs == 0)
					{
						continue;
					}
					// サブメッシュで 1 回(テクスチャごとに log2 を払わない。mip は合わせた後にテクスチャごとに 1 回)。値は「テクスチャを読む UV」
					// ごとに 3 通り。NaN(壊れた変換など)は最大に混ぜられないので印だけ付ける(合わせた後に MipForPixelsPerUv(NaN) と最小を取る)。
					SubMeshEstimate subEstimate{};
					if (!EstimateSubMesh(viewEstimate, instance, estimate, subMesh, subEstimate))
					{
						continue;
					}
					bool nanByClass[kUvClassCount]{};
					for (uint32_t uvClass{ 0 }; uvClass < kUvClassCount; ++uvClass)
					{
						nanByClass[uvClass] = IsNanBits(subEstimate.pixelsPerUvUnit[uvClass]);
					}
					for (uint32_t textureIndex{ 0 }; textureIndex < textureRefs; ++textureIndex)
					{
						const uint32_t uvClass{ UvClassOf(binding.streamingTextureUvMasks[textureIndex]) };
						const bool isNan{ nanByClass[uvClass] };
						// テクスチャごとの UV の倍率(タイリング)を掛ける(逐次の経路と同じ積 = 同じ値)。
						const float key{ RequestKey(subEstimate.pixelsPerUvUnit[uvClass] * binding.streamingTextureInvUvScales[textureIndex]) };
						const uint32_t srv{ binding.streamingTextureSrvs[textureIndex] };
						if (srv >= srvCapacity)
						{
							continue;
						}
						const uint16_t dense{ denseBySrv[srv] };
						if (dense == kNoDense)
						{
							continue; // ストリーミング対象外
						}
						if (isNan)
						{
							nanSeen[dense] = 1u;
						}
						else
						{
							maxKey[dense] = (std::max)(maxKey[dense], key);
						}
					}
				}
			}
		};
		if (chunkCount == 1)
		{
			gather(0, 0, count);
		}
		else
		{
			TaskGroup group{ *_taskSystem };
			for (size_t chunk{ 0 }; chunk < chunkCount; ++chunk)
			{
				const size_t rangeBegin{ chunk * perChunk };
				const size_t rangeEnd{ (std::min)(rangeBegin + perChunk, count) };
				group.Launch(TaskDesc{ .name = u8"TextureStreamer.Estimate" }, [&gather, chunk, rangeBegin, rangeEnd]
					{
						gather(chunk, rangeBegin, rangeEnd);
					});
			}
			group.Wait();
		}

		// チャンクを合わせる(最大は順序に依らない = 分け方に依らず同じ)。
		ZEN_PROFILE_ZONE_NAMED("TextureStreamer::AccumulateView.Merge");
		for (size_t chunk{ 1 }; chunk < chunkCount; ++chunk)
		{
			const float* const part{ scratch + chunk * textureCount };
			const uint8_t* const nanPart{ nanScratch + chunk * textureCount };
			for (size_t dense{ 0 }; dense < textureCount; ++dense)
			{
				scratch[dense] = (std::max)(scratch[dense], part[dense]);
				nanScratch[dense] |= nanPart[dense];
			}
		}
		// テクスチャごとに mip を 1 回求める。MipForPixelsPerUv は ppu について単調(大きいほど細かい mip)なので、
		// ppu の最大の mip = 要求ごとの mip の最小(従来の結果と同じ。RendererTests TextureStreamerEstimate)。
		// view をまたぐ最小は requestedTop で取る。
		const float mipBias{ GCVarStreamingMipBias.Get() };
		for (size_t dense{ 0 }; dense < textureCount; ++dense)
		{
			const float key{ scratch[dense] };
			const bool nanSeen{ nanScratch[dense] != 0u };
			if (key <= 0.0f && !nanSeen)
			{
				continue; // 要求なし
			}
			Entry& entry{ *_denseEntries[dense] };
			if (key > 0.0f)
			{
				entry.sliceTop[slice] = (std::min)(entry.sliceTop[slice],
					MipForPixelsPerUv(entry.width, entry.height, entry.mipCount, key, mipBias));
				entry.slicePpu[slice] = (std::max)(entry.slicePpu[slice], key);
			}
			if (nanSeen)
			{
				entry.sliceTop[slice] = (std::min)(entry.sliceTop[slice], MipForPixelsPerUv(entry.width, entry.height, entry.mipCount,
					std::numeric_limits<float>::quiet_NaN(), mipBias));
			}
		}
	}

	void TextureStreamer::RemoveDense(const uint32_t srvIndex)
	{
		const uint16_t dense{ _denseBySrv[srvIndex] };
		ZEN_ASSERT(dense != kNoDense && dense < _denseEntries.size());
		const size_t last{ _denseEntries.size() - 1 };
		if (dense != last)
		{
			Entry* const moved{ _denseEntries[last] };
			_denseEntries[dense] = moved;
			_denseBySrv[moved->srvIndex] = dense;
		}
		_denseEntries.pop_back();
		_denseBySrv[srvIndex] = kNoDense;
	}

	void TextureStreamer::PrefetchView(const RenderView& view, const MeshFeature& meshes, std::vector<TextureResidencyRequest>& outRequests)
	{
		// 見えているテクスチャごとの要求を集め、受け入れ予算に収めてから出す(RequestFittedResidency が同じテクスチャをまとめる)。
		std::vector<ResidencyWish> wishes{};
		// 先読み(カメラの切り替え先など)は、まだ描いていないビューなので遮蔽の情報が無い = 視錐台だけを見る。
		ForEachViewTexture(view, meshes, Span<const uint64_t>{}, 1u, 0u, [this, &wishes](const uint32_t srv, const float pixelsPerUvUnit)
			{
				const auto it{ _entries.find(srv) };
				if (it == _entries.end())
				{
					return;
				}
				wishes.push_back(ResidencyWish{ .srvIndex = srv, .finestMip = MipForScreenSize(it->second, pixelsPerUvUnit),
					.pixelsPerUvUnit = pixelsPerUvUnit });
			});
		RequestFittedResidency(wishes, outRequests);
	}

	void TextureStreamer::RequestFittedResidency(const Span<const ResidencyWish> wishes, std::vector<TextureResidencyRequest>& outRequests)
	{
		// テクスチャごとにまとめる(最も細かい mip・最大の ppu)。ストリーミング対象外・無効な SRV はそのまま要求へ回す(即 Ready / Failed)。
		struct Merged final
		{
			Entry* entry{ nullptr };
			uint8_t finestMip{ 0xFF };
			float pixelsPerUvUnit{ 0.0f };
		};
		std::unordered_map<uint32_t, Merged> merged{};
		for (const ResidencyWish& wish : wishes)
		{
			const auto it{ _entries.find(wish.srvIndex) };
			if (it == _entries.end())
			{
				outRequests.push_back(RequestResidency(wish.srvIndex, wish.finestMip));
				continue;
			}
			Merged& slot{ merged[wish.srvIndex] };
			slot.entry = &it->second;
			slot.finestMip = (std::min)(slot.finestMip, (std::min)(wish.finestMip, FirstPackedMip(it->second)));
			if (!IsNanBits(wish.pixelsPerUvUnit) && wish.pixelsPerUvUnit > slot.pixelsPerUvUnit)
			{
				slot.pixelsPerUvUnit = wish.pixelsPerUvUnit;
			}
		}

		// 受け入れ予算に収める。動かせない分 = この束に入っていないテクスチャが既に守っている量。束の中のテクスチャは、既に守っている mip
		// より粗くはしない(coarsestTarget)ので、その分は目標の量に含まれる(二重に数えない)。
		std::vector<PoolFitItem> items{};
		items.reserve(merged.size());
		uint64_t heldByItems{ 0 };
		const float mipBias{ GCVarStreamingMipBias.Get() };
		for (const auto& [srv, slot] : merged)
		{
			const Entry& entry{ *slot.entry };
			const uint8_t firstPacked{ FirstPackedMip(entry) };
			const uint8_t target{ (std::min)(slot.finestMip, entry.requiredTop) }; // 既に守っている mip より粗い要求は、守っている mip と同じ量
			PoolFitItem item{ .tiling = &entry.tiling, .srvIndex = srv, .assetId = entry.assetId, .target = target, .unbudgeted = target,
				.coarsestTarget = (std::min)(firstPacked, entry.requiredTop), .residentTop = entry.residentTop };
			if (slot.pixelsPerUvUnit > 0.0f)
			{
				const float size{ static_cast<float>((std::max)(entry.width, entry.height)) };
				item.exactMip = std::log2(size / (std::max)(slot.pixelsPerUvUnit, kMinPixelsPerUvUnit)) + mipBias;
				item.hasExactMip = true;
			}
			items.push_back(item);
			heldByItems += entry.requiredTop == 0xFF ? 0 : RequiredBytes(entry, entry.requiredTop);
		}
		const uint64_t budget{ ResidencyBudgetBytes() };
		if (budget != UINT64_MAX && !items.empty())
		{
			const uint64_t heldByOthers{ _committedBytes > heldByItems ? _committedBytes - heldByItems : 0 };
			(void)FitTargetsToPool(items, heldByOthers, budget);
		}
		// 並びを決める(unordered_map の走査順を外へ出さない)。
		std::sort(items.begin(), items.end(), [](const PoolFitItem& a, const PoolFitItem& b) { return a.srvIndex < b.srvIndex; });
		for (const PoolFitItem& item : items)
		{
			outRequests.push_back(RequestResidency(item.srvIndex, item.target));
		}
	}

	TextureResidencySummary TextureStreamer::SummarizeResidency(const Span<const TextureResidencyRequest> requests) const noexcept
	{
		TextureResidencySummary summary{};
		for (const TextureResidencyRequest request : requests)
		{
			switch (GetResidencyState(request))
			{
			case TextureResidencyState::Pending: ++summary.pending; break;
			case TextureResidencyState::Ready:   ++summary.ready; break;
			case TextureResidencyState::Failed:  ++summary.failed; break;
			}
		}
		return summary;
	}

	TextureResidencyGate::State TextureResidencyGate::Poll(const TextureStreamer& streamer)
	{
		const TextureResidencySummary summary{ streamer.SummarizeResidency(Requests()) };
		if (summary.IsSettled())
		{
			return summary.failed > 0 ? State::Degraded : State::Ready;
		}
		return ++_waitedFrames > _maxWaitFrames ? State::TimedOut : State::Waiting;
	}

	void TextureResidencyGate::Release(TextureStreamer& streamer)
	{
		for (const TextureResidencyRequest request : _requests)
		{
			streamer.ReleaseResidency(request);
		}
		_requests.clear();
	}

	template<typename Fn>
	void TextureStreamer::ForEachViewTexture(const RenderView& view, const MeshFeature& meshes, const Span<const uint64_t> occludedInstanceBits,
		const uint32_t sliceCount, const uint32_t slice, Fn&& fn) const
	{
		if (_entries.empty() || view.GetHeight() == 0)
		{
			return;
		}
		const ViewEstimate viewEstimate{ MakeViewEstimate(view) };
		for (const auto& item : meshes.Instances().items())
		{
			if (sliceCount > 1u && MeshHandle::toIndex(item.first) % sliceCount != slice)
			{
				continue; // この区画のインスタンスではない(r.Streaming.FramesForFullUpdate)
			}
			const MeshInstance& instance{ item.second.get() };
			InstanceEstimate estimate{};
			if (!EstimateInstance(viewEstimate, instance, IsInstanceOccluded(occludedInstanceBits, MeshHandle::toIndex(item.first)), estimate))
			{
				continue;
			}
			// サブメッシュごとにそのスロットのマテリアルのテクスチャへ要求する。
			for (const SubMesh& subMesh : instance.mesh->SubMeshes())
			{
				if (subMesh.materialSlot >= instance.slotMaterials.size())
				{
					continue;
				}
				const MeshMaterialBinding& binding{ instance.slotMaterials[subMesh.materialSlot] };
				SubMeshEstimate subEstimate{};
				if (!EstimateSubMesh(viewEstimate, instance, estimate, subMesh, subEstimate))
				{
					continue;
				}
				for (uint32_t index{ 0 }; index < binding.streamingTextureCount; ++index)
				{
					fn(binding.streamingTextureSrvs[index], subEstimate.pixelsPerUvUnit[UvClassOf(binding.streamingTextureUvMasks[index])]
						* binding.streamingTextureInvUvScales[index]);
				}
			}
		}
	}

	//----------------------------------------------------------------------
	// フレームの決定
	//----------------------------------------------------------------------

	void TextureStreamer::BeginFrame()
	{
		ZEN_RENDER_PHASE_ZONE(RenderPhaseZone::StreamBeginFrame, "TextureStreamer::BeginFrame");
		ProcessPendingReleases(/*force*/ false);
		PublishCompleted();
		_mipsStreamedInLastFrame = 0;
		_mipsDroppedLastFrame = 0;
		_mipsRestoredLastFrame = 0;
		_flipsLastFrame = 0;
		_overBudgetLastFrame = false;
		_budgetLimitedLastFrame = 0;
		_budgetShortfallLastFrame = 0;
		// 診断: 今から決定に使う見積もり(= 前のフレームの AccumulateView)のビューを残す(下の早期 return より前)。
		_viewsLastFrame.swap(_viewsThisFrame);
		_viewsThisFrame.clear();
		_requestersLastFrame.swap(_requestersThisFrame);
		_requestersThisFrame.clear();
		if (_entries.empty())
		{
			FlushMinMipTable();
			return;
		}
		std::vector<CopyItem> copies{};
		std::vector<Entry*> started{};
		std::vector<Entry*> tailsStarted{};
		LoadPendingTails(copies, tailsStarted);

		const int32_t forceTop{ GCVarStreamingForceTopMip.Get() };
		// 無効 = 全 mip を求めるポリシー(全テクスチャに暗黙の全 mip 要求がある扱い。予算で落とさない)。
		const bool allMipsPolicy{ !IsEnabled() };
		const uint32_t dropDelay{ static_cast<uint32_t>((std::max)(GCVarStreamingDropDelayFrames.Get(), 0)) };
		const uint64_t configuredPoolCap{ static_cast<uint64_t>((std::max)(GCVarStreamingPoolSizeMB.Get(), 0.0f) * 1024.0f * 1024.0f) };
		const rhi::VideoMemoryStatus& memory{ _device.GetVideoMemoryStatus() };
		// プールの実効の上限(r.Streaming.LimitPoolSizeToVRAM 1 のとき): 設定の上限と、OS の予算に収まる量の小さい方。使用量はフレームごとに揺れるので、下げるのはすぐ・
		// 上げるのは 1 フレーム 2 MB まで(上限が揺れて目標が行ったり来たりしないように)。
		uint64_t poolCap{ configuredPoolCap };
		if (configuredPoolCap > 0 && GCVarStreamingLimitPoolSizeToVram.Get())
		{
			uint64_t tileHeapBytes{ 0 };
			for (const TileHeap& heap : _heaps)
			{
				if (heap.heap.IsValid())
				{
					tileHeapBytes += static_cast<uint64_t>(heap.tileCount) * rhi::ReservedTileSizeInBytes;
				}
			}
			const uint64_t within{ PoolCapWithinOsBudget(configuredPoolCap, memory, tileHeapBytes, kOsBudgetMarginBytes) };
			constexpr uint64_t kRaisePerFrame{ 2ull * 1024ull * 1024ull };
			_osPoolCapBytes = (_osPoolCapBytes == UINT64_MAX || within <= _osPoolCapBytes)
				? within : (std::min)(within, _osPoolCapBytes + kRaisePerFrame);
			poolCap = _osPoolCapBytes;
		}
		else
		{
			_osPoolCapBytes = UINT64_MAX;
		}
		_effectivePoolCapLastFrame = poolCap;
		uint64_t residentBytes{ GetStats().residentBytes };
		// プール上限に収める(下の FitTargetsToPool)。全 mip を求めるポリシーと mip 固定の診断は上限より優先する(= 上限を見ない)。
		const bool fitToPool{ poolCap > 0 && !allMipsPolicy && forceTop < 0 };
		const bool osOverBudget{ memory.IsOverBudget() };
		_overBudgetLastFrame = osOverBudget || (fitToPool && residentBytes > poolCap);
		// OS の予算超過だけが「読み込みを止め、目標に関係なく落とす」(下の「予算超過」)。プールの超過は、収めた目標へ向けて落とす
		// (同じことを 2 か所でしない)。
		const bool overBudget{ osOverBudget };
		// 要らなくなった mip をキャッシュとして残すか。プール上限がある(= 残す量に天井がある)ときだけ。OS の予算を超えている間は
		// 残さない(予算の真実は OS 側。VideoMemoryBudget.md §4)。
		const bool keepCached{ fitToPool && !osOverBudget && !GCVarStreamingDropCachedMips.Get() };
		_keepCachedLastFrame = keepCached;

		struct Candidate final
		{
			Entry* entry{ nullptr };
			uint8_t target{ 0 };
			uint32_t gap{ 0 };
		};
		std::vector<Candidate> streamIn{};
		std::vector<Entry*> droppable{};
		std::vector<Entry*> waitingToDrop{}; // 目標より細かく常駐しているが、追い出しの遅延を待っているもの

		// 1) 目標を決める(見積もり + 常駐要求 + ポリシー)。
		std::vector<PoolFitItem> decisions{};
		std::vector<Entry*> decisionEntries{}; // decisions と同じ並び
		decisions.reserve(_entries.size());
		decisionEntries.reserve(_entries.size());
		const float mipBias{ GCVarStreamingMipBias.Get() };
		uint64_t tailBytes{ 0 };
		// 見積もりの区画(r.Streaming.FramesForFullUpdate): 全区画とその場の要求を合わせて今回の要求にし、次のフレームが見積もる区画の
		// 前回の要求を消す。区画数が変わったら(CVar・診断の切り替え)全区画を消して 0 からやり直す(一巡するまで要求が欠ける =
		// 落とす側は遅延とキャッシュが吸収する)。
		const uint32_t sliceCount{ GCVarStreamingTrackRequesters.Get() ? 1u
			: static_cast<uint32_t>(std::clamp(GCVarStreamingFramesForFullUpdate.Get(), 1, static_cast<int32_t>(kMaxEstimateSlices))) };
		const bool slicesChanged{ sliceCount != _estimateSliceCount };
		const uint32_t nextSlice{ slicesChanged ? 0u : (_estimateSlice + 1u) % sliceCount };
		const uint32_t foldCount{ _estimateSliceCount }; // 今まで見積もりが書いていた区画の数
		_estimateSliceCount = sliceCount;
		_estimateSlice = nextSlice;
		for (auto& [srv, entry] : _entries)
		{
			uint8_t wantedTop{ entry.requestedTop };
			float wantedPpu{ entry.requestedPpu };
			for (uint32_t slice{ 0 }; slice < foldCount; ++slice)
			{
				wantedTop = (std::min)(wantedTop, entry.sliceTop[slice]);
				wantedPpu = (std::max)(wantedPpu, entry.slicePpu[slice]);
			}
			if (slicesChanged)
			{
				std::fill(std::begin(entry.sliceTop), std::end(entry.sliceTop), uint8_t{ 0xFF });
				std::fill(std::begin(entry.slicePpu), std::end(entry.slicePpu), 0.0f);
			}
			else
			{
				entry.sliceTop[nextSlice] = 0xFF;
				entry.slicePpu[nextSlice] = 0.0f;
			}
			entry.wantedTop = wantedTop;
			entry.requestedTop = 0xFF;
			entry.wantedPpu = wantedPpu;
			entry.requestedPpu = 0.0f;
			tailBytes += static_cast<uint64_t>(entry.tailTiles.TileCount()) * rhi::ReservedTileSizeInBytes;
			if (!entry.tailReady)
			{
				continue; // mip tail を書き終えるまで(表示前)は出し入れしない
			}
			const uint8_t firstPacked{ FirstPackedMip(entry) };
			uint8_t target{ firstPacked };
			if (forceTop >= 0)
			{
				target = static_cast<uint8_t>((std::min)(static_cast<uint32_t>(forceTop), static_cast<uint32_t>(firstPacked)));
			}
			else if (entry.wantedTop != 0xFF)
			{
				target = (std::min)(entry.wantedTop, firstPacked);
			}
			if (allMipsPolicy)
			{
				target = 0;
			}
			// 受け入れ済みの常駐要求が守る mip(見積もりより細かければそちら)。読めないと分かった mip は求めない。
			target = (std::min)(target, entry.requiredTop);
			target = (std::max)(target, entry.loadableTop);
			PoolFitItem item{ .tiling = &entry.tiling, .srvIndex = entry.srvIndex, .assetId = entry.assetId, .target = target,
				.unbudgeted = target, .coarsestTarget = (std::min)(firstPacked, entry.requiredTop), .residentTop = entry.residentTop };
			if (entry.wantedPpu > 0.0f)
			{
				const float size{ static_cast<float>((std::max)(entry.width, entry.height)) };
				item.exactMip = std::log2(size / (std::max)(entry.wantedPpu, kMinPixelsPerUvUnit)) + mipBias;
				item.hasExactMip = true;
			}
			decisions.push_back(item);
			decisionEntries.push_back(&entry);
		}

		// 2) 上限に収める: 目標の合計が上限を超えるなら、目標を粗くする(どれを粗くするかは FitTargetsToPool)。
		//    結果は「今の要求・今の常駐・上限」だけで決まる(_entries の走査順に依らない)。
		if (fitToPool)
		{
			const PoolFitResult fitted{ FitTargetsToPool(decisions, tailBytes, poolCap) };
			_budgetLimitedLastFrame = fitted.limitedTextures;
			_budgetShortfallLastFrame = fitted.shortfallBytes;
		}

		// 3) 目標へ向けて出し入れする。
		for (size_t decisionIndex{ 0 }; decisionIndex < decisions.size(); ++decisionIndex)
		{
			const PoolFitItem& decision{ decisions[decisionIndex] };
			Entry& entry{ *decisionEntries[decisionIndex] };
			const uint8_t firstPacked{ FirstPackedMip(entry) };
			const uint8_t target{ decision.target };
			entry.targetTop = target;

			if (target > entry.residentTop)
			{
				// 要らなくなった mip: すぐには落とさない。キャッシュとして残す設定なら、場所が要るまで落とさない(下の「上限に空きが無い」)。
				// 残さない設定なら、遅延後に 1 フレーム 1 段ずつ。coarserFrames は「要らなくなってからのフレーム数」= 落とす順にも使う。
				if (entry.coarserFrames < 0xFFFFFFFFu)
				{
					++entry.coarserFrames;
				}
				if (!keepCached && entry.coarserFrames >= dropDelay)
				{
					DropFinestMip(entry);
				}
				else
				{
					waitingToDrop.push_back(&entry);
				}
			}
			else
			{
				entry.coarserFrames = 0;
				if (target < entry.residentTop && entry.inFlightMip == 0xFF)
				{
					streamIn.push_back(Candidate{ .entry = &entry, .target = target,
						.gap = static_cast<uint32_t>(entry.residentTop - target) });
				}
			}
			// 予算超過で落としてよいのは、要求が守る範囲より細かい mip だけ(受け入れ済みの要求は優先度でも予算でも捨てない)。
			if (!allMipsPolicy && entry.residentTop < firstPacked && (entry.requiredTop == 0xFF || entry.residentTop < entry.requiredTop))
			{
				droppable.push_back(&entry);
			}
		}

		if (overBudget)
		{
			// 予算超過: 読み込みを止め、常駐の大きいものから 1 段ずつ落とす(1 フレーム最大 4 枚)。
			// 内部解像度の自動制限(VideoMemoryRenderScaleLimit)は 120 フレーム待つので、先にこちらが効く。
			std::sort(droppable.begin(), droppable.end(), [](const Entry* a, const Entry* b)
				{
					return a->mipBytes[a->residentTop] > b->mipBytes[b->residentTop];
				});
			for (size_t index{ 0 }; index < droppable.size() && index < 4; ++index)
			{
				DropFinestMip(*droppable[index]);
			}
			// 受け入れ済みの常駐要求の分は予算超過でも揃える(受け入れ時に予算へ数えてある)。
			std::erase_if(streamIn, [allMipsPolicy](const Candidate& candidate)
				{
					return !allMipsPolicy
						&& (candidate.entry->requiredTop == 0xFF || candidate.entry->residentTop <= candidate.entry->requiredTop);
				});
		}

		// 読み込み: 不足の大きいもの(ボケが目立つもの)から。1 テクスチャ 1 フレーム 1 段(粗い側から順に足す)。
		// 受け入れ済みの常駐要求の分を先に、次に不足の大きいもの。
		const auto owesRequest = [](const Entry& entry) { return entry.requiredTop != 0xFF && entry.residentTop > entry.requiredTop; };
		std::sort(streamIn.begin(), streamIn.end(), [&owesRequest](const Candidate& a, const Candidate& b)
			{
				if (owesRequest(*a.entry) != owesRequest(*b.entry))
				{
					return owesRequest(*a.entry);
				}
				return a.gap != b.gap ? a.gap > b.gap : a.entry->mipBytes[a.entry->residentTop - 1] < b.entry->mipBytes[b.entry->residentTop - 1];
			});
		const uint64_t uploadCap{ static_cast<uint64_t>((std::max)(GCVarStreamingMaxUploadMB.Get(), 1.0f) * 1024.0f * 1024.0f) };
		uint64_t uploaded{ 0 };
		uint64_t blockedByPool{ 0 }; // 上限に空きが無くて読み込めなかった量(空けば読む)
		for (const Candidate& candidate : streamIn)
		{
			Entry& entry{ *candidate.entry };
			const uint8_t mip{ static_cast<uint8_t>(entry.residentTop - 1) };
			const uint64_t tileBytes{ static_cast<uint64_t>(entry.tiling.MipTileCount(mip)) * rhi::ReservedTileSizeInBytes };
			if (uploaded > 0 && uploaded + entry.mipBytes[mip] > uploadCap)
			{
				break;
			}
			if (TryRestorePending(entry, mip))
			{
				// 追い出し待ちのタイルをそのまま戻した(再マップ・転送なし)。上限は見ない(タイルは解放前でヒープに残っている =
				// 戻しても実メモリは増えない)が、常駐には数える(同じフレームの後の読み込みが上限を正しく見るように)。
				residentBytes += tileBytes;
				continue;
			}
			// 上限に関係なく読むもの: 全 mip を求めるポリシー・mip 固定の診断・受け入れ済みの常駐要求の分。
			const bool owed{ allMipsPolicy || forceTop >= 0 || owesRequest(entry) };
			if (!owed && poolCap > 0 && residentBytes + tileBytes > poolCap)
			{
				blockedByPool += tileBytes;
				continue;
			}
			switch (StreamIn(entry, mip, copies))
			{
			case StreamInResult::Started:
				uploaded += entry.mipBytes[mip];
				residentBytes += tileBytes;
				started.push_back(&entry);
				break;
			case StreamInResult::Waiting:
				break;
			case StreamInResult::ReadFailed:
				// 以後この mip より細かくは読まない(見積もりも求めない)。この mip を要る要求は明示的に失敗。
				// 目標が粗い側へ緩むので、黙っていると「要求を満たした」ように見える(自動検証が見逃す)。必ず警告する。
				ZEN_LOG(LogTextureStreaming, Warning,
					u8"テクスチャ(srv {Srv})の mip {Mip} を読めません(取り出し口の失敗か、大きさが cooked の規約と違う)。以後この mip より細かくは読みません",
					entry.srvIndex, mip);
				entry.loadableTop = static_cast<uint8_t>(mip + 1);
				FailRequests(entry, mip, TextureResidencyFailure::ReadFailed);
				break;
			case StreamInResult::OutOfTiles:
				if (owed)
				{
					FailRequests(entry, mip, TextureResidencyFailure::OutOfTileMemory);
				}
				break;
			}
		}
		// 上限に空きが無い: 目標より細かく常駐しているものを、追い出しの遅延を待たずに落として空ける(足りる分だけ)。
		// 空ける量 = 上限を超えている分 + 読めなかった分(ただし 1 フレームに読める量 = 読み込みの上限まで。それ以上空けても次のフレームまで
		// 読めない)。枚数は kMaxPoolEvictionsPerFrame まで: 4 枚で頭打ちにしていたときは、上限が埋まった状態で動き続けると読み込みが
		// 「1 フレーム 4 段」に詰まり、要る mip が 1 秒以上届かなかった(Venice の連続移動の実測。VideoMemoryBudget.md §8.6)。
		// 遅延は「振り向きで出し入れしない」ためのもので、上限が詰まっているときに待つと、要る mip が読めないままになる。
		// 落とすのは収めた後の目標より細かい分だけ(目標どおりの mip には触らない)。大きいものから。
		if (fitToPool && !waitingToDrop.empty())
		{
			const uint64_t overflow{ residentBytes > poolCap ? residentBytes - poolCap : 0 };
			const uint64_t needed{ (std::min)(blockedByPool, uploadCap) + overflow };
			if (overflow == 0)
			{
				// 上限は超えていない(読めないものがあるだけ): 境をまたいだばかりのものは落とさない(往復を防ぐ)。
				std::erase_if(waitingToDrop, [](const Entry* entry) { return entry->coarserFrames < kPoolPressureMinWaitFrames; });
			}
			if (needed > 0)
			{
				// 要らなくなってから長いものから(キャッシュの追い出し順。同じなら大きいものから)。
				std::sort(waitingToDrop.begin(), waitingToDrop.end(), [](const Entry* a, const Entry* b)
					{
						if (a->coarserFrames != b->coarserFrames)
						{
							return a->coarserFrames > b->coarserFrames;
						}
						const uint32_t tilesA{ a->mipTiles[a->residentTop].TileCount() };
						const uint32_t tilesB{ b->mipTiles[b->residentTop].TileCount() };
						return tilesA != tilesB ? tilesA > tilesB : a->srvIndex < b->srvIndex;
					});
				uint64_t freed{ 0 };
				for (size_t index{ 0 }; index < waitingToDrop.size() && index < kMaxPoolEvictionsPerFrame && freed < needed; ++index)
				{
					Entry& entry{ *waitingToDrop[index] };
					if (entry.residentTop >= entry.targetTop)
					{
						continue; // 同じフレームの OS の予算超過の追い出しで、もう目標まで落ちている(目標より粗くは落とさない)
					}
					freed += static_cast<uint64_t>(entry.mipTiles[entry.residentTop].TileCount()) * rhi::ReservedTileSizeInBytes;
					DropFinestMip(entry);
				}
			}
		}

		// コピーキューへまとめて提出(描画キューは待たない = クリティカルパスの外)。常駐に数えて表を下げるのは、
		// 後のフレームでこの SyncPoint の完了を見てから(PublishCompleted)。
		const rhi::SyncPoint copied{ SubmitCopies(copies) };
		for (Entry* entry : tailsStarted)
		{
			// ステージングへ写し終えた = 取り出し口の CPU コピーは要らない。表示できるのはコピー完了後(PublishCompleted)。
			entry->tailSync = copied;
			for (uint32_t mip{ FirstPackedMip(*entry) }; mip < entry->mipCount; ++mip)
			{
				entry->mipSource->ReleaseMip(mip);
			}
		}
		for (Entry* entry : started)
		{
			entry->inFlightSync = copied;
			// ステージングへ写し終えた = ディスクから読んだ CPU コピーは要らない。
			if (entry->acquiredMip != 0xFF)
			{
				entry->mipSource->ReleaseMip(entry->acquiredMip);
				entry->acquiredMip = 0xFF;
			}
		}
		// 揃った要求を Ready に(常駐は転送完了を見てから数えている = 描画キューはその後に並ぶ)。
		UpdateReadyRequests();
		FlushMinMipTable();
		LogFrameStats();
	}

	TextureStreamer::PoolFitResult TextureStreamer::FitTargetsToPool(const Span<PoolFitItem> items, const uint64_t fixedBytes,
		const uint64_t poolCap, const float residentStickiness)
	{
		const auto tilesOf = [](const PoolFitItem& item, const uint8_t mip)
			{
				return static_cast<uint64_t>(item.tiling->MipTileCount(mip));
			};
		// 「target まで常駐」のタイル(mip tail は fixedBytes 側)。coarsestTarget より粗い側は数えない(= そこで止まる)。
		const auto bytesTo = [&tilesOf](const PoolFitItem& item, const uint8_t target)
			{
				uint64_t tiles{ 0 };
				for (uint32_t mip{ target }; mip < item.tiling->FirstPackedMip(); ++mip)
				{
					tiles += tilesOf(item, static_cast<uint8_t>(mip));
				}
				return tiles * rhi::ReservedTileSizeInBytes;
			};

		PoolFitResult result{};
		result.totalBytes = fixedBytes;
		for (PoolFitItem& item : items)
		{
			item.unbudgeted = item.target;
			result.totalBytes += bytesTo(item, item.target);
		}
		if (result.totalBytes <= poolCap)
		{
			return result;
		}

		// 粗くする順: 「1 段粗くして空く量 ÷ 失う細かさ」の大きいものから。
		//  - 空く量 = 今の目標の mip のタイル(大きいテクスチャの細かい mip ほど大きい)。
		//  - 失う細かさ = 粗くした後の mip − 見積もりの端数つきの mip(端数のぶん余裕があるものは小さい。2 段目以降は 1 ずつ増える =
		//    1 枚だけを続けて粗くせず、広く薄く配る)。見積もりの要求が無いもの(常駐要求・読めない mip で決まった目標)は 1 段 = 1。
		//  - 揺れ止め: 今常駐している mip を落とす段は、失う細かさを residentStickiness 倍に数える(まだ読んでいない mip を諦める方を先に)。
		//    要求が境で揺れても、差がこの倍率を超えるまでは今あるものを残す = 落として読み直す往復をしない。
		// coarsestTarget(常駐要求が守る mip・mip tail の先頭)より粗くはしない。同点は SRV の番号(入力の並びに依らない)。
		struct Step final
		{
			double score{ 0.0 };
			size_t item{ 0 };
		};
		// 同点は資産の id(無ければ SRV の番号)の小さい方を先に粗くする。SRV の番号は作成順 = 読み込みの到着順で変わるので、
		// 資産由来のテクスチャ同士では使わない(同じ材質の同寸のテクスチャは同点になりやすい)。
		const auto worse = [&items](const Step& a, const Step& b)
			{
				if (a.score != b.score)
				{
					return a.score < b.score;
				}
				const PoolFitItem& itemA{ items[a.item] };
				const PoolFitItem& itemB{ items[b.item] };
				if (itemA.assetId.high != itemB.assetId.high)
				{
					return itemA.assetId.high > itemB.assetId.high;
				}
				if (itemA.assetId.low != itemB.assetId.low)
				{
					return itemA.assetId.low > itemB.assetId.low;
				}
				return itemA.srvIndex > itemB.srvIndex;
			};
		std::vector<Step> storage{};
		storage.reserve(items.size());
		std::priority_queue<Step, std::vector<Step>, decltype(worse)> queue{ worse, std::move(storage) };
		const auto push = [&](const size_t index)
			{
				const PoolFitItem& item{ items[index] };
				if (item.target >= item.coarsestTarget)
				{
					return;
				}
				const uint64_t saved{ tilesOf(item, item.target) * rhi::ReservedTileSizeInBytes };
				if (saved == 0)
				{
					return;
				}
				// 端数つきの mip が使えない(見積もりの要求なし・非有限)なら、今の目標ちょうど = 1 段で細かさ 1 を失う扱い。
				const double exactMip{ item.hasExactMip && IsFiniteBits(item.exactMip) ? static_cast<double>(item.exactMip)
					: static_cast<double>(item.target) };
				double loss{ (std::max)(static_cast<double>(item.target) + 1.0 - exactMip, 0.05) };
				if (item.target >= item.residentTop)
				{
					loss *= static_cast<double>(residentStickiness); // この段で落とす mip(= target)は今常駐している
				}
				queue.push(Step{ .score = static_cast<double>(saved) / loss, .item = index });
			};
		for (size_t index{ 0 }; index < items.size(); ++index)
		{
			push(index);
		}
		while (result.totalBytes > poolCap && !queue.empty())
		{
			const size_t index{ queue.top().item };
			queue.pop();
			PoolFitItem& item{ items[index] };
			result.totalBytes -= tilesOf(item, item.target) * rhi::ReservedTileSizeInBytes;
			item.target = static_cast<uint8_t>(item.target + 1);
			push(index);
		}
		for (const PoolFitItem& item : items)
		{
			if (item.target != item.unbudgeted)
			{
				++result.limitedTextures;
				result.shortfallBytes += bytesTo(item, item.unbudgeted) - bytesTo(item, item.target);
			}
		}
		return result;
	}

	void TextureStreamer::NoteMipChange(Entry& entry, const bool up)
	{
		const uint64_t frame{ _device.FrameCount() };
		const uint64_t opposite{ up ? entry.lastDownFrame : entry.lastUpFrame };
		if (opposite != 0 && frame - opposite <= kFlipWindowFrames)
		{
			++_flipsLastFrame;
		}
		(up ? entry.lastUpFrame : entry.lastDownFrame) = frame;
	}

	void TextureStreamer::LogFrameStats()
	{
		const int32_t interval{ GCVarStatsTextureStreaming.Get() };
		if (interval <= 0 || _device.FrameCount() % static_cast<uint64_t>(interval) != 0)
		{
			return;
		}
		uint64_t pendingBytes{ 0 };
		for (const PendingRelease& pending : _pendingReleases)
		{
			pendingBytes += static_cast<uint64_t>(pending.tiles.TileCount()) * rhi::ReservedTileSizeInBytes;
		}
		uint64_t inFlightBytes{ 0 };
		for (const auto& [srv, entry] : _entries)
		{
			inFlightBytes += entry.inFlightMip != 0xFF ? static_cast<uint64_t>(entry.inFlightTiles.TileCount()) * rhi::ReservedTileSizeInBytes : 0u;
		}
		const Stats stats{ GetStats() };
		ZEN_LOG(LogTextureStreaming, Info, u8"[TextureStreaming] frame {Frame} overBudget {Over} resident {Resident:.1f} MB pending {Pending:.1f} MB "
			u8"inFlight {InFlight:.1f} MB / in {In} drop {Drop} restore {Restore} flips {Flips} / cap {Cap:.0f} MB limited {Limited}",
			_device.FrameCount(), _overBudgetLastFrame ? 1 : 0, static_cast<double>(stats.residentBytes) / 1048576.0,
			static_cast<double>(pendingBytes) / 1048576.0, static_cast<double>(inFlightBytes) / 1048576.0,
			_mipsStreamedInLastFrame, _mipsDroppedLastFrame, _mipsRestoredLastFrame, _flipsLastFrame,
			static_cast<double>(_effectivePoolCapLastFrame) / 1048576.0, _budgetLimitedLastFrame);
	}

	bool TextureStreamer::TryRestorePending(Entry& entry, const uint8_t mip)
	{
		ZEN_ASSERT(mip + 1u == entry.residentTop);
		const auto it{ std::find_if(_pendingReleases.begin(), _pendingReleases.end(), [&](const PendingRelease& pending)
			{
				return pending.texture == entry.texture && !pending.tail && pending.mip == mip && !pending.hasCopySync;
			}) };
		if (it == _pendingReleases.end())
		{
			return false;
		}
		entry.mipTiles[mip] = it->tiles;
		entry.residentTop = mip;
		_pendingReleases.erase(it);
		SetMinMip(entry.srvIndex, static_cast<uint8_t>(mip | kMinMipStreamedFlag));
		++_mipsRestoredLastFrame;
		NoteMipChange(entry, /*up*/ true);
		return true;
	}

	TextureStreamer::StreamInResult TextureStreamer::StreamIn(Entry& entry, const uint8_t mip, std::vector<CopyItem>& copies)
	{
		ZEN_ASSERT(mip + 1u == entry.residentTop && mip < FirstPackedMip(entry) && entry.inFlightMip == 0xFF);
		// ピクセル: mipSource があればディスクから(非同期。まだなら読み込みを始めて次のフレームへ)、無ければ CPU の全 mip。
		Span<const std::byte> data{};
		if (entry.mipSource)
		{
			switch (entry.mipSource->TryAcquireMip(mip, data))
			{
			case MipAcquireResult::Ready:
				break;
			case MipAcquireResult::Pending:
				return StreamInResult::Waiting;
			case MipAcquireResult::Failed:
				return StreamInResult::ReadFailed;
			}
			if (data.size() != entry.mipBytes[mip])
			{
				entry.mipSource->ReleaseMip(mip);
				return StreamInResult::ReadFailed; // 読み出しの大きさが cooked の規約と違う(壊れたファイル)。この mip は使わない
			}
		}
		else
		{
			data = Span<const std::byte>{ entry.pixels.data() + entry.mipOffsets[mip], entry.mipBytes[mip] };
		}
		const TileAllocation tiles{ AllocateTiles(entry.tiling.MipTileCount(mip)) };
		if (!tiles.IsValid())
		{
			if (entry.mipSource)
			{
				entry.mipSource->ReleaseMip(mip);
			}
			return StreamInResult::OutOfTiles;
		}
		// 同じ mip の追い出し待ちが残っていれば、呼び出し側が先に TryRestorePending で戻している(ここで新しいタイルへ
		// 再マップすると、古い表で読みうる実行中の描画とマップの差し替えが競合する)。
		ZEN_ASSERT(std::none_of(_pendingReleases.begin(), _pendingReleases.end(), [&](const PendingRelease& pending)
			{
				return pending.texture == entry.texture && !pending.tail && pending.mip == mip;
			}));
		// マップ(コピーキュー)→ コピー(同じキューで後に積む)。表はまだ下げない(読まれない mip への書き込み)。
		MapTiles(entry.texture, mip, /*tail*/ false, tiles);
		copies.push_back(CopyItem{ .texture = entry.texture, .mip = mip, .data = data });
		entry.acquiredMip = entry.mipSource ? mip : static_cast<uint8_t>(0xFF);
		entry.inFlightMip = mip;
		entry.inFlightTiles = tiles;
		++_mipsStreamedInLastFrame;
		return StreamInResult::Started;
	}

	void TextureStreamer::PublishCompleted()
	{
		for (auto& [srv, entry] : _entries)
		{
			if (entry.tailInFlight && entry.tailSync.IsValid() && _device.IsSyncPointReached(entry.tailSync))
			{
				// mip tail を書き終えた = 表示できる(描画キューはこのコピーの後に並ぶ)。
				_device.GetQueue(rhi::CommandQueueType::Graphics).WaitGpu(entry.tailSync);
				entry.tailInFlight = false;
				entry.tailReady = true;
				SetMinMip(entry.srvIndex, static_cast<uint8_t>(entry.residentTop | kMinMipStreamedFlag));
				_displayChanges.push_back(srv);
			}
			if (entry.inFlightMip == 0xFF || !entry.inFlightSync.IsValid() || !_device.IsSyncPointReached(entry.inFlightSync))
			{
				continue;
			}
			const uint8_t mip{ entry.inFlightMip };
			const TileAllocation tiles{ entry.inFlightTiles };
			entry.inFlightMip = 0xFF;
			entry.inFlightTiles = TileAllocation{};
			if (mip + 1u != entry.residentTop)
			{
				// 転送中に常駐側が落とされた(予算超過等)= 連続しない mip は使わない。マップごと返す。
				_pendingReleases.push_back(PendingRelease{ .texture = entry.texture, .mip = mip, .tiles = tiles,
					.frame = _device.FrameCount() });
				continue;
			}
			// 完了済みの待ちは GPU 上で即座に通るが、描画キューがこのコピーの後に並ぶことを明示する(キュー間の可視化)。
			_device.GetQueue(rhi::CommandQueueType::Graphics).WaitGpu(entry.inFlightSync);
			entry.mipTiles[mip] = tiles;
			entry.residentTop = mip;
			SetMinMip(entry.srvIndex, static_cast<uint8_t>(mip | kMinMipStreamedFlag));
			NoteMipChange(entry, /*up*/ true);
		}
	}

	rhi::SyncPoint TextureStreamer::SubmitCopies(const Span<const CopyItem> copies)
	{
		if (copies.empty())
		{
			return rhi::SyncPoint{};
		}
		// ステージング 1 本に全 mip を並べる(D3D12 のテクスチャ配置 512 B 整列・行ピッチは GetTextureUploadLayout)。
		constexpr uint64_t kPlacementAlignment{ 512 };
		std::vector<uint64_t> offsets(copies.size());
		uint64_t total{ 0 };
		for (size_t index{ 0 }; index < copies.size(); ++index)
		{
			total = (total + kPlacementAlignment - 1) & ~(kPlacementAlignment - 1);
			offsets[index] = total;
			total += _device.GetTextureUploadLayout(copies[index].texture, copies[index].mip).totalBytes;
		}
		const rhi::BufferHandle staging{ _device.CreateBuffer(rhi::BufferDesc{ .sizeInBytes = total,
			.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"TextureStreamingStaging" }) };
		ZEN_ASSERT(staging.IsValid());
		std::byte* const mapped{ static_cast<std::byte*>(_device.GetMappedAddress(staging)) };

		rhi::CommandContext* const context{ _device.AcquireContext(rhi::CommandQueueType::Copy) };
		for (size_t index{ 0 }; index < copies.size(); ++index)
		{
			const CopyItem& item{ copies[index] };
			const rhi::TextureUploadLayout layout{ _device.GetTextureUploadLayout(item.texture, item.mip) };
			ZEN_ASSERT(item.data.size() == static_cast<size_t>(layout.rowSizeInBytes) * layout.numRows);
			for (uint32_t row{ 0 }; row < layout.numRows; ++row)
			{
				std::memcpy(mapped + offsets[index] + static_cast<uint64_t>(row) * layout.rowPitchInBytes,
					item.data.data() + static_cast<size_t>(row) * layout.rowSizeInBytes, layout.rowSizeInBytes);
			}
			// 予約テクスチャは COMMON 固定(同時アクセス)= レイアウト遷移なしでコピーキューから書ける。
			context->CopyBufferToTexture(item.texture, item.mip, 0, staging, offsets[index]);
		}
		rhi::CommandContext* contexts[]{ context };
		const rhi::SyncPoint copied{ _device.GetQueue(rhi::CommandQueueType::Copy).Submit(contexts) };
		_device.DestroyBuffer(staging); // 遅延解放(コピーキューのフェンス完了まで生きる)
		return copied;
	}

	void TextureStreamer::DropFinestMip(Entry& entry)
	{
		const uint8_t mip{ entry.residentTop };
		if (mip >= FirstPackedMip(entry) || !entry.mipTiles[mip].IsValid())
		{
			return;
		}
		// 先に表を上げる(以後のフレームはこの mip を読まない)→ そのフレームが GPU で終わってからアンマップ。
		entry.residentTop = static_cast<uint8_t>(mip + 1);
		SetMinMip(entry.srvIndex, static_cast<uint8_t>(entry.residentTop | kMinMipStreamedFlag));
		_pendingReleases.push_back(PendingRelease{ .texture = entry.texture, .mip = mip, .tiles = entry.mipTiles[mip],
			.frame = _device.FrameCount() });
		entry.mipTiles[mip] = TileAllocation{};
		++_mipsDroppedLastFrame;
		NoteMipChange(entry, /*up*/ false);
	}

	void TextureStreamer::ProcessPendingReleases(const bool force)
	{
		// フレーム F で表を上げた mip は、F 以前のフレーム(古い表で読みうる)が全て GPU で終わってから外す。
		// BeginFrame(N) は N - MaxFramesInFlight の完了を待つので、F + MaxFramesInFlight + 1 以降なら確実
		// (別キュー = 非同期コンピュートの読み出しも含めて)。
		const uint64_t now{ _device.FrameCount() };
		std::erase_if(_pendingReleases, [&](const PendingRelease& pending)
			{
				if (!force && now < pending.frame + rhi::MaxFramesInFlight + 1)
				{
					return false;
				}
				if (pending.hasCopySync && !force && !_device.IsSyncPointReached(pending.copySync))
				{
					return false; // コピーキューがまだこのタイルへ書いているかもしれない
				}
				if (pending.texture.IsValid())
				{
					// 読みうる描画フレームは終わっている(上の条件)。マップ更新はマップと同じコピーキューで順序を保つ。
					const rhi::ReservedTileMapping unmap{ .mip = pending.mip, .packedMipTail = pending.tail };
					_device.UpdateReservedTextureMappings(rhi::CommandQueueType::Copy, pending.texture,
						Span<const rhi::ReservedTileMapping>{ &unmap, 1 });
				}
				FreeTiles(pending.tiles);
				return true;
			});

		// 使われなくなったタイルヒープを返す(空のまま一定フレーム)。
		for (TileHeap& heap : _heaps)
		{
			if (!heap.heap.IsValid())
			{
				continue;
			}
			heap.idleFrames = heap.usedTiles == 0 ? heap.idleFrames + 1 : 0;
			if (heap.idleFrames >= kIdleHeapReleaseFrames)
			{
				_device.DestroyHeap(heap.heap);
				heap = TileHeap{};
			}
		}
	}

	//----------------------------------------------------------------------
	// タイルヒープ
	//----------------------------------------------------------------------

	TextureStreamer::TileAllocation TextureStreamer::AllocateTiles(const uint32_t count)
	{
		ZEN_EXPECTS(count > 0);
		TileAllocation allocation{};

		// 1) 既存ヒープの連続範囲(断片化させない・マップ 1 件で済む)。
		if (const TileRange whole{ AllocateRange(count, /*allowNewHeap*/ false) }; whole.IsValid())
		{
			allocation.ranges[allocation.rangeCount++] = whole;
			return allocation;
		}

		// 2) 空きの断片を大きい順に埋める(確保済みで使っていない端数を減らす)。最後の 1 枠は新しいヒープ用に残す。
		uint32_t remaining{ count };
		while (remaining > 0 && allocation.rangeCount + 1u < kMaxRangesPerMip)
		{
			uint16_t bestHeap{ kInvalidHeap };
			uint32_t bestFree{ 0 };
			for (uint16_t index{ 0 }; index < _heaps.size(); ++index)
			{
				const TileHeap& heap{ _heaps[index] };
				if (!heap.heap.IsValid() || heap.usedTiles == heap.tileCount)
				{
					continue;
				}
				const uint32_t largest{ heap.allocator->storageReport().largestFreeRegion };
				if (largest > bestFree)
				{
					bestFree = largest;
					bestHeap = index;
				}
			}
			if (bestHeap == kInvalidHeap || bestFree == 0)
			{
				break;
			}
			const uint32_t take{ (std::min)(remaining, bestFree) };
			TileHeap& heap{ _heaps[bestHeap] };
			const OffsetAllocator::Allocation piece{ heap.allocator->allocate(take) };
			if (piece.offset == OffsetAllocator::Allocation::NO_SPACE)
			{
				break;
			}
			heap.usedTiles += take;
			allocation.ranges[allocation.rangeCount++] = TileRange{ .heapIndex = bestHeap, .offset = piece.offset,
				.metadata = piece.metadata, .count = take };
			remaining -= take;
		}

		// 3) 足りない分は新しいヒープ(kTilesPerHeap。それより大きい残りは専用の大きさ)。
		if (remaining > 0)
		{
			const TileRange rest{ AllocateRange(remaining, /*allowNewHeap*/ true) };
			if (!rest.IsValid())
			{
				FreeTiles(allocation);
				return TileAllocation{};
			}
			allocation.ranges[allocation.rangeCount++] = rest;
		}
		return allocation;
	}

	uint32_t TextureStreamer::TileHeapSizeFor(const uint32_t tileCount) noexcept
	{
		// OffsetAllocator のビン = 隠れた 1 bit + 仮数 3 bit。8 未満はそのまま、それ以上は上位 4 bit を残して切り上げる
		// (allocate が使う uintToFloatRoundUp → floatToUint と同じ値)。
		uint32_t rounded{ tileCount };
		if (tileCount >= 8)
		{
			const uint32_t highestBit{ 31u - static_cast<uint32_t>(std::countl_zero(tileCount)) };
			const uint32_t lowMask{ (1u << (highestBit - 3u)) - 1u };
			rounded = (tileCount + lowMask) & ~lowMask;
		}
		return (std::max)(kTilesPerHeap, rounded);
	}

	TextureStreamer::TileRange TextureStreamer::AllocateRange(const uint32_t count, const bool allowNewHeap)
	{
		for (uint16_t index{ 0 }; index < _heaps.size(); ++index)
		{
			TileHeap& heap{ _heaps[index] };
			if (!heap.heap.IsValid() || heap.tileCount - heap.usedTiles < count)
			{
				continue;
			}
			const OffsetAllocator::Allocation allocation{ heap.allocator->allocate(count) };
			if (allocation.offset == OffsetAllocator::Allocation::NO_SPACE)
			{
				continue;
			}
			heap.usedTiles += count;
			return TileRange{ .heapIndex = index, .offset = allocation.offset, .metadata = allocation.metadata, .count = count };
		}
		if (!allowNewHeap)
		{
			return TileRange{};
		}

		// 新しいヒープ(空いたスロットは再利用する)。
		const uint32_t tileCount{ TileHeapSizeFor(count) };
		const rhi::HeapHandle handle{ _device.CreateTileHeap(static_cast<uint64_t>(tileCount) * rhi::ReservedTileSizeInBytes,
			u8"TextureStreamingTiles") };
		if (!handle.IsValid())
		{
			return TileRange{};
		}
		const auto freeSlot{ std::find_if(_heaps.begin(), _heaps.end(), [](const TileHeap& heap) { return !heap.heap.IsValid(); }) };
		const uint16_t index{ static_cast<uint16_t>(freeSlot != _heaps.end() ? freeSlot - _heaps.begin() : _heaps.size()) };
		if (freeSlot == _heaps.end())
		{
			_heaps.emplace_back();
		}
		TileHeap& heap{ _heaps[index] };
		heap.heap = handle;
		heap.tileCount = tileCount;
		heap.usedTiles = 0;
		heap.idleFrames = 0;
		heap.allocator = std::make_unique<OffsetAllocator::Allocator>(tileCount, 1024);
		const OffsetAllocator::Allocation allocation{ heap.allocator->allocate(count) };
		ZEN_ASSERT(allocation.offset != OffsetAllocator::Allocation::NO_SPACE);
		heap.usedTiles = count;
		return TileRange{ .heapIndex = index, .offset = allocation.offset, .metadata = allocation.metadata, .count = count };
	}

	void TextureStreamer::FreeTiles(const TileAllocation& allocation)
	{
		for (uint8_t index{ 0 }; index < allocation.rangeCount; ++index)
		{
			FreeRange(allocation.ranges[index]);
		}
	}

	void TextureStreamer::FreeRange(const TileRange& range)
	{
		if (!range.IsValid())
		{
			return;
		}
		TileHeap& heap{ _heaps[range.heapIndex] };
		ZEN_ASSERT(heap.heap.IsValid() && heap.usedTiles >= range.count);
		heap.allocator->free(OffsetAllocator::Allocation{ .offset = range.offset, .metadata = range.metadata });
		heap.usedTiles -= range.count;
	}

	void TextureStreamer::MapTiles(const rhi::TextureHandle texture, const uint8_t mip, const bool tail, const TileAllocation& allocation)
	{
		rhi::ReservedTileMapping mappings[kMaxRangesPerMip]{};
		uint32_t firstTile{ 0 };
		for (uint8_t index{ 0 }; index < allocation.rangeCount; ++index)
		{
			const TileRange& range{ allocation.ranges[index] };
			mappings[index] = rhi::ReservedTileMapping{ .mip = mip, .packedMipTail = tail, .heap = _heaps[range.heapIndex].heap,
				.heapTileOffset = range.offset, .firstTile = firstTile, .tileCount = range.count };
			firstTile += range.count;
		}
		// マップ更新はコピーキュー(続くコピーと同じキューで順序が保たれる。描画キューのクリティカルパスの外)。
		_device.UpdateReservedTextureMappings(rhi::CommandQueueType::Copy, texture,
			Span<const rhi::ReservedTileMapping>{ mappings, allocation.rangeCount });
	}

	//----------------------------------------------------------------------
	// 常駐下限 mip 表
	//----------------------------------------------------------------------

	namespace
	{
		std::atomic<uint64_t> GMinMipChangeSerial{ 0 };
	}

	uint64_t TextureStreamer::MinMipChangeSerial() noexcept
	{
		return GMinMipChangeSerial.load(std::memory_order_relaxed);
	}

	void TextureStreamer::SetMinMip(const uint32_t srvIndex, const uint8_t mip)
	{
		if (srvIndex >= _minMipTable.size() || _minMipTable[srvIndex] == mip)
		{
			return;
		}
		GMinMipChangeSerial.fetch_add(1, std::memory_order_relaxed);
		_minMipTable[srvIndex] = mip;
		_dirtyBegin = (std::min)(_dirtyBegin, srvIndex);
		_dirtyEnd = (std::max)(_dirtyEnd, srvIndex + 1);
	}

	void TextureStreamer::SetTableByte(const uint32_t index, const uint8_t value)
	{
		if (index >= _minMipTable.size() || _minMipTable[index] == value)
		{
			return;
		}
		_minMipTable[index] = value;
		_dirtyBegin = (std::min)(_dirtyBegin, index);
		_dirtyEnd = (std::max)(_dirtyEnd, index + 1);
	}

	void TextureStreamer::FlushMinMipTable()
	{
		if (_dirtyBegin >= _dirtyEnd)
		{
			return;
		}
		// シェーダは 4 バイト単位で読むので 4 バイト境界にそろえて書く。
		const uint32_t begin{ _dirtyBegin & ~3u };
		const uint32_t end{ (std::min)((_dirtyEnd + 3u) & ~3u, static_cast<uint32_t>(_minMipTable.size())) };
		_uploads.UploadBuffer(_minMipBuffer, begin,
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(_minMipTable.data() + begin), end - begin });
		_dirtyBegin = 0xFFFFFFFFu;
		_dirtyEnd = 0;
	}

	//----------------------------------------------------------------------
	// 統計
	//----------------------------------------------------------------------

	TextureStreamer::Stats TextureStreamer::GetStats() const noexcept
	{
		Stats stats{};
		for (const auto& [srv, entry] : _entries)
		{
			++stats.streamedTextures;
			stats.requestedTextures += entry.requiredTop != 0xFF ? 1u : 0u;
			for (uint32_t mip{ 0 }; mip < rhi::MaxReservedTextureMips; ++mip)
			{
				stats.residentBytes += static_cast<uint64_t>(entry.mipTiles[mip].TileCount()) * rhi::ReservedTileSizeInBytes;
			}
			stats.residentBytes += static_cast<uint64_t>(entry.tailTiles.TileCount()) * rhi::ReservedTileSizeInBytes;
			stats.residentBytes += static_cast<uint64_t>(entry.inFlightTiles.TileCount()) * rhi::ReservedTileSizeInBytes;
		}
		for (const TileHeap& heap : _heaps)
		{
			if (heap.heap.IsValid())
			{
				stats.tileHeapBytes += static_cast<uint64_t>(heap.tileCount) * rhi::ReservedTileSizeInBytes;
				++stats.tileHeapCount;
			}
		}
		stats.mipsStreamedInLastFrame = _mipsStreamedInLastFrame;
		stats.mipsDroppedLastFrame = _mipsDroppedLastFrame;
		stats.pendingReleases = static_cast<uint32_t>(_pendingReleases.size());
		stats.residencyRequests = static_cast<uint32_t>(_residency.size());
		for (const auto& [srv, entry] : _entries)
		{
			stats.pendingTails += (!entry.tailReady && !entry.tailFailed) ? 1u : 0u;
			// 目標より細かく常駐している分: キャッシュとして残す設定なら「落ち着いている」(待っても落ちない)。残さない設定なら追い出し待ち。
			const bool hasTarget{ entry.tailReady && entry.targetTop != 0xFF };
			const bool finerThanTarget{ hasTarget && entry.residentTop < entry.targetTop };
			stats.unsettledTextures += (hasTarget && (entry.residentTop > entry.targetTop || (finerThanTarget && !_keepCachedLastFrame))) ? 1u : 0u;
			if (finerThanTarget)
			{
				const uint8_t end{ (std::min)(entry.targetTop, FirstPackedMip(entry)) };
				for (uint32_t mip{ entry.residentTop }; mip < end; ++mip)
				{
					stats.cachedBytes += static_cast<uint64_t>(entry.mipTiles[mip].TileCount()) * rhi::ReservedTileSizeInBytes;
				}
			}
			stats.inFlightMips += entry.inFlightMip != 0xFF ? 1u : 0u;
		}
		stats.committedBytes = _committedBytes;
		stats.enabled = IsEnabled();
		stats.poolLimitBytes = static_cast<uint64_t>((std::max)(GCVarStreamingPoolSizeMB.Get(), 0.0f) * 1024.0f * 1024.0f);
		stats.forceTopMip = GCVarStreamingForceTopMip.Get();
		stats.budgetLimitedTextures = _budgetLimitedLastFrame;
		stats.budgetShortfallBytes = _budgetShortfallLastFrame;
		stats.keepCachedMips = _keepCachedLastFrame;
		stats.effectivePoolLimitBytes = _effectivePoolCapLastFrame;
		return stats;
	}

	std::vector<TextureStreamer::TextureInfo> TextureStreamer::CollectTextureInfos() const
	{
		std::vector<TextureInfo> infos{};
		infos.reserve(_entries.size());
		for (const auto& [srv, entry] : _entries)
		{
			TextureInfo info{};
			info.name = entry.name;
			info.srvIndex = entry.srvIndex;
			info.width = entry.width;
			info.height = entry.height;
			info.format = entry.format;
			info.mipCount = entry.mipCount;
			info.tailMip = FirstPackedMip(entry);
			info.residentMip = entry.residentTop;
			info.wantedMip = entry.wantedTop;
			info.assetId = entry.assetId;
			info.targetMip = entry.targetTop != 0xFF ? entry.targetTop : entry.residentTop;
			info.requiredMip = entry.requiredTop;
			if (const auto requester{ _requestersLastFrame.find(entry.srvIndex) }; requester != _requestersLastFrame.end())
			{
				info.requester = requester->second;
			}
			// 「top まで常駐」の量 = mip tail + top から mip tail の手前まで(RequiredBytes は top が 0xFF・mip tail 以上なら 0)。
			const uint64_t tailBytes{ static_cast<uint64_t>(entry.tiling.packedTileCount) * rhi::ReservedTileSizeInBytes };
			info.wantedBytes = tailBytes + RequiredBytes(entry, entry.wantedTop);
			info.targetBytes = tailBytes + RequiredBytes(entry, info.targetMip);
			// GetStats の residentBytes と同じ数え方(足すと一致する)。
			uint64_t fullTiles{ entry.tiling.packedTileCount };
			uint64_t residentTiles{ static_cast<uint64_t>(entry.tailTiles.TileCount()) + entry.inFlightTiles.TileCount() };
			for (uint32_t mip{ 0 }; mip < rhi::MaxReservedTextureMips; ++mip)
			{
				fullTiles += entry.tiling.MipTileCount(mip);
				residentTiles += entry.mipTiles[mip].TileCount();
			}
			info.fullBytes = fullTiles * rhi::ReservedTileSizeInBytes;
			info.residentBytes = residentTiles * rhi::ReservedTileSizeInBytes;
			infos.push_back(std::move(info));
		}
		std::sort(infos.begin(), infos.end(), [](const TextureInfo& a, const TextureInfo& b)
			{
				return a.residentBytes != b.residentBytes ? a.residentBytes > b.residentBytes : a.srvIndex < b.srvIndex;
			});
		return infos;
	}

	TextureStreamer::TextureState TextureStreamer::GetTextureState(const uint32_t srvIndex) const noexcept
	{
		const auto it{ _entries.find(srvIndex) };
		if (it == _entries.end())
		{
			return {};
		}
		const Entry& entry{ it->second };
		return TextureState{ .residentTopMip = entry.residentTop, .wantedTopMip = entry.wantedTop,
			.firstPackedMip = FirstPackedMip(entry), .mipCount = entry.mipCount };
	}
}
