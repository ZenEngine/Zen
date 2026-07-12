#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <unordered_map>

namespace zen
{
	class MeshFeature;
	class RenderGraph;
	class StaticMeshRenderResource;

	/**
	* シーンのレイトレース表現(BLAS/TLAS + ヒットシェーディングテーブル)。RenderScene が所有する。
	*
	* - BLAS はメッシュ render resource ごとにキャッシュ(サブメッシュ=ジオメトリ範囲)。生成は遅延・
	*   ビルドは初回参照フレームの RenderGraph パスで行う。参照が消えたエントリ(hot-reload の旧
	*   インスタンス・全 release)は同フレームの Update 末で破棄する(mark-and-sweep。TLAS は毎フレーム
	*   再ビルドなので即時破棄で正しく、GPU in-flight 分は RHI の遅延破棄が守る)。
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

		explicit RayTracingScene(rhi::Device& device);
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

		/** キャッシュ中の BLAS 数(統計/テスト用。sweep 後の生存数)。 */
		[[nodiscard]] size_t BlasCount() const noexcept { return _blasCache.size(); }

	private:
		struct BlasEntry final
		{
			rhi::AccelStructHandle handle{};
			rhi::BufferHandle vertexBuffer{}; // 世代込みハンドルでリソース再利用(ポインタ再割当)を検出する
			uint64_t lastUsedFrame{ 0 };      // 最後に参照された Update 回(mark-and-sweep のマーク)
			bool built{ false };
		};

		rhi::Device& _device;
		// mesh render resource → BLAS。キーはポインタだが stale 参照はしない: エントリはこのフレームの
		// 収集で参照された分だけ生き残り(mark-and-sweep)、ポインタ再割当は頂点バッファ世代で検出する。
		std::unordered_map<const StaticMeshRenderResource*, BlasEntry> _blasCache{};
		uint64_t _frameIndex{ 0 }; // Update 回数(sweep のマーク基準)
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
