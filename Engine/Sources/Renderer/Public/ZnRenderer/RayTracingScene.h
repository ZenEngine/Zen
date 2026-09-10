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
	class RenderGraph;
	class RenderMeshSystem;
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
	*   シェーダは InstanceID + GeometryIndex で 1 エントリ(32B)を引く。エントリは頂点/インデックス
	*   バッファの bindless SRV とアルベド近似(MeshMaterialBinding.rtAlbedoTextureSrv)。
	*   テーブル本体はフレームトランジェント(毎フレーム書き直し)。
	*
	* デバイスがレイトレース非対応、またはメッシュ 0 のフレームは IsReady()=false(消費側はスキップ)。
	*/
	class ZNRENDERER_API RayTracingScene final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"RayTracingScene" };

		/** ヒットシェーディングテーブルの 1 エントリ(GPU 32B)。Passes/ProbeBake.slang の Load と一致させること。 */
		struct ShadeEntry final
		{
			uint32_t vertexBufferSrv{ 0xFFFFFFFFu };
			uint32_t vertexOffsetBytes{ 0 }; // baseVertex 込み(index 値からの 32B ストライド基準)
			uint32_t indexBufferSrv{ 0xFFFFFFFFu };
			uint32_t indexOffsetBytes{ 0 };  // firstIndex 込み
			uint32_t indexIs16bit{ 0 };
			uint32_t albedoTextureSrv{ 0xFFFFFFFFu };
			/**
			* 共有マテリアルパラメータバッファ内のブロック先頭(bytes。MeshMaterialBinding.paramOffset)。
			* materialFlags bit0=1 のときブロックは DefaultMaterialParams(=GpuMaterial 32B)レイアウトで、
			* パストレーサはフル PBR(baseColor/roughness/metallic/albedoTex)を読める。bit0=0(生成
			* マテリアル等のレイアウト不明)は albedoTextureSrv の近似にフォールバックする。
			*/
			uint32_t materialParamOffset{ 0 };
			uint32_t materialFlags{ 0 };
		};
		static_assert(sizeof(ShadeEntry) == 32);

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
		* インスタンスを収集し、未ビルド BLAS のビルド + TLAS 再ビルド + テーブル更新のパスを graph へ積む。
		* 毎フレーム、G-Buffer より前(頂点アップロードと同キューなら順序で安全)に呼ぶ。
		*/
		void Update(RenderGraph& graph, const MeshFeature& meshes);

		/** このフレームの TLAS/テーブルが有効か(非対応デバイス・メッシュ 0 は false)。 */
		[[nodiscard]] bool IsReady() const noexcept { return _ready; }
		[[nodiscard]] uint32_t TlasSrv() const noexcept { return _tlasSrv; }
		[[nodiscard]] uint32_t ShadeTableSrv() const noexcept { return _shadeTableSrv; }
		[[nodiscard]] uint32_t ShadeTableOffsetBytes() const noexcept { return _shadeTableOffsetBytes; }

		/** 生存 BLAS 数(統計/テスト用。所有者=RenderMeshSystem への転送)。 */
		[[nodiscard]] size_t BlasCount() const noexcept;

	private:
		rhi::Device& _device;
		RenderMeshSystem& _meshSystem; // 非所有(RenderSystem が所有)。BLAS ストレージの実体
		rhi::AccelStructHandle _tlas{};
		uint32_t _tlasCapacity{ 0 };
		uint32_t _tlasSrv{ 0xFFFFFFFFu };
		uint32_t _shadeTableSrv{ 0xFFFFFFFFu };
		uint32_t _shadeTableOffsetBytes{ 0 };
		bool _ready{ false };
		// 統計ログ用(構成が変わったフレームだけ出す)。
		uint32_t _loggedInstanceCount{ 0xFFFFFFFFu };
		uint32_t _loggedBlasCount{ 0xFFFFFFFFu };
	};
}
