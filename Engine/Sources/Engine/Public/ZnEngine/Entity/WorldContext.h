#pragma once
#include <ZnEngine/Entity/World.h>
#include <memory>

namespace zen
{
	/**
	* 編集用 World(authored=EditorWorld)と実行用 World(play 中のみ=GameWorld)を束ね、
	* 「アクティブな World」を解決する継ぎ目。
	*
	* 使い分け契約(重要):
	*  - 編集系(SceneSync / EditorPicking など authored 状態を読み書きするもの)は **必ず Editor()**。
	*  - camera / 描画ループは **Active()**(play 中は GameWorld、編集中は EditorWorld)。
	*
	* 現段階では GameWorld を生成しない(Active() は常に EditorWorld=挙動不変)。play/stop での
	* GameWorld 生成・破棄(EditorWorld のクローン)は後続ステップで EngineLoop が足す。
	*/
	class WorldContext
	{
	public:
		WorldContext() = default;

		WorldContext(const WorldContext&) = delete;
		WorldContext& operator=(const WorldContext&) = delete;

		/** 編集用 World(authored)。SceneSync/EditorPicking など編集系は必ずこれ。 */
		[[nodiscard]] World& Editor() noexcept { return _editorWorld; }
		[[nodiscard]] const World& Editor() const noexcept { return _editorWorld; }

		/** 実行用 World(play 中のみ生成。編集中は nullptr)。 */
		[[nodiscard]] World* Game() noexcept { return _gameWorld.get(); }
		[[nodiscard]] const World* Game() const noexcept { return _gameWorld.get(); }

		/** アクティブ World: play 中は GameWorld、そうでなければ EditorWorld。camera/描画はこれを見る。 */
		[[nodiscard]] World& Active() noexcept { return _gameWorld ? *_gameWorld : _editorWorld; }
		[[nodiscard]] const World& Active() const noexcept { return _gameWorld ? *_gameWorld : _editorWorld; }

		[[nodiscard]] bool IsPlaying() const noexcept { return _gameWorld != nullptr; }

		/**
		* play 用の GameWorld を新規生成して返す(合成ルート専用)。生成直後は空 = 呼び出し側が
		* per-world サブシステムを Register/Initialize し、EditorWorld からエンティティを複製する。
		* 既に存在する場合は作り直さず既存を返す(二重 play 防止は呼び出し側)。
		*/
		World& CreateGameWorld()
		{
			if (_gameWorld == nullptr)
			{
				_gameWorld = std::make_unique<World>();
			}
			return *_gameWorld;
		}

		/** GameWorld を破棄する(合成ルートが per-world サブシステムを Deinitialize してから呼ぶこと)。 */
		void DestroyGameWorld() noexcept
		{
			_gameWorld.reset();
		}

	private:
		// GameWorld の生成/破棄(EditorWorld のクローン+添付/破棄の順序)は合成ルート=EngineLoop が握る。
		friend class EngineLoop;

		World _editorWorld{};
		std::unique_ptr<World> _gameWorld{}; // play 中のみ。生成は後続ステップ
	};
}
