using System.Diagnostics;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Runtime.Loader;

namespace ZenManaged;

/// <summary>
/// managed 側スクリプトホスト(プロセス唯一)。C++ の Scripting/ScriptHost.cpp から
/// `Boot` で起動され、関数ポインタ表を交換する。以後の毎フレーム境界横断は Update 1 回で、
/// スクリプトのディスパッチ(仮想呼び出し)はこの内側で完結する。
///
/// - スクリプト型 = <see cref="Component"/> 派生 + <see cref="ComponentAttribute"/> の非抽象 public 型。
///   ZenManaged 組み込み型+Game アセンブリ(collectible ALC)から登録される。identity は型の完全名(FullName)。
///   毎フレーム処理は [Update] メソッドの登録制(descriptor.Updates → 位相別 tick リスト)で、
///   Update を持たない型はディスパッチされない。
/// - インスタンス表はエンティティハンドル(u64)キー。型未解決の attach は記録だけ残し、
///   アセンブリの(再)ロード時に解決を試みる(スクリプトのビルドが後から来ても直る)。
/// - **ホットリロード**: Game.dll を file watch し、変化したらフレーム境界(Update 冒頭)で
///   候補 ALC へ load + 型登録まで検証 → **通ったときだけ** 旧を detach → 旧 ALC unload → 交換 →
///   記録(fields blob)から再生成。検証で落ちた場合は現用のスクリプトがそのまま動き続ける
///   (ビルドを1回壊しただけで動作中のスクリプトを巻き添えにしない)。
///   プロパティの真実は最後に受信した ZTBS blob(エディタ/レベルが正)なので状態は blob 起点で戻る。
/// - 全 API はゲームスレッドから呼ばれる(watcher イベントだけ別スレッド=タイムスタンプ書きのみ)。
/// </summary>
public static class ScriptHost
{
    private sealed class ScriptRecord
    {
        public required ulong EntityHandle { get; init; }
        public required string TypeName { get; set; } // 正典名(旧名で来たものは型の解決時に置き換える)
        /// <summary>
        /// この個体のアンカー(native の ScriptComponent)の serial。**個体はこれで識別する**(型名ではない)=
        /// 同じ Entity に同じスクリプト型が複数付いていても別の記録。0 = アンカーを持たない経路(sink の直接呼び出し)。
        /// </summary>
        public ulong AnchorSerial { get; init; }
        public Component? Instance { get; set; } // null = 型未解決(アセンブリ後着/リロード中)
        /// <summary>attach バッチの中で作られ、ライフサイクル(OnAddedToWorld …)がまだ走っていない。</summary>
        public bool PendingStart { get; set; }
        /// <summary>OnBeginSimulation を呼んだ(OnEndSimulation を呼ぶ対象。始まりと終わりは必ず対)。</summary>
        public bool Simulating { get; set; }

        private byte[] _fields = [];

        /// <summary>最後に届いたプロパティ blob(ZTFS v2)。差し替えると <see cref="ReferencedEntities"/> も作り直す。</summary>
        public byte[] Fields
        {
            get => _fields;
            set
            {
                _fields = value;
                ReferencedEntities = CollectReferencedEntities(value);
            }
        }

        /// <summary>
        /// blob の中のオブジェクト参照が指している Entity(ハンドル)の集合。参照を持たないスクリプトは null
        /// (= 大半。後から取り付いたスクリプトへの結び直しの対象を、blob を読み直さずに絞るための索引)。
        /// </summary>
        public HashSet<ulong>? ReferencedEntities { get; private set; }

        // 処理負荷の集計(script.stats。Stopwatch tick 単位・dump でリセット)。alloc-free の常時計測。
        public long StatTicks;
        public long StatMaxTicks;
        public int StatCalls;
        public long StatTaskTicks; // ZnTask 継続の再開時間(このスクリプトのスコープの分)

        /// <summary>このスクリプトの ZnTask の寿命(Docs/Design/ZnTask.md §2 の ComponentScope)。detach で Cancel、リロードで Abort。</summary>
        public TaskScope? Scope;

        /// <summary>生きているスコープを返す(止まっていれば作り直す = プレイ停止の後の次のプレイ)。</summary>
        public TaskScope EnsureScope()
        {
            if (Scope == null || Scope.IsStopping)
            {
                Scope = TaskScope.Root.CreateChild(TypeName, this);
            }
            return Scope;
        }
    }

    // 型表は ComponentDescriptor(生成コードが正・reflection はフォールバック)。ランタイムパスから
    // .NET reflection を排除する継ぎ目=NativeAOT/トリミング互換の前提。
    private static readonly Dictionary<string, ComponentDescriptor> _builtinTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<string, ComponentDescriptor> _gameTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<ulong, List<ScriptRecord>> _instances = new();

    // [Update] の位相別 tick リスト(登録=TryInstantiate 成功時・解除=SafeDetach)。要素の Invoke は
    // 型ごとの静的デリゲート(game ALC 由来)なので、detach での確実な除去がホットリロードの前提。
    private struct TickEntry
    {
        public ScriptRecord Record;
        public Action<Component, TickContext> Invoke;
    }

    private static readonly List<TickEntry>[] _tickLists = [[], [], []]; // UpdatePhase の値順
    private static readonly List<TickEntry> _tickScratch = new();

    // 二世界 PIE(item 2)の移送状態。play 開始で editor インスタンスを退避(型名+blob)し、
    // game 側 id で再生成する。stop で game 側を除去し editor 側を退避 blob から復元する。
    // ScriptRecord.Fields が値の真実なので export 不要=退避 blob からの Attach で往復する。
    private static readonly Dictionary<ulong, List<(string TypeName, byte[] Fields, ulong AnchorSerial)>> _editorSnapshot = new();
    // attach バッチ(入れ子可)。中で作られた個体は値の適用までで止め、ライフサイクルは最外の End でまとめて呼ぶ。
    private static int _attachBatchDepth;
    private static readonly List<ScriptRecord> _batchPending = [];
    private static readonly HashSet<ulong> _playCloneIds = new();

    private static AssemblyLoadContext? _gameContext;
    private static string? _gameAssemblyPath;
    private static FileSystemWatcher? _watcher;
    private static long _reloadRequestedAtMs = -1; // watcher スレッドが書く(volatile 相当の単一 long)
    private const long ReloadDebounceMs = 300;     // dotnet build の書き込み完了を待つ

    // ロード成功のたびに増える世代番号。エディタ/テストが「実際にリロードが起きたか」を観測する唯一の手段
    // (「リロード後も動いている」だけでは、watcher が一度も発火しなくても成立してしまう)。
    private static int _assemblyGeneration;

    // 旧 ALC の回収確認(フレーム分散)。UnloadGameContext が仕掛け、PumpUnloadCheck が刈る。
    private static WeakReference? _pendingUnloadCheck;
    private static int _pendingUnloadPolls;
    private const int UnloadPollIntervalFrames = 8; // 確認の間隔(フル GC の頻度を抑える)
    private const int MaxUnloadPolls = 8;           // これを超えても生きていればリーク疑いとして警告

    // play mode(edit=OnUpdate/Fixed/Late 停止・attach/プロパティ適用は生きる=Inspector は動く)。
    // 既定は play(スタンドアロン起動)。エディタは接続後 script.stop で edit mode に落とす。
    private static bool _playing = true;

    // play セッション世代(play 開始のたびに増える)。GameSession が「自分の play がまだ生きているか」を
    // 停止→再開の跨ぎ込みで判定するための番号。
    private static int _playSession;

    /// <summary>play 中か(GameSession.Current の裏)。</summary>
    internal static bool IsPlaying => _playing;

    /// <summary>現在の play セッション世代(GameSession の番号)。</summary>
    internal static int CurrentPlaySession => _playSession;

    // per-script の Tracy/PIX ゾーンを張るか(C++ 側のコンパイル時定数。Boot で 1 回取得)。
    // false のとき境界呼び出し自体を省く=プロファイラ無効ビルドのコストゼロ。
    private static bool _profileZones;
    // 固定ステップ。既定はホスト自前のアキュムレータだが、ネイティブのシミュレーション位相(物理)が
    // 繋がった世界では駆動元をそちらへ移す(SetFixedStepDrivenExport)。刻みが 2 本あると
    // 「C# の FixedStep 回数」と「物理ステップ回数」がヒッチのたびに独立にズレるため。
    private const float FixedDeltaSeconds = 1.0f / 60.0f; // 自前駆動時の刻み(外部駆動時は呼び出し側の dt)
    private const int MaxFixedStepsPerFrame = 4;          // 重いフレーム後のスパイラル防止(残りは切り捨て)
    private static float _fixedAccumulator;
    private static bool _fixedStepExternallyDriven;

    // ===== ブート(C++ から UNMANAGEDCALLERSONLY_METHOD で解決される入口) =====

    [UnmanagedCallersOnly]
    public static unsafe int Boot(nint nativeApi, nint managedApiOut)
    {
        try
        {
            // ABI 照合: 表の形が C++ 側とズレていたら安全に失敗する(ズレたまま呼ぶと即クラッシュ)。
            if (((NativeApiTable*)nativeApi)->InteropVersion != ScriptInterop.Version)
            {
                return 0;
            }
            Native.Api = *(NativeApiTable*)nativeApi;
            NativeComponentBootstrap.RegisterAll(); // 生成ラッパー(native backend)の登録簿を構築

            var table = (ManagedApiTable*)managedApiOut;
            table->InteropVersion = ScriptInterop.Version;
            table->Update = &UpdateExport;
            table->LateUpdate = &LateUpdateExport;
            table->OnScriptAttached = &OnScriptAttachedExport;
            table->OnScriptDetached = &OnScriptDetachedExport;
            table->OnEntityDestroyed = &OnEntityDestroyedExport;
            table->IsScriptType = &IsScriptTypeExport;
            table->LoadGameAssembly = &LoadGameAssemblyExport;
            table->WriteSchemaJson = &WriteSchemaJsonExport;
            table->SetPlayMode = &SetPlayModeExport;
            table->Shutdown = &ShutdownExport;
            table->DumpTasks = &DumpTasksExport;
            table->DumpStats = &DumpStatsExport;
            table->DetachEditorInstances = &DetachEditorInstancesExport;
            table->AttachGameInstances = &AttachGameInstancesExport;
            table->DetachGameInstances = &DetachGameInstancesExport;
            table->RestoreEditorInstances = &RestoreEditorInstancesExport;
            table->GetAssemblyGeneration = &GetAssemblyGenerationExport;
            table->FixedStep = &FixedStepExport;
            table->SetFixedStepDriven = &SetFixedStepDrivenExport;
            table->LaunchDebugger = &LaunchDebuggerExport;
            table->WaitForDebugger = &WaitForDebuggerExport;
            table->BeginAttachBatch = &BeginAttachBatchExport;
            table->EndAttachBatch = &EndAttachBatchExport;
            table->RuntimeOperation = &RuntimeOperationExport;
            table->ConfigureUserSettings = &ConfigureUserSettingsExport;
            table->QueryBootSettings = &QueryBootSettingsExport;
            table->OnMainWindowCreated = &OnMainWindowCreatedExport;

            _profileZones = Native.Api.IsProfilerActive != null && Native.Api.IsProfilerActive() != 0;
            ZnTaskScheduler.ProfileZones = _profileZones;
            ZnTaskScheduler.SimulationThreadId = Environment.CurrentManagedThreadId;
            ZnTaskScheduler.ResumeProfiler = static (tag, ticks) =>
            {
                if (tag is ScriptRecord record)
                {
                    record.StatTaskTicks += ticks;
                }
            };

            // 組み込み型は同一コンパイル内の生成コードを直呼び(reflection ゼロ。AOT でもこのまま)。
            foreach (ComponentDescriptor descriptor in Generated.ComponentRegistration.CreateDescriptors())
            {
                _builtinTypes[descriptor.TypeName] = descriptor;
            }
            ScriptTypes.RegisterBuiltin(Generated.ComponentRegistration.CreateTypeEntries()); // 型参照(SubclassOf)の解決表
            Native.LogInfo($"ZenManaged boot ({Environment.Version}, 組み込みスクリプト型 {_builtinTypes.Count} 件)");
            return 1;
        }
        catch
        {
            return 0; // Boot 前はログ経路も無い(native 側が失敗ログを出す)
        }
    }

    // ===== エクスポート(例外を境界から漏らさない=UnmanagedCallersOnly からの例外はプロセス死) =====

    // ===== デバッグ Pause/Step(Docs/Design/PlayPause.md §3.1・§5) =====
    // 止まったフレームでは「止める入口」を呼ばない。止まっているかは native の時計が決めて FrameContext で渡す。
    // 準備完了の瞬間(予約 Pause 中に門が開いた)はフレームの途中で止める(Halt)。

    /// <summary>このフレームのこの時点でゲームを止めているか(止まったフレーム、または準備完了の瞬間に止めた)。</summary>
    internal static bool Halted { get; private set; }

    // Pause 要求(予約を含む)。門が開いた瞬間に止めるかの判定に使う(GameSession.SetGameplayOpen が見る)。
    private static bool _pauseRequested;
    private static bool _reloadDeferredLogged;

    // 止まっている間の attach(ユーザーのコンストラクタ以降を保留した記録)。次の進めるフレームで生成する。
    private static readonly List<ScriptRecord> _deferredInstantiate = new();

    /// <summary>
    /// 門が開いた直後に呼ぶ(GameSession)。Pause 要求があれば、このフレームの残りを止める(PlayPause.md §5)。
    /// native 側も同じ瞬間から止まる(時計が門を読む)ので、同じフレームの物理・アニメも進まない。
    /// </summary>
    internal static void HaltIfPauseRequested()
    {
        if (_playing && _pauseRequested && !Halted)
        {
            Halted = true;
            Native.LogInfo("Pause 予約: 準備が完了したので停止しました");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe void UpdateExport(FrameContext* context)
    {
        try
        {
            PumpUnloadCheck(); // 旧 ALC の回収確認(ユーザーコードなし。リロード直後の数フレームだけ働く)
            UserSettings.PumpFrame(); // 設定の変更の通知(フレームの頭・スクリプトの Update より前)と遅らせた保存

            if (!_playing)
            {
                Halted = false;
                _pauseRequested = false;
                ZTime.DeltaSeconds = context->DeltaSeconds;
                ZTime.TotalSeconds = context->TotalSeconds;
                ZTime.FrameNumber = context->FrameNumber;
                ZTime.Tick = context->Tick;
                Input.BeginFrame(context);
                PumpReload(); // edit 中のリロードは即時
                ZLoadRequest.PumpPending(); // アセットロードの完了発火(edit 中も動く=Inspector 起点のロード)
                _fixedAccumulator = 0.0f; // edit 中は固定ステップを溜めない(play 開始時のバーストを防ぐ)
                return;
            }

            _pauseRequested = context->PauseRequested != 0;
            if (context->Advancing == 0)
            {
                // 止まったフレーム: 止める入口を呼ばない。入力の前回状態・フレーム番号は「最後に進めたフレーム」のまま。
                Halted = true;
                ZTime.DeltaSeconds = 0.0f;
                if (IsReloadRequested() && !_reloadDeferredLogged)
                {
                    _reloadDeferredLogged = true;
                    Native.LogInfo("Pause 中のためホットリロードを保留しています(再開 / Step で適用します)");
                }
                return;
            }
            Halted = false;
            _reloadDeferredLogged = false;
            ZnClock.Game.Advance(context->DeltaSeconds); // ZnTask の Delay・状態機械の滞在時間の時計(double で積算)
            ZTime.DeltaSeconds = context->DeltaSeconds;
            ZTime.TotalSeconds = context->TotalSeconds;
            ZTime.FrameNumber = context->FrameNumber;
            ZTime.Tick = context->Tick;

            // 進めるフレーム。準備完了の瞬間に本来走るはずだった順序を保つ(§5):
            // リロード → 入力 → ロード完了 → Body 消失検出 → 保留した開始 → 継続 → 固定ステップ → Update。
            PumpReload(); // 保留していたリロードもここ(先頭)で適用する
            Input.BeginFrame(context);
            ZLoadRequest.PumpPending();
            if (Halted) { return; }

            // 操作中 Body の消失検出(破棄の同期点の後・継続再開の前=同じフレームの WaitUntil が結果を見る)。
            GameSession.Pump();
            if (Halted) { return; }

            // 止まっている間に保留したもの: attach の生成 → シミュレーションの開始 → Ready の発火。
            RunDeferredStarts();
            if (Halted) { return; }

            // ZnTask の継続再開(NextFrame/Delay/WaitUntil)。契約=「次フレーム Update 先頭・
            // スクリプトディスパッチ前・play 中のみ」。途中で止まったら残りは保留へ戻る(ZnTaskScheduler.Pump)。
            ZnTaskScheduler.Pump(ZnTaskPhase.Update);
            if (Halted) { return; }

            // 固定ステップ。ネイティブのシミュレーション位相(物理)が繋がっている世界では、そちらの
            // アキュムレータ 1 本が刻む(FixedStepExport が 1 ステップずつ呼ばれる)ので、ここでは回さない。
            // 独自に回すと「C# の FixedStep 回数」と「物理ステップ回数」が独立にズレる。
            if (!_fixedStepExternallyDriven)
            {
                _fixedAccumulator += context->DeltaSeconds;
                int steps = 0;
                while (_fixedAccumulator >= FixedDeltaSeconds && steps < MaxFixedStepsPerFrame)
                {
                    _fixedAccumulator -= FixedDeltaSeconds;
                    RunFixedStep(FixedDeltaSeconds, context->FrameNumber);
                    steps++;
                }
                if (steps == MaxFixedStepsPerFrame)
                {
                    _fixedAccumulator = 0.0f; // ヒッチで積み過ぎた残りは捨てる(spiral of death 防止)
                }
            }

            DispatchPhase(
                UpdatePhase.Update,
                new TickContext { DeltaSeconds = context->DeltaSeconds, FrameNumber = context->FrameNumber },
                "update");
        }
        catch (Exception e)
        {
            Native.LogError($"Script update failed: {e}");
        }
    }

    /// <summary>
    /// 固定ステップを 1 回進める。ネイティブのシミュレーション位相(物理)が 1 ステップごとに呼ぶ入口で、
    /// <paramref name="deltaSeconds"/> はそのシミュレーションの固定 dt(= 刻み幅の真実はネイティブ側)。
    /// </summary>
    [UnmanagedCallersOnly]
    private static void FixedStepExport(float deltaSeconds)
    {
        try
        {
            // 止まっている間は物理が進まないので呼ばれない。呼ばれても無視する(防御)。
            if (_playing && !Halted)
            {
                RunFixedStep(deltaSeconds, ZTime.FrameNumber);
            }
        }
        catch (Exception e)
        {
            Native.LogError($"Script fixed step failed: {e}");
        }
    }

    /// <summary>
    /// 固定ステップの駆動元を切り替える。1 = ネイティブのシミュレーション位相が刻む(FixedStepExport)。
    /// 0 = ホスト自前のアキュムレータ(物理を持たない世界・ヘッドレステスト)。
    /// </summary>
    [UnmanagedCallersOnly]
    private static void SetFixedStepDrivenExport(int driven)
    {
        _fixedStepExternallyDriven = driven != 0;
        _fixedAccumulator = 0.0f; // 駆動元の切替でため込みを持ち越さない
    }

    private static void RunFixedStep(float deltaSeconds, ulong frameNumber)
    {
        ZnTaskScheduler.Pump(ZnTaskPhase.FixedStep); // NextFixedStep=各ステップ冒頭
        DispatchOverlapEvents(); // 前のステップの重なりの Begin / End(ZnTask の継続の後・スクリプトの FixedStep の前。OverlapEvents.md §1.5 g)
        DispatchPhase(
            UpdatePhase.FixedStep,
            new TickContext { DeltaSeconds = deltaSeconds, FrameNumber = frameNumber },
            "fixed-update");
        // 標準の歩行(CharacterControllerComponent.SetMoveVelocity / Jump を使ったキャラクター)の速度を決める。この直後に物理のステップが解く
        // (物理の前の 1:1 の結線。CharacterPhysics.md §2)。スクリプトの FixedStep が先 = 同じステップの希望が効く。
        try
        {
            CharacterWalking.Step(deltaSeconds);
        }
        catch (Exception e)
        {
            Native.LogError($"Character standard walking failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static void LateUpdateExport(float deltaSeconds)
    {
        try
        {
            if (_playing && !Halted) // 止まったフレーム・準備完了の瞬間に止めたフレームは LateUpdate も止める
            {
                ZnTaskScheduler.Pump(ZnTaskPhase.PreRender); // NextPreRender=ディスパッチ前
                DispatchPhase(
                    UpdatePhase.PreRender,
                    new TickContext { DeltaSeconds = deltaSeconds, FrameNumber = ZTime.FrameNumber },
                    "pre-render");
            }
        }
        catch (Exception e)
        {
            Native.LogError($"Script late-update failed: {e}");
        }
    }

    // OnSimulate を override している型か(型ごとに 1 回だけ reflection で判定してキャッシュ。
    // 生成 descriptor へ焼く移行はここが単一の判定点=差し替えは 1 箇所)。
    private static readonly Dictionary<Type, bool> _hasSimulateCache = new();

    private static bool HasSimulate(Component instance)
    {
        Type type = instance.GetType();
        if (!_hasSimulateCache.TryGetValue(type, out bool has))
        {
            has = type.GetMethod(nameof(Component.OnSimulate))?.DeclaringType != typeof(Component);
            _hasSimulateCache[type] = has;
        }
        return has;
    }

    /// <summary>
    /// シミュレーションの本体(OnSimulate)を起動する。呼び出し元が ambient owner
    /// (TaskScope.CurrentRaw = record.EnsureScope())を設定済みであること — body の ZnTask はそのスコープに属し、
    /// シミュレーションの終わり(<see cref="EndSimulation"/>)の Cancel / play 停止の CancelAll で自動キャンセルされる。
    /// </summary>
    private static void StartSimulate(ScriptRecord record, Component instance)
    {
        if (!HasSimulate(instance))
        {
            return; // override しない型は起動コストもゼロ
        }
        try
        {
            _ = instance.OnSimulate(record.EnsureScope().Token); // 本体はこのスコープに属し、トークンも同じスコープの物
        }
        catch (Exception e)
        {
            // 最初の await より前の同期区間で投げた場合はここへ来る(以降は ZnTask 側の失敗経路)。
            Native.LogError($"OnSimulate threw ({record.TypeName}): {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static void SetPlayModeExport(int playing)
    {
        try
        {
            bool play = playing != 0;
            if (play == _playing)
            {
                return;
            }
            _playing = play;
            _fixedAccumulator = 0.0f;
            CharacterWalking.Reset(); // 前の play の希望速度・ジャンプの予約を持ち越さない
            // デバッグ Pause の状態は Play ごと(停止すれば保留も捨てる。Stop は Pause 中でも通常どおり後始末を走らせる)。
            Halted = false;
            _pauseRequested = false;
            _deferredInstantiate.Clear();
            if (play)
            {
                _playSession++; // 新しい play セッション(前セッションの GameSession は失効)
                ZnClock.Game.Reset();
                // ゲームプレイ用乱数の根を起動構成の seed から作り直す(GameVerificationLoop.md §6.2。GameSession より前=GameRules から引ける)。
                unsafe
                {
                    ZnRandom.ResetRoots(Native.Api.GetGameSeed != null ? Native.Api.GetGameSeed() : 0ul);
                }
                GameSession.OnPlayStarted(_playSession); // シミュレーションの開始より前(スクリプトが Current を引ける)
                ScriptDataLoader.Clear(); // 編集中に値が変わった ScriptData を前の Play のインスタンスで返さない
            }
            else
            {
                GameSession.OnPlayStopping(); // 以後の Possess/参加を拒否(OnEndSimulation・finally から触られても増えない)
            }
            // 遷移通知(インスタンスは生きたまま = Inspector は動き続ける):
            //  play 開始 = シミュレーションの開始(全員の OnBeginSimulation → 各自の OnSimulate。GameSession の準備完了までは保留)
            //  停止     = シミュレーションの終わり(始まった個体だけ。OnSimulate を取り消してから OnEndSimulation)
            List<ScriptRecord> records = SnapshotRecords();
            if (play)
            {
                records.RemoveAll(static record => record.Instance == null);
                StartOrDeferSimulations(records);
            }
            else
            {
                foreach (ScriptRecord record in records)
                {
                    EndSimulation(record, abortTasks: false);
                }
            }
            if (!play)
            {
                // 停止中に継続が走らない契約: play→edit で全 ZnTask をキャンセル(finally は走る。OnEndSimulation が始めた物も)。
                // 巻き戻しの思想(真実はエディタ/blob)とも一貫=停止で走行状態は残さない。
                ZnTaskScheduler.CancelAll();
                _pendingSimulation.Clear();
                // 最後にセッションの取り消しスコープを逆順に解放(入力の結線を降ろす。active world はまだ game)。
                GameSession.OnPlayStopped();
            }
            Native.LogInfo(play ? "スクリプト実行を開始しました(play)" : "スクリプト実行を停止しました(edit)");
        }
        catch (Exception e)
        {
            Native.LogError($"Script play-mode change failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe void OnScriptAttachedExport(ulong entityId, byte* typeName, byte* fields, int fieldsLength, ulong anchorSerial)
    {
        try
        {
            var blob = fieldsLength > 0 ? new ReadOnlySpan<byte>(fields, fieldsLength).ToArray() : [];
            Attach(entityId, Native.FromUtf8(typeName), blob, anchorSerial);
        }
        catch (Exception e)
        {
            Native.LogError($"Script attach failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe void OnScriptDetachedExport(ulong entityId, byte* typeName, ulong anchorSerial)
    {
        try { Detach(entityId, Native.FromUtf8(typeName), anchorSerial); }
        catch (Exception e) { Native.LogError($"Script detach failed: {e}"); }
    }

    [UnmanagedCallersOnly]
    private static void BeginAttachBatchExport()
    {
        try { BeginAttachBatch(); }
        catch (Exception e) { Native.LogError($"BeginAttachBatch failed: {e}"); }
    }

    [UnmanagedCallersOnly]
    private static void EndAttachBatchExport()
    {
        try { EndAttachBatch(); }
        catch (Exception e) { Native.LogError($"EndAttachBatch failed: {e}"); }
    }

    [UnmanagedCallersOnly]
    private static void OnEntityDestroyedExport(ulong entityId)
    {
        try { DestroyEntity(entityId); }
        catch (Exception e) { Native.LogError($"Script entity-destroy failed: {e}"); }
    }

    // ===== 二世界 PIE(item 2): editor world のスクリプトを game world のクローンへ移送する =====
    // native 側が各段の間で active world を切替える(下記コメントの [world] が各段の解決先):
    //   EnterPlay: DetachEditor[editor] → (activeWorld=game) → AttachGame[game] → setPlayMode(1)[game]
    //   ExitPlay : setPlayMode(0)[game] → DetachGame[game] → (activeWorld=editor) → RestoreEditor[editor]
    // これで各インスタンスの OnAddedToWorld / OnEndSimulation 等が「正しい世界」で解決する(値は blob 由来で世界非依存)。

    [UnmanagedCallersOnly]
    private static unsafe void DetachEditorInstancesExport(ulong* editorIds, int count)
    {
        try
        {
            // editor インスタンスを退避(型名+blob)してから detach する(active world はまだ editor)。
            _editorSnapshot.Clear();
            for (int i = 0; i < count; i++)
            {
                ulong editorId = editorIds[i];
                if (!_instances.TryGetValue(editorId, out List<ScriptRecord>? records) || records.Count == 0)
                {
                    continue;
                }
                var snapshot = new List<(string, byte[], ulong)>(records.Count);
                foreach (ScriptRecord record in records)
                {
                    snapshot.Add((record.TypeName, record.Fields, record.AnchorSerial));
                }
                _editorSnapshot[editorId] = snapshot;
                DetachAll(editorId); // OnEndSimulation / OnRemovingFromWorld は editor world へ解決
            }
        }
        catch (Exception e)
        {
            Native.LogError($"DetachEditorInstances failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe void AttachGameInstancesExport(
        ulong* editorIds, ulong* gameIds, int count, ulong* componentSrc, ulong* componentDst, int componentCount)
    {
        try
        {
            // 退避 blob を対応 game id で再生成する(active world は既に game=OnAddedToWorld / OnBeginSimulation は game world へ)。
            _playCloneIds.Clear();
            // blob の中のオブジェクト参照は editor world のハンドル。game world の複製のハンドルへ付け替える(全個体の対応を先に作る)。
            var editorToGame = new Dictionary<ulong, ulong>(count);
            for (int i = 0; i < count; i++)
            {
                editorToGame[editorIds[i]] = gameIds[i];
            }
            // コンポーネント個体(serial)の editor → game の対応 = 複製という操作が持つ対応(型や並び順からの推測ではない)。
            // スクリプトの個体(アンカー)と、値の中のコンポーネント参照の両方をこれで写す。
            var componentToGame = new Dictionary<ulong, ulong>(componentCount);
            for (int i = 0; i < componentCount; i++)
            {
                componentToGame[componentSrc[i]] = componentDst[i];
            }
            // 全個体を先に作ってから値の中の参照が引けるよう、バッチで括る(ライフサイクルは全部そろってから)。
            BeginAttachBatch();
            try
            {
                for (int i = 0; i < count; i++)
                {
                    if (!_editorSnapshot.TryGetValue(editorIds[i], out List<(string TypeName, byte[] Fields, ulong AnchorSerial)>? snapshot))
                    {
                        continue;
                    }
                    ulong gameId = gameIds[i];
                    foreach ((string type, byte[] fields, ulong anchor) in snapshot)
                    {
                        // instance.Entity=gameId → native は game world の複製へ解決。参照プロパティも game world の相手を指す。
                        ulong gameAnchor = anchor != 0 && componentToGame.TryGetValue(anchor, out ulong mapped) ? mapped : 0;
                        Attach(gameId, type, TaggedBinary.RemapObjectRefs(fields, editorToGame, componentToGame), gameAnchor);
                    }
                    _playCloneIds.Add(gameId);
                }
            }
            finally
            {
                EndAttachBatch();
            }
            Native.LogInfo($"二世界 PIE: editor→game へ {_playCloneIds.Count} エンティティのスクリプトを移送しました");
        }
        catch (Exception e)
        {
            Native.LogError($"AttachGameInstances failed: {e}");
        }
    }

    /// <summary>ランタイム operation(game.state / game.hash / input.inject / playtest.*)。応答は Native.Api.RuntimeOperationReply。</summary>
    [UnmanagedCallersOnly]
    private static unsafe int RuntimeOperationExport(ulong requestId, byte* nameUtf8, byte* paramsJsonUtf8)
    {
        try
        {
            string name = System.Runtime.InteropServices.Marshal.PtrToStringUTF8((nint)nameUtf8) ?? "";
            string paramsJson = System.Runtime.InteropServices.Marshal.PtrToStringUTF8((nint)paramsJsonUtf8) ?? "";
            return RuntimeOperations.Dispatch(requestId, name, paramsJson);
        }
        catch (Exception e)
        {
            Native.LogError($"RuntimeOperation failed: {e}");
            return 0;
        }
    }

    /// <summary>生きているスクリプト個体(Entity ハンドル, インスタンス)を全部集める(ツール経路: スナップショット用)。</summary>
    internal static List<(ulong entity, Component instance)> CollectLiveInstances()
    {
        var result = new List<(ulong, Component)>();
        foreach (KeyValuePair<ulong, List<ScriptRecord>> pair in _instances)
        {
            foreach (ScriptRecord record in pair.Value)
            {
                if (record.Instance is { } instance && !instance.Detached)
                {
                    result.Add((pair.Key, instance));
                }
            }
        }
        return result;
    }

    /// <summary>ロード済みのゲームアセンブリ(無ければ空)。[PlayTest] の探索用。</summary>
    internal static IEnumerable<System.Reflection.Assembly> GameAssemblies => _gameContext?.Assemblies ?? [];

    [UnmanagedCallersOnly]
    private static void DetachGameInstancesExport()
    {
        try
        {
            // game クローンを破棄する(active world はまだ game=OnEndSimulation / OnRemovingFromWorld は game world へ)。
            foreach (ulong gameId in _playCloneIds)
            {
                DetachAll(gameId);
            }
            _playCloneIds.Clear();
        }
        catch (Exception e)
        {
            Native.LogError($"DetachGameInstances failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static void RestoreEditorInstancesExport()
    {
        try
        {
            // editor を退避 blob から復元する(active world は editor へ戻り済み=編集状態へ巻き戻し)。
            BeginAttachBatch();
            try
            {
                foreach ((ulong editorId, List<(string TypeName, byte[] Fields, ulong AnchorSerial)> snapshot) in _editorSnapshot)
                {
                    foreach ((string type, byte[] fields, ulong anchor) in snapshot)
                    {
                        Attach(editorId, type, fields, anchor); // editor world のアンカーはそのまま = 同じ serial の個体へ戻る
                    }
                }
            }
            finally
            {
                EndAttachBatch();
            }
            _editorSnapshot.Clear();
        }
        catch (Exception e)
        {
            Native.LogError($"RestoreEditorInstances failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe int IsScriptTypeExport(byte* typeName)
    {
        try
        {
            return ResolveDescriptor(Native.FromUtf8(typeName)) != null ? 1 : 0; // 旧名([FormerName])も含む
        }
        catch { return 0; }
    }

    /// <summary>ゲームアセンブリのロード成功回数(0 = 未ロード)。リロードが実際に起きたかの観測点。</summary>
    [UnmanagedCallersOnly]
    private static int GetAssemblyGenerationExport() => _assemblyGeneration;

    [UnmanagedCallersOnly]
    private static void LaunchDebuggerExport()
    {
        try
        {
            if (Debugger.IsAttached)
            {
                Native.LogInfo("managed デバッガは attach 済みです");
                return;
            }
            Native.LogInfo($"managed デバッガの attach を要求します(PID {Environment.ProcessId}。VS の JIT ダイアログが開きます)…");
            if (Debugger.Launch())
            {
                Native.LogInfo("managed デバッガが attach されました");
            }
            else
            {
                Native.LogWarning("デバッガの起動が拒否されました(VS からプロセスに手動アタッチ → .NET Core でも可)");
            }
        }
        catch (Exception e)
        {
            Native.LogError($"Debugger launch failed: {e.Message}");
        }
    }

    [UnmanagedCallersOnly]
    private static void WaitForDebuggerExport(int timeoutSeconds)
    {
        try
        {
            if (Debugger.IsAttached)
            {
                return;
            }
            Native.LogInfo($"managed デバッガの attach を待機します(PID {Environment.ProcessId}、最大 {timeoutSeconds} 秒)…");
            var elapsed = Stopwatch.StartNew();
            while (!Debugger.IsAttached && elapsed.Elapsed.TotalSeconds < timeoutSeconds)
            {
                Thread.Sleep(100);
            }
            Native.LogInfo(Debugger.IsAttached
                ? "managed デバッガが attach されました(起動を続行します)"
                : "attach されないまま待機時間を過ぎたので続行します");
        }
        catch (Exception e)
        {
            Native.LogError($"Debugger wait failed: {e.Message}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe int LoadGameAssemblyExport(byte* path)
    {
        try { return LoadGame(Native.FromUtf8(path)) ? 1 : 0; }
        catch (Exception e)
        {
            Native.LogError($"Game assembly load failed: {e}");
            return 0;
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe int WriteSchemaJsonExport(byte* path, int includeSelfTest)
    {
        try
        {
            bool withSelfTest = includeSelfTest != 0;
            SchemaWriter.Write(Native.FromUtf8(path), CollectEditorVisibleDescriptors(withSelfTest), CollectEditorVisibleTypeEntries(withSelfTest));
            return 1;
        }
        catch (Exception e)
        {
            Native.LogError($"Script schema export failed: {e}");
            return 0;
        }
    }

    /// <summary>
    /// schema へ出す型(SelfTest=ScriptingTests 用の組み込みは除外。attach 自体は可能なまま)。
    /// includeSelfTest(native の ScriptHost::WriteSchemaJson の引数)が立っているときだけ SelfTest も出す(schema の形を検証するテスト用)。
    /// </summary>
    private static List<ComponentDescriptor> CollectEditorVisibleDescriptors(bool includeSelfTest)
    {
        var descriptors = new List<ComponentDescriptor>();
        foreach (ComponentDescriptor descriptor in _builtinTypes.Values)
        {
            if (includeSelfTest || !descriptor.TypeName.StartsWith("ZenManaged.SelfTest", StringComparison.Ordinal))
            {
                descriptors.Add(descriptor);
            }
        }
        descriptors.AddRange(_gameTypes.Values);
        return descriptors;
    }

    /// <summary>schema へ出す型参照の候補階層(SelfTest の扱いは <see cref="CollectEditorVisibleDescriptors"/> と同じ)。</summary>
    private static List<ScriptTypeEntry> CollectEditorVisibleTypeEntries(bool includeSelfTest)
    {
        return ScriptTypes.All()
            .Where(t => includeSelfTest || !t.TypeName.StartsWith("ZenManaged.SelfTest", StringComparison.Ordinal))
            .ToList();
    }

    [UnmanagedCallersOnly]
    private static void DumpStatsExport()
    {
        try
        {
            // 型別に集計(record は per-entity。dump は低頻度なので確保 OK)。出力後リセット=区間計測。
            var byType = new Dictionary<string, (long Ticks, long MaxTicks, int Calls, long TaskTicks, int Instances)>(
                StringComparer.Ordinal);
            foreach (List<ScriptRecord> records in _instances.Values)
            {
                foreach (ScriptRecord record in records)
                {
                    byType.TryGetValue(record.TypeName, out var stat);
                    stat.Ticks += record.StatTicks;
                    stat.MaxTicks = Math.Max(stat.MaxTicks, record.StatMaxTicks);
                    stat.Calls += record.StatCalls;
                    stat.TaskTicks += record.StatTaskTicks;
                    stat.Instances++;
                    byType[record.TypeName] = stat;
                    record.StatTicks = 0;
                    record.StatMaxTicks = 0;
                    record.StatCalls = 0;
                    record.StatTaskTicks = 0;
                }
            }
            double toMs = 1000.0 / Stopwatch.Frequency;
            var sorted = new List<KeyValuePair<string, (long Ticks, long MaxTicks, int Calls, long TaskTicks, int Instances)>>(byType);
            sorted.Sort((a, b) => (b.Value.Ticks + b.Value.TaskTicks).CompareTo(a.Value.Ticks + a.Value.TaskTicks));
            Native.LogInfo($"script.stats(前回 dump からの累計・{sorted.Count} 型):");
            foreach ((string typeName, var stat) in sorted)
            {
                double totalMs = stat.Ticks * toMs;
                double avgMs = stat.Calls > 0 ? totalMs / stat.Calls : 0.0;
                Native.LogInfo(
                    $"  {typeName} x{stat.Instances}: 呼び出し {stat.Calls}, 合計 {totalMs:F3}ms, "
                    + $"平均 {avgMs:F4}ms, 最大 {stat.MaxTicks * toMs:F3}ms, ZnTask {stat.TaskTicks * toMs:F3}ms");
            }
        }
        catch (Exception e)
        {
            Native.LogError($"Script stats dump failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static void DumpTasksExport()
    {
        try { ZnTaskScheduler.DumpTasks(); }
        catch (Exception e) { Native.LogError($"ZnTask dump failed: {e}"); }
    }

    // ===== ユーザー設定(Docs/Design/UserSettings.md §4) =====

    [UnmanagedCallersOnly]
    private static unsafe void ConfigureUserSettingsExport(byte* pathUtf8, int flags)
    {
        try
        {
            string? path = pathUtf8 == null ? null : Native.FromUtf8(pathUtf8);
            EngineSettingsAppliers.ApplyToEngine = (flags & 1) != 0;
            EngineSettingsAppliers.Register();
            UserSettings.Initialize(string.IsNullOrEmpty(path) ? new InMemorySettingsStorage(null) : new FileSettingsStorage(path));
            UserSettings.ApplyEngineSettings(); // CVar(反映しない構成では反映役が何もしない)
            Native.LogInfo(string.IsNullOrEmpty(path) ? "ユーザー設定: ファイル無し(既定値)" : $"ユーザー設定: {path}");
        }
        catch (Exception e)
        {
            Native.LogError($"ユーザー設定の初期化に失敗しました(既定値で続行): {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe int QueryBootSettingsExport(BootSettings* output)
    {
        try
        {
            if (!EngineSettingsAppliers.ApplyToEngine)
            {
                return 0;
            }
            DisplaySettings display = UserSettings.Get<DisplaySettings>();
            output->WindowMode = (int)display.Mode;
            output->Width = display.Width;
            output->Height = display.Height;
            output->Reserved = 0;
            return 1;
        }
        catch (Exception e)
        {
            Native.LogError($"起動時の設定の読み取りに失敗しました(既定の窓で続行): {e}");
            return 0;
        }
    }

    [UnmanagedCallersOnly]
    private static void OnMainWindowCreatedExport() => EngineSettingsAppliers.MarkWindowCreated();

    [UnmanagedCallersOnly]
    private static void ShutdownExport()
    {
        try
        {
            UserSettings.FlushNow(); // 保留中の設定を書き切る
            _watcher?.Dispose();
            _watcher = null;
            GameSession.OnPlayStopping();
            foreach (List<ScriptRecord> records in _instances.Values)
            {
                foreach (ScriptRecord record in records)
                {
                    SafeDetach(record);
                }
            }
            _instances.Clear();
            foreach (List<TickEntry> list in _tickLists)
            {
                list.Clear(); // SafeDetach で空のはずだが、ALC 参照を残さないことを保証する
            }
            _gameTypes.Clear();
            _gameAssemblyPath = null;
            ZnTaskScheduler.CancelAll(); // owner なしの継続も含めて畳む(再初期化に持ち越さない)
            GameSession.OnPlayStopped();
            ScriptDataLoader.Clear();
            UnloadGameContext(synchronous: true); // 同一プロセスでの再初期化(テスト等)に旧アセンブリ/static 状態を持ち越さない
        }
        catch (Exception e)
        {
            Native.LogError($"Script shutdown failed: {e}");
        }
    }

    // ===== 実装(ゲームスレッド) =====

    /// <summary>
    /// ゲームアセンブリのスクリプト型登録。正規=生成コード(well-known 型 1 点だけの reflection 呼び出し。
    /// AOT プレイヤーはゲームコードを静的リンクするのでこの lookup 自体が直呼びに置き換わる)。
    /// generator 未適用のアセンブリは reflection スキャンへフォールバック(警告=NativeAOT 非互換)。
    /// 現用状態(_gameTypes)には触らず新しい表を返す = Prepare 段での検証に使える(例外は呼び出し側が捕る)。
    /// </summary>
    private static Dictionary<string, ComponentDescriptor> CollectGameDescriptors(Assembly assembly)
    {
        var types = new Dictionary<string, ComponentDescriptor>();
        if (assembly.GetType("ZenManaged.Generated.ComponentRegistration") is { } registration
            && registration.GetMethod("CreateDescriptors", BindingFlags.Public | BindingFlags.Static) is { } factory
            && factory.Invoke(null, null) is ComponentDescriptor[] descriptors)
        {
            foreach (ComponentDescriptor descriptor in descriptors)
            {
                types[descriptor.TypeName] = descriptor;
            }
            return types;
        }
        Native.LogWarning(
            "ComponentRegistration(生成コード)が見つかりません。reflection フォールバックで登録します"
            + "(ZenManaged.SourceGen を Analyzer 参照すると解消・NativeAOT 非互換)");
        foreach (Type type in assembly.GetTypes())
        {
            if (!type.IsAbstract && type.IsPublic && typeof(Component).IsAssignableFrom(type)
                && type.GetCustomAttribute<ComponentAttribute>() != null && type.FullName != null)
            {
                types[type.FullName] = ReflectionScriptSupport.CreateDescriptor(type);
            }
        }
        return types;
    }

    /// <summary>
    /// ゲームアセンブリの型参照の解決表(生成コードの CreateTypeEntries。無ければ reflection で同じ形に包む:
    /// コンポーネント = 名前 → 型、[SubclassRoot] の階層 = 生成と schema 付き)。
    /// </summary>
    private static List<ScriptTypeEntry> CollectGameTypeEntries(Assembly assembly)
    {
        if (assembly.GetType("ZenManaged.Generated.ComponentRegistration") is { } registration
            && registration.GetMethod("CreateTypeEntries", BindingFlags.Public | BindingFlags.Static) is { } factory
            && factory.Invoke(null, null) is ScriptTypeEntry[] generated)
        {
            return generated.ToList();
        }
        var entries = new List<ScriptTypeEntry>();
        foreach (Type type in assembly.GetTypes())
        {
            if (!type.IsClass || !type.IsPublic || type.FullName == null)
            {
                continue;
            }
            if (typeof(Component).IsAssignableFrom(type))
            {
                if (!type.IsAbstract && type.GetCustomAttribute<ComponentAttribute>() != null)
                {
                    entries.Add(new ScriptTypeEntry { TypeName = type.FullName, Type = type });
                }
            }
            else if (ReflectionScriptSupport.FindSubclassRoot(type) is { } root)
            {
                entries.Add(ReflectionScriptSupport.CreateHierarchyEntry(type, root));
            }
        }
        return entries;
    }

    private static ComponentDescriptor? ResolveDescriptor(string typeName)
    {
        if (_gameTypes.TryGetValue(typeName, out ComponentDescriptor? game))
        {
            return game;
        }
        if (_builtinTypes.TryGetValue(typeName, out ComponentDescriptor? builtin))
        {
            return builtin;
        }
        // 旧名([FormerName])。保存データは再保存で新名に置き換わる。
        foreach (ComponentDescriptor descriptor in _gameTypes.Values.Concat(_builtinTypes.Values))
        {
            if (descriptor.FormerNames.Contains(typeName, StringComparer.Ordinal))
            {
                if (_reportedFormerNames.Add(typeName))
                {
                    Native.LogWarning($"スクリプト型 {typeName} は {descriptor.TypeName} に改名されています(旧名で読み替えました。保存し直すと新名になります)");
                }
                return descriptor;
            }
        }
        return null;
    }

    private static readonly HashSet<string> _reportedFormerNames = new(StringComparer.Ordinal);

    // GameSession の準備完了まで開始を保留しているシミュレーション(Docs/Design/GameFramework.md §4)。
    private static readonly List<ScriptRecord> _pendingSimulation = new();

    // attach バッチの最外の End の中で付いた個体(全員のライフサイクルの後にまとめて始める)。null = バッチの外。
    private static List<ScriptRecord>? _simulationBatch;

    /// <summary>この個体のシミュレーションを始める(attach バッチの中ならバッチの終わりにまとめて)。準備中なら保留。</summary>
    private static void StartOrDeferSimulation(ScriptRecord record)
    {
        if (_simulationBatch != null)
        {
            _simulationBatch.Add(record);
            return;
        }
        StartOrDeferSimulations([record]);
    }

    /// <summary>並んだ個体のシミュレーションを始める。GameSession がまだ準備中なら、準備完了まで保留する。</summary>
    private static void StartOrDeferSimulations(IReadOnlyList<ScriptRecord> records)
    {
        if (GameSession.IsGameplayOpen())
        {
            StartSimulations(records);
            return;
        }
        foreach (ScriptRecord record in records)
        {
            if (!_pendingSimulation.Contains(record))
            {
                _pendingSimulation.Add(record);
            }
        }
    }

    /// <summary>
    /// シミュレーションを始める: 全員の OnBeginSimulation を呼び終えてから、各自の OnSimulate を始める
    /// (誰かの待てる処理が動き出す時点で、同じ時機に始まる全員の同期の準備 = 購読などが済んでいる)。
    /// OnBeginSimulation が投げた個体は OnSimulate を始めない(OnEndSimulation は呼ぶ = 始まりと対)。
    /// </summary>
    private static void StartSimulations(IReadOnlyList<ScriptRecord> records)
    {
        List<ScriptRecord> begun = new(records.Count);
        foreach (ScriptRecord record in records)
        {
            if (record.Instance is not { Detached: false } instance || record.Simulating)
            {
                continue;
            }
            TaskScope? previousScope = TaskScope.CurrentRaw;
            try
            {
                TaskScope.CurrentRaw = record.EnsureScope();
                record.Simulating = true; // 呼んだ個体には必ず OnEndSimulation を呼ぶ(投げても)
                instance.OnBeginSimulation();
                begun.Add(record);
            }
            catch (Exception e)
            {
                Native.LogError($"OnBeginSimulation threw ({record.TypeName}): {e}");
            }
            finally
            {
                TaskScope.CurrentRaw = previousScope;
            }
        }
        foreach (ScriptRecord record in begun)
        {
            // 他の個体の OnBeginSimulation が外した(= もう終えた)ものは始めない。
            if (record.Instance is not { Detached: false } instance || !record.Simulating)
            {
                continue;
            }
            TaskScope? previousScope = TaskScope.CurrentRaw;
            try
            {
                TaskScope.CurrentRaw = record.EnsureScope();
                StartSimulate(record, instance);
            }
            finally
            {
                TaskScope.CurrentRaw = previousScope;
            }
        }
    }

    /// <summary>
    /// シミュレーションを終える(始まった個体だけ = OnBeginSimulation と対)。先にこの個体のタスク(OnSimulate を含む)を
    /// 取り消し(ホットリロードは Abort = 旧 ALC の finally を走らせない)、それから OnEndSimulation を呼ぶ。
    /// </summary>
    private static void EndSimulation(ScriptRecord record, bool abortTasks)
    {
        if (!record.Simulating)
        {
            return;
        }
        record.Simulating = false;
        if (record.Scope is { } scope)
        {
            record.Scope = null;
            if (abortTasks)
            {
                scope.Abort();
            }
            else
            {
                scope.Cancel();
            }
        }
        if (record.Instance is not { } instance)
        {
            return;
        }
        TaskScope? previousScope = TaskScope.CurrentRaw;
        try
        {
            TaskScope.CurrentRaw = record.EnsureScope(); // 取り消した後の新しいスコープ(取り外しの末尾・停止の CancelAll で畳む)
            instance.OnEndSimulation();
        }
        catch (Exception e)
        {
            Native.LogError($"OnEndSimulation threw ({record.TypeName}): {e}");
        }
        finally
        {
            TaskScope.CurrentRaw = previousScope;
        }
    }

    /// <summary>
    /// 止まっている間に保留した開始を、進めるフレームで行う(PlayPause.md §5 の順序: attach の生成 →
    /// シミュレーションの開始 → Ready の発火)。止まっていないフレームでは、どれも空なので何もしない。
    /// </summary>
    private static void RunDeferredStarts()
    {
        if (_deferredInstantiate.Count > 0)
        {
            ScriptRecord[] deferred = _deferredInstantiate.ToArray();
            _deferredInstantiate.Clear();
            foreach (ScriptRecord record in deferred)
            {
                // 保留中に detach/破棄された記録は、もう _instances に居ない。
                if (record.Instance == null
                    && _instances.TryGetValue(record.EntityHandle, out List<ScriptRecord>? records)
                    && records.Contains(record))
                {
                    TryInstantiate(record);
                }
                if (Halted)
                {
                    return; // 生成したスクリプトが門を開けた(準備完了の瞬間)= 残りは次の進めるフレーム
                }
            }
        }
        if (GameSession.IsGameplayOpen())
        {
            OnGameplayReady(); // 準備完了の瞬間に止めたため始めていなかったシミュレーション
            if (Halted)
            {
                return;
            }
        }
        GameSession.FireDeferredReady();
    }

    /// <summary>GameSession が準備完了になった: 保留していたシミュレーションを始める(GameSession が呼ぶ)。</summary>
    internal static void OnGameplayReady()
    {
        if (_pendingSimulation.Count == 0)
        {
            return;
        }
        if (Halted)
        {
            return; // 準備完了の瞬間に Pause 予約が実効になった: 始めずに保留したまま(次の進めるフレームで始める)
        }
        ScriptRecord[] pending = _pendingSimulation.ToArray();
        _pendingSimulation.Clear();
        StartSimulations(pending);
    }

    /// <summary>入口で型名を正典名へそろえる(旧名で来たら新名。未知の名前はそのまま=後で型が来たら解決する)。</summary>
    private static string CanonicalTypeName(string typeName) => ResolveDescriptor(typeName)?.TypeName ?? typeName;

    /// <summary>記録の特定: アンカーがあればその個体、無ければその型の最初の 1 個(アンカーを持たない呼び出し側の互換)。</summary>
    private static ScriptRecord? FindRecord(List<ScriptRecord> records, string typeName, ulong anchorSerial)
    {
        foreach (ScriptRecord record in records)
        {
            if (anchorSerial != 0 ? record.AnchorSerial == anchorSerial : record.TypeName == typeName)
            {
                return record;
            }
        }
        return null;
    }

    private static void Attach(ulong entityId, string typeName, byte[] fields, ulong anchorSerial = 0)
    {
        typeName = CanonicalTypeName(typeName);
        if (!_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            records = [];
            _instances[entityId] = records;
        }

        // upsert: 同じ個体(アンカー)への再送 = blob 更新 + 再適用(エディタの編集経路)。
        // 同じ型でも別のアンカーなら別の個体 = 新しい記録(同じ Entity に同じスクリプト型を複数持てる)。
        if (FindRecord(records, typeName, anchorSerial) is { } existing && existing.TypeName == typeName)
        {
            existing.Fields = fields;
            if (existing.Instance != null && ResolveDescriptor(typeName) is { } descriptor)
            {
                ApplyBlob(descriptor, existing.Instance, fields);
                PinHardRefs(descriptor, existing.Instance, existing);
            }
            return;
        }

        var record = new ScriptRecord { EntityHandle = entityId, TypeName = typeName, Fields = fields, AnchorSerial = anchorSerial };
        records.Add(record);
        TryInstantiate(record); // 型未解決なら記録のみ(アセンブリ後着/リロードで解決)
    }

    private static void TryInstantiate(ScriptRecord record)
    {
        if (_playing && Halted)
        {
            // 止まっている間の attach は、ユーザーのコンストラクタから保留する(記録だけ残す。PlayPause.md §3.1)。
            if (!_deferredInstantiate.Contains(record))
            {
                _deferredInstantiate.Add(record);
            }
            return;
        }
        ComponentDescriptor? descriptor = ResolveDescriptor(record.TypeName);
        if (descriptor == null)
        {
            return;
        }
        record.TypeName = descriptor.TypeName; // 旧名のまま記録されていたら正典名へ(GetComponent<T> は正典名で引く)
        Component instance;
        try
        {
            instance = descriptor.Create();
            instance.Entity = new Entity(record.EntityHandle);
            instance.Serial = record.AnchorSerial;
            ApplyBlob(descriptor, instance, record.Fields);
            PinHardRefs(descriptor, instance, record);
        }
        catch (Exception e)
        {
            Native.LogError($"Script instantiate failed ({record.TypeName}): {e}");
            return;
        }
        if (_attachBatchDepth > 0)
        {
            // バッチ中: 個体は**先に公開する**(他のスクリプトの参照がこの個体へ引ける)が、ライフサイクルは最外の
            // EndAttachBatch まで走らせない = 初期化コードに「相手がまだ居ない途中の状態」を見せない。
            record.Instance = instance;
            record.PendingStart = true;
            _batchPending.Add(record);
            return;
        }
        StartInstance(record, descriptor, instance);
    }

    /// <summary>
    /// ライフサイクルの開始([RequireComponent] の解決 → OnAddedToWorld → tick 登録 →(play 中なら)シミュレーションの開始)。
    /// 失敗したインスタンスは公開しない / 取り下げる(record は残る = blob 保持なので、リロード/再 attach で再試行できる)。
    /// </summary>
    private static void StartInstance(ScriptRecord record, ComponentDescriptor descriptor, Component instance)
    {
        try
        {
            // [RequireComponent<T>] の解決(OnAddedToWorld の前=ライフサイクルから見て要求が先に存在する)。
            ResolveRequiredComponents(instance.Entity, descriptor);
            TaskScope.CurrentRaw = record.EnsureScope();
            instance.OnAddedToWorld();
            // OnAddedToWorld 成功後に公開・tick 登録する(失敗したインスタンスを Update へ回さない)。
            record.Instance = instance;
            record.PendingStart = false;
            foreach (ComponentUpdate update in descriptor.Updates)
            {
                _tickLists[(int)update.Phase].Add(new TickEntry { Record = record, Invoke = update.Invoke });
            }
            // このエンティティのスクリプトを指していた参照(取り付け順が先だったので null になっていたもの)を結び直す。
            RebindReferrers(record.EntityHandle);
            if (_playing)
            {
                StartOrDeferSimulation(record); // play 中の後付け attach は即シミュレーション開始(準備中・バッチ中なら保留)
            }
        }
        catch (Exception e)
        {
            Native.LogError($"Script instantiate failed ({record.TypeName}): {e}");
            if (record.PendingStart && ReferenceEquals(record.Instance, instance))
            {
                // バッチで先に公開していた個体を取り下げる(握られている参照は IsValid = false になる)。
                instance.Detached = true;
                record.Instance = null;
                record.PendingStart = false;
            }
        }
        finally
        {
            TaskScope.CurrentRaw = null;
        }
    }

    private static void BeginAttachBatch() => _attachBatchDepth++;

    private static void EndAttachBatch()
    {
        if (_attachBatchDepth == 0 || --_attachBatchDepth > 0)
        {
            return;
        }
        if (_batchPending.Count == 0)
        {
            return;
        }
        List<ScriptRecord> pending = [.. _batchPending];
        _batchPending.Clear();
        // ① 参照を全部引いてから(値を受け取った時点で相手の個体がまだ無かった参照 = エディタのスナップショットの並び順など)
        foreach (ScriptRecord record in pending)
        {
            if (record.PendingStart && record.Instance != null)
            {
                RebindReferrers(record.EntityHandle);
            }
        }
        // ② ライフサイクルを呼ぶ(全個体が揃い、値も参照も入った状態)。
        List<ScriptRecord>? outerBatch = _simulationBatch;
        List<ScriptRecord> simulations = [];
        _simulationBatch = simulations;
        try
        {
            foreach (ScriptRecord record in pending)
            {
                if (record.PendingStart && record.Instance is { } instance && ResolveDescriptor(record.TypeName) is { } descriptor)
                {
                    StartInstance(record, descriptor, instance);
                }
            }
        }
        finally
        {
            _simulationBatch = outerBatch;
        }
        // ③ シミュレーションを始める(バッチの全員の OnBeginSimulation → 各自の OnSimulate)。
        if (simulations.Count > 0)
        {
            StartOrDeferSimulations(simulations);
        }
    }

    /// <summary>
    /// [RequireComponent&lt;T&gt;] の不足分を自動追加する(C++ の ZNCLASS(RequireComponent) と同じ意味論)。
    /// native 型は registry 経由の型名追加(C++ 側でさらに孫依存=Transform 等がカスケード)、
    /// managed 型はアンカー追加(observer 経由の再入 Attach でそのスクリプトの要求も解決される)。
    /// </summary>
    private static unsafe void ResolveRequiredComponents(Entity entity, ComponentDescriptor descriptor)
    {
        foreach (Type required in descriptor.RequiredComponents)
        {
            if (NativeComponentRegistry.TryGet(required, out NativeComponentRegistry.Entry entry))
            {
                if (!Native.HasComponent(entity.Id, entry.TypeId))
                {
                    entity.AddComponentSerial(entry.TypeName);
                }
                continue;
            }
            if (FindInstance(entity.Id, required.FullName!) == null)
            {
                ulong id = entity.Id;
                Native.WithUtf8(required.FullName!, p => Native.Api.AddScriptComponent(id, (byte*)p));
            }
        }
    }

    private static void Detach(ulong entityId, string typeName, ulong anchorSerial = 0)
    {
        typeName = CanonicalTypeName(typeName);
        if (!_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            return;
        }
        // 個体(アンカー)を外す。アンカーを持たない呼び出し側だけが「その型の最初の 1 個」。
        if (FindRecord(records, typeName, anchorSerial) is { } record)
        {
            SafeDetach(record);
            records.Remove(record);
        }
        if (records.Count == 0)
        {
            _instances.Remove(entityId);
        }
    }

    /// <summary>そのエンティティの全スクリプトを外す(記録ごと。二世界 PIE の退避 / 破棄)。</summary>
    private static void DetachAll(ulong entityId)
    {
        if (_instances.Remove(entityId, out List<ScriptRecord>? records))
        {
            foreach (ScriptRecord record in records)
            {
                SafeDetach(record);
            }
        }
    }

    private static void DestroyEntity(ulong entityId)
    {
        if (_instances.Remove(entityId, out List<ScriptRecord>? records))
        {
            foreach (ScriptRecord record in records)
            {
                SafeDetach(record);
            }
        }
    }

    private static void SafeDetach(ScriptRecord record, bool abortTasks = false)
    {
        _pendingSimulation.Remove(record);
        _simulationBatch?.Remove(record);
        // play 中の取り外しは シミュレーションの終わり → OnRemovingFromWorld の順(始まっていない個体は終わりも無い)。
        EndSimulation(record, abortTasks);
        try
        {
            if (record.Instance != null && !record.PendingStart)
            {
                TaskScope.CurrentRaw = record.EnsureScope();
                record.Instance.OnRemovingFromWorld();
            }
        }
        catch (Exception e) { Native.LogError($"Script detach threw ({record.TypeName}): {e}"); }
        finally
        {
            TaskScope.CurrentRaw = null;
        }
        if (record.Instance != null)
        {
            record.Instance.Detached = true; // ユーザーが握り続ける参照の IsValid を false にする
        }
        record.Instance = null;
        record.PendingStart = false;
        _batchPending.Remove(record);
        // tick 登録を外す(Invoke デリゲートは game ALC 由来=残すとホットリロードの unload を妨げる)。
        foreach (List<TickEntry> list in _tickLists)
        {
            for (int i = list.Count - 1; i >= 0; i--)
            {
                if (ReferenceEquals(list[i].Record, record))
                {
                    list.RemoveAt(i);
                }
            }
        }
        // このスクリプトのスコープを止める(ALC unload を妨げる継続参照もここで確実に手放す。Docs/Design/ZnTask.md §4.4)。
        // 取り外し = Cancel(await 地点へ OCE = finally が走る)。ホットリロード = Abort(旧 ALC の finally を走らせない)。
        if (record.Scope is { } scope)
        {
            record.Scope = null;
            if (abortTasks)
            {
                scope.Abort();
            }
            else
            {
                scope.Cancel();
            }
        }
    }

    /// <summary>スクリプトが途中で attach/detach しても安全なスナップショット(呼び出し順は登録順)。低頻度パス用。</summary>
    private static List<ScriptRecord> SnapshotRecords()
    {
        var snapshot = new List<ScriptRecord>();
        foreach (List<ScriptRecord> records in _instances.Values)
        {
            snapshot.AddRange(records);
        }
        return snapshot;
    }

    //--- 重なりのイベント(Docs/Design/OverlapEvents.md §1.5 g)---
    private static readonly List<OverlapEvent> _overlapEvents = new();   // この固定ステップに配った分(Physics.OverlapEventsThisStep)
    private static readonly List<Component> _overlapTargets = new();     // 配る相手の固定(ハンドラの attach / detach に対して安全)
    private static readonly Dictionary<Type, bool> _hasOverlapCache = new(); // OnOverlapBegin / End を override している型
    private static bool _overlapRedeliverInitial;                        // ホットリロード: 次の配りで今の集合を Initial として配り直す
    private const int OverlapTakeBatch = 256;

    internal static IReadOnlyList<OverlapEvent> OverlapEventsThisStep => _overlapEvents;

    private static bool HasOverlapHandlers(Component instance)
    {
        Type type = instance.GetType();
        if (!_hasOverlapCache.TryGetValue(type, out bool has))
        {
            has = type.GetMethod(nameof(Component.OnOverlapBegin))?.DeclaringType != typeof(Component)
                || type.GetMethod(nameof(Component.OnOverlapEnd))?.DeclaringType != typeof(Component);
            _hasOverlapCache[type] = has;
        }
        return has;
    }

    /// <summary>
    /// 固定ステップの最初: 物理が記録した前のステップの Begin / End を引き取り、受け手の Entity → 相手の Entity の順に、
    /// 各 Entity のスクリプト(付いた順)へ配る。**配る相手は配り始める前に列ごと固定**し(ハンドラで足したコンポーネントには今回は配らない)、
    /// 呼び出しごとに例外を分ける(DispatchPhase と同じ規則)。Gameplay の門が閉じていれば引き取らない(物理側に保持 = 次のステップへ)。
    /// </summary>
    private static unsafe void DispatchOverlapEvents()
    {
        _overlapEvents.Clear();
        if (!GameSession.IsGameplayOpen() || Native.Api.PhysicsTakeOverlapEvents == null)
        {
            return;
        }
        OverlapEventNative* buffer = stackalloc OverlapEventNative[OverlapTakeBatch];
        // 保留(前のステップの Begin / End)を全部引き取る。
        int taken;
        do
        {
            taken = Native.Api.PhysicsTakeOverlapEvents(buffer, OverlapTakeBatch);
            for (int i = 0; i < taken; i++) { _overlapEvents.Add(new OverlapEvent(in buffer[i])); }
        }
        while (taken == OverlapTakeBatch);
        int pendingCount = _overlapEvents.Count;
        // リロードの配り直しかどうかはフラグで持つ(件数で判定すると、今の集合が空のとき保留の End が作り直した型にも届く)。
        bool redeliver = _overlapRedeliverInitial;
        if (redeliver)
        {
            // ホットリロード(§1.5 g): 保留は**作り直されないコンポーネント(常駐 = ゲームの型でない)**にだけ配る(捨てると受けた Begin の End が
            // 失われる)。作り直されたコンポーネント(ゲームの型)には、今の集合を Initial の Begin として配り直す。
            _overlapRedeliverInitial = false;
            int total = 0;
            int written = Native.Api.PhysicsCollectOverlaps(buffer, OverlapTakeBatch, &total);
            if (total > OverlapTakeBatch)
            {
                OverlapEventNative[] large = new OverlapEventNative[total];
                fixed (OverlapEventNative* p = large)
                {
                    written = Native.Api.PhysicsCollectOverlaps(p, total, &total);
                    for (int i = 0; i < written; i++) { _overlapEvents.Add(new OverlapEvent(in p[i])); }
                }
            }
            else
            {
                for (int i = 0; i < written; i++) { _overlapEvents.Add(new OverlapEvent(in buffer[i])); }
            }
        }
        if (_overlapEvents.Count == 0)
        {
            return;
        }
        // 配る相手を列ごと固定する(イベント e の相手 = _overlapTargets[ranges[e] .. ranges[e+1])。
        _overlapTargets.Clear();
        int[] ranges = new int[_overlapEvents.Count + 1];
        for (int e = 0; e < _overlapEvents.Count; e++)
        {
            ranges[e] = _overlapTargets.Count;
            OverlapEvent ev = _overlapEvents[e];
            // リロードの配り直し: 保留(先頭 pendingCount 件)は常駐のコンポーネントへ、Initial の配り直しはゲームの型へ。
            bool? gameTypesOnly = redeliver ? e >= pendingCount : null;
            CollectOverlapTargets(ev.Receiver.Entity.Id, gameTypesOnly);
            if (ev.Other.Entity.Id != ev.Receiver.Entity.Id)
            {
                CollectOverlapTargets(ev.Other.Entity.Id, gameTypesOnly);
            }
        }
        ranges[_overlapEvents.Count] = _overlapTargets.Count;
        for (int e = 0; e < _overlapEvents.Count; e++)
        {
            OverlapEvent ev = _overlapEvents[e];
            for (int i = ranges[e]; i < ranges[e + 1]; i++)
            {
                Component target = _overlapTargets[i];
                if (target.Detached)
                {
                    continue; // 前のハンドラが外した
                }
                ScriptRecord? record = FindRecord(target);
                try
                {
                    TaskScope.CurrentRaw = record?.EnsureScope();
                    if (ev.IsBegin) { target.OnOverlapBegin(in ev); } else { target.OnOverlapEnd(in ev); }
                }
                catch (Exception ex)
                {
                    Native.LogError($"Script {(ev.IsBegin ? "OnOverlapBegin" : "OnOverlapEnd")} threw ({target.GetType().FullName}): {ex}");
                }
            }
        }
        TaskScope.CurrentRaw = null;
        _overlapTargets.Clear();
    }

    /// <summary>entity のスクリプトのうちハンドラを持つものを集める。gameTypesOnly: null = 全部 / true = ゲームの型だけ / false = 組み込みの型だけ。</summary>
    private static void CollectOverlapTargets(ulong entityId, bool? gameTypesOnly)
    {
        if (!_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            return;
        }
        foreach (ScriptRecord record in records)
        {
            if (record.Instance is not { } instance || record.PendingStart || !HasOverlapHandlers(instance))
            {
                continue;
            }
            if (gameTypesOnly.HasValue && _gameTypes.ContainsKey(record.TypeName) != gameTypesOnly.Value)
            {
                continue;
            }
            _overlapTargets.Add(instance);
        }
    }

    private static ScriptRecord? FindRecord(Component instance)
    {
        if (_instances.TryGetValue(instance.Entity.Id, out List<ScriptRecord>? records))
        {
            foreach (ScriptRecord record in records)
            {
                if (ReferenceEquals(record.Instance, instance))
                {
                    return record;
                }
            }
        }
        return null;
    }

    // 位相ディスパッチ(登録された [Update] だけを呼ぶ)。_tickScratch は再利用バッファ
    // (毎フレーム×3 位相の List 確保=エンティティ数比例の GC 圧を排除)。
    // dispatch は入れ子にならない(Update/Fixed/PreRender は逐次・スクリプトから DispatchPhase は届かない)。
    private static void DispatchPhase(UpdatePhase phase, in TickContext context, string phaseName)
    {
        if (!GameSession.IsGameplayOpen())
        {
            return; // GameSession の準備完了(構成の読み込み・GameRules・初回スポーン)まで通常のスクリプトは動かさない
        }
        List<TickEntry> list = _tickLists[(int)phase];
        if (list.Count == 0)
        {
            return;
        }
        // スナップショット(dispatch 中の attach/detach に対して安全)を再利用バッファへ。
        _tickScratch.Clear();
        _tickScratch.AddRange(list);
        for (int i = 0; i < _tickScratch.Count; i++)
        {
            TickEntry entry = _tickScratch[i];
            ScriptRecord record = entry.Record;
            if (record.Instance == null)
            {
                continue; // dispatch 中に detach された(tick リストからは除去済み)
            }
            if (_profileZones)
            {
                Native.ProfileScriptBegin(record.TypeName);
            }
            long startTicks = Stopwatch.GetTimestamp();
            try
            {
                TaskScope.CurrentRaw = record.EnsureScope();
                entry.Invoke(record.Instance, context);
            }
            catch (Exception e)
            {
                // 1 スクリプトの例外でフレームを殺さない(スクリプトのバグはログで報告)。
                Native.LogError($"Script {phaseName} threw ({record.TypeName}): {e}");
            }
            finally
            {
                long elapsed = Stopwatch.GetTimestamp() - startTicks;
                record.StatTicks += elapsed;
                record.StatCalls++;
                if (elapsed > record.StatMaxTicks)
                {
                    record.StatMaxTicks = elapsed;
                }
                if (_profileZones)
                {
                    Native.ProfileScriptEnd();
                }
            }
        }
        TaskScope.CurrentRaw = null;
        _tickScratch.Clear(); // 参照を掴み続けない(ホットリロード時の ALC unload を妨げない)
    }

    /// <summary>取り付け済みインスタンスの検索(Entity.AddScript/GetScript 用。同期的な attach 直後にも使える)。</summary>
    /// <summary>このエンティティの managed スクリプトインスタンスを収集する(Entity.EnumerateComponents 用)。</summary>
    internal static void CollectInstances(ulong entityId, List<Component> into)
    {
        if (_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            foreach (ScriptRecord record in records)
            {
                if (record.Instance != null)
                {
                    into.Add(record.Instance);
                }
            }
        }
    }

    /// <summary>個体(アンカーの serial)で引く。</summary>
    internal static Component? FindInstance(ulong entityId, ulong anchorSerial)
    {
        if (anchorSerial != 0 && _instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            foreach (ScriptRecord record in records)
            {
                if (record.AnchorSerial == anchorSerial)
                {
                    return record.Instance;
                }
            }
        }
        return null;
    }

    /// <summary>その型の最初の 1 個。</summary>
    internal static Component? FindInstance(ulong entityId, string typeName)
    {
        if (_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            foreach (ScriptRecord record in records)
            {
                if (record.TypeName == typeName)
                {
                    return record.Instance;
                }
            }
        }
        return null;
    }

    // ===== Game アセンブリ(collectible ALC)+ホットリロード =====

    private static bool LoadGame(string path)
    {
        _gameAssemblyPath = Path.GetFullPath(path);
        string? directory = Path.GetDirectoryName(_gameAssemblyPath);
        if (directory == null)
        {
            return false;
        }
        // 未ビルド/壊れていても待ち受ける: ディレクトリを掘って file watch を張り、正常なビルドが
        // 届き次第ホットリロードと同じ経路(PumpReload)で拾う。初回ロードの失敗(ビルド途中の
        // 半端なファイル等)でホストを諦めない=エディタワークフローの回復力を優先する。
        Directory.CreateDirectory(directory);
        if (File.Exists(_gameAssemblyPath))
        {
            if (PrepareGameAssembly() is { } prepared)
            {
                CommitPreparedAssembly(prepared);
            }
            else
            {
                Native.LogWarning($"ゲームアセンブリの初回ロードに失敗(次のビルドで再試行します): {_gameAssemblyPath}");
            }
        }
        else
        {
            Native.LogInfo($"ゲームアセンブリ未ビルド(ビルドされ次第ロードします): {_gameAssemblyPath}");
        }
        StartWatcher(_gameAssemblyPath);
        return true;
    }

    /// <summary>
    /// 検証まで済んだ「交換候補」のアセンブリ。Prepare が組み立て、Commit が現用と差し替える。
    /// これを挟むことで、壊れた DLL・依存欠落・生成登録コードの例外は Prepare 段で落ち、
    /// 現用の ALC とインスタンスに一切触れないまま中止できる(= リロードが原子的になる)。
    /// </summary>
    private sealed class PreparedAssembly
    {
        public required AssemblyLoadContext Context;
        public required Dictionary<string, ComponentDescriptor> Types;
        public required List<ScriptTypeEntry> TypeEntries; // 型参照(SubclassOf)の解決表
    }

    /// <summary>
    /// 候補 ALC へ新アセンブリをロードし、スクリプト型の登録まで通るか検証する。現用状態は変更しない。
    /// 失敗時は候補 ALC を unload して null を返す(呼び出し側はそのまま現用を使い続けられる)。
    /// </summary>
    private static PreparedAssembly? PrepareGameAssembly()
    {
        AssemblyLoadContext? candidate = null;
        try
        {
            candidate = LoadGameAssemblyIntoCandidateContext(out Assembly? assembly);
            if (candidate == null || assembly == null)
            {
                return null;
            }
            // 型登録(生成コードの CreateDescriptors 実行 or reflection 走査)は、壊れた DLL /
            // 依存欠落が最も現れる場所。ここを Commit の前に通すのが検証の要。
            return new PreparedAssembly
            {
                Context = candidate,
                Types = CollectGameDescriptors(assembly),
                TypeEntries = CollectGameTypeEntries(assembly),
            };
        }
        catch (Exception e)
        {
            Native.LogError($"新しいゲームアセンブリの検証に失敗しました: {e}");
            // 候補 ALC は誰にも公開していないので、ここで捨てれば痕跡は残らない。
            try { candidate?.Unload(); }
            catch (Exception unloadError) { Native.LogWarning($"候補 ALC の unload に失敗: {unloadError.Message}"); }
            return null;
        }
    }

    /// <summary>候補 ALC を作って新アセンブリをロードする(型登録はまだ行わない)。</summary>
    /// <summary>
    /// エンジンの管理モジュールの目録(Docs/Design/StateMachine.md §1.3)。ゲームが参照していても、ZenManaged と同じ
    /// ホスト側の ALC に 1 回だけ読む(ホットリロードで読み直さない・型 identity を保つ・受け口に登録した参照で
    /// ゲームの ALC の unload を妨げない)。名前の前方一致のような暗黙の規則にしない。Plugins.md 段階 4 で .zplugin の目録に移す。
    /// </summary>
    private static readonly string[] EngineManagedModules = ["Zen.StateMachine"];

    private static readonly Dictionary<string, Assembly> _engineModules = new(StringComparer.Ordinal);

    private static Assembly? ResolveEngineModule(string assemblyName)
    {
        if (Array.IndexOf(EngineManagedModules, assemblyName) < 0)
        {
            return null;
        }
        lock (_engineModules)
        {
            if (_engineModules.TryGetValue(assemblyName, out Assembly? loaded))
            {
                return loaded;
            }
            Assembly host = typeof(ScriptHost).Assembly;
            string path = Path.Combine(Path.GetDirectoryName(host.Location) ?? "", assemblyName + ".dll");
            if (!File.Exists(path))
            {
                Native.LogError($"エンジンの管理モジュール {assemblyName} が見つかりません: {path}");
                return null;
            }
            AssemblyLoadContext hostContext = AssemblyLoadContext.GetLoadContext(host) ?? AssemblyLoadContext.Default;
            loaded = hostContext.LoadFromAssemblyPath(path);
            _engineModules[assemblyName] = loaded;
            return loaded;
        }
    }

    private static AssemblyLoadContext? LoadGameAssemblyIntoCandidateContext(out Assembly? loaded)
    {
        loaded = null;
        if (_gameAssemblyPath == null || !File.Exists(_gameAssemblyPath))
        {
            Native.LogWarning($"ゲームアセンブリが見つかりません: {_gameAssemblyPath}");
            return null;
        }

        // ファイルをロックしないよう bytes 経由でロードする(dotnet build がその場で上書きできる=リロードの前提)。
        byte[] assemblyBytes = File.ReadAllBytes(_gameAssemblyPath);
        string pdbPath = Path.ChangeExtension(_gameAssemblyPath, ".pdb");
        byte[]? pdbBytes = File.Exists(pdbPath) ? File.ReadAllBytes(pdbPath) : null;

        var context = new AssemblyLoadContext("ZenGame", isCollectible: true);
        // 参照解決の規則(優先順):
        //  1) ZenManaged は**ロード済みの本体**へ束ねる。ホストの分離 ALC にいるため既定解決では見つからず、
        //     同一インスタンスへ束ねないと Component の型 identity が分裂する(cast 不能)。
        //  2) それ以外(NuGet/プロジェクト参照/同フォルダ DLL)は Game.deps.json 駆動の
        //     AssemblyDependencyResolver → 同フォルダ probing の順で、bytes ロード(非ロック)する。
        AssemblyDependencyResolver? resolver = null;
        try { resolver = new AssemblyDependencyResolver(_gameAssemblyPath); }
        catch { /* deps.json 無し等。同フォルダ probing にフォールバック */ }
        string assemblyDirectory = Path.GetDirectoryName(_gameAssemblyPath)!;
        context.Resolving += (loadContext, name) =>
        {
            if (name.Name == "ZenManaged")
            {
                return typeof(ScriptHost).Assembly;
            }
            if (name.Name != null && ResolveEngineModule(name.Name) is { } engineModule)
            {
                return engineModule; // エンジンの管理モジュールはエンジン常駐(ゲームの collectible ALC に入れない)
            }
            string? dependencyPath = resolver?.ResolveAssemblyToPath(name);
            if (dependencyPath == null && name.Name != null)
            {
                string probe = Path.Combine(assemblyDirectory, name.Name + ".dll");
                dependencyPath = File.Exists(probe) ? probe : null;
            }
            if (dependencyPath == null)
            {
                return null;
            }
            using var stream = new MemoryStream(File.ReadAllBytes(dependencyPath));
            return loadContext.LoadFromStream(stream);
        };
        using (var assemblyStream = new MemoryStream(assemblyBytes))
        {
            loaded = pdbBytes != null
                ? context.LoadFromStream(assemblyStream, new MemoryStream(pdbBytes))
                : context.LoadFromStream(assemblyStream);
        }
        return context;
    }

    /// <summary>
    /// 検証済みの候補を現用と差し替える。ここから先は失敗しない前提の操作だけを並べる
    /// (旧インスタンスの detach → 旧 ALC の unload → 交換 → 記録からの再生成)。
    /// </summary>
    private static void CommitPreparedAssembly(PreparedAssembly prepared)
    {
        if (_gameContext != null)
        {
            // 1) 全ゲームスクリプトを detach(記録=fields blob は残す。状態は blob 起点で戻る)。
            foreach (List<ScriptRecord> records in _instances.Values)
            {
                foreach (ScriptRecord record in records)
                {
                    if (record.Instance != null && _gameTypes.ContainsKey(record.TypeName))
                    {
                        SafeDetach(record, abortTasks: true);
                    }
                }
            }
            // 2) 旧 ALC を unload(ゲームスクリプトへの参照は 1 で全て手放している=延命リークさせない)。
            _gameTypes.Clear();
            UnloadGameContext();
        }

        // 3) 交換。以後 ResolveDescriptor は新しい型を返す。
        _gameContext = prepared.Context;
        _gameTypes.Clear();
        foreach (KeyValuePair<string, ComponentDescriptor> entry in prepared.Types)
        {
            _gameTypes[entry.Key] = entry.Value;
        }
        ScriptTypes.SetGame(prepared.TypeEntries);
        GameSession.OnGameAssemblyLoaded(); // ゲームの型だった GameRules を新しい型で作り直す
        _assemblyGeneration++;

        // 4) 未解決の記録(アセンブリ後着/リロード)を解決する。
        // 全個体を作ってからライフサイクルを呼ぶ(スクリプト → スクリプトの参照が並び順に依らず入る。ライフサイクルが
        // 記録の表を触っても走査中にならない)。
        int resolved = 0;
        BeginAttachBatch();
        try
        {
            foreach (ScriptRecord record in SnapshotRecords())
            {
                if (record.Instance == null)
                {
                    TryInstantiate(record);
                    if (record.Instance != null) { resolved++; }
                }
            }
        if (_gameContext != null || _assemblyGeneration > 0)
        {
            _overlapRedeliverInitial = true; // リロード: 作り直したコンポーネントへ今の重なりを Initial として配り直す(OverlapEvents.md §1.5 g)
        }
        }
        finally
        {
            EndAttachBatch();
        }
        Native.LogInfo($"ゲームアセンブリをロードしました: {Path.GetFileName(_gameAssemblyPath)}"
            + $"(世代 {_assemblyGeneration}、スクリプト型 {_gameTypes.Count} 件、インスタンス解決 {resolved} 件)");
        WriteEditorSchema(); // (再)ロードのたびに schema を更新=エディタが watch してライブ反映する
    }

    /// <summary>
    /// スクリプト型 schema をプロジェクトの Intermediate へ書く。パスは規約
    /// <c>&lt;Project&gt;/Binaries/Managed/Game.dll</c> → <c>&lt;Project&gt;/Intermediate/Reflection/scripts.schema.json</c>
    /// から導出する(エディタ側 EditorPaths.ScriptSchemaFile と一致)。失敗は警告のみ(実行へ影響させない)。
    /// </summary>
    private static void WriteEditorSchema()
    {
        if (_gameAssemblyPath == null)
        {
            return;
        }
        // 規約レイアウト(<Project>/Binaries/Managed/*.dll)のときだけ出力する(テストの temp 配置等で
        // 無関係な場所に Intermediate を作らない)。
        string managedDir = Path.GetDirectoryName(_gameAssemblyPath)!;
        if (!managedDir.Replace('\\', '/').EndsWith("/Binaries/Managed", StringComparison.OrdinalIgnoreCase))
        {
            return;
        }
        try
        {
            string projectDir = Path.GetFullPath(Path.Combine(managedDir, "..", ".."));
            string schemaPath = Path.Combine(projectDir, "Intermediate", "Reflection", "scripts.schema.json");
            // エディタ用の schema にはテスト用の組み込み型(SelfTest)を出さない。
            SchemaWriter.Write(schemaPath, CollectEditorVisibleDescriptors(includeSelfTest: false), CollectEditorVisibleTypeEntries(includeSelfTest: false));
        }
        catch (Exception e)
        {
            Native.LogWarning($"Script schema export failed: {e.Message}");
        }
    }

    private static void StartWatcher(string assemblyPath)
    {
        _watcher?.Dispose();
        string? directory = Path.GetDirectoryName(assemblyPath);
        if (directory == null)
        {
            return;
        }
        _watcher = new FileSystemWatcher(directory, Path.GetFileName(assemblyPath))
        {
            NotifyFilter = NotifyFilters.LastWrite | NotifyFilters.FileName | NotifyFilters.Size,
        };
        // watcher スレッドからはタイムスタンプを書くだけ(リロード本体はゲームスレッドの Update 冒頭)。
        FileSystemEventHandler onChanged = (_, _) => Interlocked.Exchange(ref _reloadRequestedAtMs, Environment.TickCount64);
        _watcher.Changed += onChanged;
        _watcher.Created += onChanged;
        _watcher.Renamed += (_, _) => Interlocked.Exchange(ref _reloadRequestedAtMs, Environment.TickCount64);
        _watcher.EnableRaisingEvents = true;
    }

    /// <summary>ホットリロードの要求が出ているか(Pause 中に保留していることを知らせる用)。</summary>
    private static bool IsReloadRequested() => Interlocked.Read(ref _reloadRequestedAtMs) >= 0;

    private static void PumpReload()
    {
        long requestedAt = Interlocked.Read(ref _reloadRequestedAtMs);
        if (requestedAt < 0 || Environment.TickCount64 - requestedAt < ReloadDebounceMs)
        {
            return; // 未要求 or 書き込み完了待ち(デバウンス)
        }
        Interlocked.Exchange(ref _reloadRequestedAtMs, -1);
        try
        {
            ReloadGameAssembly();
        }
        catch (IOException)
        {
            // まだ書き込み中(ロック)。次フレームに再試行。
            Interlocked.Exchange(ref _reloadRequestedAtMs, Environment.TickCount64);
        }
        catch (Exception e)
        {
            Native.LogError($"Script hot-reload failed: {e}");
        }
    }

    /// <summary>
    /// ホットリロード。**新アセンブリの検証が通ってから**現用を捨てる(トランザクショナル)。
    /// 壊れた DLL / 依存欠落 / 登録コードの例外では現用のスクリプトが動き続け、次のビルドで再試行できる。
    /// 逆順(先に unload)にすると、ビルドを1回壊しただけで動いていたスクリプトまで巻き添えで止まる。
    /// </summary>
    private static void ReloadGameAssembly()
    {
        bool reload = _gameContext != null; // false = 初回(watch だけ張っていた=ビルド後着)
        if (reload)
        {
            Native.LogInfo("スクリプトのホットリロードを開始します…");
        }

        // 1) 候補 ALC へロード + 型登録まで検証(現用には触らない)。
        long startTicks = Stopwatch.GetTimestamp();
        PreparedAssembly? prepared = PrepareGameAssembly();
        if (prepared == null)
        {
            Native.LogError(reload
                ? "ホットリロードを中止しました(実行中のスクリプトはそのまま動き続けます)"
                : "ゲームアセンブリのロードに失敗しました");
            return;
        }
        long preparedTicks = Stopwatch.GetTimestamp();

        // 2) 検証が通ったのでフレーム境界(Update 冒頭)で交換する。
        CommitPreparedAssembly(prepared);
        if (reload)
        {
            // 内訳ログ: 遅くなったとき「検証(ロード+型登録)か差し替え(detach/再生成)か」を切り分ける窓。
            double toMs = 1000.0 / Stopwatch.Frequency;
            double prepareMs = (preparedTicks - startTicks) * toMs;
            double commitMs = (Stopwatch.GetTimestamp() - preparedTicks) * toMs;
            Native.LogInfo(
                $"スクリプトのホットリロードが完了しました(検証 {prepareMs:F1} ms + 差し替え {commitMs:F1} ms)");
        }
    }

    /// <summary>
    /// collectible ALC を unload する。reload と shutdown の共通経路。
    ///
    /// <para><paramref name="synchronous"/>=false(リロード)では回収の確認をフレームへ分散する
    /// (<see cref="PumpUnloadCheck"/>)。ALC の unload は協調的で、Unload() から戻った時点で未完了なのは
    /// 正常だからで、その場でフル GC を連打しても「リロードフレームが大きく停止する」だけになる。
    /// shutdown では以後フレームが来ないので同期的に確認する。</para>
    /// </summary>
    private static void UnloadGameContext(bool synchronous = false)
    {
        if (_gameContext == null)
        {
            return;
        }
        // Type をキーに持つキャッシュは旧アセンブリの型を根で掴む=collectible ALC の回収を阻む。
        // unload 前に必ず空にする(組み込み型ぶんは次の参照で安価に再判定される)。
        _hasSimulateCache.Clear();
        _hasOverlapCache.Clear();
        ScriptTypes.ClearGame(); // 旧アセンブリの型を掴まない
        UserSettings.OnAssemblyUnloading(_gameContext); // ゲームの設定の型・購読を外す(値は設定の木に残る)
        ScriptDataLoader.DropCollectible(); // ゲーム側の型の ScriptData インスタンス(次の Load で作り直す)
        GameSession.OnGameAssemblyUnloading(); // 参加者の状態・購読がゲーム型を掴んでいれば捨てる
        // 直前の確認がまだ終わっていないなら、ここで決着を付けてから引き継ぐ。黙って捨てると
        // 「短い間隔で 2 回リロード」「リロード直後に shutdown」でリークを取りこぼす。
        if (_pendingUnloadCheck != null)
        {
            FinishUnloadCheck(_pendingUnloadCheck);
            _pendingUnloadCheck = null;
        }
        WeakReference weak = DetachAndUnloadGameContext();
        if (synchronous)
        {
            FinishUnloadCheck(weak);
            return;
        }
        _pendingUnloadCheck = weak;
        _pendingUnloadPolls = 0;
    }

    /// <summary>
    /// フレームを跨げない場面(shutdown・次のリロードでの引き継ぎ)で回収確認に決着を付ける。
    /// GC を 1 回回しただけでは判定できない — ALC のアンロードは協調的で、確定するまでに
    /// 複数回の収集を要する。ここをケチると「リークしていないのにリーク警告」になる。
    /// </summary>
    private static void FinishUnloadCheck(WeakReference weak)
    {
        for (int i = 0; weak.IsAlive && i < MaxUnloadPolls; i++)
        {
            CollectForUnloadCheck();
        }
        ReportUnloadResult(weak);
    }

    /// <summary>
    /// ALC 参照を手放して Unload() を呼び、弱参照だけを返す。
    ///
    /// <para><c>MethodImplOptions.NoInlining</c> が必須。ALC への強参照(ローカル変数・JIT が積んだ一時値)は
    /// このメソッドのスタックフレームに載りうるので、**呼び出し元へ戻ってからでないと**回収され得ない。
    /// unload と生存確認を同じメソッドに書くと、その一時値自身が ALC を延命させて偽の「リーク検出」になる。</para>
    /// </summary>
    [MethodImpl(MethodImplOptions.NoInlining)]
    private static WeakReference DetachAndUnloadGameContext()
    {
        AssemblyLoadContext context = _gameContext!;
        _gameContext = null;
        context.Unload();
        return new WeakReference(context);
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void CollectForUnloadCheck()
    {
        GC.Collect();
        GC.WaitForPendingFinalizers();
    }

    private static void ReportUnloadResult(WeakReference weak)
    {
        if (weak.IsAlive)
        {
            // どこかが旧アセンブリを掴んでいる(static 参照・未解除イベント・生存スレッド等)。
            // 続行はできるが、リロードのたびにアセンブリが積み上がるので要調査。
            Native.LogWarning("旧スクリプトアセンブリの unload が完了していません(参照リークの疑い)");
        }
    }

    /// <summary>
    /// 旧 ALC が回収されたかを数フレームおきに確認する(Update 冒頭)。確認できた/諦めた時点で終了。
    /// 1 フレームあたり GC 1 回に抑え、ホットリロード直後のフレームを不必要に止めない。
    /// </summary>
    private static void PumpUnloadCheck()
    {
        if (_pendingUnloadCheck == null)
        {
            return;
        }
        if (++_pendingUnloadPolls % UnloadPollIntervalFrames != 0)
        {
            return;
        }
        CollectForUnloadCheck();
        if (!_pendingUnloadCheck.IsAlive)
        {
            _pendingUnloadCheck = null;
            return;
        }
        if (_pendingUnloadPolls >= MaxUnloadPolls * UnloadPollIntervalFrames)
        {
            ReportUnloadResult(_pendingUnloadCheck);
            _pendingUnloadCheck = null;
        }
    }

    // ===== プロパティ適用(ZTBS blob → descriptor.Apply) =====

    // ===== オブジェクト参照の結び直し(スクリプト → スクリプトの参照を取り付け順に依らなくする)=====
    //
    // スクリプト型のフィールド(例 `public Door? Target;`)は、値を適用する時点で相手のインスタンスが取り付いていないと null に
    // なる(native コンポーネントのラッパーと Entity は相手の生成後ならいつでも引けるので、この問題が無い)。cooked の spawn・
    // エディタのスナップショット・ホットリロード・二世界 PIE は、どれもスクリプトを 1 個ずつ取り付けるので、相手が後ろに並ぶと
    // 参照が入らない。そこで**インスタンスを公開した直後**に、そのエンティティを指している他のスクリプトの**参照スロットだけ**を
    // 引き直す(値の再適用ではない)。対象は「blob がそのエンティティを指していて、今は生きた相手を持っていないスロット」だけ =
    // 参照以外の値・構造体の他のフィールド・実行中に付け替えた参照・組み替えた配列を blob の値へ戻さない。

    /// <summary>blob の中のオブジェクト参照が指す Entity の集合(無ければ null)。構造体の中・配列の要素まで降りる。</summary>
    private static HashSet<ulong>? CollectReferencedEntities(byte[] blob)
    {
        if (blob.Length == 0 || TaggedBinary.Parse(blob) is not { } bag)
        {
            return null;
        }
        HashSet<ulong>? found = null;
        foreach (object? value in bag.Values)
        {
            CollectReferencedEntities(value, ref found);
        }
        return found;
    }

    private static void CollectReferencedEntities(object? value, ref HashSet<ulong>? found)
    {
        switch (value)
        {
            case TaggedObjectRef reference when reference.Entity != 0:
                (found ??= []).Add(reference.Entity);
                break;
            case Dictionary<string, object?> nested:
                foreach (object? item in nested.Values)
                {
                    CollectReferencedEntities(item, ref found);
                }
                break;
            case List<object?> items:
                foreach (object? item in items)
                {
                    CollectReferencedEntities(item, ref found);
                }
                break;
        }
    }

    /// <summary>
    /// <paramref name="targetEntity"/> を指す参照を持つ、取り付け済みの他のスクリプトの**参照スロットだけ**を引き直す
    /// (<see cref="ComponentDescriptor.Rebind"/>)。値の適用(Apply)はしない = 参照以外の値、別の相手を指す参照、
    /// 生きた相手を持つスロット、実行中に組み替えた配列は触らない。
    /// </summary>
    private static void RebindReferrers(ulong targetEntity)
    {
        List<(ScriptRecord Record, Dictionary<string, object?> Bag)>? pending = null;
        foreach (List<ScriptRecord> records in _instances.Values)
        {
            foreach (ScriptRecord referrer in records)
            {
                if (referrer.Instance != null && referrer.ReferencedEntities?.Contains(targetEntity) == true
                    && TaggedBinary.Parse(referrer.Fields) is { } bag)
                {
                    (pending ??= []).Add((referrer, bag));
                }
            }
        }
        if (pending == null)
        {
            return;
        }
        // 走査と引き直しを分ける(プロパティの setter がスクリプトのコードを呼び得る。_instances を走査中に触らせない)。
        foreach ((ScriptRecord referrer, Dictionary<string, object?> bag) in pending)
        {
            if (referrer.Instance is { } instance && ResolveDescriptor(referrer.TypeName) is { } descriptor)
            {
                try
                {
                    // Rebind を持たない(旧い生成コードの)ディスクリプタは reflection 版で代替する(意味論は同じ)。
                    (descriptor.Rebind ?? ReflectionScriptSupport.RebindBag)(instance, bag, targetEntity);
                }
                catch (Exception e)
                {
                    Native.LogError($"Script reference rebind failed ({referrer.TypeName}): {e}");
                }
            }
        }
    }

    /// <summary>
    /// hard 参照(無印のアセット型のフィールド)を集めて native のアンカーへ渡す = 自動ロード + ピン(C++ の TResourcePtr
    /// フィールドと同じ意味論)。値を適用するたびに差し替える(外れた参照のピンは解放される)。アンカーを持たない経路は対象外。
    /// </summary>
    private static unsafe void PinHardRefs(ComponentDescriptor descriptor, Component instance, ScriptRecord record)
    {
        if (descriptor.CollectHardRefs == null || record.AnchorSerial == 0 || Native.Api.SetScriptHardRefs == null)
        {
            return;
        }
        var refs = new List<ResourceRef>();
        descriptor.CollectHardRefs(instance, refs);
        ulong[] pairs = new ulong[refs.Count * 2];
        for (int i = 0; i < refs.Count; i++)
        {
            pairs[i * 2] = refs[i].Low;
            pairs[i * 2 + 1] = refs[i].High;
        }
        fixed (ulong* p = pairs)
        {
            Native.Api.SetScriptHardRefs(record.EntityHandle, record.AnchorSerial, p, refs.Count);
        }
    }

    private static void ApplyBlob(ComponentDescriptor descriptor, Component instance, byte[] blob)
    {
        if (blob.Length == 0 || TaggedBinary.Parse(blob) is not { } bag)
        {
            return;
        }
        descriptor.Apply(instance, bag);
    }
}
