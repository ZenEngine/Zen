using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Threading.Tasks;
using ZenEditor.App.Plugins.Contributions;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Image;
using ZenEditor.Reflection.Entities;
using ZenEditor.Mathematics;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Terrain;

namespace ZenEditor.App.Operations
{
    /// <summary>
    /// 地形 op 群のエディタ側実装(ProceduralLandscape.md §13.12)。headless 契約(EditorOwnsWrites)の書き込みは、エディタが
    /// 生きているとき CLI から委譲されてここで走る = エディタが開いているアセットと同じ実体を変えて保存する(ファイルの取り違え無し)。
    /// 変更は <see cref="TerrainToolState.NotifyTerrainAssetChanged"/> でランタイム表示(ライブ cook / セクタ差分)へ流す。
    /// </summary>
    internal static class TerrainEditorOps
    {
        public static async Task<(TerrainAsset Asset, AssetId Id)> LoadAsync(IContentMount mount, IAssetManager assets, string assetPath, OperationContext context)
        {
            if (!mount.TryResolve(assetPath, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"terrain asset not found: {assetPath}", OperationExitCode.InvalidArguments)
                    { Hint = "Use assets.find --type Terrain to look up the virtual path." };
            }
            AssetHandle<TerrainAsset> handle = await assets.LoadAssetAsync<TerrainAsset>(header.AssetId, context.Cancellation).ConfigureAwait(true);
            if (!assets.TryGet(handle, out TerrainAsset asset))
            {
                throw new OperationException($"not a Terrain asset: {assetPath}", OperationExitCode.InvalidArguments);
            }
            return (asset, header.AssetId);
        }

        public static IReadOnlyList<TerrainAttributeDto> ToDtos(TerrainAttributeTable table)
        {
            var list = new List<TerrainAttributeDto>();
            foreach (TerrainAttribute a in table.Attributes)
            {
                list.Add(new TerrainAttributeDto(a.Name, a.Kind.ToString(), a.Slot, a.SlotCount, a.Default, a.Description ?? string.Empty));
            }
            return list;
        }

        public static IReadOnlyList<TerrainLayerDto> ToDtos(List<TerrainOps.LayerDto> layers)
        {
            var list = new List<TerrainLayerDto>();
            foreach (TerrainOps.LayerDto l in layers)
            {
                list.Add(new TerrainLayerDto(l.Id, l.Name, l.Kind, l.Visible, l.Locked, l.HeightAlpha, l.HeightUnit, l.WeightAlpha, l.Order));
            }
            return list;
        }

        public static (byte[]? Gray, int W, int H) LoadGray(string? path)
        {
            if (string.IsNullOrWhiteSpace(path))
            {
                return (null, 0, 0);
            }
            if (!File.Exists(path))
            {
                throw new OperationException($"image not found: {path}", OperationExitCode.InvalidArguments);
            }
            if (!PngDecoder.TryDecode(File.ReadAllBytes(path), out DecodedImage? image) || image == null)
            {
                throw new OperationException($"not a PNG: {path}", OperationExitCode.InvalidArguments);
            }
            byte[] rgba = image.ToRgba8();
            var gray = new byte[image.Width * image.Height];
            for (int i = 0; i < gray.Length; i++)
            {
                gray[i] = rgba[i * 4];
            }
            return (gray, image.Width, image.Height);
        }
    }

    internal sealed class TerrainAttributesEditorHandler : IOperationHandler<TerrainAttributesRequest, TerrainAttributesResponse>
    {
        public Task<TerrainAttributesResponse> HandleAsync(TerrainAttributesRequest request, OperationContext context)
        {
            bool changed;
            TerrainAttributeTable table;
            try
            {
                changed = TerrainOps.EditAttributes(request.Set, request.Add, request.Kind, request.Slot, request.Default, request.Remove, out table);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments);
            }
            if (changed)
            {
                TerrainAttributes.Save(table); // Changed → パネル / ブラシ / 配置グラフの選択肢が追従
            }
            return Task.FromResult(new TerrainAttributesResponse(TerrainEditorOps.ToDtos(table), TerrainAttributes.SourceFilePath, changed));
        }
    }

    /// <summary><c>terrain.biomes</c>: プロジェクトのバイオーム表の一覧 / 編集(ProceduralLandscape.md §5.1)。</summary>
    internal sealed class TerrainBiomesEditorHandler : IOperationHandler<TerrainBiomesRequest, TerrainBiomesResponse>
    {
        public Task<TerrainBiomesResponse> HandleAsync(TerrainBiomesRequest request, OperationContext context)
        {
            bool changed;
            TerrainBiomeTable table;
            try
            {
                changed = TerrainOps.EditBiomes(request.Set, request.Add, request.Id, request.Color, request.Description, request.Remove, request.Attribute, out table);
                if (changed)
                {
                    TerrainBiomes.Save(table);
                }
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "terrain.attributes lists the Id attributes that can store biomes." };
            }
            int layer = table.TryResolveStorage(TerrainAttributes.Current, out int resolved) ? resolved : -1;
            var dtos = new List<TerrainBiomeDto>();
            foreach (BiomeDefinition b in table.Biomes)
            {
                dtos.Add(new TerrainBiomeDto(b.Name, b.Id, b.Color, b.Description));
            }
            return Task.FromResult(new TerrainBiomesResponse(table.Attribute, layer, dtos, TerrainBiomes.FilePath, changed));
        }
    }

    internal sealed class TerrainPaintEditorHandler(IContentMount mount, IAssetManager assets, TerrainToolState? toolState = null)
        : IOperationHandler<TerrainPaintRequest, TerrainPaintResponse>
    {
        public async Task<TerrainPaintResponse> HandleAsync(TerrainPaintRequest request, OperationContext context)
        {
            (TerrainAsset asset, AssetId id) = await TerrainEditorOps.LoadAsync(mount, assets, request.AssetPath, context);
            (byte[]? gray, int w, int h) = TerrainEditorOps.LoadGray(request.Image);
            TerrainOps.PaintResult result;
            try
            {
                int component = string.Equals(request.Component, "y", StringComparison.OrdinalIgnoreCase) ? 1 : 0;
                double? value = TerrainOps.ResolvePaintValue(request.Attribute, request.Value, request.Biome);
                result = TerrainOps.Paint(asset, TerrainAttributes.Current, request.Attribute, component, gray, w, h,
                    value.HasValue ? (float)value.Value : null, request.Mode, request.Rect, request.FlipY);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "terrain.attributes lists the attribute names; --value 0..1 or --image <png>." };
            }
            assets.MarkDirty(id);
            toolState?.NotifyTerrainAssetChanged(asset); // ランタイム表示へ(ライブ cook)
            bool saved = false;
            if (!request.NoSave)
            {
                await assets.SaveAsync(asset).ConfigureAwait(true);
                saved = true;
            }
            return new TerrainPaintResponse(request.AssetPath, result.Attribute, result.Slot, result.Touched, result.Width, result.Height, saved, "editor");
        }
    }

    internal sealed class TerrainLayersEditorHandler(IContentMount mount, IAssetManager assets, TerrainToolState? toolState = null)
        : IOperationHandler<TerrainLayersRequest, TerrainLayersResponse>
    {
        public async Task<TerrainLayersResponse> HandleAsync(TerrainLayersRequest request, OperationContext context)
        {
            (TerrainAsset asset, AssetId id) = await TerrainEditorOps.LoadAsync(mount, assets, request.AssetPath, context);
            List<string> changed;
            try
            {
                changed = TerrainOps.EditLayers(asset, request.AddPaint, request.Set, request.Visible, request.Locked, request.Alpha, request.Unit,
                    request.WeightAlpha, request.Rename, request.Remove);
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Run terrain.layers <asset> without options to list layer names and ids." };
            }
            bool saved = false;
            if (changed.Count > 0)
            {
                assets.MarkDirty(id);
                toolState?.NotifyTerrainAssetChanged(asset);
                if (!request.NoSave)
                {
                    await assets.SaveAsync(asset).ConfigureAwait(true);
                    saved = true;
                }
            }
            return new TerrainLayersResponse(request.AssetPath, TerrainEditorOps.ToDtos(TerrainOps.ListLayers(asset)), changed, saved, "editor");
        }
    }

    /// <summary><c>terrain.field-rows</c>(エディタ): 開いている地形へ当てて Undo なしで dirty・表示へ反映(TerrainFields.md §3)。</summary>
    internal sealed class TerrainFieldRowsEditorHandler(IContentMount mount, IAssetManager assets, TerrainToolState? toolState = null)
        : IOperationHandler<TerrainFieldRowsRequest, TerrainFieldRowsResponse>
    {
        public async Task<TerrainFieldRowsResponse> HandleAsync(TerrainFieldRowsRequest request, OperationContext context)
        {
            (TerrainAsset asset, AssetId id) = await TerrainEditorOps.LoadAsync(mount, assets, request.AssetPath, context);
            List<string> changed;
            try
            {
                changed = TerrainFieldRowOps.Apply(asset, TerrainAttributes.Current, new TerrainFieldRowOps.Edit(
                    request.Attribute, request.AddPaint, request.AddReference, request.Set, request.Visible, request.Locked, request.Rename,
                    request.InMin, request.InMax, request.OutMin, request.OutMax, request.Remove, request.MoveUp, request.MoveDown));
            }
            catch (InvalidOperationException e)
            {
                throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "Run terrain.field-rows <asset> without options to list the rows and ids." };
            }
            bool saved = false;
            if (changed.Count > 0)
            {
                assets.MarkDirty(id);
                toolState?.NotifyTerrainAssetChanged(asset);
                if (!request.NoSave)
                {
                    await assets.SaveAsync(asset).ConfigureAwait(true);
                    saved = true;
                }
            }
            var rows = new List<TerrainFieldRowDto>();
            foreach (TerrainFieldRowOps.RowDto r in TerrainFieldRowOps.List(asset, TerrainAttributes.Current, request.Attribute))
            {
                rows.Add(new TerrainFieldRowDto(r.Id, r.Field, r.Kind, r.Name, r.Visible, r.Locked, r.Source, r.InMin, r.InMax, r.OutMin, r.OutMax, r.Order));
            }
            return new TerrainFieldRowsResponse(request.AssetPath, rows, changed, saved, "editor");
        }
    }

    /// <summary><c>foliage.layer</c>: ペイント植生の層(Transform + FoliagePaintedComponent)を作って選ぶ(§13.9 作成導線)。</summary>
    internal sealed class FoliageLayerHandler(IContentMount mount, IAssetManager assets, ISceneService scene, EntityFactory factory, ISelectionService selection)
        : IOperationHandler<FoliageLayerRequest, FoliageLayerResponse>
    {
        public async Task<FoliageLayerResponse> HandleAsync(FoliageLayerRequest request, OperationContext context)
        {
            if (string.IsNullOrWhiteSpace(request.Mesh) || !mount.TryResolve(request.Mesh, out string real) || string.IsNullOrEmpty(real) || !File.Exists(real)
                || !AssetFile.TryReadHeader(real, out AssetFileHeader header))
            {
                throw new OperationException($"static mesh asset not found: {request.Mesh}", OperationExitCode.InvalidArguments)
                    { Hint = "Use assets.find --type StaticMesh to look up the virtual path." };
            }
            // 型の確認: Prefab 等を指すと個体は描かれない(同名の別アセットが別フォルダにある事故を早く止める)。
            AssetHandle<StaticMeshAsset> meshHandle = await assets.LoadAssetAsync<StaticMeshAsset>(header.AssetId, context.Cancellation).ConfigureAwait(true);
            if (!assets.TryGet(meshHandle, out StaticMeshAsset _))
            {
                throw new OperationException($"not a Static Mesh asset: {request.Mesh}", OperationExitCode.InvalidArguments)
                    { Hint = "Use assets.find <name> and pick the row typed 'Static Mesh'." };
            }
            if (scene.ActiveDocument is not { } document)
            {
                throw new OperationException("no level is open") { Hint = "assets.open <level> first." };
            }
            ZenEditor.Reflection.Entities.ComponentInstance? transform = factory.CreateComponent("TransformComponent");
            ZenEditor.Reflection.Entities.ComponentInstance? foliage = factory.CreateComponent("FoliagePaintedComponent");
            if (transform == null || foliage == null)
            {
                throw new OperationException("the schema lacks FoliagePaintedComponent (rebuild the runtime)");
            }
            foliage.Values.Fields["_mesh"] = new ZenEditor.Reflection.ScalarValue(header.AssetId.ToString());
            foliage.Values.Fields["_alignToSlope"] = new ZenEditor.Reflection.ScalarValue((float)Math.Clamp(request.AlignToSlope, 0.0, 1.0));
            foliage.Values.Fields["_cullDistance"] = new ZenEditor.Reflection.ScalarValue((float)Math.Max(0.0, request.CullDistance));
            string name = !string.IsNullOrWhiteSpace(request.Name) ? request.Name! : Path.GetFileNameWithoutExtension(real) + " Foliage";
            var entity = new Entity
            {
                Id = document.AllocateEntityId(),
                Name = name,
                TypeLabel = "FoliagePaintedComponent",
            };
            transform.Id = document.AllocateComponentId();
            foliage.Id = document.AllocateComponentId();
            entity.AddComponent(transform);
            entity.AddComponent(foliage);
            entity.ActiveComponent = foliage;
            document.ApplyLocalChange(new CreateEntity(entity, EntityId.None, document.Asset.Entities.Count));
            selection.SetSelection(new object[] { entity }, source: this);
            return new FoliageLayerResponse((long)entity.Id.Value, name, request.Mesh);
        }
    }

    /// <summary><c>terrain.volume</c>: 開いているレベルへ地形ボリューム Entity を作る(§13.15)。</summary>
    internal sealed class TerrainVolumeHandler(TerrainPatchSyncContribution volumes) : IOperationHandler<TerrainVolumeRequest, TerrainVolumeResponse>
    {
        public async Task<TerrainVolumeResponse> HandleAsync(TerrainVolumeRequest request, OperationContext context)
        {
            static TerrainPatchBlend ParseBlend(string? text, string option) => (text ?? "set").Trim().ToLowerInvariant() switch
            {
                "set" or "alpha" => TerrainPatchBlend.Alpha,
                "add" or "additive" => TerrainPatchBlend.Additive,
                "min" => TerrainPatchBlend.Min,
                "max" => TerrainPatchBlend.Max,
                _ => throw new OperationException($"--{option}: '{text}' is not set / add / min / max", OperationExitCode.InvalidArguments),
            };
            static float[] ParseFloats(string text, int count, string option)
            {
                string[] parts = text.Split(',', StringSplitOptions.TrimEntries);
                if (parts.Length != count)
                {
                    throw new OperationException($"--{option} expects {count} numbers", OperationExitCode.InvalidArguments);
                }
                var values = new float[count];
                for (int i = 0; i < count; i++)
                {
                    if (!float.TryParse(parts[i], NumberStyles.Float, CultureInfo.InvariantCulture, out values[i]))
                    {
                        throw new OperationException($"--{option}: '{parts[i]}' is not a number", OperationExitCode.InvalidArguments);
                    }
                }
                return values;
            }
            Vector3? center = null;
            if (!string.IsNullOrWhiteSpace(request.Center))
            {
                float[] c = ParseFloats(request.Center, 3, "center");
                center = new Vector3(c[0], c[1], c[2]);
            }
            float halfX = 16.0f, halfZ = 16.0f;
            if (!string.IsNullOrWhiteSpace(request.HalfSize))
            {
                float[] h = ParseFloats(request.HalfSize, 2, "half-size");
                halfX = h[0];
                halfZ = h[1];
            }
            string attribute = request.Attribute?.Trim() ?? string.Empty;
            double paintValue = request.Value;
            if (!string.IsNullOrWhiteSpace(request.Biome))
            {
                try
                {
                    (attribute, paintValue) = TerrainOps.BiomePaintTarget(request.Biome.Trim());
                }
                catch (InvalidOperationException e)
                {
                    throw new OperationException(e.Message, OperationExitCode.InvalidArguments) { Hint = "terrain.biomes lists the biome names." };
                }
            }
            int slot = -1;
            if (attribute.Length > 0 && !TerrainAttributes.Current.TryResolveSlot(attribute, 0, out slot))
            {
                throw new OperationException($"unknown attribute '{attribute}'", OperationExitCode.InvalidArguments) { Hint = "terrain.attributes lists the attribute names." };
            }
            var options = new TerrainPatchSyncContribution.VolumeCreateOptions
            {
                Name = request.Name,
                Center = center,
                HalfSizeX = Math.Max(0.01f, halfX),
                HalfSizeZ = Math.Max(0.01f, halfZ),
                RotationDeg = (float)request.Rotation,
                Shape = request.Shape.Trim().ToLowerInvariant() is "rect" or "roundedrect" or "box" ? TerrainPatchShape.RoundedRect : TerrainPatchShape.Circle,
                Falloff = (float)Math.Clamp(request.Falloff, 0.0, 1.0),
                CornerRadius = (float)Math.Max(0.0, request.CornerRadius),
                Priority = request.Priority,
                AffectHeight = request.Height,
                HeightBlend = ParseBlend(request.HeightBlend, "height-blend"),
                HeightOffset = (float)request.HeightOffset,
                MaterialId = Math.Clamp(request.MaterialId, 0, 255),
                PaintAttribute = attribute,
                PaintValue = (int)Math.Round(Math.Clamp(paintValue, 0.0, 1.0) * 255.0),
                PaintBlend = ParseBlend(request.PaintBlend, "paint-blend"),
            };
            TerrainPatchSyncContribution.CreatedVolume? created = await volumes.AddVolumeAsync(options).ConfigureAwait(true);
            if (created == null)
            {
                throw new OperationException("could not create the volume (no level open, no terrain in the level, or the schema lacks TerrainPatchComponent)")
                    { Hint = "Open a level that has a TerrainComponent (assets.open <level>) and retry." };
            }
            return new TerrainVolumeResponse(created.EntityId, created.Name, attribute, slot);
        }
    }

    /// <summary><c>terrain.spline</c>: 開いているレベルへ地形スプライン Entity を作る(Terrain パネルの「道/川を追加」と同じ経路)。</summary>
    internal sealed class TerrainSplineHandler(TerrainSplineSyncContribution splines) : IOperationHandler<TerrainSplineRequest, TerrainSplineResponse>
    {
        public async Task<TerrainSplineResponse> HandleAsync(TerrainSplineRequest request, OperationContext context)
        {
            TerrainSplineKind kind = request.Kind.Trim().ToLowerInvariant() switch
            {
                "road" => TerrainSplineKind.Road,
                "river" or "water" => TerrainSplineKind.Water,
                "generic" or "band" => TerrainSplineKind.Generic,
                _ => throw new OperationException($"unknown kind '{request.Kind}' (road / river / generic)", OperationExitCode.InvalidArguments),
            };
            List<Vector3>? points = null;
            if (!string.IsNullOrWhiteSpace(request.Points))
            {
                points = new List<Vector3>();
                foreach (string item in request.Points.Split(';', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries))
                {
                    string[] xyz = item.Split(',', StringSplitOptions.TrimEntries);
                    if (xyz.Length != 3
                        || !float.TryParse(xyz[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float x)
                        || !float.TryParse(xyz[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float y)
                        || !float.TryParse(xyz[2], NumberStyles.Float, CultureInfo.InvariantCulture, out float z))
                    {
                        throw new OperationException($"point '{item}' is not 'x,y,z'", OperationExitCode.InvalidArguments);
                    }
                    points.Add(new Vector3(x, y, z));
                }
                if (points.Count < 2)
                {
                    throw new OperationException("--points needs 2 or more points", OperationExitCode.InvalidArguments);
                }
            }
            var widthScales = new List<float>();
            if (!string.IsNullOrWhiteSpace(request.WidthScales))
            {
                foreach (string s in request.WidthScales.Split(',', StringSplitOptions.TrimEntries | StringSplitOptions.RemoveEmptyEntries))
                {
                    if (!float.TryParse(s, NumberStyles.Float, CultureInfo.InvariantCulture, out float v))
                    {
                        throw new OperationException($"--width-scales: '{s}' is not a number", OperationExitCode.InvalidArguments);
                    }
                    widthScales.Add(v);
                }
            }
            var options = new TerrainSplineSyncContribution.SplineCreateOptions
            {
                Name = request.Name,
                HalfWidth = request.HalfWidth.HasValue ? (float)request.HalfWidth.Value : null,
                Shoulder = request.Shoulder.HasValue ? (float)request.Shoulder.Value : null,
                Depth = request.Depth.HasValue ? (float)request.Depth.Value : null,
                BankHeight = request.BankHeight.HasValue ? (float)request.BankHeight.Value : null,
                FollowTerrain = request.FollowTerrain,
                WidthScales = widthScales,
                MaterialId = request.MaterialId,
                Closed = request.Closed,
            };
            TerrainSplineSyncContribution.CreatedSpline? created = await splines.AddSplineAsync(kind, points, options).ConfigureAwait(true);
            if (created == null)
            {
                throw new OperationException("could not create the spline (no level open, no terrain in the level, or the schema lacks TerrainSplineComponent)")
                    { Hint = "Open a level that has a TerrainComponent (assets.open <level>) and retry." };
            }
            return new TerrainSplineResponse(created.EntityId, created.Name, kind.ToString(), created.PointCount);
        }
    }
}
