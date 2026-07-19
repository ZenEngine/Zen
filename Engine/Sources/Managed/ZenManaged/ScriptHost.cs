using System.Collections;
using System.Numerics;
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
    }

    private static readonly Dictionary<string, Type> _builtinTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<string, Type> _gameTypes = new(StringComparer.Ordinal);
    private static readonly Dictionary<ulong, List<ScriptRecord>> _instances = new();

    private static AssemblyLoadContext? _gameContext;
    private static string? _gameAssemblyPath;
    private static FileSystemWatcher? _watcher;
    private static long _reloadRequestedAtMs = -1; // watcher スレッドが書く(volatile 相当の単一 long)
    private const long ReloadDebounceMs = 300;     // dotnet build の書き込み完了を待つ

    // play mode(edit=OnUpdate/Fixed/Late 停止・attach/プロパティ適用は生きる=Inspector は動く)。
    // 既定は play(スタンドアロン起動)。エディタは接続後 script.stop で edit mode に落とす。
    private static bool _playing = true;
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

            RegisterTypes(_builtinTypes, typeof(ScriptHost).Assembly);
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

            // 固定ステップ(OnUpdate より先。重いフレームでも最大 N 回=スパイラル防止)。
            _fixedAccumulator += context->DeltaSeconds;
            int steps = 0;
            while (_fixedAccumulator >= FixedDeltaSeconds && steps < MaxFixedStepsPerFrame)
            {
                _fixedAccumulator -= FixedDeltaSeconds;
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
                    if (play) { record.Instance.OnEnable(); } else { record.Instance.OnDisable(); }
                }
                catch (Exception e)
                {
                    Native.LogError($"Script {(play ? "enable" : "disable")} threw ({record.TypeName}): {e}");
                }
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
            // SelfTest 名前空間(ScriptingTests 用の組み込み)はエディタに出さない(attach 自体は可能なまま)。
            var types = new List<Type>();
            foreach (Type type in _builtinTypes.Values)
            {
                if (type.Namespace?.StartsWith("ZenManaged.SelfTest", StringComparison.Ordinal) != true)
                {
                    types.Add(type);
                }
            }
            types.AddRange(_gameTypes.Values);
            SchemaExport.Write(Native.FromUtf8(path), types);
            return 1;
        }
        catch (Exception e)
        {
            Native.LogError($"Script schema export failed: {e}");
            return 0;
        }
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
            UnloadGameContext(); // 同一プロセスでの再初期化(テスト等)に旧アセンブリ/static 状態を持ち越さない
        }
        catch (Exception e)
        {
            Native.LogError($"Script shutdown failed: {e}");
        }
    }

    // ===== 実装(ゲームスレッド) =====

    private static void RegisterTypes(Dictionary<string, Type> into, Assembly assembly)
    {
        foreach (Type type in assembly.GetTypes())
        {
            if (!type.IsAbstract && type.IsPublic && typeof(ZScript).IsAssignableFrom(type) && type.FullName != null)
            {
                into[type.FullName] = type;
            }
        }
    }

    private static Type? ResolveType(string typeName)
        => _gameTypes.TryGetValue(typeName, out Type? game) ? game
            : _builtinTypes.TryGetValue(typeName, out Type? builtin) ? builtin : null;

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
                if (existing.Instance != null)
                {
                    ApplyFields(existing.Instance, fields);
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
        Type? type = ResolveType(record.TypeName);
        if (type == null)
        {
            return;
        }
        try
        {
            var instance = (ZScript)Activator.CreateInstance(type)!;
            instance.Entity = new Entity(record.EntityId);
            ApplyFields(instance, record.Fields);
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
                if (_playing)
                {
                    record.Instance.OnDisable(); // play 中の取り外しは disable → detach の順(Unity 同等)
                }
                record.Instance.OnDetach();
            }
        }
        catch (Exception e) { Native.LogError($"Script detach threw ({record.TypeName}): {e}"); }
        record.Instance = null;
    }

    /// <summary>スクリプトが途中で attach/detach しても安全なスナップショット(呼び出し順は登録順)。</summary>
    private static List<ScriptRecord> SnapshotRecords()
    {
        var snapshot = new List<ScriptRecord>();
        foreach (List<ScriptRecord> records in _instances.Values)
        {
            snapshot.AddRange(records);
        }
        return snapshot;
    }

    private static void DispatchAll(Action<ZScript, float> callback, float deltaSeconds, string phaseName)
    {
        if (_instances.Count == 0)
        {
            return;
        }
        foreach (ScriptRecord record in SnapshotRecords())
        {
            if (record.Instance == null)
            {
                continue;
            }
            try
            {
                callback(record.Instance, deltaSeconds);
            }
            catch (Exception e)
            {
                // 1 スクリプトの例外でフレームを殺さない(スクリプトのバグはログで報告)。
                Native.LogError($"Script {phaseName} threw ({record.TypeName}): {e}");
            }
        }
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
        RegisterTypes(_gameTypes, assembly);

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
            var types = new List<Type>();
            foreach (Type type in _builtinTypes.Values)
            {
                if (type.Namespace?.StartsWith("ZenManaged.SelfTest", StringComparison.Ordinal) != true)
                {
                    types.Add(type);
                }
            }
            types.AddRange(_gameTypes.Values);
            SchemaExport.Write(schemaPath, types);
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

    // ===== プロパティ適用(ZTBS blob → public フィールド/プロパティ) =====

    private static void ApplyFields(ZScript instance, byte[] blob)
    {
        if (blob.Length == 0 || TaggedBinary.Parse(blob) is not { } bag)
        {
            return;
        }
        Type type = instance.GetType();
        foreach ((string name, object? value) in bag)
        {
            if (value == null)
            {
                continue;
            }
            try
            {
                FieldInfo? field = type.GetField(name, BindingFlags.Public | BindingFlags.Instance);
                if (field != null)
                {
                    if (Convert(value, field.FieldType) is { } converted)
                    {
                        field.SetValue(instance, converted);
                    }
                    continue;
                }
                PropertyInfo? property = type.GetProperty(name, BindingFlags.Public | BindingFlags.Instance);
                if (property?.SetMethod is { IsPublic: true }
                    && Convert(value, property.PropertyType) is { } convertedProperty)
                {
                    property.SetValue(instance, convertedProperty);
                }
            }
            catch (Exception e)
            {
                Native.LogWarning($"Script property apply failed ({type.Name}.{name}): {e.Message}");
            }
        }
    }

    /// <summary>
    /// ZTBS の値 → メンバ型へ変換(不一致/未対応は null=既定のまま)。SchemaExport が出す型面と 1:1:
    /// スカラー/Vector3・Quaternion・Color(エンジン struct のフィールド名 _x.. で往復)/enum/AssetRef({low,high})/
    /// List・配列(位置保持=変換不能要素は既定値で埋める)/ユーザー struct(再帰)。
    /// </summary>
    private static object? Convert(object value, Type target)
    {
        if (target == typeof(float)) { return value switch { float f => f, double d => (float)d, long l => (float)l, _ => null }; }
        if (target == typeof(double)) { return value switch { double d => d, float f => (double)f, long l => (double)l, _ => null }; }
        if (target == typeof(int)) { return value is long l ? (int)l : null; }
        if (target == typeof(long)) { return value is long l ? l : null; }
        if (target == typeof(bool)) { return value is bool b ? b : null; }
        if (target == typeof(string)) { return value as string; }
        if (target.IsEnum) { return value is long l ? Enum.ToObject(target, l) : null; }
        if (target == typeof(Vector3))
        {
            return value is Dictionary<string, object?> bag
                ? new Vector3(GetFloat(bag, "_x"), GetFloat(bag, "_y"), GetFloat(bag, "_z"))
                : null;
        }
        if (target == typeof(Quaternion))
        {
            return value is Dictionary<string, object?> bag
                ? new Quaternion(GetFloat(bag, "_x"), GetFloat(bag, "_y"), GetFloat(bag, "_z"), GetFloat(bag, "_w"))
                : null;
        }
        if (target == typeof(Color))
        {
            return value is Dictionary<string, object?> bag
                ? new Color(GetFloat(bag, "_r"), GetFloat(bag, "_g"), GetFloat(bag, "_b"), GetFloat(bag, "_a"))
                : null;
        }
        if (target == typeof(AssetRef))
        {
            return value is Dictionary<string, object?> bag
                ? new AssetRef { Low = GetULong(bag, "low"), High = GetULong(bag, "high") }
                : null;
        }
        if (SchemaExport.ElementTypeOf(target) is { } elementType)
        {
            if (value is not List<object?> items)
            {
                return null;
            }
            if (target.IsArray)
            {
                var array = Array.CreateInstance(elementType, items.Count);
                for (int i = 0; i < items.Count; i++)
                {
                    array.SetValue(ConvertElement(items[i], elementType), i);
                }
                return array;
            }
            var list = (IList)Activator.CreateInstance(target)!;
            foreach (object? item in items)
            {
                list.Add(ConvertElement(item, elementType)); // 位置が意味を持つ=変換不能でも既定値で場所を埋める
            }
            return list;
        }
        if (SchemaExport.IsUserStruct(target) && value is Dictionary<string, object?> structBag)
        {
            object boxed = Activator.CreateInstance(target)!;
            foreach (FieldInfo field in target.GetFields(BindingFlags.Public | BindingFlags.Instance))
            {
                if (structBag.TryGetValue(field.Name, out object? fieldValue) && fieldValue != null
                    && Convert(fieldValue, field.FieldType) is { } converted)
                {
                    field.SetValue(boxed, converted);
                }
            }
            return boxed;
        }
        return null;
    }

    private static object? ConvertElement(object? value, Type elementType)
        => (value != null ? Convert(value, elementType) : null)
            ?? (elementType.IsValueType ? Activator.CreateInstance(elementType)
                : elementType == typeof(string) ? string.Empty : null);

    private static float GetFloat(Dictionary<string, object?> bag, string name)
        => bag.TryGetValue(name, out object? value)
            ? value switch { float f => f, double d => (float)d, long l => l, _ => 0.0f }
            : 0.0f;

    private static ulong GetULong(Dictionary<string, object?> bag, string name)
        => bag.TryGetValue(name, out object? value) && value is ulong u ? u : 0UL;
}
