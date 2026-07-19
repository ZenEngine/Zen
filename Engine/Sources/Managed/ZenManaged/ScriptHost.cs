using System.Diagnostics;
using System.Reflection;
using System.Runtime.InteropServices;
using System.Runtime.Loader;

namespace ZenManaged;

/// <summary>
/// managed 側スクリプトホスト(プロセス唯一)。C++ の Scripting/ScriptHost.cpp から
/// `Boot` で起動され、関数ポインタ表を交換する。以後の毎フレーム境界横断は Update 1 回で、
/// スクリプトのディスパッチ(仮想呼び出し)はこの内側で完結する。
///
/// - スクリプト型 = <see cref="ZScript"/> 派生の非抽象 public 型。ZenManaged 組み込み型+
///   Game アセンブリ(collectible ALC)から登録される。identity は型の完全名(FullName)。
/// - インスタンス表はエンティティハンドル(u64)キー。型未解決の attach は記録だけ残し、
///   アセンブリの(再)ロード時に解決を試みる(スクリプトのビルドが後から来ても直る)。
/// - **ホットリロード**: Game.dll を file watch し、変化したらフレーム境界(Update 冒頭)で
///   全ゲームスクリプトを detach → ALC unload → 新アセンブリ load → 記録(fields blob)から再生成。
///   プロパティの真実は最後に受信した ZTBS blob(エディタ/レベルが正)なので状態は blob 起点で戻る。
/// - 全 API はゲームスレッドから呼ばれる(watcher イベントだけ別スレッド=タイムスタンプ書きのみ)。
/// </summary>
public static class ScriptHost
{
    private sealed class ScriptRecord
    {
        public required ulong EntityId { get; init; }
        public required string TypeName { get; init; }
        public ZScript? Instance { get; set; } // null = 型未解決(アセンブリ後着/リロード中)
        public byte[] Fields { get; set; } = [];

        // 処理負荷の集計(script.stats。Stopwatch tick 単位・dump でリセット)。alloc-free の常時計測。
        public long StatTicks;
        public long StatMaxTicks;
        public int StatCalls;
        public long StatTaskTicks; // ZnTask 継続の再開時間(このスクリプトが owner の分)
    }

    // 型表は ScriptTypeDescriptor(生成コードが正・reflection はフォールバック)。ランタイムパスから
    // .NET reflection を排除する継ぎ目=NativeAOT/トリミング互換の前提。
    private static readonly Dictionary<string, ScriptTypeDescriptor> _builtinTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<string, ScriptTypeDescriptor> _gameTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<ulong, List<ScriptRecord>> _instances = new();

    private static AssemblyLoadContext? _gameContext;
    private static string? _gameAssemblyPath;
    private static FileSystemWatcher? _watcher;
    private static long _reloadRequestedAtMs = -1; // watcher スレッドが書く(volatile 相当の単一 long)
    private const long ReloadDebounceMs = 300;     // dotnet build の書き込み完了を待つ

    // play mode(edit=OnUpdate/Fixed/Late 停止・attach/プロパティ適用は生きる=Inspector は動く)。
    // 既定は play(スタンドアロン起動)。エディタは接続後 script.stop で edit mode に落とす。
    private static bool _playing = true;

    // per-script の Tracy/PIX ゾーンを張るか(C++ 側のコンパイル時定数。Boot で 1 回取得)。
    // false のとき境界呼び出し自体を省く=プロファイラ無効ビルドのコストゼロ。
    private static bool _profileZones;
    private const float FixedDeltaSeconds = 1.0f / 60.0f;
    private const int MaxFixedStepsPerFrame = 4; // 重いフレーム後のスパイラル防止(残りは切り捨て)
    private static float _fixedAccumulator;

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

            _profileZones = Native.Api.IsProfilerActive != null && Native.Api.IsProfilerActive() != 0;
            ZnTaskScheduler.ProfileZones = _profileZones;
            ZnTaskScheduler.ResumeProfiler = static (owner, ticks) =>
            {
                if (owner is ScriptRecord record)
                {
                    record.StatTaskTicks += ticks;
                }
            };

            // 組み込み型は同一コンパイル内の生成コードを直呼び(reflection ゼロ。AOT でもこのまま)。
            foreach (ScriptTypeDescriptor descriptor in Generated.ScriptRegistration.CreateDescriptors())
            {
                _builtinTypes[descriptor.TypeName] = descriptor;
            }
            Native.LogInfo($"ZenManaged boot ({Environment.Version}, 組み込みスクリプト型 {_builtinTypes.Count} 件)");
            return 1;
        }
        catch
        {
            return 0; // Boot 前はログ経路も無い(native 側が失敗ログを出す)
        }
    }

    // ===== エクスポート(例外を境界から漏らさない=UnmanagedCallersOnly からの例外はプロセス死) =====

    [UnmanagedCallersOnly]
    private static unsafe void UpdateExport(FrameContext* context)
    {
        try
        {
            ZTime.DeltaSeconds = context->DeltaSeconds;
            ZTime.TotalSeconds = context->TotalSeconds;
            ZTime.FrameNumber = context->FrameNumber;
            ZInput.BeginFrame(context);

            PumpReload();
            ZLoadRequest.PumpPending(); // アセットロードの完了発火(edit 中も動く=Inspector 起点のロード)

            if (!_playing)
            {
                _fixedAccumulator = 0.0f; // edit 中は固定ステップを溜めない(play 開始時のバーストを防ぐ)
                return;
            }

            // ZnTask の継続再開(NextFrame/Delay/WaitUntil)。契約=「次フレーム Update 先頭・
            // スクリプトディスパッチ前・play 中のみ」。
            ZnTaskScheduler.Pump(ZnTaskPhase.Update, context->DeltaSeconds);

            // 固定ステップ(OnUpdate より先。重いフレームでも最大 N 回=スパイラル防止)。
            _fixedAccumulator += context->DeltaSeconds;
            int steps = 0;
            while (_fixedAccumulator >= FixedDeltaSeconds && steps < MaxFixedStepsPerFrame)
            {
                _fixedAccumulator -= FixedDeltaSeconds;
                ZnTaskScheduler.Pump(ZnTaskPhase.FixedStep, FixedDeltaSeconds); // NextFixedStep=各ステップ冒頭
                DispatchAll(static (script, dt) => script.OnFixedUpdate(dt), FixedDeltaSeconds, "fixed-update");
                steps++;
            }
            if (steps == MaxFixedStepsPerFrame)
            {
                _fixedAccumulator = 0.0f;
            }

            DispatchAll(static (script, dt) => script.OnUpdate(dt), context->DeltaSeconds, "update");
        }
        catch (Exception e)
        {
            Native.LogError($"Script update failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static void LateUpdateExport(float deltaSeconds)
    {
        try
        {
            if (_playing)
            {
                ZnTaskScheduler.Pump(ZnTaskPhase.PreRender, deltaSeconds); // NextPreRender=ディスパッチ前
                DispatchAll(static (script, dt) => script.OnLateUpdate(dt), deltaSeconds, "late-update");
            }
        }
        catch (Exception e)
        {
            Native.LogError($"Script late-update failed: {e}");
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
            // 遷移通知: play 開始=OnEnable、停止=OnDisable(インスタンスは生きたまま=Inspector は動き続ける)。
            foreach (ScriptRecord record in SnapshotRecords())
            {
                if (record.Instance == null)
                {
                    continue;
                }
                try
                {
                    ZnTaskScheduler.CurrentOwner = record;
                    ZnTaskScheduler.CurrentOwnerName = record.TypeName;
                    if (play) { record.Instance.OnEnable(); } else { record.Instance.OnDisable(); }
                }
                catch (Exception e)
                {
                    Native.LogError($"Script {(play ? "enable" : "disable")} threw ({record.TypeName}): {e}");
                }
                finally
                {
                    ZnTaskScheduler.CurrentOwner = null;
                    ZnTaskScheduler.CurrentOwnerName = "";
                }
            }
            if (!play)
            {
                // 停止中に継続が走らない契約: play→edit で全 ZnTask をキャンセル(finally は走る)。
                // 巻き戻しの思想(真実はエディタ/blob)とも一貫=停止で走行状態は残さない。
                ZnTaskScheduler.CancelAll();
            }
            Native.LogInfo(play ? "スクリプト実行を開始しました(play)" : "スクリプト実行を停止しました(edit)");
        }
        catch (Exception e)
        {
            Native.LogError($"Script play-mode change failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe void OnScriptAttachedExport(ulong entityId, byte* typeName, byte* fields, int fieldsLength)
    {
        try
        {
            var blob = fieldsLength > 0 ? new ReadOnlySpan<byte>(fields, fieldsLength).ToArray() : [];
            Attach(entityId, Native.FromUtf8(typeName), blob);
        }
        catch (Exception e)
        {
            Native.LogError($"Script attach failed: {e}");
        }
    }

    [UnmanagedCallersOnly]
    private static unsafe void OnScriptDetachedExport(ulong entityId, byte* typeName)
    {
        try { Detach(entityId, Native.FromUtf8(typeName)); }
        catch (Exception e) { Native.LogError($"Script detach failed: {e}"); }
    }

    [UnmanagedCallersOnly]
    private static void OnEntityDestroyedExport(ulong entityId)
    {
        try { DestroyEntity(entityId); }
        catch (Exception e) { Native.LogError($"Script entity-destroy failed: {e}"); }
    }

    [UnmanagedCallersOnly]
    private static unsafe int IsScriptTypeExport(byte* typeName)
    {
        try
        {
            string name = Native.FromUtf8(typeName);
            return _builtinTypes.ContainsKey(name) || _gameTypes.ContainsKey(name) ? 1 : 0;
        }
        catch { return 0; }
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
    private static unsafe int WriteSchemaJsonExport(byte* path)
    {
        try
        {
            SchemaWriter.Write(Native.FromUtf8(path), CollectEditorVisibleDescriptors());
            return 1;
        }
        catch (Exception e)
        {
            Native.LogError($"Script schema export failed: {e}");
            return 0;
        }
    }

    /// <summary>schema へ出す型(SelfTest=ScriptingTests 用の組み込みは除外。attach 自体は可能なまま)。</summary>
    private static List<ScriptTypeDescriptor> CollectEditorVisibleDescriptors()
    {
        var descriptors = new List<ScriptTypeDescriptor>();
        foreach (ScriptTypeDescriptor descriptor in _builtinTypes.Values)
        {
            if (!descriptor.TypeName.StartsWith("ZenManaged.SelfTest", StringComparison.Ordinal))
            {
                descriptors.Add(descriptor);
            }
        }
        descriptors.AddRange(_gameTypes.Values);
        return descriptors;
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

    [UnmanagedCallersOnly]
    private static void ShutdownExport()
    {
        try
        {
            _watcher?.Dispose();
            _watcher = null;
            foreach (List<ScriptRecord> records in _instances.Values)
            {
                foreach (ScriptRecord record in records)
                {
                    SafeDetach(record);
                }
            }
            _instances.Clear();
            _gameTypes.Clear();
            _gameAssemblyPath = null;
            ZnTaskScheduler.CancelAll(); // owner なしの継続も含めて畳む(再初期化に持ち越さない)
            UnloadGameContext(); // 同一プロセスでの再初期化(テスト等)に旧アセンブリ/static 状態を持ち越さない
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
    /// </summary>
    private static void RegisterGameDescriptors(Assembly assembly)
    {
        if (assembly.GetType("ZenManaged.Generated.ScriptRegistration") is { } registration
            && registration.GetMethod("CreateDescriptors", BindingFlags.Public | BindingFlags.Static) is { } factory
            && factory.Invoke(null, null) is ScriptTypeDescriptor[] descriptors)
        {
            foreach (ScriptTypeDescriptor descriptor in descriptors)
            {
                _gameTypes[descriptor.TypeName] = descriptor;
            }
            return;
        }
        Native.LogWarning(
            "ScriptRegistration(生成コード)が見つかりません。reflection フォールバックで登録します"
            + "(ZenManaged.SourceGen を Analyzer 参照すると解消・NativeAOT 非互換)");
        foreach (Type type in assembly.GetTypes())
        {
            if (!type.IsAbstract && type.IsPublic && typeof(ZScript).IsAssignableFrom(type) && type.FullName != null)
            {
                _gameTypes[type.FullName] = ReflectionScriptSupport.CreateDescriptor(type);
            }
        }
    }

    private static ScriptTypeDescriptor? ResolveDescriptor(string typeName)
        => _gameTypes.TryGetValue(typeName, out ScriptTypeDescriptor? game) ? game
            : _builtinTypes.TryGetValue(typeName, out ScriptTypeDescriptor? builtin) ? builtin : null;

    private static void Attach(ulong entityId, string typeName, byte[] fields)
    {
        if (!_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            records = [];
            _instances[entityId] = records;
        }

        // upsert: 既存(entity, typeName)はプロパティ再送=blob 更新+再適用(エディタの編集経路)。
        foreach (ScriptRecord existing in records)
        {
            if (existing.TypeName == typeName)
            {
                existing.Fields = fields;
                if (existing.Instance != null && ResolveDescriptor(typeName) is { } descriptor)
                {
                    ApplyBlob(descriptor, existing.Instance, fields);
                }
                return;
            }
        }

        var record = new ScriptRecord { EntityId = entityId, TypeName = typeName, Fields = fields };
        records.Add(record);
        TryInstantiate(record); // 型未解決なら記録のみ(アセンブリ後着/リロードで解決)
    }

    private static void TryInstantiate(ScriptRecord record)
    {
        ScriptTypeDescriptor? descriptor = ResolveDescriptor(record.TypeName);
        if (descriptor == null)
        {
            return;
        }
        try
        {
            ZScript instance = descriptor.Create();
            instance.Entity = new Entity(record.EntityId);
            ApplyBlob(descriptor, instance, record.Fields);
            ZnTaskScheduler.CurrentOwner = record;
            ZnTaskScheduler.CurrentOwnerName = record.TypeName;
            instance.OnAttach();
            if (_playing)
            {
                instance.OnEnable(); // play 中の後付け attach は即 enable(Unity 同等)
            }
            // OnAttach 成功後に公開する(失敗したインスタンスを OnUpdate へ回さない。
            // record は残る=blob 保持なので、リロード/再 attach で再試行できる)。
            record.Instance = instance;
        }
        catch (Exception e)
        {
            Native.LogError($"Script instantiate failed ({record.TypeName}): {e}");
        }
        finally
        {
            ZnTaskScheduler.CurrentOwner = null;
            ZnTaskScheduler.CurrentOwnerName = "";
        }
    }

    private static void Detach(ulong entityId, string typeName)
    {
        if (!_instances.TryGetValue(entityId, out List<ScriptRecord>? records))
        {
            return;
        }
        for (int i = records.Count - 1; i >= 0; i--)
        {
            if (records[i].TypeName == typeName)
            {
                SafeDetach(records[i]);
                records.RemoveAt(i);
            }
        }
        if (records.Count == 0)
        {
            _instances.Remove(entityId);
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

    private static void SafeDetach(ScriptRecord record)
    {
        try
        {
            if (record.Instance != null)
            {
                ZnTaskScheduler.CurrentOwner = record;
                ZnTaskScheduler.CurrentOwnerName = record.TypeName;
                if (_playing)
                {
                    record.Instance.OnDisable(); // play 中の取り外しは disable → detach の順(Unity 同等)
                }
                record.Instance.OnDetach();
            }
        }
        catch (Exception e) { Native.LogError($"Script detach threw ({record.TypeName}): {e}"); }
        finally
        {
            ZnTaskScheduler.CurrentOwner = null;
            ZnTaskScheduler.CurrentOwnerName = "";
        }
        record.Instance = null;
        // このスクリプトが待たせている ZnTask を全キャンセル(await 地点へ OCE=finally が走る)。
        // ホットリロードの ALC unload を妨げる継続参照もここで確実に手放す。
        ZnTaskScheduler.CancelOwner(record);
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

    // DispatchAll 専用の再利用バッファ(毎フレーム×3 位相の List 確保=エンティティ数比例の GC 圧を排除)。
    // dispatch は入れ子にならない(Update/Fixed/Late は逐次・スクリプトから DispatchAll は届かない)。
    private static readonly List<ScriptRecord> _dispatchScratch = new();

    private static void DispatchAll(Action<ZScript, float> callback, float deltaSeconds, string phaseName)
    {
        if (_instances.Count == 0)
        {
            return;
        }
        // スナップショット(dispatch 中の attach/detach に対して安全)を再利用バッファへ。
        _dispatchScratch.Clear();
        foreach (List<ScriptRecord> records in _instances.Values)
        {
            _dispatchScratch.AddRange(records);
        }
        for (int i = 0; i < _dispatchScratch.Count; i++)
        {
            ScriptRecord record = _dispatchScratch[i];
            if (record.Instance == null)
            {
                continue;
            }
            if (_profileZones)
            {
                Native.ProfileScriptBegin(record.TypeName);
            }
            long startTicks = Stopwatch.GetTimestamp();
            try
            {
                ZnTaskScheduler.CurrentOwner = record;
                ZnTaskScheduler.CurrentOwnerName = record.TypeName;
                callback(record.Instance, deltaSeconds);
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
        ZnTaskScheduler.CurrentOwner = null;
        ZnTaskScheduler.CurrentOwnerName = "";
        _dispatchScratch.Clear(); // 参照を掴み続けない(ホットリロード時の ALC unload を妨げない)
    }

    /// <summary>取り付け済みインスタンスの検索(Entity.AddScript/GetScript 用。同期的な attach 直後にも使える)。</summary>
    internal static ZScript? FindInstance(ulong entityId, string typeName)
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
            if (!LoadGameAssemblyIntoNewContext())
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

    private static bool LoadGameAssemblyIntoNewContext()
    {
        if (_gameAssemblyPath == null || !File.Exists(_gameAssemblyPath))
        {
            Native.LogWarning($"ゲームアセンブリが見つかりません: {_gameAssemblyPath}");
            return false;
        }

        // ファイルをロックしないよう bytes 経由でロードする(dotnet build がその場で上書きできる=リロードの前提)。
        byte[] assemblyBytes = File.ReadAllBytes(_gameAssemblyPath);
        string pdbPath = Path.ChangeExtension(_gameAssemblyPath, ".pdb");
        byte[]? pdbBytes = File.Exists(pdbPath) ? File.ReadAllBytes(pdbPath) : null;

        var context = new AssemblyLoadContext("ZenGame", isCollectible: true);
        // 参照解決の規則(優先順):
        //  1) ZenManaged は**ロード済みの本体**へ束ねる。ホストの分離 ALC にいるため既定解決では見つからず、
        //     同一インスタンスへ束ねないと ZScript の型 identity が分裂する(cast 不能)。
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
        Assembly assembly;
        using (var assemblyStream = new MemoryStream(assemblyBytes))
        {
            assembly = pdbBytes != null
                ? context.LoadFromStream(assemblyStream, new MemoryStream(pdbBytes))
                : context.LoadFromStream(assemblyStream);
        }

        _gameContext = context;
        _gameTypes.Clear();
        RegisterGameDescriptors(assembly);

        // 未解決の記録(アセンブリ後着/リロード)を解決する。
        int resolved = 0;
        foreach (List<ScriptRecord> records in _instances.Values)
        {
            foreach (ScriptRecord record in records)
            {
                if (record.Instance == null)
                {
                    TryInstantiate(record);
                    if (record.Instance != null) { resolved++; }
                }
            }
        }
        Native.LogInfo($"ゲームアセンブリをロードしました: {Path.GetFileName(_gameAssemblyPath)}"
            + $"(スクリプト型 {_gameTypes.Count} 件、インスタンス解決 {resolved} 件)");
        WriteEditorSchema(); // (再)ロードのたびに schema を更新=エディタが watch してライブ反映する
        return true;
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
            SchemaWriter.Write(schemaPath, CollectEditorVisibleDescriptors());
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

    private static void ReloadGameAssembly()
    {
        // 初回(未ロードで watch だけ張っていた=ビルド後着)は detach/unload をスキップして直接ロードする。
        if (_gameContext != null)
        {
            Native.LogInfo("スクリプトのホットリロードを開始します…");

            // 1) 全ゲームスクリプトを detach(記録=fields blob は残す。状態は blob 起点で戻る)。
            foreach (List<ScriptRecord> records in _instances.Values)
            {
                foreach (ScriptRecord record in records)
                {
                    if (record.Instance != null && _gameTypes.ContainsKey(record.TypeName))
                    {
                        SafeDetach(record);
                    }
                }
            }

            // 2) 旧 ALC を unload(ゲームスクリプトへの参照は 1 で全て手放している=延命リークさせない)。
            _gameTypes.Clear();
            UnloadGameContext();
        }

        // 3) 新アセンブリをロードし、記録から再生成(TryInstantiate が OnAttach まで行う)。
        if (LoadGameAssemblyIntoNewContext())
        {
            Native.LogInfo("スクリプトのホットリロードが完了しました");
        }
    }

    /// <summary>collectible ALC を unload し、延命(参照リーク)を検出ログする。reload と shutdown の共通経路。</summary>
    private static void UnloadGameContext()
    {
        if (_gameContext == null)
        {
            return;
        }
        var oldContext = new WeakReference(_gameContext);
        _gameContext.Unload();
        _gameContext = null;
        for (int i = 0; oldContext.IsAlive && i < 8; i++)
        {
            GC.Collect();
            GC.WaitForPendingFinalizers();
        }
        if (oldContext.IsAlive)
        {
            // どこかが旧アセンブリを掴んでいる(static 参照等)。続行はできるが要調査としてログ。
            Native.LogWarning("旧スクリプトアセンブリの unload が完了していません(参照リークの疑い)");
        }
    }

    // ===== プロパティ適用(ZTBS blob → descriptor.Apply) =====

    private static void ApplyBlob(ScriptTypeDescriptor descriptor, ZScript instance, byte[] blob)
    {
        if (blob.Length == 0 || TaggedBinary.Parse(blob) is not { } bag)
        {
            return;
        }
        descriptor.Apply(instance, bag);
    }
}
