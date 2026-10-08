#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <unordered_map>

namespace zen
{
	class MeshFeature;
	struct MeshInstance;
	class SkinningFeature;
	class RenderGraph;
	class RenderMeshSystem;
	class RtSurfaceBakeCache;
	class StaticMeshRenderResource;

	/**
	* シーンのレイトレース表現(TLAS + ヒットシェーディングテーブル)。RenderScene が所有する。
	*
	* - BLAS は **RenderMeshSystem(RenderSystem 配下・全シーン共有)が所有**する(BLAS の寿命は
	*   メッシュ GPU 実体と一体のため)。ここは per-scene の収集で必要な BLAS を引き、未生成なら
	*   生成してビルドパスを積むだけ。参照が消えたエントリの回収は system 側の tick sweep
	*   (RenderMeshSystem::BeginBlasUpdate)。
	* - TLAS は毎フレーム全インスタンスで再ビルド(標準形。静的シーンでもビルドは安価)。
	* - ヒットシェーディングテーブル: TLAS の InstanceID = そのインスタンスの先頭エントリ index、
	*   シェーダは InstanceID + GeometryIndex で 1 エントリ(64B)を引く。エントリは頂点/インデックス
	*   バッファの bindless SRV と、ベースカラー・マスク・しきい値の所在(パラメータブロック内オフセット)。
	* - アルファテスト: BLAS のジオメトリは非不透明で作り、マスクのサブメッシュを含まないインスタンスに
	*   TLAS の ForceOpaque を付ける。マスクを含むインスタンスの三角形は候補としてシェーダへ返り、
	*   ZnShaders.Scene.RayTracing がマスクの所在から読んだ値で採否を決める(生成マテリアルのマスク式は
	*   レイでは実行できないので、cook が形を解析した所在を使う)。
	*   テーブル本体はフレームトランジェント(毎フレーム書き直し)。
	*
	* デバイスがレイトレース非対応、またはメッシュ 0 のフレームは IsReady()=false(消費側はスキップ)。
	*/
	class ZNRENDERER_API RayTracingScene final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"RayTracingScene" };

		/**
		* ヒットシェーディングテーブルの 1 エントリ(GPU 80B)。ZnShaders/Scene/RayTracing.slang の RtShadeEntry と一致させること。
		* *Ref はマテリアルのパラメータブロック(materialParamOffset)からのバイトオフセット(kNoRef = 無し)で、
		* RT は実行時にブロックを読む(Docs/Design/RayTracing.md §2.1)。
		*/
		struct ShadeEntry final
		{
			uint32_t vertexBufferSrv{ 0xFFFFFFFFu };
			uint32_t vertexOffsetBytes{ 0 }; // baseVertex 込み(index 値からの頂点ストライド基準)
			uint32_t indexBufferSrv{ 0xFFFFFFFFu };
			uint32_t indexOffsetBytes{ 0 };  // firstIndex 込み
			uint32_t indexIs16bit{ 0 };
			uint32_t materialParamOffset{ 0 }; // 共有マテリアルパラメータバッファ内のブロック先頭(bytes。MeshMaterialBinding.paramOffset)
			uint32_t materialFlags{ 0 };       // kShadeFlag* の組
			uint32_t clipValueRef{ kNoRef };   // マスクのしきい値(float)
			uint32_t opacityTextureRef{ kNoRef };
			uint32_t opacityFactorRef{ kNoRef };
			float opacityConstant{ 1.0f };
			uint32_t baseColorTextureRef{ kNoRef };
			uint32_t baseColorFactorRef{ kNoRef };
			float baseColorConstant[3]{ 1.0f, 1.0f, 1.0f };
			// マテリアルのヒット面を焼いたテクスチャ(RtSurfaceBake.md §3.6。kShadeFlagBaked のときだけ有効)。
			uint32_t bakedBaseSrv{ 0xFFFFFFFFu };       // A: リニアのベースカラー + 不透明度
			uint32_t bakedEmissiveSrv{ 0xFFFFFFFFu };   // B: 発光
			uint32_t bakedRoughMetalSrv{ 0xFFFFFFFFu }; // C: 粗さ・金属・AO
			uint32_t bakedReserved{ 0 };
		};
		static_assert(sizeof(ShadeEntry) == 80);

		static constexpr uint32_t kNoRef{ 0xFFFFFFFFu };
		/** materialFlags bit0: ブロックが既定マテリアルレイアウト(GpuMaterial 32B)。パストレーサが粗さ・金属度も読む。 */
		static constexpr uint32_t kShadeFlagDefaultLayout{ 1u << 0 };
		/**
		* materialFlags bit1: Masked でマスクの所在が分かっている。レイの候補をマスクの値 >= しきい値でテストする
		* (このサブメッシュを含むインスタンスは TLAS で ForceOpaque を付けない)。
		*/
		static constexpr uint32_t kShadeFlagAlphaTested{ 1u << 1 };
		/** materialFlags bit2: ベースカラーの所在が分かっている(無ければ RT は灰)。 */
		static constexpr uint32_t kShadeFlagBaseColorValid{ 1u << 2 };
		/** materialFlags bit3: ベースカラーの動的係数は rgb(無ければスカラを rgb へブロードキャスト)。 */
		static constexpr uint32_t kShadeFlagBaseColorFactorRgb{ 1u << 3 };
		/** materialFlags bit4 / bit5: マスク / ベースカラーのテクスチャを UV1 で読む(無ければ UV0)。 */
		static constexpr uint32_t kShadeFlagOpacityUv1{ 1u << 4 };
		static constexpr uint32_t kShadeFlagBaseColorUv1{ 1u << 5 };
		/** materialFlags bit8..9: マスクのテクスチャの成分(0..3)。 */
		static constexpr uint32_t kShadeOpacityChannelShift{ 8 };
		/**
		* materialFlags bit7: 両面マテリアル(MeshMaterialBinding::twoSided。布・葉など薄い 1 枚の面)。レイが裏面(巻き順)に当たっても
		* 「ジオメトリの内側」ではなく表として照明する(ラスタの cull None と同じ定義)。GI プローブの validity 減点・位置補正の対象外。
		*/
		static constexpr uint32_t kShadeFlagTwoSided{ 1u << 7 };
		/** materialFlags bit6: 肌(サブサーフェス)。パストレーサが体積内のランダムウォークを行う。 */
		static constexpr uint32_t kShadeFlagSubsurface{ 1u << 6 };
		/**
		* materialFlags bit10: マテリアルのヒット面を焼いたテクスチャがある(bakedBaseSrv 他)。RT はベースカラー・発光・粗さ・金属・
		* マスクを所在の解析ではなくこれから読む(RtSurfaceBake.md §3.6)。bit11: 焼いた面を UV1 で引く(グラフが UV1 だけを読む)。
		*/
		static constexpr uint32_t kShadeFlagBaked{ 1u << 10 };
		static constexpr uint32_t kShadeFlagBakedUv1{ 1u << 11 };
		/**
		* materialFlags bit12: 半透明(Translucent/Additive)。レイは素通りする(候補を確定しない)。ラスタでも半透明は影を落とさず
		* G-Buffer に載らないので、それと揃える(窓・ショーケースのガラスが GI と RT 反射の光を遮らない)。
		*/
		static constexpr uint32_t kShadeFlagTranslucent{ 1u << 12 };
		/** materialFlags bit16..23: 肌のプロファイルの枠番号(シーンの表。bit6 が立っているときだけ意味を持つ)。 */
		static constexpr uint32_t kShadeSubsurfaceSlotShift{ 16 };

		/** 直近の Update の収集結果(統計/テスト用)。 */
		struct Stats final
		{
			uint32_t instanceCount{ 0 };
			/** マスクのサブメッシュを含む(= TLAS で ForceOpaque を付けなかった)インスタンス数。 */
			uint32_t alphaTestedInstanceCount{ 0 };
			uint32_t shadeEntryCount{ 0 };
			uint32_t blasBuildCount{ 0 };  // このフレームに記録した BLAS のビルド数(新規・作り直し)
			uint32_t blasUpdateCount{ 0 }; // このフレームに記録した BLAS の refit 数(スキンメッシュ)
			uint32_t blasCompactCount{ 0 }; // このフレームに記録した BLAS の詰め直し数(静的メッシュ。ビルドの数フレーム後に 1 回)
		};

		/**
		* このインスタンスが TLAS に載るか(= レイが当たり得るか)。**レイトレースの対象範囲を決める側は
		* 必ずこれを使うこと**(プローブボリュームのベイク範囲など)。載らないものを範囲に含めると、
		* 見えないジオメトリのために空間が広がる(例: 海のスカートは 2000km 級の板)。
		*/
		[[nodiscard]] static bool IsTraceableInstance(const MeshInstance& instance) noexcept;

		RayTracingScene(rhi::Device& device, RenderMeshSystem& meshSystem);
		~RayTracingScene();

		RayTracingScene(const RayTracingScene&) = delete;
		RayTracingScene& operator=(const RayTracingScene&) = delete;

		/**
		* インスタンスを収集し、未ビルド BLAS のビルド + スキンの BLAS の refit + TLAS 再ビルド + テーブル更新のパスを graph へ積む。
		* 毎フレーム、G-Buffer より前(頂点アップロードと同キューなら順序で安全)に呼ぶ。
		* skinning を渡すとスキンメッシュも載せる(BLAS は SkinningFeature が持ち、スキニングのパスより後に積むこと)。
		* null ならスキンメッシュは載せない。
		*/
		void Update(RenderGraph& graph, const MeshFeature& meshes, SkinningFeature* skinning = nullptr);

		/**
		* マテリアルのヒット面の焼き(RtSurfaceBake.md)。Update がエントリのマテリアルを要求し、焼くパスを積む。
		* null = 焼かない(RT は解析の値)。RenderScene が RenderSystem の共有キャッシュを渡す。
		*/
		void SetSurfaceBake(RtSurfaceBakeCache* bake) noexcept { _surfaceBake = bake; }
		/** Time を読むマテリアルを焼く時刻(秒。描画の view の時刻。次の Update の焼きから使う)。 */
		void SetSurfaceBakeTime(float seconds) noexcept;

		/** このフレームの TLAS/テーブルが有効か(非対応デバイス・メッシュ 0 は false)。 */
		[[nodiscard]] bool IsReady() const noexcept { return _ready; }
		[[nodiscard]] uint32_t TlasSrv() const noexcept { return _tlasSrv; }
		[[nodiscard]] uint32_t ShadeTableSrv() const noexcept { return _shadeTableSrv; }
		[[nodiscard]] uint32_t ShadeTableOffsetBytes() const noexcept { return _shadeTableOffsetBytes; }

		/** 生存 BLAS 数(統計/テスト用。所有者=RenderMeshSystem への転送)。 */
		[[nodiscard]] size_t BlasCount() const noexcept;

		/** 直近の Update の収集結果(非対応デバイスでは常に 0)。 */
		[[nodiscard]] const Stats& LastStats() const noexcept { return _stats; }

	private:
		/** このフレームに記録する BLAS のビルド/refit 1 件(グラフのフレームメモリへ複製するので trivially copyable)。 */
		struct BlasJob final
		{
			rhi::AccelStructHandle blas{};
			uint32_t sourceOffset{ 0 }; // 頂点の差し替え(BlasVertexSource)の先頭。sourceCount = 0 なら差し替えない
			uint32_t sourceCount{ 0 };
			bool update{ false };       // true = UpdateBlas(refit)、false = BuildBlas
			rhi::AccelStructHandle compactSource{}; // 有効 = blas へ詰め直してコピーする(CopyBlasCompacted)
		};

		rhi::Device& _device;
		RenderMeshSystem& _meshSystem; // 非所有(RenderSystem が所有)。BLAS ストレージの実体
		RtSurfaceBakeCache* _surfaceBake{ nullptr }; // 非所有(RenderSystem が所有)
		rhi::AccelStructHandle _tlas{};
		uint32_t _tlasCapacity{ 0 };
		uint32_t _tlasSrv{ 0xFFFFFFFFu };
		uint32_t _shadeTableSrv{ 0xFFFFFFFFu };
		uint32_t _shadeTableOffsetBytes{ 0 };
		bool _ready{ false };
		Stats _stats{};
		// 統計ログ用(構成が変わったフレームだけ出す)。
		uint32_t _loggedInstanceCount{ 0xFFFFFFFFu };
		uint32_t _loggedBlasCount{ 0xFFFFFFFFu };
	};
}
