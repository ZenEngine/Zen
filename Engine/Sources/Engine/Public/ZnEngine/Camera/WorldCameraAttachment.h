#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Camera/CameraDirector.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)
#include <cstdint>
#include <memory>
#include <vector>

namespace zen
{
	/** View(論理視点)の番号。0 = メイン(プレイヤー 0)。分割画面/観戦は CreateView で増やす。 */
	using CameraViewId = uint32_t;
	inline constexpr CameraViewId kMainCameraView{ 0 };

	/**
	* World のカメラアスペクト: View ごとの CameraDirector を所有し、World の寿命に結びつける。
	* 評価状態はここ(Director)にだけあり、消費者(GameViewportClient)は Frame を読むだけ。
	* Sequence の override、ゲーム C# の SetTarget、コンソールはこの添付経由で同じ Director を叩く。
	* EditorWorld にも登録されるが、消費者が Advance を呼ばない限り何もしない(編集中の走査コストなし)。
	*/
	class ZNENGINE_API WorldCameraAttachment final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)

	public:
		explicit WorldCameraAttachment(World& world);
		~WorldCameraAttachment() override;

		WorldCameraAttachment(const WorldCameraAttachment&) = delete;
		WorldCameraAttachment& operator=(const WorldCameraAttachment&) = delete;

		/** View を増やす(戻り値=番号。メイン 0 は生成時から存在)。 */
		[[nodiscard]] CameraViewId CreateView();
		[[nodiscard]] uint32_t ViewCount() const noexcept { return static_cast<uint32_t>(_views.size()); }
		/** 番号の Director(範囲外は nullptr)。 */
		[[nodiscard]] CameraDirector* Director(CameraViewId view) noexcept;
		[[nodiscard]] const CameraDirector* Director(CameraViewId view) const noexcept;
		[[nodiscard]] CameraDirector& MainDirector() noexcept { return *_views[kMainCameraView]; }

	private:
		std::vector<std::unique_ptr<CameraDirector>> _views{};
	};
}
