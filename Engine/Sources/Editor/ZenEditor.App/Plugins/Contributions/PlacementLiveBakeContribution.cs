using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.Placement.Heatmap;
using ZenEditor.Placement.Recipe;
using ZenEditor.Reflection;
using ZenEditor.Terrain;
using ZenEditor.WorldPartition.Scene;
using LogLevel = ZenEditor.Core.Services.LogLevel;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// 焼き込み配置をエディタの編集に追従させる(ProceduralLandscape.md §6.1 / §13.17)。地形のライブ cook(§8.2 (i))と同じ作り:
    /// <list type="bullet">
    /// <item><b>編集中(未保存)</b>: 地形の中身が変わったら(<see cref="TerrainToolState.TerrainContentChanged"/>。塗り / 高さ / Undo / 生成物)、
    /// 待ち時間の後にメモリ上の地形をスナップショット → cook → 前回結果との**差分焼き**(入力が変わったセクタだけ)を
    /// <c>Intermediate/PlacementLive/</c> へ書き、ランタイムへ差し替えさせる(RegisterAssetPath)。コンテンツのファイルは書かない。</item>
    /// <item><b>保存時</b>: 地形を保存したら、通常の焼き(<see cref="IPlacementMapSource.BakeAsync"/> = World Partition 地図の Bake と同じ)で
    /// コンテンツの product と副作用(占有 / 根元パッチ)を確定し、product の保存通知でランタイムを読み直させる。</item>
    /// </list>
    /// どのバイオームで焼くかは、前回の焼きが product の隣に書いた記録(<see cref="PlacementBakeRecord"/>)に従う。記録が無い(一度も
    /// 焼いていない / 記録導入前の焼き)レベルは何もしない = 一度 Bake Placement で焼くと以後は自動。
    /// </summary>
    internal sealed class PlacementLiveBakeContribution : IModuleContribution
    {
        /// <summary>連続した編集をまとめる待ち時間(ブラシのストロークは離した時点でまとまって届く)。</summary>
        private static readonly TimeSpan Debounce = TimeSpan.FromMilliseconds(600);

        private readonly TerrainToolState _toolState;
        private readonly ISceneService _scene;
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry _types;
        private readonly IContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly RuntimeChannel _channel;
        private readonly ILogService _log;
        private readonly IServiceProvider _services;
        private readonly IPlacementMapSource? _mapSource;

        private DispatcherTimer? _timer;
        private bool _running;
        private bool _dirty;
        private int _liveCounter;
        private string? _lastLiveOutput; // 直前のライブ焼き(次の差分焼きの基準)。保存時の本焼きで null(基準 = コンテンツの product)
        private AssetId _lastLiveLevel;
        private string? _missingRecordLogged; // 記録なしの案内はレベルごとに 1 回
        private bool _confirming; // 保存時の本焼き中(本焼きが地形へ副作用を書き戻す = 地形の保存通知がもう一度来るので無視する)

        public PlacementLiveBakeContribution(TerrainToolState toolState, ISceneService scene, IAssetManager assets, IAssetRegistry registry,
            IAssetTypeRegistry types, IContentMount mount, AssetSerializer serializer, RuntimeChannel channel, ILogService log,
            IServiceProvider services, IPlacementMapSource? mapSource = null)
        {
            _toolState = toolState;
            _scene = scene;
            _assets = assets;
            _registry = registry;
            _types = types;
            _mount = mount;
            _serializer = serializer;
            _channel = channel;
            _log = log;
            _services = services;
            _mapSource = mapSource;
        }

        public void Contribute()
        {
            _toolState.TerrainContentChanged += id => Dispatcher.UIThread.Post(() => OnTerrainChanged(id));
            _assets.Saved += id => Dispatcher.UIThread.Post(() => OnAssetSaved(id));
            _scene.ActiveSceneChanged += () => Dispatcher.UIThread.Post(() =>
            {
                _lastLiveOutput = null; // レベルが変わった = 別の product
                _dirty = false;
            });
        }

        /// <summary>今のレベルで自動焼き直しをするための情報(焼いていない / 地形が違う = null)。UI スレッド。</summary>
        private Target? ResolveTarget(AssetId changedTerrain, bool logMissing)
        {
            AssetId levelId = _scene.ActiveSceneId;
            if (!levelId.IsValid || _scene.ActiveDocument is not { } document || !_registry.TryGetAsset(levelId, out AssetRecord levelRecord))
            {
                return null;
            }
            AssetId terrainId = default;
            foreach (Entity entity in document.Index.Entities)
            {
                foreach (var component in entity.Components)
                {
                    if (component.Type.Name == "TerrainComponent" && PlacementTerrainCook.TryReadTerrainId(component.Values, out AssetId id))
                    {
                        terrainId = id;
                        break;
                    }
                }
                if (terrainId.IsValid)
                {
                    break;
                }
            }
            if (!terrainId.IsValid || (changedTerrain.IsValid && terrainId != changedTerrain))
            {
                return null;
            }
            string productVirtual = PlacementBakeRunner.DefaultOutputPath(levelRecord.Path);
            if (!_mount.TryResolve(productVirtual, out string productReal) || string.IsNullOrEmpty(productReal) || !File.Exists(productReal)
                || !AssetFile.TryReadHeader(productReal, out AssetFileHeader productHeader))
            {
                return null; // 一度も焼いていない
            }
            PlacementBakeRecord? record = PlacementBakeRecord.Load(productReal);
            if (record == null || record.VegetationSets.Count == 0)
            {
                if (logMissing && _missingRecordLogged != productReal)
                {
                    _missingRecordLogged = productReal;
                    _log.Log(LogLevel.Info, $"焼き込み配置の自動焼き直し: {productVirtual} に焼き設定の記録がありません。一度 Bake Placement(World Partition 地図 / "
                        + "zen bake-placement)で焼くと、以後は地形の編集に追従します", "Placement");
                }
                return null;
            }
            return new Target(levelId, levelRecord.Path, terrainId, productReal, productHeader.AssetId, record);
        }

        private void OnTerrainChanged(AssetId terrainId)
        {
            if (ResolveTarget(terrainId, logMissing: true) == null)
            {
                return;
            }
            _dirty = true;
            if (_timer == null)
            {
                _timer = new DispatcherTimer { Interval = Debounce };
                _timer.Tick += (_, _) =>
                {
                    _timer!.Stop();
                    _ = RunLiveAsync();
                };
            }
            _timer.Stop();
            _timer.Start();
        }

        /// <summary>ライブ焼き(同時に 1 つ。走っている間に変更があれば、終わった後にもう 1 回)。</summary>
        private async Task RunLiveAsync()
        {
            if (_running)
            {
                return; // 終わった後に _dirty を見てもう一周する
            }
            _running = true;
            try
            {
                while (_dirty)
                {
                    _dirty = false;
                    if (ResolveTarget(default, logMissing: false) is not { } target
                        || !_assets.TryGetUntyped(new AssetHandle(target.TerrainId), out Asset asset) || asset is not TerrainAsset terrain)
                    {
                        return;
                    }
                    byte[] snapshot = TerrainLiveCook.Snapshot(terrain, _serializer); // UI スレッド(アセットは UI スレッドで書き換わる)
                    string directory = Path.Combine(EditorPaths.IntermediateDir, "PlacementLive", target.LevelId.ToString());
                    int n = ++_liveCounter;
                    string terrainCooked = Path.Combine(directory, $"terrain{n}.cooked.znasset");
                    string output = Path.Combine(directory, $"live{n}{AssetFile.Extension}");
                    string? previous = _lastLiveLevel == target.LevelId && _lastLiveOutput != null && File.Exists(_lastLiveOutput)
                        ? _lastLiveOutput : target.ProductReal;
                    var started = System.Diagnostics.Stopwatch.StartNew();
                    var messages = new List<string>();
                    PlacementLiveBakeOutcome outcome;
                    try
                    {
                        outcome = await Task.Run(() =>
                        {
                            AssetCookResult cook = TerrainLiveCook.CookSnapshot(snapshot, directory, terrainCooked, line => messages.Add(line));
                            if (!cook.Success)
                            {
                                throw new InvalidOperationException("terrain cook failed: " + string.Join("; ", cook.Errors));
                            }
                            var runner = new PlacementBakeRunner(_mount, _registry, _types, _serializer, _services.GetService(typeof(TypeRegistry)) as TypeRegistry);
                            try
                            {
                                return runner.RunLive(new PlacementLiveBakeOptions
                                {
                                    LevelPath = target.LevelPath,
                                    VegetationSets = target.Record.VegetationSets,
                                    Seed = target.Record.Seed,
                                    TerrainCookedPath = terrainCooked,
                                    PreviousProductPath = previous,
                                    OutputPath = output,
                                    ProductId = target.ProductId,
                                }, messages.Add);
                            }
                            finally
                            {
                                TryDelete(terrainCooked);
                            }
                        });
                    }
                    catch (Exception e)
                    {
                        _log.Log(LogLevel.Warning, $"焼き込み配置のライブ焼き直しに失敗しました(保存 → 焼きで反映されます): {e.Message}", "Placement");
                        foreach (string m in messages)
                        {
                            _log.Log(LogLevel.Debug, m, "Placement");
                        }
                        return;
                    }
                    if (_scene.ActiveSceneId != target.LevelId)
                    {
                        continue; // 焼いている間にレベルが変わった(捨てる)
                    }
                    await _channel.SendSceneRegisterAssetPathAsync(target.ProductId, output);
                    string? old = _lastLiveOutput;
                    _lastLiveOutput = output;
                    _lastLiveLevel = target.LevelId;
                    DeleteOldOutputs(directory, output, old);
                    _log.Log(LogLevel.Info, $"焼き込み配置を地形の編集に追従させました({outcome.BakedSectors} セクタを焼き直し・{outcome.Instances} 個体・"
                        + $"{started.ElapsedMilliseconds} ms・保存で確定)", "Placement");
                }
            }
            finally
            {
                _running = false;
            }
        }

        /// <summary>地形を保存した = 通常の焼きで確定(コンテンツの product + 副作用)。</summary>
        private async void OnAssetSaved(AssetId id)
        {
            try
            {
                if (_confirming || _mapSource == null || ResolveTarget(id, logMissing: false) is not { } target || _assets.IsDirty(target.TerrainId))
                {
                    return;
                }
                var biomeIds = new List<AssetId>();
                foreach (string path in target.Record.VegetationSets)
                {
                    if (_registry.TryGetAsset(path, out AssetRecord biome))
                    {
                        biomeIds.Add(biome.AssetId);
                    }
                }
                if (biomeIds.Count != target.Record.VegetationSets.Count)
                {
                    _log.Log(LogLevel.Warning, "焼き込み配置の確定: 記録のバイオームが見つからないので焼きません(Bake Placement で焼き直してください)", "Placement");
                    return;
                }
                _timer?.Stop();
                _dirty = false;
                while (_running)
                {
                    await Task.Delay(50); // 走っているライブ焼きの終わりを待つ(product を同時に書かない)
                }
                PlacementMapBakeResult result;
                _confirming = true;
                try
                {
                    result = await _mapSource.BakeAsync(target.LevelId, biomeIds, null, false, CancellationToken.None, allowUnsavedLevel: true);
                }
                finally
                {
                    // 本焼きの中で積まれた地形の保存通知(副作用の書き戻し)を処理し終えてから解除する。
                    Dispatcher.UIThread.Post(() => _confirming = false, DispatcherPriority.Background);
                }
                _log.Log(result.Success ? LogLevel.Info : LogLevel.Warning, "焼き込み配置を保存に合わせて確定: " + result.Message, "Placement");
                if (result.Success)
                {
                    _lastLiveOutput = null; // 以後の差分焼きの基準 = コンテンツの product
                    _assets.NotifyExternalOverwrite(target.ProductId); // product の保存通知 = ランタイムがコンテンツの product を読み直す
                }
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"焼き込み配置の確定に失敗しました: {e.Message}", "Placement");
            }
        }

        /// <summary>古いライブ焼きを消す(今のものと、読み直し中かもしれない直前の 1 つは残す)。</summary>
        private static void DeleteOldOutputs(string directory, string current, string? previous)
        {
            try
            {
                foreach (string file in Directory.GetFiles(directory, "live*" + AssetFile.Extension))
                {
                    if (!string.Equals(file, current, StringComparison.OrdinalIgnoreCase) && !string.Equals(file, previous, StringComparison.OrdinalIgnoreCase))
                    {
                        TryDelete(file);
                    }
                }
            }
            catch (IOException)
            {
            }
        }

        private static void TryDelete(string path)
        {
            try
            {
                if (File.Exists(path))
                {
                    File.Delete(path);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        private sealed record Target(AssetId LevelId, string LevelPath, AssetId TerrainId, string ProductReal, AssetId ProductId, PlacementBakeRecord Record);
    }
}
