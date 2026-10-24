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
    // 地形アセットを書く op(terrain.paint / layers / field-rows / attributes / biomes)は ZenEditor.Operations.Headless の共有ハンドラ
    // (zen.exe と同じもの)。ここは開いているレベルが要る op(Target=Editor)だけ。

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
            static double[] Exactly(double[] value, int count, string option) => value.Length == count
                ? value
                : throw new OperationException($"{option} expects {count} numbers", OperationExitCode.InvalidArguments);
            Vector3? center = null;
            if (request.Center is { Length: > 0 })
            {
                double[] c = Exactly(request.Center, 3, "center");
                center = new Vector3((float)c[0], (float)c[1], (float)c[2]);
            }
            float halfX = 16.0f, halfZ = 16.0f;
            if (request.HalfSize is { Length: > 0 })
            {
                double[] h = Exactly(request.HalfSize, 2, "half-size");
                halfX = (float)h[0];
                halfZ = (float)h[1];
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
            if (request.Points is { Length: > 0 })
            {
                points = new List<Vector3>();
                foreach (double[] point in request.Points)
                {
                    if (point is not { Length: 3 })
                    {
                        throw new OperationException("each point is [x, y, z] in world meters", OperationExitCode.InvalidArguments)
                            { Hint = "JSON: [[0, 0, 0], [10, 0, 5]]. CLI: --points \"0,0,0;10,0,5\"." };
                    }
                    points.Add(new Vector3((float)point[0], (float)point[1], (float)point[2]));
                }
                if (points.Count < 2)
                {
                    throw new OperationException("points needs 2 or more points", OperationExitCode.InvalidArguments);
                }
            }
            var widthScales = new List<float>();
            foreach (double scale in request.WidthScales ?? Array.Empty<double>())
            {
                widthScales.Add((float)scale);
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
