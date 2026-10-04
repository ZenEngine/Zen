using System.Collections.Generic;
using System.Linq;

namespace ZenEditor.Operations.Contracts
{
    //--- マテリアルの組み立てと割り当て(headless。ハンドラは ZenEditor.CLI/Handlers/MaterialOperationHandlers.cs)。---
    // 取り込んだシーンのマテリアルを、マスター+インスタンスへ組み替える用途(テクスチャの結線をエディタ外から行う)。

    /// <summary>
    /// <c>zen material create &lt;Path&gt; --graph &lt;json&gt;</c> — JSON の宣言(ノード・結線・既定値・出力設定)から
    /// マテリアルを作る。形式は <c>ZenEditor.Material.Authoring.MaterialGraphSpec</c>。
    /// </summary>
    [Operation("material.create", Description = "Create (or with --replace overwrite, keeping its id) a material from a JSON graph: "
        + "{\"output\":{\"BlendMode\":\"Masked\",\"TwoSided\":true}, \"nodes\":{\"id\":{\"type\":\"TextureSample\",\"ParameterName\":\"BaseColor\",\"SamplerKind\":\"Color\"}}, "
        + "\"links\":{\"Output.Base Color\":\"id.RGB\"}, \"defaults\":{\"Output.Roughness\":0.5}}. "
        + "Node type = CLR name without 'Node'; texture parameters are TextureSample nodes (ParameterName is what material.instance sets); "
        + "TextureSample outputs RGBA/RGB/R/G/B/A; Output inputs use display names (Base Color, Roughness, Metallic, Emissive, Normal, Opacity Mask, Ambient Occlusion ...)",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record MaterialCreateRequest : IOperationRequest<MaterialCreateResponse>
    {
        [Argument(Description = "Virtual path of the material to create (e.g. /Game/Bistro/M_BistroMaster; .znasset is optional)")]
        public string Path { get; init; } = string.Empty;

        [Option("graph", Description = "Graph JSON (see the operation description)")]
        public string? Graph { get; init; }

        [Option("graph-file", Description = "Path of a file holding the graph JSON (instead of --graph)")]
        [LocalFile]
        public string? GraphFile { get; init; }

        [Option("replace", Description = "Overwrite an existing material at the path (its asset id is kept, so references stay valid)")]
        public bool Replace { get; init; }

        [Option("dry-run", Description = "Validate only; write nothing")]
        public bool DryRun { get; init; }
    }

    public sealed record MaterialCreateResponse(
        string AssetPath, string AssetId, bool Replaced, int Nodes, int Links, IReadOnlyList<string> Parameters, bool DryRun) : IHasSummary
    {
        public string Summary => (DryRun ? "[dry-run] " : string.Empty)
            + $"{(Replaced ? "Replaced" : "Created")} material {AssetPath} ({Nodes} node(s), {Links} link(s); parameters: {string.Join(", ", Parameters)})";
    }

    /// <summary>
    /// <c>zen material instance &lt;Path&gt; [--parent &lt;material&gt;] [--textures &lt;json&gt;] [--scalars &lt;json&gt;] [--vectors &lt;json&gt;]</c> —
    /// マテリアルインスタンスを作る/更新する。override はパラメータ名で指定し、null でその override を消す。
    /// </summary>
    [Operation("material.instance", Description = "Create or update a material instance: set its parent and override parameters by name. "
        + "--textures {\"BaseColor\":\"/Game/Tex/T_Wall\"}, --scalars {\"Roughness\":0.4}, --vectors {\"Tint\":[1,0.5,0.5]}; a null value removes that override. "
        + "Names are resolved against the root material's parameters",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record MaterialInstanceRequest : IOperationRequest<MaterialInstanceResponse>
    {
        [Argument(Description = "Virtual path of the material instance (created when missing; .znasset is optional)")]
        public string Path { get; init; } = string.Empty;

        [Option("parent", Description = "Parent material or material instance (required when creating)")]
        public string? Parent { get; init; }

        [Option("textures", Description = "JSON object: texture parameter name -> texture virtual path (or null)")]
        public string? Textures { get; init; }

        [Option("scalars", Description = "JSON object: scalar parameter name -> number (or null). OpacityMaskClipValue works on Masked parents")]
        public string? Scalars { get; init; }

        [Option("vectors", Description = "JSON object: vector parameter name -> [r,g,b(,a)] (or null)")]
        public string? Vectors { get; init; }

        [Option("dry-run", Description = "Validate only; write nothing")]
        public bool DryRun { get; init; }
    }

    public sealed record MaterialOverrideChangeDto(string Kind, string Name, string? Before, string? After);

    public sealed record MaterialInstanceResponse(
        string AssetPath, string AssetId, bool Created, string Parent, IReadOnlyList<MaterialOverrideChangeDto> Changes, bool DryRun) : IHasSummary
    {
        public string Summary => (DryRun ? "[dry-run] " : string.Empty)
            + $"{(Created ? "Created" : "Updated")} material instance {AssetPath} (parent {Parent}; {Changes.Count} override change(s))";
    }

    /// <summary>
    /// <c>zen texture set &lt;Path&gt; --values &lt;json&gt;</c> — テクスチャの設定(詳細パネルの項目)を書く。
    /// 取り込みの自動判定(色 / 法線)で決まった圧縮を、用途(パックしたマスク等)に合わせて直す用途。
    /// </summary>
    [Operation("texture.set", Description = "Set texture settings (the details-panel fields) from a JSON object, e.g. "
        + "{\"Compression\":\"PackedMask\"} for packed linear masks (roughness/metallic/AO), {\"Compression\":\"NormalMap\"}, {\"FlipGreenChannel\":true}, {\"MaxTextureSize\":1024}. "
        + "Compression decides sRGB (BaseColor) vs linear (PackedMask/Grayscale/NormalMap)",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record TextureSetRequest : IOperationRequest<TextureSetResponse>
    {
        [Argument(Description = "Virtual path of the texture")]
        public string Path { get; init; } = string.Empty;

        [Option("values", Description = "JSON object of property values", Required = true)]
        public string? Values { get; init; }

        [Option("dry-run", Description = "Validate only; write nothing")]
        public bool DryRun { get; init; }
    }

    public sealed record TextureSetResponse(string AssetPath, IReadOnlyDictionary<string, string?> Before, IReadOnlyDictionary<string, string?> After, bool DryRun) : IHasSummary
    {
        public string Summary => (DryRun ? "[dry-run] " : string.Empty) + $"{AssetPath}: "
            + string.Join(", ", After.Select(kv => $"{kv.Key} {Before.GetValueOrDefault(kv.Key)} -> {kv.Value}"));
    }

    /// <summary>
    /// <c>zen mesh set-materials &lt;Mesh&gt; --slots &lt;json&gt;</c> — StaticMesh のマテリアル slot を割り当てる
    /// (メッシュの既定 = そのメッシュを置いた全 Entity に効く)。
    /// </summary>
    [Operation("mesh.set-materials", Description = "Assign materials (or material instances) to a static mesh's slots: "
        + "--slots {\"<slot imported name or index>\":\"/Game/Materials/MI_Wall\"}; null clears a slot. Use --list to see the slots",
        Target = OperationTarget.Headless, ReadOnly = false, TimeoutSeconds = 60)]
    public sealed record MeshSetMaterialsRequest : IOperationRequest<MeshSetMaterialsResponse>
    {
        [Argument(Description = "Virtual path of the static mesh")]
        public string Mesh { get; init; } = string.Empty;

        [Option("slots", Description = "JSON object: slot (imported material name or index) -> material virtual path (or null)")]
        public string? Slots { get; init; }

        [Option("list", Description = "Only list the slots and their current materials")]
        public bool List { get; init; }

        [Option("dry-run", Description = "Validate only; write nothing")]
        public bool DryRun { get; init; }
    }

    public sealed record MeshMaterialSlotDto(int Index, string ImportedName, string? Material);

    public sealed record MeshSetMaterialsResponse(
        string Mesh, IReadOnlyList<MeshMaterialSlotDto> Slots, int Changed, bool DryRun) : IHasSummary
    {
        public string Summary => (DryRun ? "[dry-run] " : string.Empty)
            + $"{Mesh}: {Changed} slot(s) changed; " + string.Join(", ", Slots.Select(s => $"[{s.Index}] {s.ImportedName} = {s.Material ?? "(none)"}"));
    }
}
