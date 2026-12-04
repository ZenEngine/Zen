#include <ZnEntry/EngineLoop.h>
#include "EngineLoopLog.h"
#include "EffectConsole.h"
#include "EngineConsole.h"
#include "EngineLoopRenderChain.h"
#include "EngineLoopStartup.h"
#include "EngineViewPresentation.h"
#include "FramePhaseTimer.h"
#include "StandaloneLevel.h"
#include "StartupAsset.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/CommandLine.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnEngine/Assets/EngineResourceTypes.h>
#include <ZnEngine/Assets/ResProjectSettings.h>
#include <ZnEngine/Assets/ResScriptData.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/InputArbiter.h>
#include <ZnInput/KeyboardMouseBridge.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnScripting/ScriptHost.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnUi/UiSystem.h>

namespace zen
{
	namespace
	{
		// GPUプロファイラのバックエンドを起動引数から決める(PIXとTracyは排他)。
		//   --attachPIX     → PIX(マーカー)
		//   --trace=...,gpu → Tracy(GPUタイムライン)
		// PIX固有の起動検出(PIXから起動された場合の自動検出)はRHI側(CreateDevice)が補う。
		[[nodiscard]] rhi::GpuProfilerBackend ResolveGpuProfilerBackend(const CommandLine& commandLine)
		{
			if (commandLine.HasOption(u8"attachPIX"))
			{
				return rhi::GpuProfilerBackend::Pix;
			}

			// --trace=<channels> に "gpu" チャンネルが含まれるか(値はカンマ分割されないため自前で分割)。
			if (const std::optional<StringView> trace{ commandLine.GetOptionValue(u8"trace") })
			{
				const StringView channels{ *trace };
				constexpr StringView target{ u8"gpu" };
				size_t start{ 0 };
				for (size_t i{ 0 }; i <= channels.size(); ++i)
				{
					if (i == channels.size() || channels.data()[i] == u8',')
					{
						if (i - start == target.size())
						{
							bool equal{ true };
							for (size_t k{ 0 }; k < target.size(); ++k)
							{
								if (channels.data()[start + k] != target.data()[k]) { equal = false; break; }
							}
							if (equal) { return rhi::GpuProfilerBackend::Tracy; }
						}
						start = i + 1;
					}
				}
			}

			return rhi::GpuProfilerBackend::None;
		}
	}

	void ApplyCommandLineCVars(const std::string_view only, const std::string_view skip)
	{
		const std::optional<StringView> cvars{ CommandLine::Get().GetOptionValue(u8"cvars") };
		if (!cvars)
		{
			return;
		}
		const String text{ *cvars };
		const char* data{ reinterpret_cast<const char*>(text.GetData()) };
		std::string buffer{ data, text.Len() };
		size_t start{ 0 };
		while (start <= buffer.size())
		{
			const size_t comma{ buffer.find(',', start) };
			const size_t end{ comma == std::string::npos ? buffer.size() : comma };
			std::string entry{ buffer.substr(start, end - start) };
			// "name=value" → "name value"(ConsoleRegistry::Execute の書式)へ変換。
			const size_t eq{ entry.find('=') };
			const bool wellFormed{ eq != std::string::npos && eq > 0 && eq + 1 < entry.size() };
			const std::string_view name{ wellFormed ? std::string_view{ entry }.substr(0, eq) : std::string_view{} };
			const bool selected{ (only.empty() || name == only) && (skip.empty() || name != skip) };
			if (!wellFormed && !entry.empty() && only.empty())
			{
				// "name=value" 以外(= が無い・名前や値が空)は黙って捨てず警告する(自動検証で条件の不成立を見逃さない)。
				ZEN_LOG(LogEngineLoop, Warning, u8"[cvars] 形式が違う(name=value): {Entry}",
					StringView{ reinterpret_cast<const char8_t*>(entry.c_str()), entry.size() });
			}
			if (wellFormed && selected)
			{
				entry[eq] = ' ';
				const String command{ reinterpret_cast<const char8_t*>(entry.c_str()), entry.size() };
				const ConsoleRegistry::ExecuteResult result{ ConsoleRegistry::Get().ExecuteWithStatus(command, CVarSetBy::CommandLine) };
				if (result.succeeded)
				{
					ZEN_LOG(LogEngineLoop, Info, u8"[cvars] {Result}", result.message.GetData());
				}
				else
				{
					// 自動検証で「意図した条件が成立しないまま進む」のを見逃さないよう警告にする(RenderCheck は警告で失敗する)。
					ZEN_LOG(LogEngineLoop, Warning, u8"[cvars] {Result}", result.message.GetData());
				}
			}
			if (comma == std::string::npos) { break; }
			start = comma + 1;
		}
	}

	// メンバの unique_ptr が前方宣言の型を持つので、完全型の見えるここで定義する。
	EngineLoop::EngineLoop()
		: _phaseTimer{ std::make_unique<FramePhaseTimer>() }
	{
	}

	EngineLoop::~EngineLoop() = default;

	// 起動の手順。上から順に実行する(順序が契約: 後の段は、前の段が作ったものを使う)。
	void EngineLoop::PreInit()
	{
		InitCoreServices();      // ジョブ基盤・プレイヤー台帳・プロジェクトの場所・ResourceManager
		StartScriptHost();       // C# の段階 1: ユーザー設定まで(デバイスと窓の作り方を決めるので、デバイスより前)
		CreateRenderSystem();    // RHI デバイス・描画系・UiApplication
		RegisterStandardSets();  // 可視化・アイコン・描画結線・per-world サブシステムの標準セットの登録
		LoadGameScripts();       // C# の段階 2: 入力の登録とゲームアセンブリ(UiApplication ができた後)
		InitEditorWorld();       // per-world サブシステムの生成・初期化と、dev の既定マテリアル
		ApplyStartupGameSetup(); // プロジェクト設定・--experience・--seed を World へ書いてから、--level を実体化する
		ReadAutomationOptions(); // --screenshot-* / --exit-frame / --pick-frame
		CreateMainViewport();    // ViewportContext・コンソールの対象・見せ方の口・編集側 client
		CreateMainWindow();      // メインの窓(大きさはユーザー設定と r.SetRes から)
		CreateUiAndInput();      // ゲーム UI・パッド・キーボード / マウス
		BindScriptInput();       // C# へのアクション入力と、C# からの入力操作

		// 入力の配送順 = 登録順: ImGui → ゲーム UI → スクリプト状態 → キーボード / マウスの供給元 → viewport client。
		if (_keyboardMouseBridge)
		{
			UiApplication::GetInstance()->AddInputListener(_keyboardMouseBridge.get());
		}
		UiApplication::GetInstance()->AddInputListener(&_clientList);

		BindUiRenderer();        // UiRenderer へ描画系・ゲーム UI・デバッグ表示を結ぶ
		// 開発用(--devpreview): 2 個目の World+描画添付+viewport を作り、小窓合成を実証する
		// (マルチワールド/複数 viewport の土台確認。UiViewport ウィジェット化までの暫定経路)。
		// プレビュー側は別パラメータの空だけを描く=メインと目視で区別できる。
		if (CommandLine::Get().HasOption(u8"devpreview"))
		{
			CreateDevPreview();
		}
		BuildSceneLayer();       // UI ツリーのシーンレイヤー(viewport スロット)

		// 起動時 CVar 設定(自動チューニング用): --cvars="name=value,name2=value2,..."
		// 例: --cvars="r.VolumetricClouds.ResolutionDivisor=2,r.AutoExposure=0"。r.SetRes は窓を作る前に適用済み。
		ApplyCommandLineCVars({}, "r.SetRes");

		_lastTickTime = PlatformInstant::Now();
	}

	void EngineLoop::InitCoreServices()
	{
		// ジョブ基盤は全サービスより先に立てる(並列 tick / 描画準備ジョブの供給元)。
		// メインスレッドを GameThread として登録する(所有ガードのみ。GameThread 宛タスクを使い始める
		// ときに Pump(GameThread) を FrameBegin アンカー直前へ置く。早期 return 経路が増えたら RAII 化を検討)。
		_taskSystem = std::make_unique<TaskSystem>(TaskSystemDesc{ .debugName = u8"Zen" });
		_taskSystem->RegisterNamedThread(TaskExecutionTarget::GameThread);
		_tickScheduler.SetTaskSystem(_taskSystem.get());

		// ローカルプレイヤー台帳(per-world の WorldInputAttachment が参照するため、World のサブシステム登録より前に作る)。
		// プレイヤー 0 = メインビューポート(キーボード/マウス+物理パッド 0)。分割画面は AddPlayerInput で増やす。
		_playerInputs = std::make_unique<input::PlayerInputRegistry>();
		(void)_playerInputs->Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 });
		_inputArbiter = std::make_unique<input::InputArbiter>(*_playerInputs);

		// エディタ/CLI から渡された --project=<dir> をプロジェクトルートに採用する。以後
		// Paths::ProjectSavedDirectory() が {Project}/Saved を指す(RenderGraph ダンプ等の出力先が
		// エディタと一致する)。無ければ既定(Engine の親)のまま。引用符なし・空白なしパス前提。
		// ユーザー設定の置き場所と Game.dll の規約パスが使うので、C# の起動(段階 1)より前に決める。
		if (const std::optional<StringView> project{ CommandLine::Get().GetOptionValue(u8"project") })
		{
			Paths::SetProjectDirectory(*project);
		}

		// アセットの所有/解決は ResourceManager(EngineLoop 所有・参照を渡す)。device 非依存
		// (Res* は純 CPU データ。GPU 実体はブリッジが持つ)。型 factory は合成ルートの明示登録。
		_resourceManager = std::make_unique<ResourceManager>();
		RegisterEngineResourceTypes(*_resourceManager);
	}

	void EngineLoop::StartScriptHost()
	{
		// C# スクリプティングホストの段階 1(Docs/Design/UserSettings.md §4.1): CoreCLR・ZenManaged・ユーザー設定の読み込みを、
		// デバイス(RHI)と窓を作る前に行う(デバイスと窓の作り方をユーザー設定から決めるため)。前提 = デバイスより前に要る値は
		// エンジンが定義する設定だけで完結する。ゲームアセンブリ(Game.dll)はまだ読まない(段階 2)=ゲームのコードはデバイスより前に走らない。
		// ZenManaged 未ビルド/ランタイム無しなら警告してスクリプト無しで続行する(既存の起動を壊さない)。
		const bool embedded{ CommandLine::Get().HasOption(u8"embedded") };
		_scriptHost = std::make_unique<ScriptHost>(_worldContext.Editor(), _tickScheduler);
		_scriptHost->SetResourceManager(*_resourceManager); // スクリプトのアセット API(AssetRef.Load/GetState)
		{
			ScriptHostDesc scriptDesc{};
			// ユーザー設定(Settings.toml): スタンドアロン = ユーザーごとの置き場所で、画面・画質をエンジンへ反映する。
			// エディタ埋め込み = プロジェクトの Saved(ゲームの設定だけ。エディタの表示は変えない)。--nousersettings = ファイル無し(既定値)。
			if (!CommandLine::Get().HasOption(u8"nousersettings"))
			{
				const Path settingsPath{ PathOps::Combine(
					embedded ? Paths::ProjectSavedDirectory() : Paths::UserDataDirectory(), u8"Settings.toml") };
				scriptDesc.userSettingsPath.assign(settingsPath.GetData(), settingsPath.Len());
				scriptDesc.applyUserSettingsToEngine = !embedded;
			}
			// --waitManagedDebugger[=秒]: 起動直後に managed デバッガの attach を待つ
			// (起動シーケンスへブレークを張る用。値省略は 60 秒)。
			if (const std::optional<StringView> waitDebugger{
					CommandLine::Get().GetOptionValue(u8"waitManagedDebugger") })
			{
				int32_t seconds{ 60 };
				(void)TryParse(*waitDebugger, seconds);
				scriptDesc.waitForDebuggerSeconds = seconds > 0 ? seconds : 60;
			}
			// --managedDir=<dir>: ZenManaged の置き場の上書き(既定 = <binaries>/managed)。実行中のエディタが既定の出力を
			// ロックしているあいだ、別ディレクトリへビルドした ZenManaged を読ませる開発導線(csproj の /p:ZenManagedDir と対)。
			// 環境変数ではなく引数で渡す(AGENTS.md §7)。
			if (const std::optional<StringView> managedDir{ CommandLine::Get().GetOptionValue(u8"managedDir") };
				managedDir.has_value() && !managedDir->empty())
			{
				scriptDesc.managedDirectory.assign(managedDir->data(), managedDir->size());
			}
			if (!_scriptHost->Initialize(scriptDesc))
			{
				_scriptHost.reset(); // スクリプト無し運転(sink 未登録=applier は未知型を従来どおり skip)
			}
		}
	}

	void EngineLoop::CreateRenderSystem()
	{
		// メッシュのページストリーミングの大きさは描画系を作るときに 1 回だけ読む(RenderMeshSystem。「起動時のみ」)。--cvars の残りは
		// 描画系の後で適用するので、これらだけ先に入れる(r.SetRes と同じ。後でもう一度同じ値が入るだけ)。
		for (const std::string_view name : { "r.MeshStreaming.RootPoolMB", "r.MeshStreaming.PagePoolMB", "r.MeshStreaming.EvictGraceFrames",
			"r.MeshStreaming.WantTimeoutFrames", "r.MeshStreaming.RequestCapacity" })
		{
			ApplyCommandLineCVars(name, {});
		}

		// Rhiの初期化を行う。GPUプロファイラのバックエンドは起動引数から決めてDeviceDescで渡す。
		// 生成は合成ルート(ここ)、所有は RenderSystem(「device 寿命で1個」を所有で構造化)。
		_renderSystem = std::make_unique<RenderSystem>(rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = CommandLine::Get().HasOption(u8"gpuvalidation")
				? rhi::ValidationLevel::Full : rhi::ValidationLevel::Disabled,
			.gpuProfilerBackend = ResolveGpuProfilerBackend(CommandLine::Get()),
			.rootSignature = MakeGlobalRootSignatureDesc() }));
		rhi::Device& device{ _renderSystem->GetDevice() };
		// シーン共通の描画の全件処理(テクスチャストリーミングの見積もり)をワーカーへ分ける(null なら逐次)。
		_renderSystem->SetTaskSystem(_taskSystem.get());

		UiApplication::Initialize(std::make_shared<UiRenderer>(&device));
	}

	void EngineLoop::LoadGameScripts()
	{
		// C# スクリプティングホストの段階 2(入力の登録先 = UiApplication ができた後): 入力・結線口の登録と、ゲームアセンブリの読み込み。
		// ゲームアセンブリは --scripts=<Game.dll の絶対パス>。
		if (_scriptHost != nullptr)
		{
			std::u8string gameAssemblyPath{};
			if (const std::optional<StringView> scripts{ CommandLine::Get().GetOptionValue(u8"scripts") })
			{
				gameAssemblyPath.assign(scripts->GetData(), scripts->Len());
			}
			else
			{
				// 未指定なら規約パス <Project>/Binaries/Managed/Game.dll(エディタが --scripts に渡すものと同じ)。
				// スタンドアロン(--project --level)で cooked レベルのスクリプトを動かすための既定。無ければ従来どおり未ロード。
				const Path candidate{ PathOps::Combine(
					PathOps::Combine(PathOps::Combine(Paths::ProjectDirectory(), u8"Binaries"), u8"Managed"), u8"Game.dll") };
				if (IFileProvider::GetPhysicalProvider().FileExists(candidate))
				{
					gameAssemblyPath.assign(candidate.GetData(), candidate.Len());
				}
			}
			{
				// スクリプト用入力スナップショット(状態記録のみ・イベント非消費・静的寿命)。
				// 既知の限界: ImGui(コンソール等)が入力をキャプチャ中の key-up は届かない(稀にスタック。
				// 対策する場合は OnFocusChanged/キャプチャ開始で状態クリアを足す)。
				UiApplication::GetInstance()->AddInputListener(&ScriptHost::InputListener());
				// SceneSync からの結線口(未知型名→スクリプト routing)を per-world サブシステムとして登録
				// (生成済みインスタンス=ScriptHost 提供。生成/初期化は下の Subsystems().Initialize() で一括)。
				_worldContext.Editor().Subsystems().RegisterInstance<ScriptComponentSink>(_scriptHost->CreateSink());
				// スクリプトのコンポーネント書き込みは全経路(SetLocalTransform=セッター /
				// ComponentSetField=ComponentFieldAccess / SetParent=World)が MarkChanged 済みなので、
				// 旧 SetEntityMutatedCallback → SyncEntity の結線は不要(binder の PreRender flush が消費する。
				// 旧結線は active world に関わらず EditorWorld を引く問題も抱えていた=マーク方式で解消)。
				// スクリプト型 schema(エディタ統合)は managed 側がゲームアセンブリの(再)ロードごとに
				// <Project>/Intermediate/Reflection/scripts.schema.json へ自動出力する(エディタが watch)。
			}
			if (!gameAssemblyPath.empty())
			{
				(void)_scriptHost->LoadGameAssembly(StringView{ gameAssemblyPath.c_str() });
			}
		}
	}

	void EngineLoop::ApplyStartupGameSetup()
	{
		// World の中身(メッシュ/ライト/空/雲)はレベルから入る。エディタ接続時は SceneSync がエンティティ単位に
		// 流し、スタンドアロンは --level=<identity>(仮想パス "/Game/..." か Guid)で cooked レベルを実体化する。
		// どちらも同じ identity を指す(UE のパッケージパスと同じ発想: 環境で実体が差し替わる)。
		// 旧 --devsky(既定パラメータの空/雲を Feature へ直セット)は廃止: 真実がコンポーネントと二重になるため。
		bool projectAssetsRegistered{ false };
		const std::optional<StringView> startupLevel{ CommandLine::Get().GetOptionValue(u8"level") };
		if (startupLevel)
		{
			// Guid → パスの供給はスタンドアロンでは自前(エディタの RegisterAssetPath push 相当):
			// <Project>/Assets の source と <Project>/Intermediate/Cooked の product を登録する(cooked 優先)。
			RegisterProjectAssets(*_resourceManager);
			projectAssetsRegistered = true;
		}
		// プロジェクト設定(cook 済み。固定の AssetId)。スタンドアロンでだけ読む(PIE はエディタが送る)。
		if (projectAssetsRegistered)
		{
			const ResourceId settingsId{ ResProjectSettings::kAssetId };
			_resourceManager->Load(Span<const ResourceId>{ &settingsId, 1 }, LoadPolicy::SelfOnly)->Wait();
			if (const TResourcePtr<ResProjectSettings> project{ _resourceManager->TryGet<ResProjectSettings>(settingsId, LoadPolicy::SelfOnly) })
			{
				if (WorldGameSettings* const settings{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
				{
					settings->projectExperience = project->DefaultExperience();
					settings->projectDefaultRules = String{ StringView{ project->DefaultGameRules().data(), project->DefaultGameRules().size() } };
					settings->collisionChannels = project->CollisionChannels();
					settings->collisionPresets = project->CollisionPresets();
				}
			}
		}
		// 起動時の Experience の指定(Docs/Design/GameFramework.md §2: 最初に「継承」でない層 = 起動時の指定 > レベル設定 >
		// プロジェクト設定)。`--experience=none` = 構成なしの明示。エディタの World の起動構成に書き、Play 開始時に
		// game world へ写る(EnterPlay)。解決できない指定は構成なしにせず、指定のまま(無効な id)にして起動エラーにする。
		if (const std::optional<StringView> experience{ CommandLine::Get().GetOptionValue(u8"experience") })
		{
			if (WorldGameSettings* const settings{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
			{
				if (*experience == StringView{ u8"none" })
				{
					settings->launchChoice = ExperienceChoice::None;
				}
				else
				{
					if (!projectAssetsRegistered)
					{
						RegisterProjectAssets(*_resourceManager);
					}
					const std::optional<Guid> guid{ ResolveStartupAsset(*experience, ResScriptData::kTypeId, u8"--experience") };
					settings->launchChoice = ExperienceChoice::Use;
					settings->launchExperience = guid.value_or(Guid{});
				}
			}
		}

		// ゲームプレイ用乱数の種(Docs/Design/GameVerificationLoop.md §6.2)。--seed=N。未指定(0)は Play 開始時に実時間から決める。
		if (const std::optional<StringView> seedText{ CommandLine::Get().GetOptionValue(u8"seed") })
		{
			if (WorldGameSettings* const settings{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
			{
				const String text{ *seedText };
				settings->seed = std::strtoull(reinterpret_cast<const char*>(text.GetData()), nullptr, 10);
			}
		}

		// レベルは起動構成(プロジェクト設定・--experience・--seed)を World へ書いた**後で**実体化する。スタンドアロンには明示の Play 開始の
		// 通知が無く、GameSession はスクリプトの付け外しで最初に参照された時点で起動構成を読んで始まる(GameSession.Current)。
		// 先に実体化すると、設定が入る前の空の構成で「構成なし」に決まってしまう(#122)。
		if (startupLevel)
		{
			SpawnStartupLevel(_worldContext.Editor(), *_resourceManager, *startupLevel);
		}
	}

	void EngineLoop::Shutdown()
	{
		ClearMainWindowResolutionHandler(); // this を捕まえた通知を外す(CVar は静的寿命)
		// 重ねるモード: 描画の連鎖が手持ちのフレームを処理し終えるのを待ち、描いたフレームを退役させてから、連鎖のスレッドを畳む。
		RenderSceneWriteGate::SetRenderChainWaiter(nullptr, nullptr); // 以後の窓 / バリアは待たない(下で自分で片付ける)
		if (_renderChainKicked)
		{
			WaitRenderChain();
			_renderChainKicked = false;
			if (!(_renderSystem && _renderSystem->IsInRenderFrame()))
			{
				RetireFramePacket(/*discard=*/false); // 描画フレームは閉じている = 描き終えたフレーム
			}
		}
		_publishedFramePending = false;
		_renderChain.reset();
		// 検証モード(r.FramePacket.DeferConsume)で持ち越した分を畳む: 公開したまま消費していないパケットを捨て、
		// 開いたままの描画フレームを閉じる(以降の破棄が「描画フレームの外」で行われる前提を保つ)。
		// 描いていないフレームなので、描画側で適用する変更(フォントアトラス)は未適用のまま = Retire ではなく Discard。
		if (_frameHandoff && _frameHandoff->Published() != nullptr)
		{
			RetireFramePacket(/*discard=*/true);
		}
		if (_renderSystem && _renderSystem->IsInRenderFrame())
		{
			_renderSystem->EndRenderFrame();
		}
		// play 中に stop せず終了した場合は先に GameWorld を畳む(サブシステムが Initialized のまま
		// World dtor に入ると残存 check に当たるため)。ExitPlay は冪等(非 playing は no-op)。
		ExitPlay();

		// 最初に worker を静止させる(tick/収集ジョブが renderer/world 参照を持つため、リソース破棄より
		// 先に全ジョブを join する)。Shutdown は冪等(ThreadPool 側 CAS ガード)なので dtor 経由の再実行も安全。
		if (_taskSystem)
		{
			_taskSystem->UnregisterNamedThread(TaskExecutionTarget::GameThread);
			_taskSystem->Shutdown();
		}

		// スクリプトの managed 側を先に unload する(managed が entity ハンドル/transform を参照するため。
		// OnDetach の SyncEntity は render がまだ生きているうちに走る)。sink/host の C++ 破棄は下で行う。
		if (_scriptHost)
		{
			_scriptHost->Shutdown();
		}

		// デバイスより先にUI側(スワップチェーン・リソースプール)を破棄する。
		// UiSystem(DrawList 所有)は GameUi パスの供給元なので UiApplication(レンダラ)より後に消す。
		UiApplication::Shutdown();
		_uiSystem.reset();
		_mainWindow.reset();

		// GPU 参照を device(RenderSystem)破棄前に断つ: viewports → プレビュー窓 → editor world の
		// per-world サブシステム。**Subsystems().Deinitialize() が初期化の逆順(sink→anim→physics→render)で
		// 破棄=手書き detach 順を撤廃**。sink は _scriptHost の Impl(C++)をまだ参照するので reset より先。
		ConsoleTargets().viewports = nullptr; // dangling 防止(コマンドは以後「未初期化」扱い)
		ConsoleTargets().resources = nullptr;
		ConsoleTargets().worlds = nullptr;
		ConsoleTargets().viewPresentation = nullptr;
		SetViewPresentation(nullptr);
		_viewPresentation.reset();
		SetEffectConsoleTargets(nullptr, nullptr, nullptr);
		_viewports.reset();        // ViewportContext 群(scene/deferred 参照を断つ)
		_worldContext.Editor().Subsystems().Deinitialize();

		// スクリプトホスト本体(C++ Impl)を破棄する(sink は上の Deinitialize で破棄済み)。
		_scriptHost.reset();

		// devpreview world(2 個目)も per-world サブシステムを畳んでから破棄する。
		if (_previewWorld)
		{
			_previewWorld->Subsystems().Deinitialize();
			_previewWorld.reset();
		}
		_resourceManager.reset();  // 所有アセット(CPU データ)を解放(参照が残る分は zombie で遅延)
		ConsoleTargets().viewportClient = nullptr; // client 破棄前に無効化
		_gameViewportClient.reset();       // ExitPlay 済(上)=配送対象からは外れている
		_viewportClient.reset();
		_renderSystem.reset();     // 最後: 共有資源(マテリアルバッファ/PSO/シェーダ)→ device の順で死ぬ
	}
}
