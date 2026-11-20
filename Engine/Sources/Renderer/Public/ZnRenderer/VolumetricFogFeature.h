#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/RenderObjectTable.h>
#include <ZnCore/Math/Matrix44.h>
#include <cstdint>
#include <vector>

namespace zen
{
	/** 大域フォグ(1 世界 1 個。VolumetricFogComponent → RenderSceneBinder → ここ)。単位は Frostbite 準拠(σt 1/m)。 */
	struct VolumetricFogParams final
	{
		float density{ 0.02f };        // σt(消散係数 1/m)
		float albedo[3]{ 0.9f, 0.9f, 0.9f };
		float anisotropy{ 0.3f };      // HG の g
		float baseHeight{ 0.0f };      // 高さフォグの基準(ワールド Y)
		float heightFalloff{ 0.02f };  // 1/m(0 = 一様)
		float maxDistance{ 500.0f };   // froxel の最終スライス距離(以遠はスカイの aerial perspective)
		float sunScale{ 1.0f };
		float ambientScale{ 1.0f };
		float noiseScale{ 0.0f };      // 3D ノイズ周波数(1/m)。0 = なし
		float noiseStrength{ 0.5f };
		float windX{ 0.0f };
		float windZ{ 0.0f };
		float temporalBlend{ 0.9f };

		[[nodiscard]] bool operator==(const VolumetricFogParams&) const noexcept = default;
	};

	/** 局所フォグボリューム(箱 = entity の OBB)。 */
	struct FogVolumeDesc final
	{
		Matrix44f worldToLocal{ Matrix44f::Identity }; // ワールド → 箱ローカル(スケール込み)
		float halfExtent[3]{ 1.0f, 1.0f, 1.0f };       // ローカル半幅(スケール適用後の m)
		float density{ 0.1f };
		float albedo[3]{ 0.9f, 0.9f, 0.9f };
		float falloff{ 1.0f };                         // 縁のフェード幅(m)
	};

	/**
	* Volumetric Fog の保持型レコード(Docs/Design/VolumetricFog.md)。大域パラメータ(単一)と局所ボリューム
	* (最大 kMaxVolumes)。RenderPipeline が pull して VolumetricFogPass へ渡す。
	*/
	class ZNRENDERER_API VolumetricFogFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"VolumetricFogFeature" };

		static constexpr uint32_t kMaxVolumes{ 16 };

		void SetParameters(const VolumetricFogParams& params) noexcept { _params = params; _active = true; }
		void ClearParameters() noexcept { _active = false; }
		[[nodiscard]] bool IsActive() const noexcept { return _active; }
		[[nodiscard]] const VolumetricFogParams& Parameters() const noexcept { return _params; }

		/** 局所ボリューム(id = 0 は無効)。上限超過は 0 を返す。 */
		[[nodiscard]] uint32_t AcquireVolume(const FogVolumeDesc& desc)
		{
			if (_volumes.size() >= kMaxVolumes)
			{
				return 0;
			}
			const uint32_t id{ _nextVolumeId++ };
			_volumes.push_back(Entry{ id, desc });
			return id;
		}
		void UpdateVolume(const uint32_t id, const FogVolumeDesc& desc)
		{
			for (Entry& entry : _volumes) { if (entry.id == id) { entry.desc = desc; return; } }
		}
		void ReleaseVolume(const uint32_t id)
		{
			for (size_t i = 0; i < _volumes.size(); ++i)
			{
				if (_volumes[i].id == id) { _volumes.erase(_volumes.begin() + static_cast<ptrdiff_t>(i)); return; }
			}
		}
		void ClearVolumes() noexcept { _volumes.clear(); }
		struct Entry final
		{
			uint32_t id{ 0 };
			FogVolumeDesc desc{};
		};
		[[nodiscard]] const std::vector<Entry>& Volumes() const noexcept { return _volumes; }

		//--- コマンド(RenderCommandList。§7-7)の宛先。ゲーム側(結線層)はハンドルの入口を呼ばず、ID と値をコマンドで送る ---
		/** その ID の描画物が無ければ作り、あれば置き換える(ID → ハンドルの表はこの Feature が持つ)。 */
		void SetFogVolume(FogVolumeObjectId id, const FogVolumeDesc& desc);
		/** 外す(無い ID・旧世代宛ては何もしない)。 */
		void RemoveFogVolume(FogVolumeObjectId id);
		/** packet 経路で作られて生きている描画物の数(テスト・診断用)。 */
		[[nodiscard]] size_t SceneObjectCount() const noexcept { return _sceneObjects.Count(); }

	private:
		RenderObjectTable<FogVolumeObjectId, uint32_t> _sceneObjects{}; // ID → 局所ボリューム id(0 = 上限超過で取れていない)
		VolumetricFogParams _params{};
		bool _active{ false };
		std::vector<Entry> _volumes{};
		uint32_t _nextVolumeId{ 1 };
	};
}
