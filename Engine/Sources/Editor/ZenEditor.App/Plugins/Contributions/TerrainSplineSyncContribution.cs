using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.App.Viewport;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Terrain;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// レベルの <c>TerrainSplineComponent</c>(+ 同じ Entity の SplineComponent / Transform)を地形アセットの生成物
    /// <see cref="TerrainAsset.Splines"/> へ写し、ライブ cook で地形に反映する(Docs/Design/ProceduralLandscape.md §13.2)。
    /// <para>
    /// 起点は文書の変更(<see cref="ISceneService.Edited"/> = 構造/コンポーネント値の変更・Undo・ランタイムからの
    /// ビューポート編集の書き戻し)と詳細パネルの編集(<see cref="EntityDocument.ValuesEdited"/>)。どれも短くまとめて
    /// (<see cref="Debounce"/>)レベル全体を読み直す(スプラインは少数なので差分追跡はしない)。
    /// 結果が変わった地形だけ dirty にし、<see cref="TerrainToolState.NotifyTerrainAssetChanged"/> → TerrainEditContribution でライブ cook を予約する。
    /// アセット側には Undo を積まない(文書の Undo が来れば同じ経路で作り直す = 派生物)。
    /// </para>
    /// </summary>
    internal sealed class TerrainSplineSyncContribution : IModuleContribution
    {
        private static readonly TimeSpan Debounce = TimeSpan.FromMilliseconds(250);

        private readonly ISceneService _scene;
        private readonly IAssetManager _assets;
        private readonly ILogService _log;
        private readonly TerrainToolState? _toolState;
        private readonly ICommandRegistry? _commands;
        private readonly EntityFactory? _factory;
        private readonly ISelectionService? _selection;
        private int _counter;
        private DispatcherTimer? _timer;
        private EntityDocument? _subscribed;
        private bool _running;
        private bool _pending;

        public TerrainSplineSyncContribution(ISceneService scene, IAssetManager assets, ILogService log,
            TerrainToolState? toolState = null, ICommandRegistry? commands = null, EntityFactory? factory = null,
            ISelectionService? selection = null)
        {
            _scene = scene;
            _assets = assets;
            _log = log;
            _toolState = toolState;
            _commands = commands;
            _factory = factory;
            _selection = selection;
        }

        public void Contribute()
        {
            // Terrain パネル「道を追加 / 川を追加」(§13.8): 最初の地形の中央に、地形に沿う(_followTerrain)スプライン Entity を置いて選ぶ。
            _commands?.Register(new CommandDescriptor
            {
                Id = "Terrain.AddRoadSpline",
                Title = "Add Terrain Road Spline",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = context => { _ = AddSplineAsync(TerrainSplineKind.Road); },
            });
            _commands?.Register(new CommandDescriptor
            {
                Id = "Terrain.AddRiverSpline",
                Title = "Add Terrain River Spline",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = context => { _ = AddSplineAsync(TerrainSplineKind.Water); },
            });
            _scene.ActiveSceneChanged += () => Dispatcher.UIThread.Post(() =>
            {
                Resubscribe();
                Schedule();
            });
            _scene.Edited += _ => Dispatcher.UIThread.Post(Schedule);
            Resubscribe();
        }

        private void Resubscribe()
        {
            if (_subscribed != null)
            {
                _subscribed.ValuesEdited -= OnValuesEdited;
            }
            _subscribed = _scene.ActiveDocument;
            if (_subscribed != null)
            {
                _subscribed.ValuesEdited += OnValuesEdited;
            }
        }

        private void OnValuesEdited(IReadOnlyList<EntityId> _) => Schedule();

        /// <summary>UI スレッド。短い間隔の連続変更(ギズモの Live など)をまとめる。</summary>
        internal void Schedule()
        {
            if (_timer == null)
            {
                _timer = new DispatcherTimer { Interval = Debounce };
                _timer.Tick += (_, _) =>
                {
                    _timer!.Stop();
                    _ = SyncAsync();
                };
            }
            _timer.Stop();
            _timer.Start();
        }

        /// <summary>今すぐ同期する(テスト / コマンド用)。同時に 1 つ、走行中の変更は終わってからもう 1 回。</summary>
        internal async Task SyncAsync()
        {
            if (_running)
            {
                _pending = true;
                return;
            }
            _running = true;
            try
            {
                do
                {
                    _pending = false;
                    await SyncOnceAsync();
                }
                while (_pending);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形スプラインの同期に失敗しました: {e.Message}", "TerrainSpline");
            }
            finally
            {
                _running = false;
            }
        }

        /// <summary>
        /// 地形スプラインの Entity(Transform + Spline + TerrainSpline)を最初の地形の中央に作る。道は X 方向、川は Z 方向に ±24 m の
        /// 2 点(Auto)。高さは地形に沿う(_followTerrain 既定 true)ので、置いた瞬間に地形を壊さない。作った Entity を選択する
        /// (ビューポートでハンドルを掴める)。同期は文書の変更イベントで自動的に走る。
        /// </summary>
        internal async Task AddSplineAsync(TerrainSplineKind kind)
        {
            if (_factory == null || _scene.ActiveDocument is not { } document)
            {
                _log.Log(LogLevel.Warning, "レベルが開いていないので地形スプラインを追加できません", "TerrainSpline");
                return;
            }
            var sources = new List<TerrainSplineSource>();
            var terrains = new List<TerrainSplineDocumentReader.TerrainRef>();
            TerrainSplineDocumentReader.Read(document.Asset, sources, terrains);
            if (terrains.Count == 0)
            {
                _log.Log(LogLevel.Warning, "レベルに地形(TerrainComponent)が無いので地形スプラインを追加できません", "TerrainSpline");
                return;
            }
            TerrainSplineDocumentReader.TerrainRef terrainRef = terrains[0];
            Vector3 center = terrainRef.Translation;
            try
            {
                AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(terrainRef.Terrain);
                TerrainAsset asset = _assets.Get(handle);
                center = new Vector3(
                    terrainRef.Translation.X + asset.OriginX + Math.Max(0, asset.SourceWidth - 1) * 0.25f,
                    terrainRef.Translation.Y + asset.OriginY,
                    terrainRef.Translation.Z + asset.OriginZ + Math.Max(0, asset.SourceHeight - 1) * 0.25f);
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形アセットを開けないので地形の原点に置きます: {e.Message}", "TerrainSpline");
            }
            if (!ReferenceEquals(_scene.ActiveDocument, document))
            {
                return;
            }
            ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
            ComponentInstance? spline = _factory.CreateComponent("SplineComponent");
            ComponentInstance? terrainSpline = _factory.CreateComponent("TerrainSplineComponent");
            if (transform == null || spline == null || terrainSpline == null)
            {
                _log.Log(LogLevel.Error, "スキーマに TerrainSplineComponent / SplineComponent がありません(ランタイムを再ビルドしてください)", "TerrainSpline");
                return;
            }
            transform.Values.Fields["_translation"] = Vec(center.X, center.Y, center.Z);
            bool road = kind == TerrainSplineKind.Road;
            var points = new ArrayValue();
            foreach ((float x, float z) in road ? new[] { (-24.0f, 0.0f), (24.0f, 0.0f) } : new[] { (0.0f, -24.0f), (0.0f, 24.0f) })
            {
                var p = new StructValue();
                p.Fields["position"] = Vec(x, 0.0f, z);
                p.Fields["arriveTangent"] = Vec(0.0f, 0.0f, 0.0f);
                p.Fields["leaveTangent"] = Vec(0.0f, 0.0f, 0.0f);
                p.Fields["type"] = new EnumValue(0); // Auto
                points.Items.Add(p);
            }
            spline.Values.Fields["_points"] = points;
            terrainSpline.Values.Fields["_kind"] = new EnumValue((long)kind);
            var entity = new Entity
            {
                Id = document.AllocateEntityId(),
                Name = $"{(road ? "Road" : "River")} {++_counter}",
                TypeLabel = "TerrainSplineComponent",
            };
            transform.Id = document.AllocateComponentId();
            spline.Id = document.AllocateComponentId();
            terrainSpline.Id = document.AllocateComponentId();
            entity.AddComponent(transform);
            entity.AddComponent(spline);
            entity.AddComponent(terrainSpline);
            entity.ActiveComponent = terrainSpline;
            document.ApplyLocalChange(new CreateEntity(entity, EntityId.None, document.Asset.Entities.Count));
            _selection?.SetSelection(new object[] { entity }, source: this);
            _log.Log(LogLevel.Info, $"{entity.Name} を地形の中央 ({center.X:F1}, {center.Z:F1}) に置きました(地形に沿う。ハンドルで形を変えてください)", "TerrainSpline");
        }

        private static StructValue Vec(float x, float y, float z)
        {
            var v = new StructValue();
            v.Fields["_x"] = new ScalarValue(x);
            v.Fields["_y"] = new ScalarValue(y);
            v.Fields["_z"] = new ScalarValue(z);
            return v;
        }

        private async Task SyncOnceAsync()
        {
            if (_scene.ActiveDocument is not { } document)
            {
                return;
            }
            var sources = new List<TerrainSplineSource>();
            var terrains = new List<TerrainSplineDocumentReader.TerrainRef>();
            TerrainSplineDocumentReader.Read(document.Asset, sources, terrains);
            if (terrains.Count == 0)
            {
                return;
            }
            var seen = new HashSet<AssetId>();
            foreach (TerrainSplineDocumentReader.TerrainRef terrainRef in terrains)
            {
                if (!seen.Add(terrainRef.Terrain))
                {
                    continue; // 同じアセットを 2 つの Entity が指す(最初の平行移動で写す)
                }
                TerrainAsset terrain;
                try
                {
                    AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(terrainRef.Terrain);
                    terrain = _assets.Get(handle);
                }
                catch (Exception e)
                {
                    _log.Log(LogLevel.Warning, $"地形アセット {terrainRef.Terrain} を開けません(スプラインを写せません): {e.Message}", "TerrainSpline");
                    continue;
                }
                if (!ReferenceEquals(_scene.ActiveDocument, document))
                {
                    return; // 読み込み待ちの間にレベルが変わった(次の Schedule がやり直す)
                }
                if (!TerrainSplineSync.Apply(terrain, terrainRef.Translation, sources))
                {
                    continue;
                }
                _assets.MarkDirty(terrain.AssetId);
                _toolState?.NotifyTerrainAssetChanged(terrain); // → TerrainEditContribution.NotifyTerrainChanged(ライブ cook)
                _log.Log(LogLevel.Info, $"地形スプライン {sources.Count} 本を地形 \"{terrain.AssetId}\" へ写しました(保存で確定)", "TerrainSpline");
            }
        }
    }
}
