#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnRenderer/GpuUploadArray.h>
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	class Bc6hCompressPass;
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* プローブ 1 個の記述(binder が component + transform から充填する純データ)。
	* shape は ReflectionProbeShape の生値(0=Sphere 1=Box。Renderer は Engine の enum を知らない)。
	*/
	struct ReflectionProbeDesc final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity }; // Box の向き(Sphere は不使用)
		Vector3f boxHalfExtents{ 5.0f, 5.0f, 5.0f };
		Vector3f captureOffset{ 0.0f, 0.0f, 0.0f };  // キャプチャ点のローカルオフセット(影響中心は position のまま)
		float influenceRadius{ 5.0f };
		float transitionDistance{ 1.0f };
		float brightness{ 1.0f };                    // 映り込みの明度係数
		uint8_t shape{ 0 };                          // 0=Sphere 1=Box
	};

	/**
	* GPU プローブレコード(96B。ライティングが raw バッファで読む。レイアウトはシェーダ
	* LoadReflectionProbe と一致必須)。basis* は Box のワールド→ローカル基底(行=右/上/前)。
	* shapeAndMips = shape(下位 8bit)| prefiltered mip 数 << 8(解像度可変 = mip 数もプローブ毎)。
	*/
	struct GpuReflectionProbe final
	{
		float position[3];
		float invTransition;      // 1 / max(transitionDistance, 1cm)
		float boxHalfExtents[3];
		uint32_t shapeAndMips;
		float basisRight[3];
		float influenceRadius;
		float basisUp[3];
		uint32_t prefilteredCubeSrv; // per-probe BC6H キューブ
		float basisForward[3];
		uint32_t shSrv;              // per-probe SH9(float4×9 raw)
		float captureOffsetWorld[3]; // キャプチャ点 - position(ワールド。パララックスの視点補正)
		float brightness;
	};
	static_assert(sizeof(GpuReflectionProbe) == 96);

	/** プローブ 1 個の保持レコード(per-probe の永続 GPU リソース込み)。 */
	struct ReflectionProbeEntry final
	{
		ReflectionProbeDesc desc{};
		rhi::TextureHandle prefilteredCubemapBc6h{}; // BC6H UF16(ライティングが読む正本)
		uint32_t prefilteredSrv{ 0xFFFFFFFFu };
		rhi::BufferHandle irradianceSh{};            // SH9(float4×9)
		uint32_t shSrv{ 0xFFFFFFFFu };
		bool captured{ false };       // 一度でも焼けた(1 フレーム遅延で ready に昇格)
		bool ready{ false };          // ライティングが読んでよい(GPU リストに載る)
		bool capturePending{ false }; // キャプチャ FIFO に積まれている(二重登録防止)
	};

	using ReflectionProbeHandle = dod::slot_map_key64<ReflectionProbeEntry>;

	/**
	* ReflectionProbe(ローカル反射プローブ)の feature。**複数プローブ**(最大 kMaxProbes)を
	* ライトと同型の Acquire/Update/Release ハンドル API で保持し、ready なプローブの GPU レコード配列
	* (bindless SRV・**影響サイズ降順**)をライティングへ供給する。ライティングは配列順のペインターズ
	* 合成(後勝ち=ネストした小プローブが優先)で、範囲外はスカイ IBL へフェードする。
	*
	* キャプチャは FIFO で 1 フレーム 1 個(6 面レンダリングのミニパイプラインは RenderPipeline 側の責務)。
	* per-probe の永続リソースは BC6H キューブ + SH のみ(キャプチャ中間のソースキューブ/RGBA16F
	* prefilter スクラッチは全プローブ共有 = 直列キャプチャなので 1 セットで足りる)。
	* ready は SkyLightFeature と同じ 1 フレーム遅延(import 終端遷移がグラフ末尾のため)。
	*/
	class ZNRENDERER_API ReflectionProbeFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"ReflectionProbeFeature" };

		// 既定解像度(r.ReflectionProbe.Resolution で可変。mip 数 = log2(解像度)-1 = 末端 mip 4px 固定
		// = BC6H の 4×4 ブロック粒度にちょうど収まる)。mip 数はプローブレコードに載る(スカイと独立)。
		static constexpr uint32_t kDefaultCubemapSize{ 128 };
		static constexpr uint32_t kMaxProbes{ 128 };

		ReflectionProbeFeature(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~ReflectionProbeFeature();

		ReflectionProbeFeature(const ReflectionProbeFeature&) = delete;
		ReflectionProbeFeature& operator=(const ReflectionProbeFeature&) = delete;

		/**
		* プローブを登録し、per-probe リソースを確保してキャプチャ要求を積む。
		* kMaxProbes 超過は無効ハンドル(警告ログ。以後の Update/Release は no-op = 呼び出し側は分岐不要)。
		*/
		[[nodiscard]] ReflectionProbeHandle AcquireProbe(const ReflectionProbeDesc& desc);

		/** 記述を更新する。requestCapture = 位置が変わった等で焼き直しが必要なとき true。 */
		void UpdateProbe(ReflectionProbeHandle handle, const ReflectionProbeDesc& desc, bool requestCapture);

		/** プローブを外す(per-probe リソースも破棄)。無効ハンドルは no-op(冪等)。 */
		void ReleaseProbe(ReflectionProbeHandle handle);

		/**
		* 毎フレーム先頭に呼ぶ: 解像度 CVar の反映(変更時は全リソース再生成+全プローブ再キャプチャ)+
		* captured → ready の 1 フレーム遅延ラッチ + ready プローブの GPU レコード配列(サイズ降順)を
		* 再構築して upload する。影響範囲の可視化は WorldDebugVisualizer(Engine)の責務。
		*
		* frameIndex = device のフレーム番号(view ローカルの番号は viewport ごとに進むので使わないこと)。
		* 同じフレームで 2 回目以降の呼び出しは no-op = 4 分割やプレビューで view が増えても
		* レコード再構築と upload は 1 回で済む(内容は view 非依存)。
		*/
		void UpdateReady(uint64_t frameIndex);

		/**
		* キャプチャ FIFO の先頭を取り出す(1 フレーム 1 個)。返り値 false = 要求なし、または
		* このフレームで既に 1 個開始済み(**1 フレーム 1 個は view ではなくフレームの制約**。
		* view ごとに呼ぶと viewport の枚数だけ FIFO が進んでしまう)。frameIndex は device のフレーム番号。
		* RenderPipeline が true のとき 6 面キャプチャ → FinishCapture(handle) を実行する。
		*/
		[[nodiscard]] bool TryBeginPendingCapture(uint64_t frameIndex, ReflectionProbeHandle& outHandle, Vector3f& outPosition);

		/**
		* このフレームの TryBeginPendingCapture がキャプチャを開始するか(FIFO を進めない照会)。キャプチャは主ビューのカスケード影を
		* 借りる(EnvironmentNode)ので、キャプチャするフレームは影の受光面カリング(主ビューの受光面だけで間引く)を止めるのに使う
		* (Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。
		*/
		[[nodiscard]] bool WillBeginCapture(uint64_t frameIndex) const;

		/** キャプチャ開始: 共有ソースキューブを import して書き込み先ハンドルを返す。 */
		[[nodiscard]] RGTextureHandle BeginCapture(RenderGraph& graph);

		/**
		* 面 1 枚の書き込みパスを積む(lit HDR + 深度 → キューブ面。遠平面はスカイキューブで補完)。
		*/
		[[nodiscard]] RGTextureHandle AddFaceCopyPass(RenderGraph& graph, uint32_t faceIndex,
			RGTextureHandle litColor, RGTextureHandle depth, uint32_t skyCubeSrv, RGTextureHandle sourceCube);

		/**
		* 全面書き込み後に呼ぶ: SH9 + GGX プリフィルタ + BC6H 圧縮を handle のプローブへ焼くパス群を積む。
		*/
		void FinishCapture(RenderGraph& graph, RGTextureHandle sourceCube, ReflectionProbeHandle handle);

		/** ライティングが pull する GPU 面(ready プローブのレコード配列 SRV と件数)。 */
		[[nodiscard]] uint32_t ProbeBufferSrv() const noexcept { return _gpu.Srv(); }
		[[nodiscard]] uint32_t ProbeCount() const noexcept { return _gpu.Count(); }

		/** ready なプローブが 1 個でもあるか(EnvBRDF LUT 要求などのゲート)。 */
		[[nodiscard]] bool AnyReady() const noexcept { return _gpu.Count() > 0; }

		/** 現在のキャプチャ解像度 / prefiltered mip 数(r.ReflectionProbe.Resolution 反映後)。 */
		[[nodiscard]] uint32_t CubemapSize() const noexcept { return _cubemapSize; }
		[[nodiscard]] uint32_t PrefilteredMipCount() const noexcept { return _prefilteredMipCount; }

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		/** requestCapture = キャプチャ点が動いた(焼き直す。作る時は見ない = 必ず焼く)。 */
		void SetProbe(ReflectionProbeObjectId id, const ReflectionProbeDesc& desc, bool requestCapture);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveProbe(ReflectionProbeObjectId id);
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<ReflectionProbeObjectId, ReflectionProbeHandle> _sceneObjects{};
		void DestroyEntryResources(ReflectionProbeEntry& entry);
		void CreateEntryResources(ReflectionProbeEntry& entry);
		void CreateSharedCaptureResources();
		void ApplyResolutionCVar(); // 変更検出 → 全リソース再生成 + 全プローブ再キャプチャ
		[[nodiscard]] GpuReflectionProbe BuildGpuRecord(const ReflectionProbeEntry& entry) const;

		rhi::Device& _device;
		uint32_t _cubemapSize{ kDefaultCubemapSize };
		uint32_t _prefilteredMipCount{ 6 };

		rhi::PipelineHandle _faceCopyPipeline{};
		rhi::PipelineHandle _irradianceShPipeline{};
		rhi::PipelineHandle _prefilterPipeline{};
		std::unique_ptr<Bc6hCompressPass> _bc6hCompress{};

		// キャプチャ中間(全プローブ共有。直列キャプチャなので 1 セット)。
		rhi::TextureHandle _sourceCubemap{};
		rhi::TextureHandle _prefilteredScratch{}; // RGBA16F(prefilter の UAV 先 = BC6H 圧縮の入力)
		rhi::DescriptorIndex _sourceCubemapSrv{ rhi::InvalidBindlessIndex };

		dod::slot_map<ReflectionProbeEntry> _probes{};
		std::vector<ReflectionProbeHandle> _captureQueue{}; // FIFO(1 フレーム 1 個ずつ消化)
		std::vector<GpuReflectionProbe> _packed{};          // ready のみ(GPU バッファと同順)
		// 「このフレームでは実施済み」の記録(0 = 未実施。frameIndex + 1 を入れて frame 0 と区別する)。
		uint64_t _readyUpdatedFrame{ 0 };
		uint64_t _captureStartedFrame{ 0 };
		TGpuUploadArray<GpuReflectionProbe> _gpu;
	};
}
