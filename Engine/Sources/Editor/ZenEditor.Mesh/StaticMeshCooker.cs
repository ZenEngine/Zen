using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// StaticMesh の cook を MeshCook(C++)へ委譲するインプロセスクッカー。<c>Zen-MeshCookHost.dll</c> を
    /// P/Invoke し、source .znasset(ZTFS payload + ImportedMeshGeometry bulk)→ cook 済みランタイム
    /// .znasset(ZPRB MeshProduct + defaultMaterials)へ変換する。
    /// マテリアル(永続 Materials 順の guid)と slot remap は **asset のオーサリングプロパティが真実**で、
    /// ここから native へ引数として渡す(native は C# payload を読まない)。
    /// 封筒(ImportMap/RegistryMeta の引き継ぎ)は AssetCookDriver が一元処理する — ここでは書かない。
    /// </summary>
    internal sealed class StaticMeshCooker : AssetCooker<StaticMeshAsset>
    {
        public StaticMeshCooker(IAssetTypeRegistry types) : base(types) { }

        // cook 実装はネイティブ側なので、DLL の内容ハッシュがそのまま cook キャッシュの無効化キーになる
        // (MeshCook を再ビルドすると全メッシュが自動再 cook される)。
        public override string CacheStamp => EngineTools.ToolStamp("Zen-MeshCookHost.dll");

        public override AssetCookResult Cook(StaticMeshAsset asset, AssetCookContext context)
        {
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            byte[] materials = MeshCookInterop.GuidBytes(asset.Materials);
            uint[] slotMap = asset.ImportedMaterialSlotMap.ToArray();
            int code = NativeMeshCook.ZenCookStaticMesh(
                context.AssetFilePath, context.OutputPath,
                materials, asset.Materials.Count, slotMap, slotMap.Length);
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail(
                    $"ZenCookStaticMesh('{context.AssetFilePath}') failed ({MeshCookInterop.Describe(code)}).");
        }
    }

    /// <summary>mesh cook C ABI との相互運用ヘルパ(guid のバイト順契約はここ 1 箇所)。</summary>
    internal static class MeshCookInterop
    {
        /// <summary>
        /// 永続 Materials 順の guid 配列を 16B×n(Low u64 LE, High u64 LE)へ。
        /// native 側 DecodeGuids(zen::Guid{low,high} の memcpy)とバイト順契約を共有する。
        /// </summary>
        public static byte[] GuidBytes(IReadOnlyList<StaticMaterialSlot> materials)
        {
            var bytes = new byte[materials.Count * 16];
            for (int i = 0; i < materials.Count; i++)
            {
                AssetId id = materials[i].Material.Value;
                BitConverter.TryWriteBytes(bytes.AsSpan(i * 16, 8), id.Low);
                BitConverter.TryWriteBytes(bytes.AsSpan(i * 16 + 8, 8), id.High);
            }
            return bytes;
        }

        /// <summary>単一 guid の 16B 表現(skeleton 用)。</summary>
        public static byte[] GuidBytes(AssetId id)
        {
            var bytes = new byte[16];
            BitConverter.TryWriteBytes(bytes.AsSpan(0, 8), id.Low);
            BitConverter.TryWriteBytes(bytes.AsSpan(8, 8), id.High);
            return bytes;
        }

        public static string Describe(int code) => code switch
        {
            1 => "code 1: 引数不正",
            2 => "code 2: 入力読込失敗(ImportedMeshGeometry が読めない=旧形式/破損。FBX 再 import が必要)",
            3 => "code 3: 空メッシュ",
            4 => "code 4: 書込失敗",
            5 => "code 5: skeleton guid 不正(SkinnedMeshAsset.Skeleton 未設定)",
            6 => "code 6: slot map 範囲外(ImportedMaterialSlotMap と geometry の slot 数が不整合)",
            _ => $"code {code}",
        };
    }

    /// <summary>Zen-MeshCookHost.dll(C ABI)への P/Invoke と DLL 解決。</summary>
    internal static class NativeMeshCook
    {
        private const string Dll = "Zen-MeshCookHost.dll";

        // dev レイアウトでは <engine>/binaries/tools 配下に DLL と依存(Zen-Core/Asset/FileSystem)が同居する。
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.ToolsDir : null;
        private static bool _searchPathPrepared;

        // const char* / UTF-8。x64 は単一呼出規約だが慣例で Cdecl を明示。
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookStaticMesh(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output,
            byte[]? materialGuids, int materialCount,
            uint[]? slotMap, int slotMapCount);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookSkinnedMesh(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output,
            byte[]? materialGuids, int materialCount,
            uint[]? slotMap, int slotMapCount,
            byte[] skeletonGuid);

        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (ToolsDir == null)
            {
                error =
                    $"{Dll} not found. Build engine tools, set ZEN_ENGINE_TOOLS_DIR, " +
                    "or place it under <engine>/binaries/tools.";
                return false;
            }
            if (!_searchPathPrepared)
            {
                // 依存 Zen-*.dll は DLL と同ディレクトリ。OS の DLL 検索パスへ追加する。
                SetDllDirectory(ToolsDir);
                _searchPathPrepared = true;
            }
            error = null;
            return true;
        }
    }
}
