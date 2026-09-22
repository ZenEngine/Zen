#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/RenderPipelineDeclaration.h>
#include <ZnRenderer/Pipeline/SceneTextures.h>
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
	* 成果の**固定 slot 配置**(compile が全ノードの宣言から作る)。成果ごとに arena 内の offset/size/align を持ち、
	* 同じ名前を別の型指紋で宣言したノードは compile が外す。実行時のストアはこの配置へ bind して arena を
	* 1 回だけ確保する(フレームごとの per-product 確保は無い)。
	*/
	class ZNRENDERER_API RenderPipelineProductLayout final
	{
	public:
		struct Slot final
		{
			StringId name{};
			uint32_t offset{ 0 };
			uint32_t size{ 0 };
			uint32_t align{ 0 };
			RenderProductPhase phase{ RenderProductPhase::GraphBuild }; // 生成相(producer の宣言。実行時の相逆行検出に使う)
		};

		/** 成果を登録する(既存と型指紋が一致すれば no-op)。false = 同名で別指紋(呼び側が検証エラーにする)。 */
		bool Add(const RenderPipelineProductTypeInfo& info);
		/** 生成相を記録する(compile が producer の宣言から書く。同名で相が食い違えば false)。 */
		bool SetPhase(StringId name, RenderProductPhase phase);
		[[nodiscard]] const Slot* Find(StringId name) const noexcept;
		[[nodiscard]] int32_t IndexOf(StringId name) const noexcept;
		[[nodiscard]] const std::vector<Slot>& Slots() const noexcept { return _slots; }
		[[nodiscard]] size_t ArenaSize() const noexcept { return _arenaSize; }

	private:
		std::vector<Slot> _slots{};
		std::unordered_map<uint32_t, uint32_t> _index{}; // StringId 値 → slot
		size_t _arenaSize{ 0 };
	};

	/**
	* **型付き成果ストア**(ノード間の受け渡し。Unity SRP の ContextContainer / UE RDG の Blackboard に相当)。
	* 成果は「タグ型」で識別する: `struct SceneColorProduct { static constexpr const char8_t* kName; using Type = ...; }`。
	*  - `Write<Tag>(value)`  : 生成/差し替え(SceneColor のように段階的に差し替わる成果は最新値だけを持つ)
	*  - `Read<Tag>()`        : 必須読み(不在は check 失敗。ノードが Requires を宣言していれば compile と実行時ゲートで保証される)
	*  - `TryRead<Tag>()`     : 任意読み(不在 = その機能 Off)
	*  - `TryMutable<Tag>()`  : 既存値の部分更新(不在 = null)
	* 値は trivially copyable(ハンドル束/POD)に限り、compile 済みの配置(<see cref="RenderPipelineProductLayout"/>)の
	* 固定 slot(整列済み arena)に置く。
	*
	* **宣言の強制**: core が各ノードの呼び出し前に <see cref="BeginNode"/> でそのノードの宣言と実行中の相を渡す。宣言に無い
	* アクセス(Requires せず Read / Optional を Read / Produces・Modifies せず Write)と相の逆行(BuildGraph 生成の成果を
	* PrepareView で読む)は違反として 1 回ログし、<see cref="Violations"/> に数える(テストが 0 を確認する)。
	* 型指紋(サイズ)の不一致は check 失敗。ストアは実行(RenderPipelineExecution)ごとに 1 つ = view ごとに独立で並列構築できる。
	*/
	class ZNRENDERER_API RenderPipelineProductStore final
	{
	public:
		RenderPipelineProductStore();
		~RenderPipelineProductStore();
		RenderPipelineProductStore(const RenderPipelineProductStore&) = delete;
		RenderPipelineProductStore& operator=(const RenderPipelineProductStore&) = delete;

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
		[[nodiscard]] bool Has(StringId name) const noexcept;

		/** タグの StringId(内部化は型ごとに 1 回)。 */
		template<class Tag>
		[[nodiscard]] static StringId Key() noexcept
		{
			static const StringId key{ Tag::kName };
			return key;
		}

		/** タグの型指紋(名前 + サイズ + 整列)。 */
		template<class Tag>
		[[nodiscard]] static RenderPipelineProductTypeInfo TypeInfo() noexcept
		{
			static_assert(alignof(typename Tag::Type) <= 16, "成果の整列は 16 バイトまで(arena の整列単位)");
			return RenderPipelineProductTypeInfo{ Key<Tag>(), static_cast<uint32_t>(sizeof(typename Tag::Type)),
				static_cast<uint32_t>(alignof(typename Tag::Type)) };
		}

	private:
		static constexpr size_t kScratchBytes{ 256 }; // 配置に無い成果への Write の捨て先の大きさ

		/** slot を解決し、宣言/型指紋/存在を検査する。null = 不在(TryRead)or 配置に無い。 */
		[[nodiscard]] const std::byte* Resolve(StringId key, const RenderPipelineProductTypeInfo& info,
			RenderPipelineProductAccess access, bool requirePresent) const noexcept;
		/** 書き込み用(配置に無い成果は scratch へ落とす=捨てる。違反として数える)。 */
		[[nodiscard]] std::byte* ResolveMutable(StringId key, const RenderPipelineProductTypeInfo& info,
			RenderPipelineProductAccess access, bool requirePresent) noexcept;
		void ReportViolation(StringId key, RenderPipelineProductAccess access, const char8_t* why) const noexcept;

		const RenderPipelineProductLayout* _layout{ nullptr };
		const RenderPipelineNodeDeclaration* _current{ nullptr };
		RenderProductPhase _phase{ RenderProductPhase::GraphBuild };
		std::vector<std::byte> _storage{};      // arena(整列のため余分に確保)
		std::byte* _base{ nullptr };            // 16 バイト整列済みの arena 先頭
		std::vector<uint8_t> _present{};        // slot ごとの生成済みフラグ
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
			Span<const DrawPacket> water{};          // 水面 forward(Water リスト)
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

	/** TAA velocity(動的メッシュ。水パスが RT1 として書き足す)。不在 = TAA なし。 */
	struct VelocityProduct final
	{
		static constexpr const char8_t* kName{ u8"Velocity" };
		using Type = RGTextureHandle;
	};

	/** 薄い物体レイヤー RG16F(被覆率, 深度)。髪などが将来書く(DOF が読む)。 */
	struct ThinLayerProduct final
	{
		static constexpr const char8_t* kName{ u8"ThinLayer" };
		using Type = RGTextureHandle;
	};

	/**
	* SceneColor が**出力解像度**へアップスケール済みであることの印(FSR/XeSS 等のアップスケーラノードが
	* SceneColor を Modifies した上で Produces する)。不在 + 内部 != 出力 なら Upscale ノードがバイリニアでフォールバックする。
	*/
	struct UpscaledColorProduct final
	{
		static constexpr const char8_t* kName{ u8"UpscaledColor" };
		struct Type final { bool active{ true }; };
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

	/** 最終出力(LDR)。Tonemap ノード(または置き換え表示 Wireframe / DebugView)が確定し、AfterOutput のノードが差し替える。 */
	struct FinalColorProduct final
	{
		static constexpr const char8_t* kName{ u8"FinalColor" };
		using Type = RGTextureHandle;
	};
}
