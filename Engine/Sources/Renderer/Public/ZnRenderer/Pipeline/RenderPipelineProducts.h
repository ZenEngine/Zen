#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderPipelineDeclaration.h>
#include <ZnRenderer/Pipeline/SceneTextures.h>
#include <ZnRenderCore/TypedSlotStore.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/StringId.h>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace zen
{
	class DirectionalLightFeature;
	class PointLightFeature;
	class SkyLightFeature;
	class SpotLightFeature;

	/**
	* 成果の**固定 slot 配置**(compile が全ノードの宣言から作る)= RenderCore の TypedSlotLayout に**生成相**を足したもの。
	* 成果ごとに arena 内の offset/size/align を持ち、同じ名前を別の型指紋で宣言したノードは compile が外す。
	* 実行時のストアはこの配置へ bind して arena を 1 回だけ確保する(フレームごとの per-product 確保は無い)。
	* 生成相は基底 Slot::tag に載せる(0 = 未設定 = GraphBuild、1 = ViewPrepare、2 = GraphBuild 明示)。
	*/
	class ZNRENDERER_API RenderPipelineProductLayout final : public TypedSlotLayout
	{
	public:
		/** 生成相を記録する(compile が producer の宣言から書く。ViewPrepare 記録済みを GraphBuild と宣言した producer は false)。 */
		bool SetPhase(StringId name, RenderProductPhase phase);
		/** 成果の生成相(未登録/未記録 = GraphBuild)。実行時の相逆行検出と診断に使う。 */
		[[nodiscard]] RenderProductPhase PhaseOf(StringId name) const noexcept;
	};

	/**
	* **型付き成果ストア**(ノード間の受け渡し。Unity SRP の ContextContainer / UE RDG の Blackboard に相当)。
	* 器は RenderCore の <see cref="TypedSlotStore"/>(配置 + 型指紋 + 存在)で、ここはそれを内包して
	* **パイプラインの宣言との突き合わせ**を足す(= Unity の ContextContainer に無い部分。だから Renderer にある)。
	* 成果は「タグ型」で識別する: `struct SceneColorProduct { static constexpr const char8_t* kName; using Type = ...; }`。
	*  - `Write<Tag>(value)`  : 生成/差し替え(SceneColor のように段階的に差し替わる成果は最新値だけを持つ)
	*  - `Read<Tag>()`        : 必須読み(不在は check 失敗。ノードが Requires を宣言していれば compile と実行時ゲートで保証される)
	*  - `TryRead<Tag>()`     : 任意読み(不在 = その機能 Off)
	*  - `TryMutable<Tag>()`  : 既存値の部分更新(不在 = null)
	*
	* **宣言の強制**: core が各ノードの呼び出し前に <see cref="BeginNode"/> でそのノードの宣言と実行中の相を渡す。宣言に無い
	* アクセス(Requires せず Read / Optional を Read / Produces・Modifies せず Write)と相の逆行(BuildGraph 生成の成果を
	* PrepareView で読む)は違反として 1 回ログし、<see cref="Violations"/> に数える(テストが 0 を確認する)。
	* 型指紋(サイズ)の不一致は check 失敗。ストアは実行(RenderPipelineExecution)ごとに 1 つ = view ごとに独立で並列構築できる。
	*/
	class ZNRENDERER_API RenderPipelineBlackboard final
	{
	public:
		RenderPipelineBlackboard();
		~RenderPipelineBlackboard();
		RenderPipelineBlackboard(const RenderPipelineBlackboard&) = delete;
		RenderPipelineBlackboard& operator=(const RenderPipelineBlackboard&) = delete;

		/** compile 済み配置へ bind する(arena を確保。配置が同じなら再確保しない)。 */
		void Bind(const RenderPipelineProductLayout& layout);
		/** 全成果を「未生成」に戻す(arena は保持)。 */
		void Clear() noexcept;
		/** これから実行するノードの宣言と相(null = 検査しない。core 以外は触らない)。 */
		void BeginNode(const RenderPipelineNodeDeclaration* declaration,
			const RenderProductPhase phase = RenderProductPhase::GraphBuild) noexcept
		{
			_current = declaration;
			_phase = phase;
		}
		/** 宣言違反の累計(bind 以降)。 */
		[[nodiscard]] uint32_t Violations() const noexcept { return _violations; }

		template<class Tag>
		[[nodiscard]] bool Has() const noexcept
		{
			return Has(Key<Tag>());
		}

		template<class Tag>
		[[nodiscard]] const typename Tag::Type& Read() const
		{
			const std::byte* bytes{ Resolve(Key<Tag>(), TypeInfo<Tag>(), RenderPipelineProductAccess::Read, /*requirePresent=*/true) };
			ZEN_CHECK(bytes != nullptr); // 未生成(producer より前に読んでいる / Requires 未宣言 / 配置に無い)
			return *reinterpret_cast<const typename Tag::Type*>(bytes);
		}

		template<class Tag>
		[[nodiscard]] const typename Tag::Type* TryRead() const noexcept
		{
			const std::byte* bytes{ Resolve(Key<Tag>(), TypeInfo<Tag>(), RenderPipelineProductAccess::TryRead, /*requirePresent=*/true) };
			return reinterpret_cast<const typename Tag::Type*>(bytes);
		}

		template<class Tag>
		[[nodiscard]] typename Tag::Type* TryMutable() noexcept
		{
			std::byte* bytes{ ResolveMutable(Key<Tag>(), TypeInfo<Tag>(), RenderPipelineProductAccess::Write, /*requirePresent=*/true) };
			return reinterpret_cast<typename Tag::Type*>(bytes);
		}

		template<class Tag>
		typename Tag::Type& Write(const typename Tag::Type& value)
		{
			static_assert(std::is_trivially_copyable_v<typename Tag::Type>, "成果はハンドル束(POD)のみ");
			std::byte* bytes{ ResolveMutable(Key<Tag>(), TypeInfo<Tag>(), RenderPipelineProductAccess::Write, /*requirePresent=*/false) };
			std::memcpy(bytes, &value, sizeof(value));
			return *reinterpret_cast<typename Tag::Type*>(bytes);
		}

		/** 名前(StringId)で存在確認(実行時ゲート用。型は見ない)。 */
		[[nodiscard]] bool Has(StringId name) const noexcept { return _store.Has(name); }

		/** タグの StringId(内部化は型ごとに 1 回)。 */
		template<class Tag>
		[[nodiscard]] static StringId Key() noexcept
		{
			return TypedSlotStore::Key<Tag>();
		}

		/** タグの型指紋(名前 + サイズ + 整列)。 */
		template<class Tag>
		[[nodiscard]] static RenderPipelineProductTypeInfo TypeInfo() noexcept
		{
			return TypedSlotStore::TypeInfo<Tag>();
		}

	private:
		/** 宣言と相を検査してから器へ。null = 不在(TryRead)or 配置に無い。 */
		[[nodiscard]] const std::byte* Resolve(StringId key, const RenderPipelineProductTypeInfo& info,
			RenderPipelineProductAccess access, bool requirePresent) const noexcept;
		/** 書き込み用(配置に無い成果は器が scratch へ落とす=捨てる。違反として数える)。 */
		[[nodiscard]] std::byte* ResolveMutable(StringId key, const RenderPipelineProductTypeInfo& info,
			RenderPipelineProductAccess access, bool requirePresent) noexcept;
		void ReportViolation(StringId key, RenderPipelineProductAccess access, const char8_t* why) const noexcept;

		TypedSlotStore _store{};                          // 器(RenderCore)
		const RenderPipelineProductLayout* _layout{ nullptr }; // 生成相を引くため(器は基底 TypedSlotLayout として同じものを持つ)
		const RenderPipelineNodeDeclaration* _current{ nullptr };
		RenderProductPhase _phase{ RenderProductPhase::GraphBuild };
		mutable std::vector<uint64_t> _reported{}; // (ノード id, 成果) の違反ログ 1 回化
		mutable uint32_t _violations{ 0 };
	};

	// ============================================================================================
	// 標準の成果タグ(公開面: RenderGraph ハンドル / SRV / feature ポインタだけ。パス私有型の成果は Renderer 内部
	// の InternalProducts.h)。拡張ノードは独自タグを同じ形で宣言してよい。
	// ============================================================================================

	/** 収集の成果: view の draw list(graph 寿命へコピー済み)と VisBuffer 経路の有効判定。 */
	struct DrawListsProduct final
	{
		static constexpr const char8_t* kName{ u8"DrawLists" };
		struct Type final
		{
			bool visBufferEnabled{ false };
			Span<const DrawPacket> gbuffer{};
			Span<const DrawPacket> shadow{};
			Span<const DrawPacket> shadowDistance{}; // Masked のみ(ポイントライト距離マップ用)
			Span<const DrawPacket> velocity{};
			Span<const DrawPacket> picking{};
			Span<const DrawPacket> selection{};
			Span<const DrawPacket> wireframe{};      // ViewMode::Wireframe のみ(他モードは空)
			Span<const DrawPacket> editorIcon{};     // エディタ開発アイコン(奥→手前ソート済み)
			Span<const DrawPacket> translucent{};    // 半透明 forward(遠→手前ソート済み)
			// DOF / モーションブラーの後に合成する半透明(TranslucentAfterDof リスト。遠→手前ソート済み。TranslucencyPass.md §10)
			Span<const DrawPacket> translucentAfterDof{};
			Span<const DrawPacket> water{};          // 水面 forward(Water リスト)
			// 影の受光面の印(r.Shadow.Meshlet.Occlusion 2 のときだけ。半透明・水面の洗い済み packet。ShadowReceiver リスト)
			Span<const DrawPacket> shadowReceiver{};
		};
	};

	/** 太陽方向の大気透過率(フレーム頭に CPU 積分。ライティング/フォグ/水の太陽項に掛ける)。 */
	struct SunTransmittanceProduct final
	{
		static constexpr const char8_t* kName{ u8"SunTransmittance" };
		struct Type final
		{
			Vector3f camera{ 1.0f, 1.0f, 1.0f }; // カメラ高度
			Vector3f sea{ 1.0f, 1.0f, 1.0f };    // 海面高度(海洋 forward 用)
		};
	};

	/** G-Buffer(3 枚 + 深度)と VisBuffer 経路の可視化用ハンドル。 */
	struct GBufferProduct final
	{
		static constexpr const char8_t* kName{ u8"GBuffer" };
		struct Type final
		{
			GBufferOutput textures{};
			bool fromVisBuffer{ false };
			RGTextureHandle visBufferTexture{}; // Meshlet 可視化(ViewMode::Meshlet)用。VisBuffer 経路でだけ有効
			RGBufferHandle overdrawBuffer{};    // Overdraw 可視化用。そのモードのときだけ計上
			RGTextureHandle phase1HzbTexture{}; // 二相化の相1 Hi-Z(hzb1)。Hi-Z 可視化の検証用
			uint32_t phase1HzbMips{ 0 };
		};
	};

	/** SSAO term(R8_Uint、255 = 遮蔽なし)。不在 = SSAO Off。 */
	struct SsaoProduct final
	{
		static constexpr const char8_t* kName{ u8"Ssao" };
		using Type = RGTextureHandle;
	};

	/** SSR term(rgb=放射輝度, a=信頼度)。不在 = SSR Off/履歴未確定。 */
	struct SsrProduct final
	{
		static constexpr const char8_t* kName{ u8"Ssr" };
		using Type = RGTextureHandle;
	};

	/**
	* 反射の層(r.Reflections.Mode 1〜4 の経路。ReflectionsNode)。SsrProduct と同じ契約(rgb = プリフィルタ済み放射輝度、
	* a = 信頼度)。ライティングはこちらを SsrProduct より優先して読む(同じフレームに両方は作られない)。
	*/
	struct ReflectionsProduct final
	{
		static constexpr const char8_t* kName{ u8"Reflections" };
		using Type = RGTextureHandle;
	};

	/** ライト/IBL 入力(scene の feature から解決した SRV/件数/ready)。 */
	struct LightInputsProduct final
	{
		static constexpr const char8_t* kName{ u8"LightInputs" };
		struct Type final
		{
			const PointLightFeature* pointLights{ nullptr };
			const SpotLightFeature* spotLights{ nullptr };
			const DirectionalLightFeature* directionalLights{ nullptr };
			const SkyLightFeature* skyLight{ nullptr };
			bool skyLightReady{ false };
			bool probeReady{ false };                                // ready なローカルプローブが 1 個以上ある
			uint32_t skyOnlyShSrv{ rhi::InvalidBindlessIndex };      // プローブ非依存の純スカイ SH
			uint32_t skyIrradianceShSrv{ rhi::InvalidBindlessIndex };
			uint32_t prefilteredEnvSrv{ rhi::InvalidBindlessIndex };
			uint32_t envBrdfLutSrv{ rhi::InvalidBindlessIndex };
			uint32_t reflectionProbeBufferSrv{ rhi::InvalidBindlessIndex }; // GpuReflectionProbe 配列(ready のみ)
			uint32_t reflectionProbeCount{ 0 };
		};
	};

	/** HDR シーンカラー(現在値。ライティングが生成し、以降の各段が差し替える)。 */
	struct SceneColorProduct final
	{
		static constexpr const char8_t* kName{ u8"SceneColor" };
		using Type = RGTextureHandle;
	};

	/**
	* 測光用シーンカラー(PostProcess ノードが Bloom 合成の**直前**の HDR を書く。内部解像度・線形)。
	* 自動露出 / ローカル露出はこれを計測する(Bloom 後の SceneColor を測ると「露出 → ブルーム量 → 露出」の
	* フィードバックになり、輝点の周辺で適応が揺れる)。不在(PostProcess を積まない分岐)なら読み手は SceneColor へ戻る。
	*/
	struct PreBloomSceneColorProduct final
	{
		static constexpr const char8_t* kName{ u8"PreBloomSceneColor" };
		using Type = RGTextureHandle;
	};

	/** シーン深度(D32・reverse-Z。G-Buffer 後から有効)。 */
	struct SceneDepthProduct final
	{
		static constexpr const char8_t* kName{ u8"SceneDepth" };
		using Type = RGTextureHandle;
	};

	/** 肌の拡散放射照度(r.SSS 有効時にライティングが分離して書く)。不在 = SSS なし。 */
	struct SssDiffuseProduct final
	{
		static constexpr const char8_t* kName{ u8"SssDiffuse" };
		using Type = RGTextureHandle;
	};

	/** パストレーサがこのフレームの SceneColor を置き換えたか。 */
	struct PathTracerStateProduct final
	{
		static constexpr const char8_t* kName{ u8"PathTracerState" };
		struct Type final { bool active{ false }; };
	};

	/** 大気散乱 LUT(スカイパス後から有効。雲が太陽色の減衰/大気減光に使う)。 */
	struct SkyLutsProduct final
	{
		static constexpr const char8_t* kName{ u8"SkyLuts" };
		struct Type final
		{
			RGTextureHandle transmittance{};
			RGTextureHandle aerialPerspective{};
		};
	};

	/** Volumetric Fog の積分済みボリューム(永続)。不在 = フォグなし。 */
	struct FogVolumeProduct final
	{
		static constexpr const char8_t* kName{ u8"FogVolume" };
		struct Type final
		{
			uint32_t integratedSrv{ 0xFFFFFFFFu };
			float maxDistance{ 0.0f };
		};
	};

	/**
	* Velocity(RG16F・UV 差 cur−prev。0 = 静止 = 消費者がカメラ再投影で埋める)。Velocity ノードが G-Buffer 直後に作り
	* (動的メッシュ + メッシュレット再ラスタ)、水面 / 髪が書き足す。消費者 = SSR / RT 反射のテンポラル・TAA・DOF/MB・外部アップスケーラ。
	* 不在 = このフレームに消費者が無い(TAA Off・水なし・MB Off・SSR Off)か、パストレーサが置き換える。
	*/
	struct VelocityProduct final
	{
		static constexpr const char8_t* kName{ u8"Velocity" };
		using Type = RGTextureHandle;
	};

	/**
	* 分離半透明の層(SceneColorHdr と同じ形式。rgb = premultiplied 色 / a = 透過率。TranslucencyPass.md §10)。
	* Translucent ノードが TranslucentAfterDof リストから作り、PostProcess が DOF / モーションブラーの後・Bloom の前に
	* scene × a + rgb で重ねる。不在 = DOF 後に合成する半透明が無い。
	*/
	struct SeparateTranslucencyProduct final
	{
		static constexpr const char8_t* kName{ u8"SeparateTranslucency" };
		using Type = RGTextureHandle;
	};

	/** 薄い物体レイヤー RG16F(被覆率, 深度)。髪などが将来書く(DOF が読む)。 */
	struct ThinLayerProduct final
	{
		static constexpr const char8_t* kName{ u8"ThinLayer" };
		using Type = RGTextureHandle;
	};

	/**
	* アップスケーラ(FSR/XeSS 等)が作った**出力解像度**の HDR 色。SceneColor(内部解像度)は触らずに別成果として渡す。
	* 不在 + 内部 != 出力 なら Upscale ノードがバイリニアでフォールバックする。Upscale が OutputColor へまとめる = 後段はこれを直接読まない。
	*/
	struct UpscaledColorProduct final
	{
		static constexpr const char8_t* kName{ u8"UpscaledColor" };
		struct Type final { RGTextureHandle color{}; };
	};

	/**
	* **出力解像度**の HDR 色と深度(Upscale ノードの成果。内部 == 出力ならハンドルは SceneColor/SceneDepth と同一 = コピー無し)。
	* SceneColor/SceneDepth は内部解像度のまま残る。出力解像度で動く段(Tonemap / Fxaa / SceneOverlay)はこれを Requires する
	* = Upscale を Recipe から外すと producer 不在で compile が落ちる(解像度の意味を成果名で契約する。RenderFrameContextCleanup.md)。
	* 色空間は線形 HDR(トーンマップ前)、深度は D32 reverse-Z。
	*/
	struct OutputColorProduct final
	{
		static constexpr const char8_t* kName{ u8"OutputColor" };
		struct Type final
		{
			RGTextureHandle color{};
			RGTextureHandle depth{};
		};
	};

	/**
	* 露出の解決結果(Exposure ノードが view の ExposureParams(露出は 1 グループ)から解く。Main と DebugView の両分岐で走る)。
	* Manual = 固定露出(EV100 → 線形)、Auto = 自動露出パスを積んだ上で状態バッファ(GPU 常駐値が manualExposure より優先)。
	* トーンマップとバッファ可視化(SceneColorHdr 等)が同じ値を読む = 露出の適応は 1 フレーム 1 回だけ進む。
	*/
	struct ExposureProduct final
	{
		static constexpr const char8_t* kName{ u8"Exposure" };
		struct Type final
		{
			float manualExposure{ 1.0f };   // 自動露出が無効/Manual のときにトーンマップ前へ掛ける線形露出
			RGBufferHandle autoState{};     // 自動露出の状態バッファ(有効なら GPU 常駐値が manualExposure より優先)
		};
	};

	/**
	* ローカル露出(LocalExposure ノードの成果。Main 分岐)。Tonemap が**任意**で読み、画素ごとの EV 補正を全体露出へ掛ける。
	* 無効なフレーム(強度 0・中立・ポストプロセス非表示 等)は書かれない = Tonemap は従来どおり。
	* グリッドは内部解像度の SceneColor(測光と同じ色)から作る。適用は出力解像度の画素の log 輝度をガイドに読む
	* (設計: Docs/Design/LocalExposureImplementationPlan.md D3 / D4)。値は解決済み(範囲と有限値を保証済み)。
	*/
	struct LocalExposureProduct final
	{
		static constexpr const char8_t* kName{ u8"LocalExposure" };
		struct Type final
		{
			RGBufferHandle grid{};          // 平滑化後のグリッド(raw・float。形式 = LocalExposureMath.h)。無効 = ローカル露出なし
			uint32_t gridWidth{ 0 };        // タイル数
			uint32_t gridHeight{ 0 };
			uint32_t sourceWidth{ 0 };      // グリッドを作った画像の寸法(内部解像度)
			uint32_t sourceHeight{ 0 };
			float middleGray{ 0.18f };      // ピボット用(ExposureParams)
			float compensationEV{ 0.0f };
			float strength{ 0.0f };         // LocalExposureParams(Sanitized 済み)
			float shadowContrast{ 1.0f };
			float highlightContrast{ 1.0f };
			float maxBrightenEV{ 0.0f };
			float maxDarkenEV{ 0.0f };
			float softMix{ 0.0f };
			uint32_t debugMode{ 0 };        // r.LocalExposure.DebugView

			[[nodiscard]] bool IsValid() const noexcept { return grid.IsValid(); }
		};
	};

	/**
	* 最終出力。契約 = **LDR・sRGB 符号化**・B8G8R8A8(SDR の 10 bit の窓のシーンは R10G10B10A2 = LdrOutputFormat。HdrOutput.md §11)・出力解像度(Main)。Tonemap ノード(または置き換え表示 Wireframe / DebugView)
	* が確定し、Fxaa(BeforeOutput)と AfterOutput のオーバーレイが差し替える。Tonemap を差し替えるノードはこの契約で書く。
	*
	* α の意味は表示先で変わる(Docs/Design/HdrOutput.md §3):
	*  - SDR(view.GetDisplayOutput() が SDR): 不透明の完成画像。α は使わない(表示側は RGB だけを貼る)。
	*  - HDR: シーンは <see cref="HdrOutputColorProduct"/> にあり、FinalColor は**その上に重ねる SDR の層**
	*    (premultiplied α。Tonemap が (0,0,0,0) でクリアし、オーバーレイが One/InvSrcAlpha で積む)。HdrOutputColor が
	*    無い(置き換え表示・差し替えた Tonemap)ときは不透明の SDR 画像として紙白の明るさで表示される。
	*/
	struct FinalColorProduct final
	{
		static constexpr const char8_t* kName{ u8"FinalColor" };
		using Type = RGTextureHandle;
	};

	/**
	* HDR 表示のときのシーン(Tonemap ノードが HDR 出力時だけ書く)。契約 = **表示リニア・1.0 = 100 nits・Rec.709 原色**・
	* R16G16B16A16_Float・α 未使用・出力解像度。SDR 表示では生成されない(読み手は TryRead)。
	* 符号化(scRGB / PQ)と SDR の層(FinalColor)・UI との合成は表示側(DisplayCompositor)が行う。HdrOutput.md §3。
	*/
	struct HdrOutputColorProduct final
	{
		static constexpr const char8_t* kName{ u8"HdrOutputColor" };
		using Type = RGTextureHandle;
	};
}
