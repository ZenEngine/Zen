using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Mathematics;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Terrain;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// レベルの <c>TerrainPatchComponent</c>(地形ボリューム。ProceduralLandscape.md §13.15)を地形アセットの
    /// <see cref="TerrainAsset.Patches"/> へ写す(<see cref="TerrainSplineSyncContribution"/> と同じ形): 文書の変更(値編集 / Undo /
    /// ギズモ)を 250 ms でまとめてレベル全体を読み直し、結果が変わった地形だけ dirty にしてランタイム表示へ流す
    /// (<see cref="TerrainToolState.NotifyTerrainAssetChanged"/> → セクタ差分 / ライブ cook)。
    /// </summary>
    internal sealed class TerrainPatchSyncContribution : IModuleContribution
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

        public TerrainPatchSyncContribution(ISceneService scene, IAssetManager assets, ILogService log,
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
            _commands?.Register(new CommandDescriptor
            {
                Id = "Terrain.AddVolume",
                Title = "Add Terrain Volume",
                Category = "Terrain",
                ExternallyInvocable = true,
                Execute = context => { _ = AddVolumeAsync(null); },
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
                _log.Log(LogLevel.Warning, $"地形ボリュームの同期に失敗しました: {e.Message}", "TerrainVolume");
            }
            finally
            {
                _running = false;
            }
        }

        /// <summary>terrain.volume op / コマンドの作成オプション(null = 既定)。</summary>
        public sealed class VolumeCreateOptions
        {
            public string? Name { get; init; }
            /// <summary>中心(ワールド)。null = 最初の地形の中央。</summary>
            public Vector3? Center { get; init; }
            public float HalfSizeX { get; init; } = 16.0f;
            public float HalfSizeZ { get; init; } = 16.0f;
            public float RotationDeg { get; init; }
            public TerrainPatchShape Shape { get; init; } = TerrainPatchShape.Circle;
            public float Falloff { get; init; } = 0.25f;
            public float CornerRadius { get; init; } = 4.0f;
            public int Priority { get; init; }
            public bool AffectHeight { get; init; }
            public TerrainPatchBlend HeightBlend { get; init; } = TerrainPatchBlend.Alpha;
            public float HeightOffset { get; init; }
            public int MaterialId { get; init; } = 255;
            public string? PaintAttribute { get; init; }
            public int PaintValue { get; init; }
            public TerrainPatchBlend PaintBlend { get; init; } = TerrainPatchBlend.Alpha;
        }

        public sealed record CreatedVolume(long EntityId, string Name);

        /// <summary>地形ボリュームの Entity(Transform + TerrainPatch)を置いて選択する。同期は文書の変更イベントで自動的に走る。</summary>
        public async Task<CreatedVolume?> AddVolumeAsync(VolumeCreateOptions? options)
        {
            if (_factory == null || _scene.ActiveDocument is not { } document)
            {
                _log.Log(LogLevel.Warning, "レベルが開いていないので地形ボリュームを追加できません", "TerrainVolume");
                return null;
            }
            var sources = new List<TerrainPatchSource>();
            var terrains = new List<TerrainSplineDocumentReader.TerrainRef>();
            TerrainPatchDocumentReader.Read(document.Asset, sources, terrains);
            if (terrains.Count == 0)
            {
                _log.Log(LogLevel.Warning, "レベルに地形(TerrainComponent)が無いので地形ボリュームを追加できません", "TerrainVolume");
                return null;
            }
            options ??= new VolumeCreateOptions();
            TerrainSplineDocumentReader.TerrainRef terrainRef = terrains[0];
            Vector3 center = terrainRef.Translation;
            try
            {
                AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(terrainRef.Terrain);
                TerrainAsset asset = _assets.Get(handle);
                center = new Vector3(
                    terrainRef.Translation.X + asset.OriginX + Math.Max(0, asset.SourceWidth - 1) * (TerrainSplineSync.SampleSpacingMeters * 0.5f),
                    terrainRef.Translation.Y + asset.OriginY,
                    terrainRef.Translation.Z + asset.OriginZ + Math.Max(0, asset.SourceHeight - 1) * (TerrainSplineSync.SampleSpacingMeters * 0.5f));
            }
            catch (Exception e)
            {
                _log.Log(LogLevel.Warning, $"地形アセットを開けないので地形の原点に置きます: {e.Message}", "TerrainVolume");
            }
            if (!ReferenceEquals(_scene.ActiveDocument, document))
            {
                return null;
            }
            ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
            ComponentInstance? patch = _factory.CreateComponent(TerrainPatchDocumentReader.TerrainPatchTypeName);
            if (transform == null || patch == null)
            {
                _log.Log(LogLevel.Error, "スキーマに TerrainPatchComponent がありません(ランタイムを再ビルドしてください)", "TerrainVolume");
                return null;
            }
            Vector3 origin = options.Center ?? center;
            transform.Values.Fields["_translation"] = Vec(origin.X, origin.Y, origin.Z);
            if (options.RotationDeg != 0.0f)
            {
                float half = options.RotationDeg * (MathF.PI / 180.0f) * 0.5f;
                var q = new StructValue();
                q.Fields["_x"] = new ScalarValue(0.0f);
                q.Fields["_y"] = new ScalarValue(MathF.Sin(half));
                q.Fields["_z"] = new ScalarValue(0.0f);
                q.Fields["_w"] = new ScalarValue(MathF.Cos(half));
                transform.Values.Fields["_rotation"] = q;
            }
            patch.Values.Fields["_shape"] = new EnumValue((long)options.Shape);
            patch.Values.Fields["_halfSizeX"] = new ScalarValue(options.HalfSizeX);
            patch.Values.Fields["_halfSizeZ"] = new ScalarValue(options.HalfSizeZ);
            patch.Values.Fields["_cornerRadius"] = new ScalarValue(options.CornerRadius);
            patch.Values.Fields["_falloff"] = new ScalarValue(options.Falloff);
            patch.Values.Fields["_priority"] = new ScalarValue((long)options.Priority);
            patch.Values.Fields["_affectHeight"] = new ScalarValue(options.AffectHeight);
            patch.Values.Fields["_heightBlend"] = new EnumValue((long)options.HeightBlend);
            patch.Values.Fields["_heightOffset"] = new ScalarValue(options.HeightOffset);
            patch.Values.Fields["_materialId"] = new ScalarValue((long)options.MaterialId);
            patch.Values.Fields["_paintAttribute"] = new ScalarValue(options.PaintAttribute ?? string.Empty);
            patch.Values.Fields["_paintValue"] = new ScalarValue((long)options.PaintValue);
            patch.Values.Fields["_paintBlend"] = new EnumValue((long)options.PaintBlend);
            var entity = new Entity
            {
                Id = document.AllocateEntityId(),
                Name = !string.IsNullOrWhiteSpace(options.Name) ? options.Name : $"Volume {++_counter}",
                TypeLabel = TerrainPatchDocumentReader.TerrainPatchTypeName,
            };
            transform.Id = document.AllocateComponentId();
            patch.Id = document.AllocateComponentId();
            entity.AddComponent(transform);
            entity.AddComponent(patch);
            entity.ActiveComponent = patch;
            document.ApplyLocalChange(new CreateEntity(entity, EntityId.None, document.Asset.Entities.Count));
            _selection?.SetSelection(new object[] { entity }, source: this);
            _log.Log(LogLevel.Info, $"{entity.Name} を ({origin.X:F1}, {origin.Z:F1}) に置きました(属性 \"{options.PaintAttribute}\" = {options.PaintValue})", "TerrainVolume");
            return new CreatedVolume((long)entity.Id.Value, entity.Name);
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
            var sources = new List<TerrainPatchSource>();
            var terrains = new List<TerrainSplineDocumentReader.TerrainRef>();
            TerrainPatchDocumentReader.Read(document.Asset, sources, terrains);
            if (terrains.Count == 0)
            {
                return;
            }
            var seen = new HashSet<AssetId>();
            foreach (TerrainSplineDocumentReader.TerrainRef terrainRef in terrains)
            {
                if (!seen.Add(terrainRef.Terrain))
                {
                    continue;
                }
                TerrainAsset terrain;
                try
                {
                    AssetHandle<TerrainAsset> handle = await _assets.LoadAssetAsync<TerrainAsset>(terrainRef.Terrain);
                    terrain = _assets.Get(handle);
                }
                catch (Exception e)
                {
                    _log.Log(LogLevel.Warning, $"地形アセット {terrainRef.Terrain} を開けません(ボリュームを写せません): {e.Message}", "TerrainVolume");
                    continue;
                }
                if (!ReferenceEquals(_scene.ActiveDocument, document))
                {
                    return;
                }
                List<TerrainPatch> previousPatches = TerrainPatch.CloneList(terrain.Patches);
                List<TerrainSpline> splines = TerrainSpline.CloneList(terrain.Splines);
                if (!TerrainPatchSync.Apply(terrain, terrainRef.Translation, sources, TerrainAttributes.Current))
                {
                    continue;
                }
                _assets.MarkDirty(terrain.AssetId);
                _toolState?.NotifyTerrainAssetChanged(terrain, splines, previousPatches);
                _log.Log(LogLevel.Info, $"地形ボリューム {sources.Count} 個を地形 \"{terrain.AssetId}\" へ写しました(保存で確定)", "TerrainVolume");
            }
        }
    }
}
