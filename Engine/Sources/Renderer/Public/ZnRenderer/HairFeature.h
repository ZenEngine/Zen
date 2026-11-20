#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zen
{
	class GpuUploadManager;

	/**
	* 量子化した点(8B。GroomProductPoint と同じ並び。Docs/Design/StrandHair.md §2.2)。
	* 位置はクラスタの境界箱の中の 16bit、半径はグルームの最大半径に対する 8bit、u は根 0 → 先 255。
	*/
	struct HairPackedPoint final
	{
		uint16_t x{ 0 };
		uint16_t y{ 0 };
		uint16_t z{ 0 };
		uint8_t radius{ 0 };
		uint8_t u{ 0 };
	};
	static_assert(sizeof(HairPackedPoint) == 8);

	/**
	* GPU のストランド表の 1 件(16B。シェーダ側 HairStrandGpu と同じ並び)。頂点 LOD ごとに作る
	* (product のストランド 40B から、その LOD の欄だけを抜き出して線分の先頭を足したもの)。
	*/
	struct HairStrandGpu final
	{
		uint32_t pointOffset{ 0 };    // 点バッファの中の先頭
		uint32_t segmentOffset{ 0 };  // 線分バッファの中の先頭(= それより前のストランドの (点の数 − 1) の和)
		uint32_t packed{ 0 };         // bit0..7 = 点の数(2 以上)/ bit8..23 = クラスタ番号
		float random{ 0.0f };         // ストランド乱数 [0, 1)

		[[nodiscard]] static constexpr uint32_t Pack(const uint32_t pointCount, const uint32_t cluster) noexcept
		{
			return (pointCount & 0xFFu) | ((cluster & 0xFFFFu) << 8);
		}
	};
	static_assert(sizeof(HairStrandGpu) == 16);

	/** クラスタの境界箱(24B。点の量子化の基準)。 */
	struct HairClusterBoundsGpu final
	{
		float boundsMin[3]{ 0.0f, 0.0f, 0.0f };
		float boundsMax[3]{ 0.0f, 0.0f, 0.0f };
	};
	static_assert(sizeof(HairClusterBoundsGpu) == 24);

	/** 髪の見た目(属性キャッシュが入るまではインスタンスで 1 つ。Docs/Design/StrandHair.md §5.4)。 */
	struct HairShadingParams final
	{
		Vector3f baseColor{ 0.35f, 0.2f, 0.1f };
		float roughness{ 0.4f };
		float specularScale{ 1.0f };
		float scatter{ 0.0f };        // 多重散乱(Dual Scattering)と自己遮蔽・環境光の強さ(0 = 単一散乱だけ。コンポーネントの既定は 1)
	};

	/** グルーム 1 つ(1 つの頂点 LOD)の内容。AcquireGroom が GPU バッファへ写す(呼び出しの間だけ生きていればよい)。 */
	struct HairGroomDesc final
	{
		Span<const HairPackedPoint> points{};
		Span<const HairStrandGpu> strands{};
		Span<const HairClusterBoundsGpu> clusters{};
		float maxRadius{ 0.0f }; // 半径の量子化の基準(m)
	};

	/**
	* グルーム 1 つの中身の所有データ(コマンド HairFeature::CreateGroom の引数。資産から写した物を move で渡す)。
	* 中身は不変: 同じ ID の 2 回目の CreateGroom は無視する。
	*/
	struct HairGroomData final
	{
		std::vector<HairPackedPoint> points{};
		std::vector<HairStrandGpu> strands{};
		std::vector<HairClusterBoundsGpu> clusters{};
		float maxRadius{ 0.0f };
	};

	/** インスタンス(グルームを 1 つ、ある変換で置いたもの)。 */
	struct HairInstanceDesc final
	{
		Matrix44f localToWorld{ Matrix44f::Identity };
		float widthScale{ 1.0f };
		float shadowStrength{ 1.0f }; // 髪が落とす影の濃さ(0 = 影を作らない)
		HairShadingParams shading{};
	};

	/** 描画側(Hair ノード)が読む、インスタンス 1 つぶんの束。 */
	struct HairInstanceView final
	{
		uint32_t handle{ 0 };            // インスタンスのハンドル(影の除外の番号。0 = 無効)
		uint32_t groom{ 0 };             // グルームのハンドル(同じグルームのバッファを 1 つのグラフへ 2 回 import しないための鍵)
		rhi::BufferHandle points{};
		rhi::BufferHandle strands{};
		rhi::BufferHandle clusters{};
		rhi::TextureHandle density{};    // 密度ボリューム(Texture3D R16F。kDensityResolution³。中身は densityBuilt のときだけ有効)
		bool densityBuilt{ false };
		uint32_t pointCount{ 0 };
		uint32_t strandCount{ 0 };
		uint32_t segmentCount{ 0 };
		float maxRadius{ 0.0f };
		float boundsMin[3]{};            // グルームの境界箱(ローカル。クラスタの境界箱の和)
		float boundsMax[3]{};
		HairInstanceDesc desc{};
		Matrix44f prevLocalToWorld{ Matrix44f::Identity }; // 前に描いたフレームの変換(速度の出力)
	};

	class RenderView;

	/** 境界箱を包む球(ワールド。変換の最大の拡大率で半径を取る)。 */
	ZNRENDERER_API void ComputeHairInstanceBoundingSphere(const HairInstanceView& instance, Vector3f& centerWs, float& radiusWs);
	/** 境界球の画面上の直径(画素)。視点に一番近い点で見積もる(球の中に視点があれば無限大)。 */
	[[nodiscard]] ZNRENDERER_API float HairInstanceProjectedDiameter(const RenderView& view, const HairInstanceView& instance);
	/** 毛が画面上で取りうる最大の幅(画素)の上界(太い毛の経路を積むかの判定)。 */
	[[nodiscard]] ZNRENDERER_API float HairInstanceMaxProjectedWidth(const RenderView& view, const HairInstanceView& instance);

	/**
	* ストランドの髪の描画データの持ち主(シーンごと。Docs/Design/StrandHair.md §3)。
	* - グルーム = 点・ストランド表・クラスタの GPU バッファ(不変。AcquireGroom で 1 回転送する)。
	* - インスタンス = グルーム + 変換 + 幅の倍率 + 見た目。
	* 描画は Hair ノード(投影 → 頂点ごとの照明 → ラスタ → 合成)が CollectInstances で引く。DrawPacket は出さない。
	* ハンドルは 0 = 無効。Renderer は Res* を見ない(結線層が ResGroom から HairGroomDesc を組む)。
	* いまは頂点 LOD 0 だけ・剛体追従だけ(束縛・シミュレーション・カリングは未)。
	*/
	class ZNRENDERER_API HairFeature final
	{
	public:
		static constexpr const char8_t* kFeatureName{ u8"HairFeature" };
		static constexpr uint32_t kDensityResolution{ 64 }; // 密度ボリュームの一辺(升)

		HairFeature(rhi::Device& device, GpuUploadManager& uploads);
		~HairFeature();
		HairFeature(const HairFeature&) = delete;
		HairFeature& operator=(const HairFeature&) = delete;

		/** グルームを GPU へ写す。内容が空・不整合(点の数 0 等)なら 0(無効)。 */
		[[nodiscard]] uint32_t AcquireGroom(const HairGroomDesc& desc);
		/** グルームを手放す(GPU バッファは破棄)。使っているインスタンスがあれば先に手放すこと。無効・解放済みは no-op。 */
		void ReleaseGroom(uint32_t groom);

		[[nodiscard]] uint32_t AcquireInstance(uint32_t groom, const HairInstanceDesc& desc);
		void UpdateInstance(uint32_t instance, const HairInstanceDesc& desc);
		void ReleaseInstance(uint32_t instance);

		/** 密度ボリュームを作った印(HairShadow ノードが作ったフレームに呼ぶ。以後は使い回す)。 */
		void MarkDensityBuilt(uint32_t groom);

		[[nodiscard]] uint32_t InstanceCount() const noexcept { return _instanceCount; }
		[[nodiscard]] uint32_t GroomCount() const noexcept { return _groomCount; }
		/** 生きているインスタンスを out へ足す(登録順)。 */
		void CollectInstances(std::vector<HairInstanceView>& out) const;

		/**
		* 描画フレームの末尾(RenderScene::EndRenderFrame)。前フレームの変換を「描いた変換」へ追従させる。
		* ゲーム側(結線層)は呼ばない。
		*/
		void EndFrame();

		/**
		* **ゲーム側(結線層)の入口**(コマンド。RenderCommandList に `&HairFeature::CreateGroom` などと値を積む)。
		* 順序は積んだ順で成り立たせる: グルームを作る → それを使うインスタンス、インスタンスを外す → グルームを外す、の順に積む。
		*  - CreateGroom: その ID のグルームを作る(中身を GPU へ写す)。同じ ID の 2 回目は無視。中身が不正なら枠だけ残し、ログを出す。
		*  - RemoveGroom: 外す(使っているインスタンスを先に外しておくこと)。
		*  - SetInstance: その ID のインスタンスを、無ければ groom で作り、あれば desc を置き換える(groom は作る時にだけ使う)。
		*    グルームが無い / 作れなかった時は作らない(描かない)。
		*  - RemoveInstance: 外す。
		* ID → ハンドルの表はこの Feature が持つ。ハンドルの入口(AcquireGroom …)は、描画側の内部とテストの物。
		*/
		void CreateGroom(HairGroomObjectId id, HairGroomData data);
		void RemoveGroom(HairGroomObjectId id);
		void SetInstance(HairInstanceObjectId id, HairGroomObjectId groom, const HairInstanceDesc& desc);
		void RemoveInstance(HairInstanceObjectId id);
		/** コマンドで作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _instanceObjects.Count(); }

	private:
		RenderObjectTable<HairGroomObjectId, uint32_t> _groomObjects{};       // ID → グルームのハンドル(0 = 中身が不正で作れなかった)
		RenderObjectTable<HairInstanceObjectId, uint32_t> _instanceObjects{}; // ID → インスタンスのハンドル
		struct Groom final
		{
			bool alive{ false };
			rhi::BufferHandle points{};
			rhi::BufferHandle strands{};
			rhi::BufferHandle clusters{};
			rhi::TextureHandle density{};
			bool densityBuilt{ false };
			uint32_t pointCount{ 0 };
			uint32_t strandCount{ 0 };
			uint32_t segmentCount{ 0 };
			float maxRadius{ 0.0f };
			float boundsMin[3]{};
			float boundsMax[3]{};
		};
		struct Instance final
		{
			bool alive{ false };
			uint32_t groom{ 0 };
			HairInstanceDesc desc{};
			Matrix44f prevLocalToWorld{ Matrix44f::Identity };
		};

		[[nodiscard]] rhi::BufferHandle Upload(const void* data, size_t bytes, const char8_t* name);

		rhi::Device& _device;
		GpuUploadManager& _uploads;
		std::vector<Groom> _grooms{};       // ハンドル − 1 = 添字
		std::vector<Instance> _instances{};
		uint32_t _groomCount{ 0 };
		uint32_t _instanceCount{ 0 };
	};
}
