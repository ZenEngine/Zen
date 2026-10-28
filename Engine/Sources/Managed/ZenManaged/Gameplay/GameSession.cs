using System.Numerics;

namespace ZenManaged;

/// <summary><see cref="GameSession.Possess"/> の結果。Possessed 以外は**何も変わっていない**(旧 Body の操作権も残る)。</summary>
public enum PossessResult
{
    Possessed,          // 付け替えた(既に同じ Body を操作していた場合も)
    SessionEnded,       // Play が停止した / 停止中
    ParticipantRemoved, // 参加者が離脱済み・別セッションの参加者
    InvalidBody,        // Body が存在しない(破棄済み・無効ハンドル)
    BodyTaken,          // Body は別の参加者が操作中(奪うなら先にその参加者を Release する)
    InputFailed,        // ローカル操作者の入力を結線できない(プレイヤー番号が存在しない等)
}

/// <summary>GameSession の起動の状態(Docs/Design/GameFramework.md §4)。</summary>
public enum GameSessionState
{
    /// <summary>構成を読み込んでいる。通常のスクリプトの OnSimulate / Update と、物理・アニメーションの時間はまだ進まない。</summary>
    Starting,
    /// <summary>準備完了(構成なしの場合もここ)。ゲーム用シミュレーションの門が開き、通常のスクリプトが動く。</summary>
    Ready,
    /// <summary>
    /// 起動に失敗した(Experience を読めない・GameRules の型を解決できない・必須の初回 Body を出せない等)。門は閉じたまま
    /// (通常のスクリプトも物理も進まない。描画は動く)。
    /// </summary>
    Failed,
}

/// <summary>
/// 1 回のゲームプレイ(Play 開始から停止まで)の単位(Docs/Design/GameFramework.md)。参加者・操作権・起動と終了の後始末を持つ。
///
/// <para>寿命: Play 開始で作られ、Play 停止で終了する(エディタでは同じプロセスで何度も作り直される)。World をまたいで
/// 続き、参加者はセッションに、GameRules・Body の操作権は World ごとのスコープに属する。<see cref="Current"/> は Play 中だけ非 null。</para>
///
/// <para>起動(§4): 構成(Experience)を決めて読み込み、GameRules を作り、参加者を用意して開始(初回スポーン)を済ませてから
/// <see cref="GameSessionState.Ready"/> にする。それまで World のゲーム用シミュレーションの門(native の WorldGameplayGate)を
/// 閉じ、ScriptHost は通常のスクリプトの OnSimulate / Update を始めない。構成が無ければすぐ Ready(参加者も GameRules も作らない)。</para>
///
/// <para>停止の順序(ScriptHost が駆動): ① <see cref="IsActive"/>=false → ② 始まった各スクリプトの OnSimulate の取り消し → OnEndSimulation → ③ 全 ZnTask キャンセル →
/// ④ World スコープ(GameRules.OnEnd・操作権)→ セッションのスコープを逆順に解放 → Current=null。Body の Entity は World の持ち物なので破棄しない。</para>
///
/// <para>ゲームスレッド専用。</para>
/// </summary>
public sealed class GameSession
{
    private static GameSession? _current;

    private readonly List<Participant> _participants = new();
    private readonly TypedStateStore _state = new();
    private readonly List<Participant> _lostScratch = new();
    private readonly List<Entity> _lostBodies = new();
    private int _nextParticipantId = 1;
    // ZnTask の寿命(Docs/Design/ZnTask.md §2)。セッションの起動の待ちは _sessionTasks(Play 停止でキャンセル)、
    // GameRules の呼び出し中に起動したタスクは _worldTasks(World の終了でキャンセル)に属する。
    private TaskScope _sessionTasks = TaskScope.Root.CreateChild("GameSession");
    private TaskScope _worldTasks = TaskScope.Root.CreateChild("World");

    private GameSession(int playSession)
    {
        PlaySession = playSession;
        Scope = new LifetimeScope($"GameSession#{playSession}");
        WorldScope = Scope.CreateChild("World");
    }

    /// <summary>
    /// 実行中のセッション(edit 中は null)。スタンドアロン起動のように明示の Play 開始通知が無い場合は、
    /// 最初に参照された時点で作られる(起動もそこで始まる)。
    /// </summary>
    public static GameSession? Current
    {
        get
        {
            if (!ScriptHost.IsPlaying)
            {
                return null;
            }
            if (_current == null || _current.PlaySession != ScriptHost.CurrentPlaySession)
            {
                OnPlayStarted(ScriptHost.CurrentPlaySession);
            }
            return _current;
        }
    }

    /// <summary>このセッションを作った Play の世代番号(ScriptHost が Play の開始ごとに進める番号)。</summary>
    public int PlaySession { get; }

    /// <summary>停止が始まっていないか。await の後はこれ(または <see cref="Participant.IsActive"/>)を確かめてから触る。</summary>
    public bool IsActive { get; private set; } = true;

    /// <summary>起動の状態。</summary>
    public GameSessionState State { get; private set; } = GameSessionState.Starting;

    /// <summary>起動に失敗した理由(<see cref="GameSessionState.Failed"/> のとき)。</summary>
    public string? FailureReason { get; private set; }

    /// <summary>セッションの取り消しスコープ(Play 停止で逆順に解放)。参加者の寿命の後始末はここへ積む。</summary>
    public LifetimeScope Scope { get; }

    /// <summary>今の World の取り消しスコープ(World の終了・Play 停止で解放)。操作権と GameRules の後始末はここ。</summary>
    public LifetimeScope WorldScope { get; private set; }

    /// <summary>適用中の構成(構成なし・起動前は null)。</summary>
    public ExperienceDefinition? Experience { get; private set; }

    /// <summary>今の World の GameRules(構成なし・起動前・起動失敗は null)。</summary>
    public GameRules? Rules { get; private set; }

    public IReadOnlyList<Participant> Participants => _participants;

    /// <summary>
    /// 操作中の Body が消えた(破棄された)。検出は毎フレーム Update 冒頭(破棄の同期点の後)で、
    /// 操作権は通知の前に解放済み。GameRules.OnBodyLost の後に呼ばれる。
    /// </summary>
    public event Action<Participant, Entity>? BodyLost;

    /// <summary>準備完了になった(<see cref="GameSessionState.Ready"/> へ遷移したとき 1 回)。</summary>
    public event Action? Ready;

    /// <summary>
    /// セッション全体の状態(キャンペーンの進行・World をまたいで持ち越すもの)。型ごとに 1 個を遅延生成して返す。
    /// World の切り替えでは消えない(World の状態は GameRules、参加者ごとの状態は <see cref="Participant.GetState{T}"/>)。
    /// ゲームアセンブリの型もここに置けるが、ホットリロードでは破棄される(旧アセンブリを掴まないため)。
    /// </summary>
    public T GetState<T>() where T : class, new() => _state.Get<T>();

    /// <summary>状態を持っているか(生成はしない)。</summary>
    public bool TryGetState<T>(out T? state) where T : class => _state.TryGet(out state);

    // ===== 起動 =====

    /// <summary>通常のスクリプトを動かしてよいか(Play 中でなければ true。ScriptHost のゲート)。</summary>
    internal static bool IsGameplayOpen() => Current is not { } session || session.State == GameSessionState.Ready;

    /// <summary>起動する(Play 開始時に 1 回)。構成を決め、あれば非同期に読み込む。</summary>
    private void BeginStartup()
    {
        StartupSettings settings = ReadSettings();
        if (!settings.Specified)
        {
            if (!string.IsNullOrEmpty(settings.ExperienceSource))
            {
                Native.LogInfo($"GameSession: 構成なし({settings.ExperienceSource})");
            }
            MarkReady(); // 構成なし: 参加者も GameRules も作らない
            return;
        }
        SetGameplayOpen(false); // 準備完了まで World のゲーム用シミュレーションを止める(描画・ロードは動く)
        if (!settings.Experience.IsValid)
        {
            Fail($"Experience が「指定」ですが資産が空です({settings.ExperienceSource})");
            return;
        }
        using (_sessionTasks.Activate()) // 起動の待ち(ロード)は Play 停止でキャンセルされる
        {
            StartupAsync(settings).Forget();
        }
    }

    private async ZnTask StartupAsync(StartupSettings settings)
    {
        var experienceRef = new ScriptDataRef<ExperienceDefinition>(settings.Experience.Low, settings.Experience.High);
        ExperienceDefinition? experience = await experienceRef.LoadAsync();
        if (!IsActive)
        {
            return;
        }
        if (experience == null)
        {
            Fail($"Experience {settings.Experience}({settings.ExperienceSource})を読み込めません"
                + "(資産が無い・ExperienceDefinition の派生ではない・ロードに失敗した)");
            return;
        }
        if (await BeginWorldAsync(experience, settings.DefaultRules, settings.ExperienceSource))
        {
            MarkReady();
        }
    }

    /// <summary>
    /// World を始める(§4 の 3〜5): GameRules の型を決めて作り、準備(OnPrepareAsync)を待ち、OnStart・参加者の用意・初回スポーン。
    /// 失敗は <see cref="Fail"/> して false。World の切り替えでも呼ぶ(参加者は作り直さない)。
    /// </summary>
    internal async ZnTask<bool> BeginWorldAsync(ExperienceDefinition experience, string? projectDefaultRules, string experienceSource)
    {
        SetGameplayOpen(false); // この World の準備が終わるまで止める(起動時は既に閉じている。World の切り替えではここで閉じる)
        if (!CreateRules(experience, projectDefaultRules, experienceSource))
        {
            return false;
        }
        GameRules rules = Rules!;
        TaskScope? previousScope = TaskScope.CurrentRaw;
        TaskScope.CurrentRaw = _worldTasks; // 準備の待ちは World の終了でもキャンセルされる
        ZnTask prepare;
        try
        {
            prepare = rules.OnPrepareAsync();
        }
        catch (Exception e)
        {
            Fail($"GameRules.OnPrepareAsync が例外を投げました: {e.Message}");
            return false;
        }
        finally
        {
            TaskScope.CurrentRaw = previousScope;
        }
        try
        {
            await prepare;
        }
        catch (OperationCanceledException)
        {
            return false; // Play 停止・World の終了
        }
        catch (Exception e)
        {
            Fail($"GameRules.OnPrepareAsync が失敗しました: {e.Message}");
            return false;
        }
        if (!IsActive || !ReferenceEquals(Rules, rules))
        {
            return false; // 待っている間に止まった / World が替わった
        }
        bool started;
        try
        {
            started = await StartWorldAsync(rules);
        }
        catch (OperationCanceledException)
        {
            return false; // Play 停止・World の終了
        }
        if (started && State == GameSessionState.Ready)
        {
            SetGameplayOpen(true); // World の切り替え(起動時は MarkReady が開く)
        }
        return started;
    }

    /// <summary>GameRules の型を決めて作る(§2: Experience の指定 → プロジェクトの既定 → エンジン標準)。</summary>
    private bool CreateRules(ExperienceDefinition experience, string? projectDefaultRules, string experienceSource)
    {
        Experience = experience;
        string? rulesName = null;
        string rulesSource;
        if (!experience.Rules.IsEmpty)
        {
            rulesName = experience.Rules.TypeName;
            rulesSource = "Experience の指定";
        }
        else if (!string.IsNullOrEmpty(projectDefaultRules))
        {
            rulesName = projectDefaultRules;
            rulesSource = "プロジェクトの既定";
        }
        else
        {
            rulesSource = "エンジン標準";
        }
        GameRules? rules;
        if (rulesName == null)
        {
            rules = new GameRules();
        }
        else
        {
            var reference = new SubclassOf<GameRules>(rulesName);
            if (reference.Resolve() == null)
            {
                Fail($"GameRules の型 {rulesName}({rulesSource})を解決できません(型が無い・GameRules の派生ではない)");
                return false;
            }
            rules = reference.CreateInstance();
            if (rules == null)
            {
                Fail($"GameRules の型 {rulesName}({rulesSource})を作れません(抽象・既定コンストラクタが無い)");
                return false;
            }
        }
        rules.Session = this;
        rules.Experience = experience;
        Rules = rules;
        Native.LogInfo($"GameRules: {rules.GetType().FullName}({rulesSource})/ Experience: {experienceSource}");
        return true;
    }

    /// <summary>
    /// OnStart・ローカル参加者の用意(既にいれば作らない)・各参加者の開始(OnParticipantReadyAsync。既定 = 初回スポーン)。
    /// 開始の失敗は起動失敗(<see cref="Fail"/> して false)。
    /// </summary>
    private async ZnTask<bool> StartWorldAsync(GameRules rules)
    {
        if (!InvokeRules(static r => r.OnStart(), "OnStart"))
        {
            Fail("GameRules.OnStart が例外を投げました");
            return false;
        }
        // ローカル参加者(既にいれば作らない = World をまたいでも重複しない)。
        for (int i = 0; i < Experience!.LocalParticipants; ++i)
        {
            if (FindLocal(i) == null)
            {
                AddParticipant($"Player{i}", i);
            }
        }
        foreach (Participant participant in _participants.ToArray())
        {
            if (!participant.IsActive)
            {
                continue;
            }
            ParticipantStart start = await StartParticipantAsync(rules, participant);
            if (!IsActive || !ReferenceEquals(Rules, rules))
            {
                return false; // 待っている間に止まった / World が替わった
            }
            if (!start.Succeeded)
            {
                Fail(start.FailureReason ?? $"{participant.Name} を開始できません");
                return false;
            }
        }
        return true;
    }

    /// <summary>GameRules.OnParticipantReadyAsync を World の ZnTask owner の下で呼ぶ(例外は失敗の結果にする)。</summary>
    private async ZnTask<ParticipantStart> StartParticipantAsync(GameRules rules, Participant participant)
    {
        TaskScope? previousScope = TaskScope.CurrentRaw;
        TaskScope.CurrentRaw = _worldTasks;
        ZnTask<ParticipantStart> pending;
        try
        {
            pending = rules.OnParticipantReadyAsync(participant);
        }
        catch (Exception e)
        {
            return ParticipantStart.Failed($"GameRules.OnParticipantReadyAsync が例外を投げました({participant.Name}): {e.Message}");
        }
        finally
        {
            TaskScope.CurrentRaw = previousScope;
        }
        try
        {
            return await pending;
        }
        catch (OperationCanceledException)
        {
            throw;
        }
        catch (Exception e)
        {
            return ParticipantStart.Failed($"GameRules.OnParticipantReadyAsync が失敗しました({participant.Name}): {e.Message}");
        }
    }

    /// <summary>World を終える(GameRules.OnEnd → World の継続をキャンセル → 操作権を外す)。参加者は残る。</summary>
    internal void EndWorld()
    {
        if (Rules != null)
        {
            InvokeRules(static r => r.OnEnd(), "OnEnd");
        }
        _worldTasks.Cancel();
        WorldScope.Dispose(); // 操作権(入力の結線)はここで外れる
        foreach (Participant participant in _participants)
        {
            participant.Possession = null;
        }
        Rules = null;
        _worldTasks = TaskScope.Root.CreateChild("World");
        WorldScope = Scope.CreateChild("World");
    }

    private void MarkReady()
    {
        if (State == GameSessionState.Ready)
        {
            return;
        }
        State = GameSessionState.Ready;
        SetGameplayOpen(true);         // 物理・アニメーションの時間を進め始める(Pause 予約があればここで止まる)
        ScriptHost.OnGameplayReady(); // 保留していた OnSimulate を始める(止まったら始めずに保留)
        if (ScriptHost.Halted)
        {
            _readyPending = true; // Ready の購読者(ユーザーコード)も次の進めるフレームまで保留(PlayPause.md §5)
            return;
        }
        InvokeReady();
    }

    // 準備完了の瞬間に止めたため発火を保留した Ready(次の進めるフレームで ScriptHost が発火させる)。
    private bool _readyPending;

    /// <summary>保留していた Ready を発火する(止まっていないフレームで ScriptHost が呼ぶ)。</summary>
    internal static void FireDeferredReady()
    {
        if (_current is { _readyPending: true } session)
        {
            session._readyPending = false;
            session.InvokeReady();
        }
    }

    private void InvokeReady()
    {
        try
        {
            Ready?.Invoke();
        }
        catch (Exception e)
        {
            Native.LogError($"GameSession.Ready の購読者が例外を投げました: {e}");
        }
    }

    private void Fail(string reason)
    {
        State = GameSessionState.Failed;
        FailureReason = reason;
        SetGameplayOpen(false); // 門は閉じたまま(ゲームは始まらない。描画は動く)
        Native.LogError($"GameSession の起動に失敗しました: {reason}(ゲームは始まりません)");
    }

    /// <summary>active world のゲーム用シミュレーションの門(native の WorldGameplayGate)を開閉する。</summary>
    private static unsafe void SetGameplayOpen(bool open)
    {
        if (Native.Api.SetGameplayOpen != null)
        {
            Native.Api.SetGameplayOpen(open ? 1 : 0);
        }
        if (open)
        {
            // 準備完了の瞬間(起動 / World の切り替え)。Pause 予約があれば、このフレームの残りを止める。
            ScriptHost.HaltIfPauseRequested();
        }
    }

    /// <summary>GameRules を呼ぶ(World の ZnTask owner の下で。例外はログして false)。</summary>
    private bool InvokeRules(Action<GameRules> call, string what)
    {
        if (Rules is not { } rules)
        {
            return false;
        }
        TaskScope? previousScope = TaskScope.CurrentRaw;
        TaskScope.CurrentRaw = _worldTasks;
        try
        {
            call(rules);
            return true;
        }
        catch (Exception e)
        {
            Native.LogError($"GameRules.{what} が例外を投げました({rules.GetType().FullName}): {e}");
            return false;
        }
        finally
        {
            TaskScope.CurrentRaw = previousScope;
        }
    }

    /// <summary>
    /// 起動構成の決定結果。<see cref="Specified"/> = false は構成なし(明示・または全層が継承)。true で Experience が無効なのは
    /// 「指定」なのに資産が空の層(起動エラー)。
    /// </summary>
    private readonly record struct StartupSettings(bool Specified, ResourceRef Experience, string ExperienceSource, string? DefaultRules);

    // 層ごとの指定(native の ExperienceChoice と同じ数値)。
    private const byte ChoiceInherit = 0;
    private const byte ChoiceUse = 1;
    private const byte ChoiceNone = 2;

    /// <summary>
    /// 起動構成を native(WorldGameSettings)から読む(GameFramework.md §2)。層 = 起動時の指定 &gt; レベル &gt; プロジェクト。
    /// 最初に「継承」でない層で決まる(「構成なし」の明示で下の層の既定を止められる)。
    /// </summary>
    private static unsafe StartupSettings ReadSettings()
    {
        if (Native.Api.GetGameSettings == null)
        {
            return default;
        }
        byte* choices = stackalloc byte[3];
        ulong* guids = stackalloc ulong[6];
        byte* rules = stackalloc byte[512];
        int rulesLength = Native.Api.GetGameSettings(choices, guids, rules, 512);
        if (rulesLength < 0)
        {
            return default; // 設定の無い World(ヘッドレスのテスト等)= 構成なし
        }
        string? defaultRules = rulesLength > 0 && rulesLength <= 512
            ? System.Text.Encoding.UTF8.GetString(rules, rulesLength)
            : null;
        string[] sources = ["起動時の指定", "レベル設定", "プロジェクト設定"];
        for (int i = 0; i < 3; ++i)
        {
            switch (choices[i])
            {
                case ChoiceInherit:
                    continue;
                case ChoiceNone:
                    return new StartupSettings(false, default, sources[i], defaultRules);
                case ChoiceUse:
                    return new StartupSettings(true, new ResourceRef { Low = guids[i * 2], High = guids[i * 2 + 1] }, sources[i], defaultRules);
                default:
                    continue; // 未知の値は継承として扱う
            }
        }
        return new StartupSettings(false, default, string.Empty, defaultRules);
    }

    // ===== 参加者 =====

    /// <summary>
    /// 参加者を加える。localPlayerIndex &gt;= 0 はローカル操作者(同じ番号の参加者は 1 人まで)、-1 は持たない。
    /// 停止後・番号重複は InvalidOperationException。
    /// </summary>
    public Participant AddParticipant(string name, int localPlayerIndex = -1)
    {
        if (!IsActive)
        {
            throw new InvalidOperationException("GameSession は終了しています");
        }
        if (localPlayerIndex >= 0 && FindLocal(localPlayerIndex) != null)
        {
            throw new InvalidOperationException($"ローカルプレイヤー {localPlayerIndex} の参加者は既にいます");
        }
        var participant = new Participant(this, _nextParticipantId++, name, localPlayerIndex < 0 ? -1 : localPlayerIndex);
        _participants.Add(participant);
        return participant;
    }

    /// <summary>参加者を外す(操作権を解放する。Body は破棄しない)。既に外れていれば false。</summary>
    public bool RemoveParticipant(Participant participant)
    {
        if (participant.Session != this || participant.Removed)
        {
            return false;
        }
        ReleaseCore(participant, clearCamera: IsActive, cameraBlendSeconds: 0.0f);
        foreach (InputAttachmentRecord record in participant.InputAttachments.ToArray())
        {
            record.Scope.Dispose(); // 操作権とは別の入力も離脱で降りる
        }
        participant.Removed = true;
        _participants.Remove(participant);
        return true;
    }

    /// <summary>ローカルプレイヤー番号の参加者(居なければ null)。</summary>
    public Participant? FindLocal(int localPlayerIndex)
    {
        foreach (Participant participant in _participants)
        {
            if (participant.LocalPlayerIndex == localPlayerIndex)
            {
                return participant;
            }
        }
        return null;
    }

    /// <summary>body を操作している参加者(居なければ null)。</summary>
    public Participant? FindController(Entity body)
    {
        if (!body.IsValid)
        {
            return null;
        }
        foreach (Participant participant in _participants)
        {
            if (participant.Possession != null && participant.Possession.Body.Equals(body))
            {
                return participant;
            }
        }
        return null;
    }

    // ===== 操作権 =====

    /// <summary>
    /// participant に body を操作させる(操作権の付け替えの唯一の入口)。手順:
    /// <list type="number">
    /// <item>検証(セッション・参加者・Body の生存・他人の操作中でないか)。失敗なら何も変えない。</item>
    /// <item>ローカル参加者なら新しい Body の入力(PlayerInputComponent)の持ち主を自分にする(調停者への割り当て)。失敗なら何も変えない。</item>
    /// <item>旧 Body の操作権を解放する(入力を外す)。新を先に結線するので、両方に共通のコンテキストは途切れない。</item>
    /// <item>ローカル参加者なら Body 内(自分→子孫)の最初の CameraComponent へカメラを向ける(無ければ触らない)。</item>
    /// </list>
    /// 解放は操作権ごとの子スコープ(World スコープの下)に積まれ、Release・Body の消失・参加者の離脱・World の終了・Play 停止の
    /// どれでも同じ経路で外れる。
    /// </summary>
    public PossessResult Possess(Participant participant, Entity body, float cameraBlendSeconds = 0.0f)
    {
        if (!IsActive)
        {
            return PossessResult.SessionEnded;
        }
        if (participant.Session != this || participant.Removed)
        {
            return PossessResult.ParticipantRemoved;
        }
        if (!IsAlive(body))
        {
            return PossessResult.InvalidBody;
        }
        Participant? holder = FindController(body);
        if (ReferenceEquals(holder, participant))
        {
            return PossessResult.Possessed;
        }
        if (holder != null || FindInputAttacher(body) != null)
        {
            return PossessResult.BodyTaken; // 他人の Body、または AttachInput で入力だけ積まれている Entity(操作権と重ねない)
        }

        bool inputBound = false;
        if (participant.IsLocal)
        {
            int bind = BindInput(body, participant.LocalPlayerIndex);
            if (bind < 0)
            {
                return PossessResult.InputFailed;
            }
            inputBound = bind > 0;
        }

        // ここから確定(以降は失敗しない)。
        ReleaseCore(participant, clearCamera: false, cameraBlendSeconds: 0.0f);
        LifetimeScope scope = WorldScope.CreateChild($"possess:{participant.Name}");
        if (inputBound)
        {
            scope.Defer("input", () => UnbindInput(body));
        }
        // 視点を切り替えたときだけ記録に残す(ビューが無ければ切り替えずに進む = 操作権の付け替えを途中で止めない。
        // 手放すときは切り替えたビューが今も在る場合だけ戻す。GameplayScriptingModel.md §7.4)。
        Entity camera = default;
        if (participant.IsLocal)
        {
            Entity found = FindCamera(body);
            View view = View.ForPlayer(participant.LocalPlayerIndex);
            if (found.IsValid && view.Exists)
            {
                Camera.SetTarget(found, cameraBlendSeconds, view: view);
                camera = found;
            }
        }
        var record = new PossessionRecord(participant, body, camera, scope);
        participant.Possession = record;
        scope.Defer("record", () =>
        {
            if (ReferenceEquals(participant.Possession, record))
            {
                participant.Possession = null;
            }
        });
        return PossessResult.Possessed;
    }

    /// <summary>
    /// 操作権を手放す(Body は残る)。ローカル参加者で Possess がカメラを向けていたなら自動選択へ戻す。
    /// 操作していなければ false。
    /// </summary>
    public bool Release(Participant participant, float cameraBlendSeconds = 0.0f)
        => participant.Session == this && ReleaseCore(participant, clearCamera: true, cameraBlendSeconds);

    // ===== 操作権とは別の入力(メニュー・Experience の参加者用。Body を持たない参加者にも入力を積む)=====

    /// <summary>
    /// entity の入力文脈(PlayerInputComponent)を、Body の操作権とは別に participant(ローカル操作者)へ積む。
    /// タイトルのメニュー用 Entity や Experience の参加者用コンテキストなど「Body が替わっても残る入力」はこれで積む
    /// (Body の入力は <see cref="Possess"/>)。同じ Entity を Possess と AttachInput の両方で持つことはできない。
    /// 解放は <see cref="DetachInput"/>・参加者の離脱・World の終了・Play 停止のどれでも同じスコープ経由。
    /// 既に積んでいれば true。非ローカル参加者・PlayerInputComponent の無い Entity・破棄済み Entity は false。
    /// </summary>
    public bool AttachInput(Participant participant, Entity entity)
    {
        if (!IsActive || participant.Session != this || participant.Removed || !participant.IsLocal || !IsAlive(entity))
        {
            return false;
        }
        if (participant.HasAttachedInput(entity))
        {
            return true;
        }
        if (FindController(entity) != null || FindInputAttacher(entity) != null)
        {
            return false; // 操作中の Body / 他の参加者が積んでいる Entity
        }
        if (BindInput(entity, participant.LocalPlayerIndex) <= 0)
        {
            return false; // 入力無し(PlayerInputComponent が無い)か失敗
        }
        LifetimeScope scope = WorldScope.CreateChild($"input:{participant.Name}");
        scope.Defer("input", () => UnbindInput(entity));
        var record = new InputAttachmentRecord(entity, scope);
        participant.InputAttachments.Add(record);
        scope.Defer("record", () => participant.InputAttachments.Remove(record));
        return true;
    }

    /// <summary><see cref="AttachInput"/> で積んだ入力を降ろす。積んでいなければ false。</summary>
    public bool DetachInput(Participant participant, Entity entity)
    {
        if (participant.Session != this)
        {
            return false;
        }
        foreach (InputAttachmentRecord record in participant.InputAttachments)
        {
            if (record.Entity.Equals(entity))
            {
                record.Scope.Dispose(); // Defer("record") が一覧から外す
                return true;
            }
        }
        return false;
    }

    /// <summary>entity の入力を AttachInput で積んでいる参加者(居なければ null)。</summary>
    public Participant? FindInputAttacher(Entity entity)
    {
        if (!entity.IsValid)
        {
            return null;
        }
        foreach (Participant participant in _participants)
        {
            if (participant.HasAttachedInput(entity))
            {
                return participant;
            }
        }
        return null;
    }

    private bool ReleaseCore(Participant participant, bool clearCamera, float cameraBlendSeconds)
    {
        PossessionRecord? record = participant.Possession;
        if (record == null)
        {
            return false;
        }
        participant.Possession = null;
        record.Scope.Dispose();
        if (clearCamera && participant.IsLocal && record.Camera.IsValid)
        {
            View view = View.ForPlayer(participant.LocalPlayerIndex);
            if (view.Exists)
            {
                Camera.ClearTarget(cameraBlendSeconds, view: view);
            }
        }
        return true;
    }

    // ===== Body の生成 =====

    /// <summary>
    /// Body を生成し、<see cref="SpawnRequest.Possess"/> なら participant に操作させる(同期。未ロードの prefab は
    /// ヒッチしうる=<see cref="SpawnBodyAsync"/> を推奨)。
    /// <list type="bullet">
    /// <item>位置: <see cref="SpawnRequest.Location"/>(座標の明示)→ <see cref="SpawnRequest.StartPoint"/>(地点の明示。
    ///   有効な PlayerStart で <see cref="GameRules.CanSpawnAt"/> を満たさなければ <see cref="SpawnStatus.InvalidStartPoint"/>)→
    ///   GameRules の <see cref="GameRules.ChoosePlayerStart"/>(GameRules が無ければ番号の一致する地点 → 誰でも可の地点)。
    ///   どれも無ければ <see cref="SpawnStatus.NoStartPoint"/>(原点へは置かない)。</item>
    /// <item>選んだ地点は生成の直前に <see cref="GameRules.CanSpawnAt"/> で確かめ直す。</item>
    /// <item>生成した後で操作させられなかった場合は Body を破棄して <see cref="SpawnStatus.PossessFailed"/>。</item>
    /// </list>
    /// </summary>
    public SpawnResult SpawnBody(Participant participant, SpawnRequest request)
    {
        ArgumentNullException.ThrowIfNull(request);
        SpawnStatus precondition = CheckSpawnPreconditions(participant, request);
        if (precondition != SpawnStatus.Spawned)
        {
            return SpawnResult.Fail(precondition);
        }
        SpawnStatus locationStatus = ResolveLocation(participant, request, out SpawnLocation location);
        if (locationStatus != SpawnStatus.Spawned)
        {
            return SpawnResult.Fail(locationStatus);
        }

        Entity body = World.SpawnPrefab(request.Prefab, default, location.Position, location.Rotation, Vector3.One);
        if (!body.IsValid)
        {
            return SpawnResult.Fail(SpawnStatus.SpawnFailed);
        }
        if (!request.Possess)
        {
            return new SpawnResult(SpawnStatus.Spawned, body);
        }
        PossessResult possess = Possess(participant, body);
        if (possess != PossessResult.Possessed)
        {
            Native.LogWarning($"GameSession: 生成した Body を {participant.Name} に操作させられませんでした({possess})。破棄します");
            body.Destroy();
            return new SpawnResult(SpawnStatus.PossessFailed, default, possess);
        }
        return new SpawnResult(SpawnStatus.Spawned, body, possess);
    }

    /// <summary>
    /// prefab のロードを待ってから <see cref="SpawnBody"/> する。待っている間に Play が停止した・参加者が離脱した
    /// 場合は何も生成しない(await の後で必ず確かめる。呼び出し元スクリプトの寿命キャンセルでも止まる)。
    /// </summary>
    public async ZnTask<SpawnResult> SpawnBodyAsync(Participant participant, SpawnRequest request)
    {
        ArgumentNullException.ThrowIfNull(request);
        SpawnStatus precondition = CheckSpawnPreconditions(participant, request);
        if (precondition != SpawnStatus.Spawned)
        {
            return SpawnResult.Fail(precondition);
        }
        if (request.Prefab.GetState() != ResourceState.Ready)
        {
            ZLoadRequest load = request.Prefab.LoadAsync();
            await load;
            if (load.HasFailures)
            {
                Native.LogWarning($"GameSession: Body prefab {request.Prefab} のロードに失敗しました");
                return SpawnResult.Fail(SpawnStatus.LoadFailed);
            }
        }
        // ロード中に終了した場合はここで止まる(生成すると誰も片付けない Body が残る)。
        return SpawnBody(participant, request);
    }

    private SpawnStatus CheckSpawnPreconditions(Participant participant, SpawnRequest request)
    {
        if (!IsActive)
        {
            return SpawnStatus.SessionEnded;
        }
        if (participant.Session != this || participant.Removed)
        {
            return SpawnStatus.ParticipantRemoved;
        }
        return request.Prefab.IsValid ? SpawnStatus.Spawned : SpawnStatus.InvalidPrefab;
    }

    private SpawnStatus ResolveLocation(Participant participant, SpawnRequest request, out SpawnLocation location)
    {
        location = default;
        if (request.Location is { } explicitLocation)
        {
            location = explicitLocation;
            return SpawnStatus.Spawned;
        }
        List<PlayerStartCandidate> starts = CollectStarts(participant.LocalPlayerIndex);
        PlayerSpawnContext? context = Rules != null ? new PlayerSpawnContext(Rules, participant, request.Reason, starts) : null;
        PlayerStartCandidate chosen;
        if (request.StartPoint.IsValid)
        {
            // 地点の明示: ChoosePlayerStart を通さず、その地点を検証して使う(無効なら別の地点へ黙って変えない)。
            int index = starts.FindIndex(s => s.Entity.Equals(request.StartPoint));
            if (index < 0)
            {
                return SpawnStatus.InvalidStartPoint;
            }
            chosen = starts[index];
        }
        else if (context != null)
        {
            PlayerStartSelection selection = context.Rules.ChoosePlayerStart(context);
            if (selection.Start is not { } start)
            {
                return SpawnStatus.NoStartPoint;
            }
            chosen = start;
        }
        else
        {
            // GameRules の無い構成(構成なしで手動スポーンする場合): 番号の一致する地点 → 誰でも可の地点。
            PlayerStartCandidate? fallback = starts.Where(static s => !s.AcceptsAnyPlayer).Cast<PlayerStartCandidate?>().FirstOrDefault()
                ?? starts.Cast<PlayerStartCandidate?>().FirstOrDefault();
            if (fallback is not { } start)
            {
                return SpawnStatus.NoStartPoint;
            }
            chosen = start;
        }
        // 選んだ地点を生成の直前に確かめ直す。
        if (context != null && !context.CanSpawnAt(chosen))
        {
            return request.StartPoint.IsValid ? SpawnStatus.InvalidStartPoint : SpawnStatus.NoStartPoint;
        }
        location = new SpawnLocation(chosen.Position, chosen.Rotation);
        return SpawnStatus.Spawned;
    }

    /// <summary>World の有効な PlayerStart(番号の突き合わせ済み: 一致する地点と誰でも可の地点)。</summary>
    private static unsafe List<PlayerStartCandidate> CollectStarts(int playerIndex)
    {
        var result = new List<PlayerStartCandidate>();
        if (Native.Api.CollectPlayerStarts == null)
        {
            return result;
        }
        const int Capacity = 64;
        ulong* entities = stackalloc ulong[Capacity];
        float* positions = stackalloc float[Capacity * 3];
        float* rotations = stackalloc float[Capacity * 4];
        int* indices = stackalloc int[Capacity];
        int count = Math.Min(Native.Api.CollectPlayerStarts(playerIndex, entities, positions, rotations, indices, Capacity), Capacity);
        for (int i = 0; i < count; ++i)
        {
            result.Add(new PlayerStartCandidate(
                new Entity(entities[i]),
                new Vector3(positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]),
                new Quaternion(rotations[i * 4], rotations[i * 4 + 1], rotations[i * 4 + 2], rotations[i * 4 + 3]),
                indices[i]));
        }
        return result;
    }

    // ===== ScriptHost からの駆動(internal) =====

    internal static void OnPlayStarted(int playSession)
    {
        if (_current != null)
        {
            // 前のセッションが停止通知なしで残っていた(再入・テスト)。後始末を済ませてから作り直す。
            OnPlayStopping();
            OnPlayStopped();
        }
        _current = new GameSession(playSession);
        _current.BeginStartup();
    }

    /// <summary>停止の開始(OnEndSimulation と ZnTask キャンセルの前)。以後の Possess/参加を拒否する。</summary>
    internal static void OnPlayStopping()
    {
        if (_current != null)
        {
            _current.IsActive = false;
        }
    }

    /// <summary>停止の完了(ZnTask キャンセルの後)。World を終え、スコープを逆順に解放して Current を外す。</summary>
    internal static void OnPlayStopped()
    {
        GameSession? session = _current;
        if (session == null)
        {
            return;
        }
        _current = null;
        session.IsActive = false;
        if (session.Rules != null)
        {
            session.InvokeRules(static r => r.OnEnd(), "OnEnd");
            session.Rules = null;
        }
        session.Scope.Dispose(); // World スコープ(操作権)も子としてここで外れる
        foreach (Participant participant in session._participants)
        {
            participant.Possession = null;
            participant.Removed = true;
        }
        session._participants.Clear();
        session.BodyLost = null;
        session.Ready = null;
    }

    /// <summary>毎フレーム(Update 冒頭・ZnTask 再開の前): 操作中の Body の消失を検出する。</summary>
    internal static void Pump() => _current?.DetectLostBodies();

    /// <summary>ホットリロード前: ゲームアセンブリを掴む参照(状態・イベント購読・GameRules)を捨てる。</summary>
    internal static void OnGameAssemblyUnloading()
    {
        GameSession? session = _current;
        if (session == null)
        {
            return;
        }
        foreach (Participant participant in session._participants)
        {
            participant.DropCollectibleState();
        }
        session._state.DropCollectible();
        session.BodyLost = DropCollectibleHandlers(session.BodyLost);
        session.Ready = DropCollectibleHandlers(session.Ready);
        // GameRules / Experience がゲームの型なら作り直す(ゲームの型を掴まない)。フィールドは引き継げるものだけ控えておく。
        if (session.Rules is { } rules && rules.GetType().Assembly.IsCollectible)
        {
            session._pendingRulesRecreate = true;
            session._rulesCarryOver = GameRulesCarryOver.Capture(rules);
            session.Rules = null;
        }
        if (session.Experience is { } experience && experience.GetType().Assembly.IsCollectible)
        {
            session._pendingRulesRecreate = true;
            session.Experience = null;
        }
    }

    /// <summary>ホットリロード後: 捨てた GameRules を新しい型で作り直す(Experience も読み直す)。</summary>
    internal static void OnGameAssemblyLoaded()
    {
        GameSession? session = _current;
        if (session is not { _pendingRulesRecreate: true, IsActive: true })
        {
            return;
        }
        session._pendingRulesRecreate = false;
        Dictionary<string, object?>? carryOver = session._rulesCarryOver;
        session._rulesCarryOver = null;
        StartupSettings settings = ReadSettings();
        if (!settings.Specified || !settings.Experience.IsValid)
        {
            return;
        }
        var experienceRef = new ScriptDataRef<ExperienceDefinition>(settings.Experience.Low, settings.Experience.High);
        if (experienceRef.Load() is not { } experience)
        {
            Native.LogWarning("GameSession: ホットリロード後に Experience を読み直せませんでした(GameRules なしで続けます)");
            return;
        }
        session.Experience = experience;
        string? rulesName = !experience.Rules.IsEmpty ? experience.Rules.TypeName : settings.DefaultRules;
        GameRules? rules = string.IsNullOrEmpty(rulesName) ? new GameRules() : new SubclassOf<GameRules>(rulesName).CreateInstance();
        if (rules == null)
        {
            Native.LogWarning($"GameSession: ホットリロード後に GameRules {rulesName} を作れませんでした(GameRules なしで続けます)");
            return;
        }
        rules.Session = session;
        rules.Experience = experience;
        if (carryOver != null)
        {
            GameRulesCarryOver.Apply(rules, carryOver);
        }
        session.Rules = rules;
        session.InvokeRules(static r => r.OnReloaded(), "OnReloaded"); // World は続いている(OnStart は呼ばない)
    }

    private bool _pendingRulesRecreate;
    private Dictionary<string, object?>? _rulesCarryOver;

    private static T? DropCollectibleHandlers<T>(T? handlers) where T : Delegate
    {
        if (handlers == null)
        {
            return null;
        }
        Delegate? kept = null;
        foreach (Delegate handler in handlers.GetInvocationList())
        {
            if (handler.Method.DeclaringType?.Assembly.IsCollectible != true
                && handler.Target?.GetType().Assembly.IsCollectible != true)
            {
                kept = Delegate.Combine(kept, handler);
            }
        }
        return (T?)kept;
    }

    private void DetectLostBodies()
    {
        if (!IsActive)
        {
            return;
        }
        _lostScratch.Clear();
        _lostBodies.Clear();
        foreach (Participant participant in _participants)
        {
            PossessionRecord? record = participant.Possession;
            if (record != null && !IsAlive(record.Body))
            {
                _lostScratch.Add(participant);
                _lostBodies.Add(record.Body);
            }
        }
        for (int i = 0; i < _lostScratch.Count; ++i)
        {
            // カメラは戻さない: 消えた source の扱いは CameraDirector の契約(自動選択へ落ちる)。
            ReleaseCore(_lostScratch[i], clearCamera: false, cameraBlendSeconds: 0.0f);
        }
        for (int i = 0; i < _lostScratch.Count; ++i)
        {
            Participant participant = _lostScratch[i];
            Entity body = _lostBodies[i];
            InvokeRules(r => r.OnBodyLost(participant, body), "OnBodyLost");
            try
            {
                BodyLost?.Invoke(participant, body);
            }
            catch (Exception e)
            {
                Native.LogError($"GameSession.BodyLost の購読者が例外を投げました: {e}");
            }
        }
        _lostScratch.Clear();
        _lostBodies.Clear();
    }

    // ===== native =====

    private static unsafe bool IsAlive(Entity entity)
        => entity.IsValid && Native.Api.IsEntityAlive != null && Native.Api.IsEntityAlive(entity.Id) != 0;

    private static unsafe int BindInput(Entity body, int playerIndex)
        => Native.Api.InputBindEntity != null ? Native.Api.InputBindEntity(body.Id, playerIndex) : 0;

    private static unsafe void UnbindInput(Entity body)
    {
        if (Native.Api.InputUnbindEntity != null)
        {
            Native.Api.InputUnbindEntity(body.Id);
        }
    }

    private static unsafe Entity FindCamera(Entity body)
        => Native.Api.FindComponentInSubtree != null
            ? new Entity(Native.Api.FindComponentInSubtree(body.Id, CameraComponent.TypeId))
            : default;

    public override string ToString()
        => $"GameSession(#{PlaySession}, {State}, {_participants.Count} participants{(IsActive ? "" : ", ended")})";
}
