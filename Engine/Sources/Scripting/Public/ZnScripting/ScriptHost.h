#pragma once
#include <ZnScripting/ScriptingApi.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnEngine/Entity/WorldClone.h> // EntityIdRemap(二世界 PIE の写像)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <memory>
#include <string>

namespace zen
{
	class IWindowEventListener;
	class ResourceManager;
	class ScriptComponentSink;
	class TickScheduler;
	class World;

	/** ScriptHost の起動設定。パスは全て UTF-8 絶対パス。 */
	struct ScriptHostDesc final
	{
		/** ZenManaged.dll / runtimeconfig の置き場。空 = exe から既定解決(<binaries>/managed)。 */
		std::u8string managedDirectory{};
		/** ゲームスクリプトアセンブリ(Game.dll)。空 = 未ロード(ZenManaged 組み込み型のみ)。 */
		std::u8string gameAssemblyPath{};
	};

	/**
	* C# スクリプティングホスト。CoreCLR(.NET)を in-process で起動し(nethost/hostfxr)、
	* managed 側 `ZenManaged.ScriptHost` と関数ポインタ表を交換する。
	*
	* - **境界規律**: 毎フレームの native→managed 横断は Update 1 回(TickGroup::Update に自前 tick を登録)。
	*   スクリプトのディスパッチ(仮想呼び出し)は managed 世界の内側で完結する。
	* - **寿命**: CoreCLR はプロセスから unload できないため、Shutdown は managed 側の停止
	*   (watcher/インスタンス破棄)+ tick 解除のみ。ゲームアセンブリ(Game.dll)だけが
	*   collectible ALC でリロード可能(managed 側が file watch → フレーム境界で差し替え)。
	* - **スレッド**: 全公開 API はゲームスレッド専用。
	* - Initialize 失敗(ZenManaged 未ビルド/ランタイム無し)は false を返すだけ=スクリプト無しで続行できる。
	*/
	class ZNSCRIPTING_API ScriptHost final
	{
	public:
		ScriptHost(World& world, TickScheduler& tickScheduler);
		~ScriptHost();

		ScriptHost(const ScriptHost&) = delete;
		ScriptHost& operator=(const ScriptHost&) = delete;

		/** CoreCLR 起動+ZenManaged ブート+(あれば)Game.dll ロード+Update tick 登録。 */
		[[nodiscard]] bool Initialize(const ScriptHostDesc& desc);

		/** managed 側の停止+tick 解除(冪等)。EngineLoop::Shutdown が World 破棄より前に呼ぶ。 */
		void Shutdown();

		[[nodiscard]] bool IsRunning() const noexcept;

		/**
		* SceneSync からの結線口(World へ添付する ScriptComponentSink 実装)を作る。
		* 合成ルートが `world.Subsystems().RegisterInstance<ScriptComponentSink>(...)` に渡す。
		* sink は本ホストへ転送するだけ(ホストより先に detach すること)。
		*/
		[[nodiscard]] std::unique_ptr<ScriptComponentSink> CreateSink();

		/**
		* スクリプトがエンティティ(transform 等)を書き換えた時のフック。合成ルートが描画 push
		* (RenderSceneBinder::SyncEntity)を結線する(Scripting は Renderer 層を知らない)。
		*/
		void SetEntityMutatedCallback(InplaceFunction<void(EntityId)> callback);

		/** スクリプト型の schema JSON(エディタ統合用)を書き出す。ホスト未起動は false。 */
		bool WriteSchemaJson(const char8_t* outPath);

		/**
		* アセット API(AssetRef.Load/GetState)の接続先を設定する(合成ルートが注入。非所有)。
		* 未設定のままでも動く(スクリプトのアセット API が失敗/Unknown を返すだけ=ヘッドレステスト)。
		*/
		void SetResourceManager(ResourceManager& resources);

		/**
		* スクリプト用の入力状態トラッカー(InputRouter の下流に登録する。静的寿命=解除不要)。
		* 合成ルートが `UiApplication::AddInputListener` へ渡す。イベントは消費しない(状態記録のみ)。
		*/
		[[nodiscard]] static IWindowEventListener& InputListener() noexcept;

		/** play mode の切替(コンソール script.stop と同じ素の切替)。edit=OnUpdate 停止、遷移で OnEnable/OnDisable。 */
		void SetPlayMode(bool playing);

		/**
		* 二世界 PIE(item 2): 実行モードへ入る。editor world のスクリプトインスタンスを、複製した
		* gameWorld の対応エンティティ(remap)へ移送する(managed 保持の blob から再生成)。以後 native api は
		* gameWorld へ解決し(active world 切替)、editor world は編集状態のまま凍結される。play mode も有効化。
		* remap は CloneWorld の戻り値(src=editor / dst=game)。
		*/
		void EnterPlay(World& gameWorld, Span<const EntityIdRemap> remap);

		/**
		* 二世界 PIE(item 2): 編集モードへ戻る。gameWorld 側のインスタンスを破棄し、editor world の
		* インスタンスを退避 blob から復元する(active world を editor へ戻す)。EnterPlay と対称・冪等。
		*/
		void ExitPlay();

		// 内部実装(定義は cpp)。native api コールバック(素の C 関数)が参照するため型名だけ public。
		struct Impl;

	private:
		std::unique_ptr<Impl> _impl;
	};
}
