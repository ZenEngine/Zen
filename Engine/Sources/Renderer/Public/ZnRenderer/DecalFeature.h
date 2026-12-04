#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnRhi/RhiTypes.h> // rhi::PipelineHandle
#include <ZnCore/Containers/SlotMap.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/**
	* デカール 1 個の記述(binder が component + transform から充填する純データ。Docs/Design/Decal.md)。
	* マテリアル(Blend Mode = Decal)は binder が bridge で結線済み: PSO 2 本(箱の外 / 内)とパラメータブロックの位置。
	* PSO が無効のデカールは描かない(Renderer は Res* を知らない)。
	*/
	struct DecalDesc final
	{
		Vector3f position{ 0.0f, 0.0f, 0.0f };
		Quaternion rotation{ Quaternion::Identity }; // ボックスの向き(投影はローカル -Z)
		Vector3f halfExtents{ 0.5f, 0.5f, 0.5f };
		float opacity{ 1.0f };
		float edgeFade{ 0.1f };          // 縁フェード幅(m)
		float angleFadeStartDeg{ 45.0f };
		float angleFadeEndDeg{ 80.0f };
		float tint[4]{ 1.0f, 1.0f, 1.0f, 1.0f };
		int32_t sortOrder{ 0 };          // 昇順=後勝ち(CPU ソートのみ。GPU レコードには載らない)
		rhi::PipelineHandle outsidePipeline{}; // カメラが箱の外: 表面 + 深度テスト(MaterialVertexPath::DecalOutside)
		rhi::PipelineHandle insidePipeline{};  // カメラが箱の中: 裏面 + テストなし(MaterialVertexPath::DecalInside)
		uint32_t paramOffset{ 0 };       // マテリアルのパラメータブロックの先頭(bytes)
		uint32_t instanceSeed{ 0 };      // Per-Instance Random の種(メッシュと同じ規則 = MeshFeature::InstanceRandomSeedFrom)
		/**
		* マテリアルが読むストリーミング対象テクスチャの SRV index(MeshMaterialBinding::streamingTextureSrvs の写し。binder が入れる)。
		* TextureStreamer::AccumulateDecals が、箱の画面上の大きさからここへ要求を出す(入れないと mip tail のまま写る)。
		*/
		static constexpr uint32_t kMaxStreamingTextures{ 8 };
		uint32_t streamingTextureSrvs[kMaxStreamingTextures]{};
		uint8_t streamingTextureCount{ 0 };
		/** 同じ並び: UV の倍率(タイリング)の逆数(MeshMaterialBinding::streamingTextureInvUvScales の写し。1 = 倍率なし)。 */
		float streamingTextureInvUvScales[kMaxStreamingTextures]{ 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
	};

	/**
	* GPU デカールレコード(112B。DecalPass が raw バッファで読む。レイアウトはシェーダ
	* ZnShaders.Shading.DecalMaterial の LoadDecal と一致必須)。basis* はデカールローカル軸のワールド表現(投影 = -forward)。
	*/
	struct GpuDecal final
	{
		float position[3];
		float opacity;
		float basisRight[3];
		float invEdgeFade;    // 1 / max(edgeFade, 1cm)
		float basisUp[3];
		float cosAngleStart;  // cos(angleFadeStartDeg)
		float basisForward[3];
		float cosAngleEnd;    // cos(angleFadeEndDeg)
		float halfExtents[3];
		uint32_t paramOffset;  // マテリアルのパラメータブロックの先頭(bytes)
		float tint[4];         // マテリアルからは Vertex Color として見える
		uint32_t instanceSeed; // Per-Instance Random の種
		uint32_t _pad0;
		float _pad1;
		float _pad2;
	};
	static_assert(sizeof(GpuDecal) == 112);

	struct DecalEntry final
	{
		DecalDesc desc{};
	};

	using DecalHandle = dod::slot_map_key64<DecalEntry>;

	/** Packed() と同じ並びの、デカールごとの PSO(マテリアルが替わる所で DecalPass が描画を分ける)。 */
	struct DecalPipelines final
	{
		rhi::PipelineHandle outside{};
		rhi::PipelineHandle inside{};
	};

	/**
	* デカールの feature(Acquire/Update/Release ハンドル API。ライト/ReflectionProbe と同型)。
	* CPU 側の sortOrder 昇順配列(Packed)を保持するだけの純データコンテナで、GPU upload と
	* per-view のカリング/分割は DecalPass 側の責務(per-view で可視集合が変わるため)。
	*/
	class ZNRENDERER_API DecalFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"DecalFeature" };

		DecalFeature() = default;
		~DecalFeature() = default;

		DecalFeature(const DecalFeature&) = delete;
		DecalFeature& operator=(const DecalFeature&) = delete;

		[[nodiscard]] DecalHandle AcquireDecal(const DecalDesc& desc);
		void UpdateDecal(DecalHandle handle, const DecalDesc& desc);
		/** デカールを外す。無効ハンドルは no-op(冪等)。 */
		void ReleaseDecal(DecalHandle handle);

		/** 毎フレーム(DecalPass が pull 時に)呼ぶ: sortOrder 昇順の GPU レコード配列を再構築する。 */
		/**
		* GPU レコード配列(sortOrder 昇順)を作り直す。内容は view 非依存なので、frameIndex
		* (device のフレーム番号)で 1 フレーム 1 回に絞る = view が増えても作り直しは 1 回。
		*/
		void UpdateReady(uint64_t frameIndex);

		/** sortOrder 昇順の GPU レコード配列(UpdateReady 後に有効)。 */
		[[nodiscard]] Span<const GpuDecal> Packed() const noexcept
		{
			return Span<const GpuDecal>{ _packed.data(), _packed.size() };
		}

		/** Packed() と同じ並びの PSO。 */
		[[nodiscard]] Span<const DecalPipelines> PackedPipelines() const noexcept
		{
			return Span<const DecalPipelines>{ _packedPipelines.data(), _packedPipelines.size() };
		}

		[[nodiscard]] uint32_t DecalCount() const noexcept { return static_cast<uint32_t>(_decals.size()); }
		/** 全デカールの記述(並びは不定。テクスチャストリーミングの見積もりが読む)。 */
		[[nodiscard]] const dod::slot_map<DecalEntry>& Entries() const noexcept { return _decals; }

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		/** マテリアルは解決済みの値(PSO のハンドルとパラメータの位置)で desc に入っている。PSO が無効なら描かれない。 */
		void SetDecal(DecalObjectId id, const DecalDesc& desc);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveDecal(DecalObjectId id);
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<DecalObjectId, DecalHandle> _sceneObjects{};
		dod::slot_map<DecalEntry> _decals{};
		uint64_t _readyUpdatedFrame{ 0 };  // このフレームで作り直し済み(0 = 未実施。frameIndex + 1 を格納)
		std::vector<GpuDecal> _packed{}; // sortOrder 昇順(描画順=合成順)
		std::vector<DecalPipelines> _packedPipelines{}; // _packed と同じ並び
	};
}
