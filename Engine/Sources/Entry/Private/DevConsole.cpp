#include "EngineConsole.h"
#include "EngineLoopLog.h"
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldContext.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zen
{
	namespace
	{
#if !ZEN_BUILD_RETAIL
		// debug.crash <av|abort|check> — わざと落とす(開発用。Retail には無い)。クラッシュ時の診断・ダンプ収集の仕組み
		// (無人実行のクラッシュハンドラ・ミニダンプ・RenderCheck の失敗報告)を、GoogleTest を通さない実際のプロセスで確かめるため。
		zen::ConsoleCommand g_cmdDebugCrash{
			u8"debug.crash",
			u8"わざと落とす(開発用)。 debug.crash av(アクセス違反)| abort | check(Check 失敗)",
			[](Span<const StringView> args)
			{
				const StringView kind{ args.empty() ? StringView{ u8"av" } : args[0] };
				ZEN_LOG(LogEngineLoop, Warning, u8"[debug.crash] {Kind} で落とします(開発用コマンド)", kind);
				Logger::Flush();
				if (kind == StringView{ u8"abort" })
				{
					std::abort();
				}
				if (kind == StringView{ u8"check" })
				{
					ZEN_CHECK_MSG(false, u8"debug.crash check");
				}
				volatile int32_t* const pointer{ nullptr };
				*pointer = 1;
			} };
#endif

		// asset.reload — 資産の再ロード(エディタの保存 → 再 cook → パス再送と同じ経路 = RenderSceneBinder::OnAssetPathRegistered)。
		// 開発・検証用: 再ロード中に旧世代で描き続けること、新しい世代が読めないとき旧世代を維持することを実機で確かめる。
		zen::ConsoleCommand g_cmdAssetReload{
			u8"asset.reload",
			u8"資産を再ロードする(アクティブな World の描画結線で)。 asset.reload <guid> [新しい絶対パス](パスを渡すと先に登録を差し替える。"
			u8"存在しないパスで読み込み失敗を起こせる)",
			[](Span<const StringView> args)
			{
				if (ConsoleTargets().resources == nullptr || ConsoleTargets().worlds == nullptr || args.empty())
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[asset.reload] 未初期化か引数不足。 asset.reload <guid> [path]");
					return;
				}
				const std::optional<Guid> guid{ Guid::TryParse(std::u8string_view{ args[0].GetData(), args[0].Len() }) };
				if (!guid)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[asset.reload] Guid を読めません");
					return;
				}
				if (args.size() >= 2)
				{
					ConsoleTargets().resources->RegisterAssetPath(ResourceId{ *guid }, std::u8string{ args[1].GetData(), args[1].Len() });
				}
				WorldRenderAttachment* render{ ConsoleTargets().worlds->Active().Subsystems().Get<WorldRenderAttachment>() };
				if (render == nullptr)
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[asset.reload] アクティブな World に描画結線がありません");
					return;
				}
				render->Binding().OnAssetPathRegistered(*guid);
				ZEN_LOG(LogEngineLoop, Info, u8"[asset.reload] {Guid}", guid->ToString().GetData());
			}
		};

		// entity.hide — StaticMesh 資産の guid か Entity 名の部分一致で、アクティブな World の Entity の永続可視フラグを切り替える
		// (World::SetVisible = 描画結線の入口で落ちる。影・RT シーンからも消える)。計測用: 資産を隠した差分で資産別の GPU 時間を出す
		// (Docs/Design/MeshletCookQuality.md §46)。
		zen::ConsoleCommand g_cmdEntityHide{
			u8"entity.hide",
			u8"StaticMesh 資産の guid か Entity 名の部分一致で Entity を隠す / 戻す。 entity.hide <guid|名前>[,<guid|名前>...] [0|1](省略 = 0 = 隠す)",
			[](Span<const StringView> args)
			{
				if (ConsoleTargets().worlds == nullptr || args.empty())
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[entity.hide] 未初期化か引数不足。 entity.hide <guid|名前>[,...] [0|1]");
					return;
				}
				const bool visible{ args.size() >= 2 && ParseFloatOr(args[1], 0.0f) != 0.0f };
				struct Key final
				{
					std::string name{};
					std::optional<Guid> guid{};
				};
				std::vector<Key> keys{};
				{
					const std::string_view list{ reinterpret_cast<const char*>(args[0].GetData()), args[0].Len() };
					size_t begin{ 0 };
					while (begin <= list.size())
					{
						const size_t end{ list.find(',', begin) };
						const std::string_view item{ list.substr(begin, end == std::string_view::npos ? std::string_view::npos : end - begin) };
						if (!item.empty())
						{
							Key key{};
							key.name = std::string{ item };
							key.guid = Guid::TryParse(std::u8string_view{ reinterpret_cast<const char8_t*>(item.data()), item.size() });
							keys.push_back(std::move(key));
						}
						if (end == std::string_view::npos)
						{
							break;
						}
						begin = end + 1;
					}
				}
				World& world{ ConsoleTargets().worlds->Active() };
				uint32_t matched{ 0 };
				uint32_t changed{ 0 };
				uint32_t total{ 0 };
				for (StaticMeshComponent* mesh : world.ComponentsOf<StaticMeshComponent>())
				{
					Entity* owner{ world.GetEntity(mesh->GetOwner()) };
					if (owner == nullptr)
					{
						continue;
					}
					if (total < 3)
					{
						// 鍵の書き方(guid の形式・名前)を確かめる手がかり。
						ZEN_LOG(LogEngineLoop, Info, u8"[entity.hide] 例 {Name} {Guid}", reinterpret_cast<const char8_t*>(owner->GetName().c_str()),
							mesh->Mesh().GetResourceId().ToString().GetData());
					}
					++total;
					bool hit{ false };
					for (const Key& key : keys)
					{
						hit = key.guid ? (mesh->Mesh().GetResourceId() == *key.guid) : (owner->GetName().find(key.name) != std::string::npos);
						if (hit)
						{
							break;
						}
					}
					if (!hit)
					{
						continue;
					}
					++matched;
					if (owner->IsVisible() != visible)
					{
						world.SetVisible(owner->GetId(), visible);
						++changed;
					}
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[entity.hide] keys {Keys} components {Total} matched {Matched} changed {Changed} visible {Visible}",
					static_cast<uint32_t>(keys.size()), total, matched, changed, visible ? 1u : 0u);
			}
		};
	}
}
