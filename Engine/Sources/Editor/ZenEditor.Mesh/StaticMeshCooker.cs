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

        // cook 実装はネイティブ側なので、DLL のリンク閉包の**ソース内容ハッシュ**が cook キャッシュの
        // 無効化キーになる(MeshCook のソースを変えると全メッシュが自動再 cook。単なる Rebuild では
        // 再 cook されず、マシン横断でも stamp が一致する)。
        // 変種(--meshlet-variant)はキーに足す = 変種ごとに別の product(派生キャッシュが別の変種の成果物を返さない)。
        public override string CacheStamp =>
            EngineTools.ToolSourceStamp("Zen-MeshCookHost.dll")
            + (EngineTools.MeshletCookVariant is { } variant ? "+variant:" + variant : string.Empty);

        public override AssetCookResult Cook(StaticMeshAsset asset, AssetCookContext context)
        {
            if (!NativeMeshCook.IsAvailable(out string? error))
            {
                return AssetCookResult.Fail(error!);
            }
            byte[] materials = MeshCookInterop.GuidBytes(asset.Materials);
            uint[] slotMap = asset.ImportedMaterialSlotMap.ToArray();
            // simple コリジョン凸包(このアセットのオーサリングデータ)。cook は詰め替えるだけ。
            float[] hullPoints = asset.CollisionHullPoints.ToArray();
            uint[] hullCounts = asset.CollisionHullPointCounts.ToArray();
            uint[] hullIndices = asset.CollisionHullIndices.ToArray();
            uint[] hullIndexCounts = asset.CollisionHullIndexCounts.ToArray();
            // 整合性ガード(P/Invoke 境界の契約)。点数の合計が点列と一致しないハルデータは捨てる
            // (壊れた/旧形式データで native を落とさない)。インデックスが無い旧形式は「index 0 個」扱い。
            long pointTotal = 0;
            foreach (uint c in hullCounts) { pointTotal += c; }
            if (pointTotal * 3 != hullPoints.Length)
            {
                hullPoints = System.Array.Empty<float>();
                hullCounts = System.Array.Empty<uint>();
            }
            if (hullIndexCounts.Length != hullCounts.Length)
            {
                hullIndices = System.Array.Empty<uint>();
                hullIndexCounts = new uint[hullCounts.Length]; // 全ハル index 0 個(可視化なし・物理は有効)
            }
            uint collisionFlags = asset.CollisionUseComplexAsSimple ? 1u : 0u; // kCollisionFlagUseComplexAsSimple
            // cook の変種(--meshlet-variant。null = 既定)。毎回入れる(プロセス全体の状態 = 既定へ戻すのも明示)。知らない印は失敗。
            int variantCode = NativeMeshCook.ZenSetMeshletCookVariant(EngineTools.MeshletCookVariant ?? string.Empty);
            if (variantCode != 0)
            {
                return AssetCookResult.Fail($"{EngineTools.MeshletVariantOption} '{EngineTools.MeshletCookVariant}' is not a known meshlet variant.");
            }
            int code = NativeMeshCook.ZenCookStaticMesh(
                context.AssetFilePath, context.OutputPath,
                materials, asset.Materials.Count, slotMap, slotMap.Length,
                hullPoints, hullCounts, hullIndices, hullIndexCounts, hullCounts.Length,
                collisionFlags,
                asset.UseImportedTangents ? 1 : 0, // 既定 0 = cook が MikkTSpace 再計算(派生の真実は cook 側)
                asset.AggregateLod ? 1u : 0u,      // bit0 = 集合体(植生)LOD
                (uint)asset.CollisionDefault,      // CollisionDefaultPolicy(C++ と同番号。Collision.md §3-1)
                0u,                                // cookFlags(bit0 = 描画 strip。profile 配線は未=常に 0)
                MeshCookInterop.Lod0KeepRatioOf(asset), // LOD0 に残す元の三角形の割合(1 = 全部。MeshletCookQuality.md §116.6)
                (uint)asset.ReductionQuality);          // 簡約の品質の段(C++ MeshReductionQuality と同番号。MeshReduction.md)
            return code == 0
                ? AssetCookResult.Ok()
                : AssetCookResult.Fail(
                    $"ZenCookStaticMesh('{context.AssetFilePath}') failed ({MeshCookInterop.Describe(code)}).");
        }
    }

    /// <summary>mesh cook C ABI との相互運用ヘルパ(guid のバイト順契約はここ 1 箇所)。</summary>
    internal static class MeshCookInterop
    {
        /// <summary>LOD0 Keep Ratio の有効範囲。下限より小さい値・1 以上・非数は 1(全部)として渡す(native 側も同じ扱い)。</summary>
        public const float Lod0KeepRatioMin = 0.05f;

        public static float Lod0KeepRatioOf(StaticMeshAsset asset)
        {
            float r = asset.Lod0KeepRatio;
            return float.IsFinite(r) && r >= Lod0KeepRatioMin && r < 1.0f ? r : 1.0f;
        }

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
        private static readonly string? ToolsDir = EngineTools.ResolveTool(Dll) != null ? EngineTools.CookToolsDir : null;
        private static bool _searchPathPrepared;

        // const char* / UTF-8。x64 は単一呼出規約だが慣例で Cdecl を明示。
        /// <summary>cook の変種(実験用。'+' 区切りの印。空 = 既定)をプロセス全体に設定する。0 = 受理、1 = 知らない印。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenSetMeshletCookVariant([MarshalAs(UnmanagedType.LPUTF8Str)] string variant);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookStaticMesh(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output,
            byte[]? materialGuids, int materialCount,
            uint[]? slotMap, int slotMapCount,
            float[]? hullPoints, uint[]? hullPointCounts,
            uint[]? hullIndices, uint[]? hullIndexCounts, int hullCount,
            uint collisionFlags,
            int useImportedTangents,
            uint meshletFlags,
            uint collisionDefault,
            uint cookFlags,
            float lod0KeepRatio,
            uint reductionQuality);

        /// <summary>凸包生成結果(native 所有。ZenFreeConvexHulls で解放)。</summary>
        [StructLayout(LayoutKind.Sequential)]
        public struct ZenConvexHullSet
        {
            public IntPtr Points;          // float3 × PointCount(ハル順連結)
            public uint PointCount;
            public IntPtr HullPointCounts; // uint × HullCount
            public uint HullCount;
            public IntPtr Indices;         // 三角形リスト(ハル順連結・ハルローカル index。可視化用)
            public uint IndexCount;
            public IntPtr HullIndexCounts; // uint × HullCount
        }

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenGenerateConvexHulls(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            int mode, // 0=SingleHull(即席・既定) 1=CoACD 分解
            double threshold, int maxHulls, int maxHullVertices, uint seed,
            out ZenConvexHullSet outSet);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern void ZenFreeConvexHulls(ref ZenConvexHullSet set);

        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookSkinnedMesh(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output,
            byte[]? materialGuids, int materialCount,
            uint[]? slotMap, int slotMapCount,
            byte[] skeletonGuid);

        /// <summary>Skeleton source(bulk Joints 'ZSKA')→ SkeletonProduct。0=成功。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookSkeleton(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output);

        /// <summary>AnimClip source(bulk Tracks 'ZANA')→ AnimClipProduct。extractRootMotion=1 で in-place 化。0=成功。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenCookAnimClip(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string output,
            int extractRootMotion);

        /// <summary>旧形式(product 直置き Skeleton/AnimClip)→ authoring artifact(生 blob)ファイル。移行用。0=成功。</summary>
        [DllImport(Dll, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        public static extern int ZenConvertLegacyAnimationAsset(
            [MarshalAs(UnmanagedType.LPUTF8Str)] string input,
            [MarshalAs(UnmanagedType.LPUTF8Str)] string outputArtifact);

        [DllImport("kernel32", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern bool SetDllDirectory(string? path);

        /// <summary>DLL が見つかり、依存解決の検索パスを設定済みなら true。</summary>
        public static bool IsAvailable(out string? error)
        {
            if (ToolsDir == null)
            {
                error =
                    EngineTools.MissingToolMessage(Dll);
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
