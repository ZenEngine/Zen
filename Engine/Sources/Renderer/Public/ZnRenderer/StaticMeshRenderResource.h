#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/MeshStreamer.h> // MeshStreamingHandle / IMeshPageSource(ページ化メッシュ)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/BoxSphereBound.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace zen
{
	class GpuUploadManager; // ZnRenderCore/GpuUploadManager.h
	struct RenderMeshData;  // ZnMeshCook/RenderMesh.h(cooked CPU payload)
	struct RenderMeshView;  // ZnMeshCook/RenderMesh.h(cooked payload への非所有 view)

	/** サブメッシュ(マテリアルスロット単位の描画範囲)。 */
	struct SubMesh final
	{
		uint32_t indexCount{ 0 };
		uint32_t firstIndex{ 0 };
		int32_t baseVertex{ 0 };
		uint32_t materialSlot{ 0 };
		/**
		* UV 密度(物体空間 1 単位あたりの uv0 の単位数。cook 時の MeshProduct::subMeshUvDensity)。
		* テクスチャストリーミングの見積もりが使う。0 = 不明(見積もりはメッシュ全体の大きさで近似する)。
		*/
		float uvDensity{ 0.0f };
		/** UV1 の密度(cook 時の MeshProduct::subMeshUv1Density)。0 = 不明 / UV1 を持たない。 */
		float uv1Density{ 0.0f };
		/**
		* このサブメッシュだけの箱(物体空間。cook 時の MeshProduct::subMeshBounds)。hasBounds = false ならメッシュ全体の箱を使う
		* (cooked に無い・三角形が無い・サブメッシュが 1 つ = メッシュ全体と同じ)。
		*/
		bool hasBounds{ false };
		BoxSphereBounds bounds{};
	};

	/**
	* cooked の並行配列(UV0 / UV1 の密度・箱)からサブメッシュ 1 つの見積もり用の値を入れる。配列が短い / 空なら既定(不明)のまま。
	* 箱はサブメッシュが 2 つ以上のときだけ持つ(1 つならメッシュ全体の箱と同じ = インスタンスの見積もりを使い回せる)。
	*/
	ZNRENDERER_API void ApplySubMeshEstimateData(SubMesh& subMesh, size_t index, size_t subMeshCount,
		Span<const float> uvDensity, Span<const float> uv1Density, Span<const float> bounds) noexcept;

	/**
	* LOD 1 段のメッシュレット範囲。cook 側 StaticMeshMeshletLod と同値のミラー
	* (MeshCook は Renderer の private 依存のため、公開ヘッダには型を漏らさない)。
	* error はメッシュローカル空間の累積簡約誤差(LOD0=0・段が進むほど単調増加)。
	*/
	struct MeshletLodRange final
	{
		uint32_t meshletOffset{ 0 };
		uint32_t meshletCount{ 0 };
		float error{ 0.0f };
	};

	/**
	* メッシュの per-asset render resource(GPU 頂点/インデックスバッファ + サブメッシュ範囲)。
	* `StaticMeshAsset` が所有する「Resource 層」。頂点は bindless vertex-pulling 用に ShaderResource。
	* これ自体は識別子を持たず直列化もされない(直列化形は RenderMeshData / .znasset)。
	*/
	class ZNRENDERER_API StaticMeshRenderResource final
	{
	public:
		StaticMeshRenderResource() = default;
		StaticMeshRenderResource(StaticMeshRenderResource&&) noexcept = default;
		StaticMeshRenderResource& operator=(StaticMeshRenderResource&&) noexcept = default;
		StaticMeshRenderResource(const StaticMeshRenderResource&) = delete;
		StaticMeshRenderResource& operator=(const StaticMeshRenderResource&) = delete;

		/**
		* CPU データ(インターリーブ頂点 + インデックス)から GPU バッファを生成する(Default ヒープ常駐)。
		* 実データは uploads のバッチ転送で描画前に GPU へコピーされる(呼び側での完了待ちは不要)。
		*/
		static StaticMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads,
			Span<const std::byte> vertexData, uint32_t vertexStride,
			Span<const std::byte> indexData, rhi::IndexFormat indexFormat,
			Span<const SubMesh> subMeshes,
			const char8_t* debugName = u8"StaticMesh");

		/** cooked payload(view)から生成する(StaticMeshVertex=32B, uint32 index)。GPU 化の正規入口。 */
		static StaticMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads, const RenderMeshView& data, const char8_t* debugName = u8"StaticMesh");

		/** RenderMeshData から生成する(View() へ転送。cook/テスト経路用)。 */
		static StaticMeshRenderResource Create(
			rhi::Device& device, GpuUploadManager& uploads, const RenderMeshData& data, const char8_t* debugName = u8"StaticMesh");

		/**
		* ページ化メッシュ(Docs/Design/MeshStreaming.md)から生成する。根ブロックはストリーマのプールへ置き、頂点・メッシュレットは
		* プール上の範囲 SRV で読む。レガシー描画・BLAS には代用形状(根の切り口)の index バッファを渡す。
		* 失敗(プール不足など)は無効な resource を返し、outError に理由を書く。
		*/
		static StaticMeshRenderResource CreatePaged(rhi::Device& device, GpuUploadManager& uploads, MeshStreamer& streamer,
			const RenderMeshView& data, std::shared_ptr<IMeshPageSource> pageSource, std::string* outError,
			const char8_t* debugName = u8"StaticMesh");

		void Destroy(rhi::Device& device);

		[[nodiscard]] bool IsValid() const { return _vertexBuffer.IsValid() && _indexBuffer.IsValid(); }
		/**
		* 頂点のバッファ。**ページ化メッシュでは全メッシュが共有するプール**(この中の根ブロックの位置 = VertexBufferOffsetBytes)。
		* シェーダへ渡す SRV は VertexSrv() を使うこと(バッファから GetSrvIndex で引くと、ページ化メッシュではプール全体の SRV になる)。
		*/
		[[nodiscard]] rhi::BufferHandle VertexBuffer() const { return _vertexBuffer; }
		/** 頂点の SRV(頂点ヘッダが offset 0。ページ化メッシュはプール上の範囲 SRV)。 */
		[[nodiscard]] uint32_t VertexSrv() const { return _vertexSrv; }
		/** VertexBuffer 内の頂点ヘッダの位置(通常 0。ページ化メッシュ = プール内の根ブロックの位置)。BLAS の頂点の先頭に足す。 */
		[[nodiscard]] uint64_t VertexBufferOffsetBytes() const { return _vertexBufferOffsetBytes; }
		/** BLAS が参照してよい頂点の数(頂点ヘッダの後ろから。ページ化メッシュは代用形状が参照する範囲)。 */
		[[nodiscard]] uint32_t BlasVertexCount() const { return _blasVertexCount; }
		/** レガシー描画・BLAS の index(ページ化メッシュは代用形状 = 根の切り口)。 */
		[[nodiscard]] rhi::BufferHandle IndexBuffer() const { return _indexBuffer; }
		[[nodiscard]] uint32_t VertexStride() const { return _vertexStride; }
		[[nodiscard]] uint32_t IndexSizeInBytes() const { return _indexSizeInBytes; }
		[[nodiscard]] rhi::IndexFormat GetIndexFormat() const { return _indexFormat; }
		[[nodiscard]] const std::vector<SubMesh>& SubMeshes() const { return _subMeshes; }

		/** ローカル空間 AABB(Create 時に頂点から算出。GI のプローブ配置などワールド範囲の見積もり用)。 */
		/**
		* 位置量子化の復元定数(p = bias + s·step。s = 頂点の snorm16 生値)。RT BLAS が量子化頂点を
		* R16G16B16A16_SNORM で直読みするため、RayTracingScene が TLAS インスタンス変換へ合成する。
		* step==0 = 量子化なし(generic Create の生 fp32 経路)。
		*/
		[[nodiscard]] const Vector3f& PositionBias() const { return _positionBias; }
		[[nodiscard]] float PositionStep() const { return _positionStep; }
		/** snorm 生値空間 → メッシュローカルの復元変換(translate(bias)·scale(32767·step))。TLAS 合成用。 */
		[[nodiscard]] Matrix44f PositionDequantTransform() const;

		[[nodiscard]] const Vector3f& BoundsMin() const { return _boundsMin; }
		[[nodiscard]] const Vector3f& BoundsMax() const { return _boundsMax; }
		/**
		* ローカル空間の境界(箱 + 球)。距離は箱(DistanceToOrientedBox)、回転で変わらない大きさは球を使う。
		* 球は箱を包む球(cook が頂点から求めた締まった半径はまだ持っていない)。
		*/
		[[nodiscard]] BoxSphereBounds Bounds() const noexcept { return BoxSphereBounds::FromMinMax(_boundsMin, _boundsMax); }
		/**
		* 量子化で頂点が AABB(fp32 の頂点から作った境界)の外へ出うる距離の上界(0 = 量子化なし)。
		* GPU が描くのは量子化後の頂点なので、カリングの境界球はこの分だけ広げる(MeshletRevision.md A1)。
		*/
		[[nodiscard]] float BoundsQuantizationSlack() const { return _boundsQuantizationSlack; }

		//------------------------------------------------------------------
		// メッシュレット(GPU 駆動描画。cook の schema v2 から。無ければレガシー経路)
		//------------------------------------------------------------------

		/** メッシュレットを持つか(v1 アセット / 生成失敗は false = レガシー描画のまま)。 */
		[[nodiscard]] bool HasMeshlets() const { return _meshletBuffer.IsValid() && !_meshletLods.empty(); }

		/**
		* メッシュレット一式を連結した raw バッファ(bindless SRV)。レイアウト(byte offset は下のアクセサ):
		*   [StaticMeshMeshlet × meshletCount][StaticMeshMeshletLod × lodCount][u32 meshletVertices][u32 meshletTriangles]
		* シェーダは各セクションの byte offset からロードする(セクション毎のバッファ分割はしない=SRV 1 個で済む)。
		*/
		[[nodiscard]] rhi::BufferHandle MeshletBuffer() const { return _meshletBuffer; }
		/** メッシュレットの SRV(クラスタヘッダが offset 0。ページ化メッシュはプール上の範囲 SRV)。 */
		[[nodiscard]] uint32_t MeshletSrv() const { return _meshletSrv; }

		/** ページ化メッシュか(カリングはメッシュレットバッファのストリーミングヘッダで判定する。インスタンスフラグは使わない)。 */
		[[nodiscard]] bool IsPaged() const { return _streaming.IsValid(); }
		[[nodiscard]] MeshStreamingHandle StreamingHandle() const { return _streaming; }
		/** 生成ごとに一意の番号(同じアドレスに別の resource が入ったことを BLAS のキャッシュが見分ける)。 */
		[[nodiscard]] uint64_t Serial() const { return _serial; }
		/** 診断用: 資産の identity(RenderMeshSystem が作成直後に入れる。資産由来でなければ無効)。描画には使わない。 */
		[[nodiscard]] const Guid& AssetId() const noexcept { return _assetId; }
		void SetAssetId(const Guid& assetId) noexcept { _assetId = assetId; }
		[[nodiscard]] uint32_t MeshletCount() const { return _meshletCount; }
		[[nodiscard]] uint32_t MeshletLodsOffsetBytes() const { return _meshletLodsOffsetBytes; }
		[[nodiscard]] uint32_t MeshletVerticesOffsetBytes() const { return _meshletVerticesOffsetBytes; }
		[[nodiscard]] uint32_t MeshletTrianglesOffsetBytes() const { return _meshletTrianglesOffsetBytes; }
		// クラスタ LOD DAG(schema v3)。cullInfo が無い(v2 cook)= 0 で、runtime は従来の LOD 選択へ落ちる。
		[[nodiscard]] uint32_t MeshletCullInfoOffsetBytes() const { return _meshletCullInfoOffsetBytes; }
		[[nodiscard]] bool HasClusterDag() const { return _meshletCullInfoOffsetBytes != 0; }
		/** 階層カリングの木(メッシュレット SRV からの相対バイト。0 = 木なし。Docs/Design/MeshletHierarchyCull.md)。 */
		[[nodiscard]] uint32_t MeshletHierarchyOffsetBytes() const { return _meshletHierarchyOffsetBytes; }
		/** 木の最大の深さ(根 = 0。木なし = 0)。段ごとの走査の段数 = シーンの最大 + 1(MeshletHierarchyCull.md §8.1)。 */
		[[nodiscard]] uint32_t MeshletHierarchyDepth() const { return _meshletHierarchyDepth; }
		/**
		* 植生頂点ストリーム(Foliage.md M3)を頂点バッファ末尾に持つか。頂点バッファヘッダ +16 に byte offset を
		* 書いてあり、MeshletScene がインスタンスフラグ(FoliageWind)を立て、シェーダは ApplyFoliageWind で読む。
		*/
		[[nodiscard]] bool HasFoliageWind() const { return _hasFoliageWind; }

		/** LOD 範囲テーブル(CPU 複製。GPU シーンのインスタンスレコード構築と容量見積もりに使う)。 */
		[[nodiscard]] const std::vector<MeshletLodRange>& MeshletLods() const { return _meshletLods; }

	private:
		rhi::BufferHandle _vertexBuffer{};
		rhi::BufferHandle _indexBuffer{};
		uint32_t _vertexSrv{ 0xFFFFFFFFu };
		uint32_t _meshletSrv{ 0xFFFFFFFFu };
		uint64_t _vertexBufferOffsetBytes{ 0 };
		uint32_t _blasVertexCount{ 0 };
		uint64_t _serial{ 0 };
		Guid _assetId{}; // 診断用
		MeshStreamingHandle _streaming{};
		MeshStreamer* _streamer{ nullptr }; // ページ化メッシュの登録先(Destroy で外す)。プールは所有しない
		uint32_t _vertexStride{ 0 };
		Vector3f _positionBias{ 0.0f, 0.0f, 0.0f };
		float _positionStep{ 0.0f }; // 0 = 量子化なし(生 fp32)
		uint32_t _indexSizeInBytes{ 0 };
		rhi::IndexFormat _indexFormat{ rhi::IndexFormat::Uint16 };
		std::vector<SubMesh> _subMeshes{};
		Vector3f _boundsMin{ Vector3f::Zero };
		Vector3f _boundsMax{ Vector3f::Zero };
		float _boundsQuantizationSlack{ 0.0f };

		rhi::BufferHandle _meshletBuffer{};
		uint32_t _meshletCount{ 0 };
		uint32_t _meshletLodsOffsetBytes{ 0 };
		uint32_t _meshletVerticesOffsetBytes{ 0 };
		uint32_t _meshletTrianglesOffsetBytes{ 0 };
		uint32_t _meshletCullInfoOffsetBytes{ 0 }; // 0 = DAG 無し(v2 cook)
		uint32_t _meshletHierarchyOffsetBytes{ 0 }; // 0 = 階層カリングの木なし
		uint32_t _meshletHierarchyDepth{ 0 };
		std::vector<MeshletLodRange> _meshletLods{};
		bool _hasFoliageWind{ false };
	};
}
