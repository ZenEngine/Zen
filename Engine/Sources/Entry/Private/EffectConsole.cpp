#include "EffectConsole.h"

#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldContext.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/RenderScene.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <utility>

#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEffectConsole, Info, All);

		WorldContext* g_worlds{ nullptr };
		ResourceManager* g_resources{ nullptr };
		IViewportClient* g_viewportClient{ nullptr };

		/** effect.spawn で出した Entity(周回移動の対象を含む)。 */
		struct SpawnedEffect final
		{
			EntityHandle entity{};
			World* world{ nullptr };
			Vector3f center{};
			float radius{ 0.0f };      // > 0 なら水平に周回する(移動する発生源の検証)
			float angularSpeed{ 0.0f }; // rad/s
			float angle{ 0.0f };
		};
		std::vector<SpawnedEffect> g_spawned{};

		// effect.record: 統計を記録して JSON に書き出す(effect.simulate が使う)。
		struct Recording final
		{
			bool active{ false };
			std::u8string path{};
			std::map<std::pair<uint64_t, uint32_t>, EffectStats> samples{}; // (instance, step) → 統計(重複なし・順序付き)
		};
		Recording g_recording{};

		[[nodiscard]] EffectFeature* ActiveEffectFeature()
		{
			if (g_worlds == nullptr)
			{
				return nullptr;
			}
			WorldRenderAttachment* render{ g_worlds->Active().Subsystems().Get<WorldRenderAttachment>() };
			return render != nullptr ? &render->Scene().GetEffectFeature() : nullptr;
		}

		void AppendFloat(std::string& out, float v)
		{
			char buffer[32];
			if (!std::isfinite(v))
			{
				out += "null";
				return;
			}
			std::snprintf(buffer, sizeof(buffer), "%.6g", static_cast<double>(v));
			out += buffer;
		}

		void AppendVector(std::string& out, const Vector3f& v)
		{
			out += '[';
			AppendFloat(out, v.GetX());
			out += ',';
			AppendFloat(out, v.GetY());
			out += ',';
			AppendFloat(out, v.GetZ());
			out += ']';
		}

		/** 記録を JSON で書き出す(C# の effect.simulate が読む。形は EffectSimulateHandler と一致させる)。 */
		void WriteRecording()
		{
			if (!g_recording.active)
			{
				return;
			}
			g_recording.active = false;
			if (EffectFeature* feature{ ActiveEffectFeature() })
			{
				feature->SetStatsEnabled(false);
			}
			std::string json{ "{\"samples\":[" };
			bool first{ true };
			for (const auto& [key, stats] : g_recording.samples)
			{
				if (!first)
				{
					json += ',';
				}
				first = false;
				json += "{\"instance\":" + std::to_string(stats.instance) + ",\"step\":" + std::to_string(stats.step) + ",\"time\":";
				AppendFloat(json, stats.time);
				json += ",\"parts\":[";
				for (size_t i = 0; i < stats.parts.size(); ++i)
				{
					const EffectPartStats& part{ stats.parts[i] };
					if (i > 0)
					{
						json += ',';
					}
					json += "{\"capacity\":" + std::to_string(part.capacity) + ",\"alive\":" + std::to_string(part.alive)
						+ ",\"dead\":" + std::to_string(part.dead) + ",\"spawned\":" + std::to_string(part.spawned)
						+ ",\"nan\":" + std::to_string(part.nanCount) + ",\"boundsMin\":";
					if (part.hasBounds) { AppendVector(json, part.boundsMin); } else { json += "null"; }
					json += ",\"boundsMax\":";
					if (part.hasBounds) { AppendVector(json, part.boundsMax); } else { json += "null"; }
					json += '}';
				}
				json += "],\"channels\":[";
				for (size_t i = 0; i < stats.channels.size(); ++i)
				{
					const EffectChannelStats& channel{ stats.channels[i] };
					if (i > 0)
					{
						json += ',';
					}
					json += "{\"written\":" + std::to_string(channel.written) + ",\"overflow\":" + std::to_string(channel.overflow)
						+ ",\"droppedByGeneration\":" + std::to_string(channel.droppedByGeneration) + '}';
				}
				json += "]}";
			}
			json += "]}";

			std::ofstream file{ std::filesystem::path{ g_recording.path }, std::ios::binary | std::ios::trunc };
			if (file)
			{
				file.write(json.data(), static_cast<std::streamsize>(json.size()));
				file.close();
				ZEN_LOG(LogEffectConsole, Info, u8"[effect.record] {Count} サンプルを書き出しました: {Path}",
					static_cast<uint32_t>(g_recording.samples.size()), g_recording.path.c_str());
			}
			else
			{
				ZEN_LOG(LogEffectConsole, Error, u8"[effect.record] 書き出せません: {Path}", g_recording.path.c_str());
			}
			g_recording.samples.clear();
		}

		// effect.record <json path> — 以後の統計を記録する(effect.record.stop か終了時に書き出す)。
		zen::ConsoleCommand g_cmdEffectRecord{
			u8"effect.record",
			u8"エフェクトの統計(生存数・bounds・NaN・Channel)を記録し、停止時/終了時に JSON へ書き出す。 effect.record <json path>",
			[](Span<const StringView> args)
			{
				if (args.empty())
				{
					ZEN_LOG(LogEffectConsole, Warning, u8"[effect.record] 引数不足。 effect.record <json path>");
					return;
				}
				g_recording.active = true;
				g_recording.path = std::u8string{ args[0].data(), args[0].size() };
				g_recording.samples.clear();
				if (EffectFeature* feature{ ActiveEffectFeature() })
				{
					feature->SetStatsEnabled(true);
				}
			}
		};

		zen::ConsoleCommand g_cmdEffectRecordStop{
			u8"effect.record.stop",
			u8"effect.record を止めて JSON を書き出す",
			[](Span<const StringView>) { WriteRecording(); }
		};

		// effect.stats — 最新の統計をログへ出す(一度だけ。以後の読み戻しも有効にする)。
		zen::ConsoleCommand g_cmdEffectStats{
			u8"effect.stats",
			u8"エフェクトの最新の統計をログへ出す(初回は読み戻しを有効にするだけ。数フレーム後にもう一度)",
			[](Span<const StringView>)
			{
				EffectFeature* feature{ ActiveEffectFeature() };
				if (feature == nullptr)
				{
					return;
				}
				feature->SetStatsEnabled(true);
				std::vector<EffectStats> stats{};
				feature->CollectStats(stats);
				for (const EffectStats& s : stats)
				{
					for (size_t i = 0; i < s.parts.size(); ++i)
					{
						const EffectPartStats& p{ s.parts[i] };
						ZEN_LOG(LogEffectConsole, Info, u8"[effect.stats] instance={Instance} step={Step} part={Part} alive={Alive}/{Capacity} spawned={Spawned} nan={Nan}",
							s.instance, s.step, static_cast<uint32_t>(i), p.alive, p.capacity, p.spawned, p.nanCount);
					}
					for (size_t i = 0; i < s.channels.size(); ++i)
					{
						const EffectChannelStats& c{ s.channels[i] };
						ZEN_LOG(LogEffectConsole, Info, u8"[effect.stats] instance={Instance} channel={Channel} written={Written} overflow={Overflow} dropped={Dropped}",
							s.instance, static_cast<uint32_t>(i), c.written, c.overflow, c.droppedByGeneration);
					}
				}
			}
		};

		// effect.spawn <cooked の絶対パス> [距離 m] [周回半径 m] [周回速度 deg/s]
		zen::ConsoleCommand g_cmdEffectSpawn{
			u8"effect.spawn",
			u8"エフェクトをカメラ前方に置く(検証用)。 effect.spawn <cooked path> [distance|origin] [orbitRadius] [orbitDegPerSec]",
			[](Span<const StringView> args)
			{
				if (g_worlds == nullptr || g_resources == nullptr)
				{
					ZEN_LOG(LogEffectConsole, Warning, u8"[effect.spawn] 未初期化");
					return;
				}
				if (args.empty())
				{
					ZEN_LOG(LogEffectConsole, Warning, u8"[effect.spawn] 引数不足。 effect.spawn <cooked path> [distance] [orbitRadius] [orbitDegPerSec]");
					return;
				}
				const std::u8string path{ args[0].data(), args[0].size() };
				const ResourceId id{ g_resources->RegisterAssetFile(path.c_str()) };
				if (!id.IsValid())
				{
					ZEN_LOG(LogEffectConsole, Warning, u8"[effect.spawn] 登録できません: {Path}", path.c_str());
					return;
				}
				g_resources->RequestRoots(Span<const ResourceId>{ &id, 1 });

				// 2 つ目の引数が "origin" ならワールド原点に置く(effect.simulate: bounds を Effect ローカルで測るため)。
				const bool atOrigin{ args.size() >= 2 && args[1] == StringView{ u8"origin" } };
				const float distance{ args.size() >= 2 && !atOrigin ? ParseFloatOr(args[1], 3.0f) : 3.0f };
				Vector3f center{ 0.0f, 0.0f, 0.0f };
				if (g_viewportClient != nullptr && !atOrigin)
				{
					const CameraState& camera{ g_viewportClient->Camera() };
					center = camera.position + camera.Forward() * distance;
				}

				World& world{ g_worlds->Active() };
				SpawnedEffect spawned{};
				spawned.entity = world.CreateEntity("effect");
				spawned.world = &world;
				spawned.center = center;
				spawned.radius = args.size() >= 3 ? ParseFloatOr(args[2], 0.0f) : 0.0f;
				spawned.angularSpeed = args.size() >= 4 ? ParseFloatOr(args[3], 90.0f) * 3.14159265f / 180.0f : 1.5707963f;

				Entity* entity{ world.GetEntity(spawned.entity) };
				entity->AddComponent(new TransformComponent());
				entity->AddComponent(new EffectComponent());
				entity->FindComponentByType<TransformComponent>()->SetLocalTransform(
					center + Vector3f{ spawned.radius, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				TResourcePtr<ResEffect> effect{};
				effect.SetResourceId(id);
				entity->FindComponentByType<EffectComponent>()->SetEffect(effect);
				world.NotifyEntityReady(spawned.entity);
				g_spawned.push_back(spawned);
				ZEN_LOG(LogEffectConsole, Info, u8"[effect.spawn] {Path} at ({X},{Y},{Z}) orbit={Radius}m",
					path.c_str(), center.GetX(), center.GetY(), center.GetZ(), spawned.radius);
			}
		};

		// effect.input <name> <x> [y z w] — effect.spawn で置いた全エフェクトの Input を上書きする(C# の Effect.SetInput と同じ経路)。
		zen::ConsoleCommand g_cmdEffectInput{
			u8"effect.input",
			u8"effect.spawn で置いたエフェクトの Input を上書きする。 effect.input <name> <x> [y z w]",
			[](Span<const StringView> args)
			{
				if (args.size() < 2)
				{
					ZEN_LOG(LogEffectConsole, Warning, u8"[effect.input] 引数不足。 effect.input <name> <x> [y z w]");
					return;
				}
				const std::u8string name{ args[0].data(), args[0].size() };
				const uint32_t hash{ ResEffect::InputNameHash(name.c_str()) };
				float v[4]{ 0.0f, 0.0f, 0.0f, 0.0f };
				for (size_t i = 1; i < args.size() && i <= 4; ++i)
				{
					v[i - 1] = ParseFloatOr(args[i], 0.0f);
				}
				uint32_t count{ 0 };
				for (const SpawnedEffect& spawned : g_spawned)
				{
					Entity* entity{ spawned.world != nullptr ? spawned.world->GetEntity(spawned.entity) : nullptr };
					if (EffectComponent* effect{ entity != nullptr ? entity->FindComponentByType<EffectComponent>() : nullptr })
					{
						effect->SetInput(hash, v[0], v[1], v[2], v[3]);
						++count;
					}
				}
				ZEN_LOG(LogEffectConsole, Info, u8"[effect.input] {Name} = ({X},{Y},{Z},{W}) → {Count} 個", name.c_str(), v[0], v[1], v[2], v[3], count);
			}
		};

		zen::ConsoleCommand g_cmdEffectClear{
			u8"effect.clear",
			u8"effect.spawn で置いたエフェクトを全部消す",
			[](Span<const StringView>)
			{
				for (const SpawnedEffect& spawned : g_spawned)
				{
					if (spawned.world != nullptr)
					{
						spawned.world->DestroyEntity(spawned.entity);
					}
				}
				ZEN_LOG(LogEffectConsole, Info, u8"[effect.clear] {Count} 個", static_cast<uint32_t>(g_spawned.size()));
				g_spawned.clear();
			}
		};
	}

	void SetEffectConsoleTargets(WorldContext* worlds, ResourceManager* resources, IViewportClient* viewportClient)
	{
		if (worlds == nullptr)
		{
			WriteRecording(); // 終了時に記録を書き出す(--exit-frame で終わる effect.simulate の経路)
		}
		g_worlds = worlds;
		g_resources = resources;
		g_viewportClient = viewportClient;
		if (worlds == nullptr)
		{
			g_spawned.clear(); // world が消える = ハンドルは無効
		}
	}

	void TickEffectConsole(const float deltaSeconds)
	{
		if (g_recording.active)
		{
			if (EffectFeature* feature{ ActiveEffectFeature() })
			{
				feature->SetStatsEnabled(true);
				std::vector<EffectStats> stats{};
				feature->CollectStats(stats);
				for (EffectStats& sample : stats)
				{
					const std::pair<uint64_t, uint32_t> key{ sample.instance, sample.step };
					g_recording.samples.emplace(key, std::move(sample));
				}
			}
		}

		for (SpawnedEffect& spawned : g_spawned)
		{
			if (spawned.radius <= 0.0f || spawned.world == nullptr)
			{
				continue;
			}
			Entity* entity{ spawned.world->GetEntity(spawned.entity) };
			TransformComponent* transform{ entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				continue;
			}
			spawned.angle += spawned.angularSpeed * deltaSeconds;
			const Vector3f offset{ std::cos(spawned.angle) * spawned.radius, 0.0f, std::sin(spawned.angle) * spawned.radius };
			transform->SetLocalTransform(spawned.center + offset, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		}
	}
}
