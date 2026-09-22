#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <cstdint>

namespace zen
{
	/**
	* エディタカメラのフライ速度段階(UE のカメラ速度スライダ 1..8 と同じ語彙)。真実は CVar `camera.speed`
	* (EditorViewportClient.cpp で定義)で、全エディタビューポート(メイン+分割ペイン)に共通。
	* 変更経路は 3 つ: エディタのツールバー(console command `camera.speed N`)/ ビューポート内の
	* RMB+ホイール / コンソール直打ち。エディタとの同期は SceneSyncSubsystem の watcher が変化を検出して
	* CameraSpeedChangedMsg を送る(ギズモ共有状態と同じ双方向 LWW)。
	*/
	inline constexpr uint8_t kCameraSpeedLevelMin{ 1 };
	inline constexpr uint8_t kCameraSpeedLevelMax{ 8 };
	inline constexpr uint8_t kCameraSpeedLevelDefault{ 4 };

	/** 現在の速度段階(1..8 にクランプ済み)。 */
	[[nodiscard]] ZNEDITORRUNTIME_API uint8_t GetCameraSpeedLevel() noexcept;

	/** 速度段階を設定する(範囲外はクランプ)。 */
	ZNEDITORRUNTIME_API void SetCameraSpeedLevel(uint8_t level);
}
