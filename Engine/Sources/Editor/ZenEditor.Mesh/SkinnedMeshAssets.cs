using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using ZenEditor.Core.Serialization;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// ランタイム SkinnedMesh アセット(頂点+メッシュレット+SkinBinding)。実体は native .znasset
    /// (Fbx2Asset が書き、cook は <see cref="SkinnedMeshCooker"/> → Zen-MeshCookHost.dll)。
    /// C# 側は型キー/識別のみ(StaticMeshAsset と同形)。
    /// </summary>
    // wire ID は native の kSkinnedMeshAssetTypeId('MSKN'。MeshCook/SkinnedMesh.h)と一致させる。
    [AssetType(0x4E4B534Du)]
    public sealed class SkinnedMeshAsset : Asset
    {
        [Browsable(false)]
        [ZField(1)]
        public string Name { get; set; } = string.Empty;
    }

    /// <summary>
    /// アニメ骨格アセット(joint 木+bind pose。inverse bind はメッシュ側)。cook 不要
    /// (Fbx2Asset の出力 = product blob がそのままランタイム形式)。
    /// </summary>
    // wire ID = kSkeletonAssetTypeId('SKEL')。
    [AssetType(0x4C454B53u)]
    public sealed class SkeletonAsset : Asset
    {
        [Browsable(false)]
        [ZField(1)]
        public string Name { get; set; } = string.Empty;
    }

    /// <summary>
    /// アニメクリップアセット(固定レートベイク済みトラック+ルートモーション)。cook 不要
    /// (Fbx2Asset の出力がそのままランタイム形式)。
    /// </summary>
    // wire ID = kAnimClipAssetTypeId('ANIM')。
    [AssetType(0x4D494E41u)]
    public sealed class AnimClipAsset : Asset
    {
        [Browsable(false)]
        [ZField(1)]
        public string Name { get; set; } = string.Empty;
    }

    /// <summary>
    /// SkinnedMesh の cook(メッシュレット/LOD 生成)を Zen-MeshCookHost.dll へ委譲する
    /// インプロセスクッカー(<see cref="StaticMeshCooker"/> と同形)。
    /// </summary>
    internal sealed class SkinnedMeshCooker : IInProcessAssetCooker
    {
        public Type AssetType => typeof(SkinnedMeshAsset);

        public string CacheStamp => EngineTools.ToolStamp("Zen-MeshCookHost.dll");

        public object? CreateDefaultOptions() => null;

        public AssetCookResult Cook(AssetCookContext context)
        {
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }

            int code = NativeSkinnedMeshCook.ZenCookSkinnedMesh(context.AssetFilePath, context.OutputPath);
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail(
                    $"ZenCookSkinnedMesh('{context.AssetFilePath}') failed (code {code}).");
        }
    }

    /// <summary>Zen-MeshCookHost.dll のスキンメッシュ cook エントリ(検索パス準備は NativeMeshCook 側)。</summary>
    internal static class NativeSkinnedMeshCook
    {
        [DllImport("Zen-MeshCookHost.dll", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookSkinnedMesh(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output);
    }
}
