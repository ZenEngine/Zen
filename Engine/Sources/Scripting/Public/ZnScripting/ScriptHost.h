#pragma once
#include <ZnScripting/ScriptingApi.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/WorldClone.h> // EntityHandleRemap(二世界 PIE の写像)
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Containers/StringView.h>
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
		/** ZenManaged.dll / runtimeconfig の置き場。空 = 既定解決(exe の場所から <binaries>/managed)。 */
		std::u8string managedDirectory{};
		/** ゲームスクリプトアセンブリ(Game.dll)。空 = 未ロード(ZenManaged 組み込み型のみ)。 */
		std::u8string gameAssemblyPath{};
		/**
		* 起動直後に managed デバッガの attach をこの秒数まで待つ(0 = 待たない)。
		* 起動シーケンス(OnAddedToWorld 等)へブレークポイントを張りたいときの入口
		* (実行後の attach はコンソール `script.debugger` = Debugger.Launch)。
		*/
		int32_t waitForDebuggerSeconds{ 0 };
		/**
		* ユーザー設定のファイル(Settings.toml。Docs/Design/UserSettings.md §2)。空 = ファイル無し(既定値・メモリだけ)。
		* managed のブートの直後・ゲームアセンブリの前に読む。
		*/
		std::u8string userSettingsPath{};
		/** ユーザー設定の画面・画質をエンジンへ反映する(スタンドアロンのゲームだけ true。エディタ埋め込み・ヘッドレス・テストは false)。 */
		bool applyUserSettingsToEngine{ false };
		/**
		* .NET の診断の口(デバッガ・EventPipe・dotnet-trace などが外から繋がる IPC)を開くか。既定は Retail だけ閉じる。
		* ランタイムはプロセスに 1 回だけ載るので、効くのは最初の Initialize だけ。
		*/
#if ZEN_BUILD_RETAIL
		bool enableManagedDiagnostics{ false };
#else
		bool enableManagedDiagnostics{ true };
#endif
	};

	/** 起動時の窓の作り方(ユーザー設定から。Docs/Design/UserSettings.md §4)。 */
	struct ScriptBootSettings final
	{
		int32_t windowMode{ 0 }; // 0 = Windowed / 1 = Borderless(排他フルスクリーンは無い)
		int32_t width{ 1280 };
		int32_t height{ 720 };
		int32_t reserved{ 0 };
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

		/**
		* CoreCLR 起動+ZenManaged ブート+ユーザー設定の読み込み+(あれば)Game.dll ロード+Update tick 登録。
		* デバイス(RHI)より前に呼べる(描画・窓に触らない)。Game.dll を後で読むときは gameAssemblyPath を空にして LoadGameAssembly。
		*/
		[[nodiscard]] bool Initialize(const ScriptHostDesc& desc);

		/** ゲームアセンブリを読む(起動の段階 2。Initialize で渡さなかったとき)。失敗してもホストは生きる。 */
		bool LoadGameAssembly(StringView path);

		/** 起動時の窓の作り方をユーザー設定から得る。false = 既定の作り方(反映しない構成・失敗)。 */
		[[nodiscard]] bool QueryBootSettings(ScriptBootSettings& outSettings) const;

		/** メインの窓を作った(以後の画面の設定の変更は、実行中の窓へ反映する)。 */
		void NotifyMainWindowCreated();

		/** 実行中の窓の画面モード・大きさを変える口(合成ルートが結線。戻り 1 = 変えた / 0 = できない)。 */
		using WindowModeFn = int32_t (*)(void* user, int32_t windowMode, int32_t width, int32_t height);
		void SetWindowModeHandler(WindowModeFn fn, void* user);

		/** managed 側の停止+tick 解除(冪等)。EngineLoop::Shutdown が World 破棄より前に呼ぶ。 */
		void Shutdown();

		[[nodiscard]] bool IsRunning() const noexcept;

		/**
		* ゲームアセンブリのロード成功回数(0 = 未ロード)。ホットリロードが**実際に起きた**ことを
		* 観測する窓。「スクリプトが動き続けている」だけでは、watcher が不発でも成立してしまうため、
		* リロードの成否はこの世代番号で判定すること(壊れた DLL では増えない=現用が維持された証拠)。
		*/
		[[nodiscard]] int32_t GetAssemblyGeneration() const;

		/**
		* 固定ステップを 1 回スクリプトへ通知する(ネイティブのシミュレーション位相=物理が 1 ステップごとに呼ぶ)。
		* `world` がアクティブでなければ何もしない(PIE 中の EditorWorld からの呼び出しを弾く)。
		* これを使う側は必ず SetFixedStepExternallyDriven(true) を立てること。刻みが 2 本あると、
		* ヒッチのたびに「スクリプトの FixedStep 回数」と「物理ステップ回数」が独立にズレる。
		*/
		void FixedStep(const World& world, float deltaSeconds);

		/**
		* 固定ステップの駆動元。true = 上の FixedStep() だけで進む(ネイティブのシミュレーションが刻む)。
		* false(既定)= スクリプトホスト自前のアキュムレータ(物理を持たない世界・ヘッドレステスト)。
		*/
		void SetFixedStepExternallyDriven(bool driven);

		/**
		* SceneSync からの結線口(World へ添付する ScriptComponentSink 実装)を作る。
		* 合成ルートが `world.Subsystems().RegisterInstance<ScriptComponentSink>(...)` に渡す。
		* sink は本ホストへ転送するだけ(ホストより先に detach すること)。
		*/
		[[nodiscard]] std::unique_ptr<ScriptComponentSink> CreateSink();

		/**
		* スクリプトがエンティティ(transform 等)を書き換えた時の汎用フック(任意)。描画反映は
		* 各書き込み経路(セッター/ComponentFieldAccess/World::SetParent)の MarkChanged →
		* RenderSceneBinder の PreRender flush が自動で行うため、描画用途の結線は不要になった。
		*/
		void SetEntityMutatedCallback(InplaceFunction<void(EntityHandle)> callback);

		/**
		* スクリプト型の schema JSON(エディタ統合用)を書き出す。ホスト未起動は false。
		* includeSelfTestTypes = テスト用の組み込み型(ZenManaged.SelfTest*)も出す(schema の形を検証するテストだけ true)。
		*/
		bool WriteSchemaJson(const char8_t* outPath, bool includeSelfTestTypes = false);

		/**
		* アセット API(AssetRef.Load/GetState)の接続先を設定する(合成ルートが注入。非所有)。
		* 未設定のままでも動く(スクリプトのアセット API が失敗/Unknown を返すだけ=ヘッドレステスト)。
		*/
		void SetResourceManager(ResourceManager& resources);

		/**
		* C# へ毎フレーム渡すアクション入力 1 件(managed 側 ScriptActionState とレイアウト完全一致)。
		* nameHash = FNV-1a32(アクション名 UTF-8)。event は input::InputTriggerEvent の値。
		* player = ローカルプレイヤー番号(アクション評価はプレイヤー単位。C# は (player, nameHash) で引く)。
		*/
		struct ScriptActionState final
		{
			uint32_t nameHash;
			float x;
			float y;
			float z;
			uint8_t event;
			uint8_t active;
			uint8_t player;
			uint8_t padding;
		};

		/** アクション状態の供給元(合成ルートが InputSystem を橋渡しする)。戻り値=書いた個数。 */
		using ScriptActionSnapshotFn = int32_t (*)(void* user, ScriptActionState* out, int32_t capacity);

		/**
		* アクション入力の供給元を設定する(非所有。EngineLoop が InputSystem で結線する)。
		* 未設定のままでも動く(スクリプトのアクション API が「無し」を返すだけ=ヘッドレステスト)。
		*/
		void SetActionSnapshotProvider(ScriptActionSnapshotFn fn, void* user);

		/**
		* マッピングコンテキストの名前指定の積み降ろし(C# Input.SetContextActive)の届け先。
		* 戻り値=名前が見つかったか(1/0)。合成ルートが InputMappingSet で結線する(Scripting は Input 非依存のまま)。
		* 未設定なら C# 側は false を受け取るだけ(ヘッドレステスト)。
		*/
		using ScriptInputContextFn = int32_t (*)(void* user, int32_t playerIndex, const char* nameUtf8, int32_t active);
		void SetInputContextHandler(ScriptInputContextFn fn, void* user);
		/** アセット参照(InputMappingContext の Guid)指定版。 */
		using ScriptInputContextByIdFn = int32_t (*)(void* user, int32_t playerIndex, uint64_t guidLow, uint64_t guidHigh, int32_t active);
		void SetInputContextByIdHandler(ScriptInputContextByIdFn fn, void* user);

		/**
		* アクション入力の注入(C# PlayTestContext.Inject / input.inject。Docs/Design/GameVerificationLoop.md §4)の届け先。
		* 戻り値 = 1 注入した / 0 プレイヤーまたはアクションが無い。合成ルートが PlayerInput の InputSystem::Inject で結線する。
		*/
		using ScriptInputInjectFn = int32_t (*)(void* user, int32_t playerIndex, const char* nameUtf8, float x, float y, float z,
			uint32_t delayTicks, uint32_t holdTicks, int32_t pressedEvent);
		void SetInputInjectHandler(ScriptInputInjectFn fn, void* user);

		/**
		* ランタイム operation(Docs/Design/GameVerificationLoop.md §7.1)。C# 側のハンドラ(game.state / game.hash / playtest.run …)へ
		* 名前と params JSON を渡す。戻り値 = 1 受け付けた(応答は reply ハンドラへ後で/同期で届く)/ 0 C# に無い名前 / -1 ホスト未起動。
		*/
		int32_t InvokeRuntimeOperation(uint64_t requestId, const char8_t* nameUtf8, const char8_t* paramsJsonUtf8);
		/** C# からの応答の届け先(合成ルートが RuntimeOperationSubsystem::Reply へ結ぶ)。 */
		using RuntimeOperationReplyFn = void (*)(void* user, uint64_t requestId, int32_t ok, const char* resultJsonUtf8, const char* errorUtf8);
		void SetRuntimeOperationReplyHandler(RuntimeOperationReplyFn fn, void* user);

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
		* 移送の後に gameWorld を購読する(Entity の破棄・スクリプトのアンカーの追加/削除が managed へ届く)。
		* gameWorld は ExitPlay(または Shutdown)まで生きていること。
		*/
		void EnterPlay(World& gameWorld, Span<const EntityHandleRemap> remap, Span<const ComponentHandleRemap> components = {});

		/**
		* 二世界 PIE(item 2): 編集モードへ戻る。gameWorld 側のインスタンスを破棄し、editor world の
		* インスタンスを退避 blob から復元する(active world を editor へ戻す)。gameWorld の購読も外す。EnterPlay と対称・冪等。
		*/
		void ExitPlay();

		// 内部実装(定義は cpp)。native api コールバック(素の C 関数)が参照するため型名だけ public。
		struct Impl;

	private:
		std::unique_ptr<Impl> _impl;
	};
}
