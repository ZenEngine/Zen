#include "EngineConsole.h"
#include "EngineLoopLog.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/IViewportClient.h>
#include <algorithm>
#include <string>

namespace zen
{
	namespace
	{
		// camera.spin の設定(検証用の連続回転と平行移動)。
		struct CameraSpin final
		{
			float yawRadPerSec{ 0.0f };
			float pitchRadPerSec{ 0.0f };
			Vector3f moveWorldPerSec{ 0.0f, 0.0f, 0.0f }; // ワールド軸, 単位/s
		};
		CameraSpin g_spin{};

		// camera.set x y z [yawDeg pitchDeg] [fovDeg] — 省略した成分は現在値を維持する。
		zen::ConsoleCommand g_cmdCameraSet{
			u8"camera.set",
			u8"視点を正確に設定(再現/比較用)。 camera.set x y z [yawDeg pitchDeg] [fovDeg]",
			[](Span<const StringView> args)
			{
				if (ConsoleTargets().viewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.set] ビューポート未初期化");
					return;
				}
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				(void)ConsoleTargets().viewportClient->GetCameraPose(position, yaw, pitch, fov); // 現在値をベースに部分更新
				if (args.size() < 3)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.set] 引数不足。 camera.set x y z [yawDeg pitchDeg] [fovDeg]");
					return;
				}
				position = Vector3f{ ParseFloatOr(args[0], position.GetX()),
					ParseFloatOr(args[1], position.GetY()), ParseFloatOr(args[2], position.GetZ()) };
				if (args.size() >= 5)
				{
					yaw = Math::DegreesToRadians(ParseFloatOr(args[3], Math::RadiansToDegrees(yaw)));
					pitch = Math::DegreesToRadians(ParseFloatOr(args[4], Math::RadiansToDegrees(pitch)));
				}
				if (args.size() >= 6)
				{
					fov = Math::DegreesToRadians(ParseFloatOr(args[5], Math::RadiansToDegrees(fov)));
				}
				ConsoleTargets().viewportClient->SetCameraPose(position, yaw, pitch, fov);
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.set] pos=({X},{Y},{Z}) yaw={Yaw} pitch={Pitch} fov={Fov}",
					position.GetX(), position.GetY(), position.GetZ(), Math::RadiansToDegrees(yaw), Math::RadiansToDegrees(pitch), Math::RadiansToDegrees(fov));
			}
		};

		// camera.spin [yawDegPerSec pitchDegPerSec] — 自由カメラを毎フレーム回し続ける(テンポラル系の残像/再投影の
		// 検証用。連続移動は camera.set の瞬間移動=カメラカットでは再現できない)。引数なし/0 0 で停止。
		zen::ConsoleCommand g_cmdCameraSpin{
			u8"camera.spin",
			u8"自由カメラを回し/動かし続ける(検証用)。 camera.spin [yawDegPerSec pitchDegPerSec [vx vy vz]]",
			[](Span<const StringView> args)
			{
				g_spin.yawRadPerSec = args.size() >= 1 ? Math::DegreesToRadians(ParseFloatOr(args[0], 0.0f)) : 0.0f;
				g_spin.pitchRadPerSec = args.size() >= 2 ? Math::DegreesToRadians(ParseFloatOr(args[1], 0.0f)) : 0.0f;
				g_spin.moveWorldPerSec = Vector3f{
					args.size() >= 3 ? ParseFloatOr(args[2], 0.0f) : 0.0f,
					args.size() >= 4 ? ParseFloatOr(args[3], 0.0f) : 0.0f,
					args.size() >= 5 ? ParseFloatOr(args[4], 0.0f) : 0.0f };
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.spin] yaw={Yaw} deg/s pitch={Pitch} deg/s move=({X},{Y},{Z})/s",
					Math::RadiansToDegrees(g_spin.yawRadPerSec), Math::RadiansToDegrees(g_spin.pitchRadPerSec),
					g_spin.moveWorldPerSec.GetX(), g_spin.moveWorldPerSec.GetY(), g_spin.moveWorldPerSec.GetZ());
			}
		};

		// camera.get — 現在の視点を print(良い視点を飛んで探し、数値を控えて再現するため)。
		zen::ConsoleCommand g_cmdCameraGet{
			u8"camera.get",
			u8"現在の視点を出力(camera.set にそのまま渡せる形式)",
			[](Span<const StringView>)
			{
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				if (ConsoleTargets().viewportClient == nullptr || !ConsoleTargets().viewportClient->GetCameraPose(position, yaw, pitch, fov))
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.get] 視点を取得できません");
					return;
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.get] camera.set {X} {Y} {Z} {Yaw} {Pitch} {Fov}",
					position.GetX(), position.GetY(), position.GetZ(),
					Math::RadiansToDegrees(yaw), Math::RadiansToDegrees(pitch), Math::RadiansToDegrees(fov));
			}
		};

		// camera.target <entityName|-> [blendSeconds] — 実行中に映すカメラ Entity を明示する(CameraDirector::SetTarget)。
		// "-" でターゲット解除(自動=最初の CameraComponent へ戻る)。秒省略=カット(履歴リセット)。
		zen::ConsoleCommand g_cmdCameraTarget{
			u8"camera.target",
			u8"実行中に映すカメラ Entity を指定。 camera.target <entityName|-> [blendSeconds](省略=カット)",
			[](Span<const StringView> args)
			{
				if (ConsoleTargets().gameViewportClient == nullptr || ConsoleTargets().gameWorld == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.target] 実行モードではありません");
					return;
				}
				CameraDirector* const director{ ConsoleTargets().gameViewportClient->Director() };
				if (director == nullptr || args.size() < 1)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.target] 引数不足。 camera.target <entityName|-> [blendSeconds]");
					return;
				}
				const float seconds{ args.size() >= 2 ? ParseFloatOr(args[1], 0.0f) : 0.0f };
				const CameraTransitionSpec spec{ CameraTransitionSpec::Blend(seconds) };
				if (args[0] == StringView{ u8"-" })
				{
					director->ClearTarget(spec);
					ZEN_LOG(LogEngineLoop, Info, u8"[camera.target] ターゲット解除(自動選択へ) blend={Sec}s", seconds);
					return;
				}
				const std::string name{ reinterpret_cast<const char*>(args[0].data()), args[0].size() };
				for (Entity& entity : ConsoleTargets().gameWorld->Entities())
				{
					if (entity.GetName() == name)
					{
						director->SetTarget(entity.GetId(), spec);
						ZEN_LOG(LogEngineLoop, Info, u8"[camera.target] {Name} blend={Sec}s", args[0], seconds);
						return;
					}
				}
				ZEN_LOG(LogEngineLoop, Warning, u8"[camera.target] Entity が見つかりません: {Name}", args[0]);
			}
		};

		// camera.cut — 実行中の視点に明示の不連続を入れる(テンポラル履歴のリセット検証用)。
		zen::ConsoleCommand g_cmdCameraCut{
			u8"camera.cut",
			u8"実行中の視点にカット(不連続)を入れる=テンポラル履歴をリセット",
			[](Span<const StringView>)
			{
				CameraDirector* const director{ ConsoleTargets().gameViewportClient != nullptr ? ConsoleTargets().gameViewportClient->Director() : nullptr };
				if (director == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.cut] 実行モードではありません");
					return;
				}
				director->Cut();
				ZEN_LOG(LogEngineLoop, Info, u8"[camera.cut] serial={Serial}", director->Frame().cameraCutSerial + 1u);
			}
		};

		// camera.frameselected — 選択エンティティをビューポートに収める(F キー)。エディタのパネル
		// (Outliner/Details)にフォーカスがあるとき、エディタがこのコマンドを送って要求を積む
		// (ビューポートにフォーカスがあるときは client が OnKey で直接拾う)。bounds 計算とカメラ移動は
		// 次フレームの EditorPickingSubsystem が行う(選択と World を持つのはそちら)。
		zen::ConsoleCommand g_cmdCameraFrameSelected{
			u8"camera.frameselected",
			u8"選択エンティティをビューポートに収める(F)",
			[](Span<const StringView>)
			{
				if (ConsoleTargets().viewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[camera.frameselected] ビューポート未初期化");
					return;
				}
				ConsoleTargets().viewportClient->RequestFrameSelected();
			}
		};

		// scene.snaptofloor — 選択エンティティを床へスナップ(End キー)。経路は camera.frameselected と同じ
		// (パネルにフォーカスがあるときエディタが送る。ビューポート内では client が OnKey で直接拾う)。
		zen::ConsoleCommand g_cmdSceneSnapToFloor{
			u8"scene.snaptofloor",
			u8"選択エンティティを直下の床(地形/メッシュ上面)へスナップする(End)",
			[](Span<const StringView>)
			{
				if (ConsoleTargets().viewportClient == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[scene.snaptofloor] ビューポート未初期化");
					return;
				}
				ConsoleTargets().viewportClient->RequestSnapSelectionToFloor();
			}
		};
	}

	void TickCameraConsole(const double timeSeconds)
	{
		// camera.spin: 自由カメラを連続回転(テンポラル検証用)。dt は壁時計の差分(初回はスキップ)。
		if ((g_spin.yawRadPerSec != 0.0f || g_spin.pitchRadPerSec != 0.0f || g_spin.moveWorldPerSec.LengthSquared() > 0.0f)
			&& ConsoleTargets().viewportClient != nullptr)
		{
			static double lastSpinTime{ -1.0 };
			if (lastSpinTime >= 0.0)
			{
				const float dt{ static_cast<float>(std::clamp(timeSeconds - lastSpinTime, 0.0, 0.1)) };
				Vector3f position{};
				float yaw{ 0.0f };
				float pitch{ 0.0f };
				float fov{ 0.0f };
				(void)ConsoleTargets().viewportClient->GetCameraPose(position, yaw, pitch, fov);
				position = position + g_spin.moveWorldPerSec * dt;
				ConsoleTargets().viewportClient->SetCameraPose(position, yaw + g_spin.yawRadPerSec * dt, pitch + g_spin.pitchRadPerSec * dt, fov);
			}
			lastSpinTime = timeSeconds;
		}
	}
}
