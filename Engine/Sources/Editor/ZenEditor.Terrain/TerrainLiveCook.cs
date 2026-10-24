using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Text;
using System.Text.Json;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 地形のライブ cook(Docs/Design/ProceduralLandscape.md §8.2 (i))。編集中(未保存)の TerrainAsset を保存と同じ形式で
    /// 一時ファイルへ書き出し、通常と同じ cook ツールで焼く = 結果は保存 → 再 cook と同じ(cook のロジックを複製しない)。
    /// 通常の cook 済みキャッシュ(Intermediate/Cooked)には書かない = 保存済みの結果と取り違えない。
    ///
    /// <para>
    /// 対象は「高さの足し算(編集セッション + base 補正)では表示に出せない変更」: 合成順・生成物(Splines/Patches)の
    /// 表示/不透明度/中身・マテリアル ID/重み・地形そのものの設定(高さ範囲・表面マテリアル・WorldData 設定など)。
    /// それらを <see cref="ComputeCookOnlySignature"/> の指紋で検出する(Paint/Procedural の高さ差分と、その層の
    /// 表示/不透明度/ロック/名前は速い経路が扱うので入れない)。
    /// </para>
    /// </summary>
    public static class TerrainLiveCook
    {
        private static readonly JsonSerializerOptions JsonOptions = new() { IncludeFields = false, WriteIndented = false };

        /// <summary>高さの足し算で出せない部分の指紋。変わったらライブ cook が要る。</summary>
        public static string ComputeCookOnlySignature(TerrainAsset terrain)
        {
            var sb = new StringBuilder(1024);
            foreach (PropertyInfo p in typeof(TerrainAsset).GetProperties(BindingFlags.Public | BindingFlags.Instance | BindingFlags.DeclaredOnly))
            {
                if (!p.CanRead || !p.CanWrite || p.GetIndexParameters().Length != 0)
                {
                    continue;
                }
                object? value = p.GetValue(terrain);
                sb.Append(p.Name).Append('=');
                switch (value)
                {
                    case AssetBulkData bulk:
                        sb.Append(RuntimeHelpers.GetHashCode(bulk)); // 差し替え = 中身の変更(bulk は不変オブジェクトとして扱われる)
                        break;
                    case List<AssetBulkData> bulks when p.Name == nameof(TerrainAsset.EditLayerHeightDeltas):
                        break; // 高さ差分は速い経路(編集セッション)
                    case List<AssetBulkData> bulks:
                        foreach (AssetBulkData? b in bulks)
                        {
                            sb.Append(b == null ? 0 : RuntimeHelpers.GetHashCode(b)).Append(',');
                        }
                        break;
                    case List<TerrainSpline> splines:
                        // スプラインの形(点列/幅/種類/層/地形に沿う)はセクタ差分ライブ反映(§13.10)が表示へ写す = 指紋に入れない。
                        // マテリアル ID を持つスプラインだけは ID ラスタ(cook 専用)に効くので、その形も含めて指紋に入れる。
                        foreach (TerrainSpline s in splines)
                        {
                            if (s.MaterialId != 255)
                            {
                                sb.Append(s.MaterialId).Append(':').Append(ToJson(s)).Append(';');
                            }
                        }
                        break;
                    case List<TerrainPatch> patches:
                        // パッチ(地形ボリューム §13.15)の足跡/高さ/属性ペイントもセクタ差分が写す = 指紋に入れない。マテリアル ID を持つものだけ形ごと入れる。
                        foreach (TerrainPatch patch in patches)
                        {
                            if (patch.MaterialId != 255)
                            {
                                sb.Append(patch.MaterialId).Append(':').Append(ToJson(patch)).Append(';');
                            }
                        }
                        break;
                    case List<TerrainEditLayer> layers:
                        foreach (TerrainEditLayer l in layers)
                        {
                            // 順序は常に(生成物・マテリアル ID の結果が順序に依存する)。生成物は表示/不透明度/単位も。
                            sb.Append(l.Id).Append(':').Append((int)l.Kind);
                            if (l.Kind is TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches)
                            {
                                sb.Append(':').Append(l.Visible).Append(':').Append(l.HeightAlpha).Append(':').Append(l.HeightUnit);
                            }
                            sb.Append(':').Append(l.WeightAlpha).Append(':').Append(l.MaterialVisible).Append(';'); // マテリアルの効きは全レイヤー(速い経路は高さだけ)
                        }
                        break;
                    default:
                        sb.Append(ToJson(value));
                        break;
                }
                sb.Append('|');
            }
            return sb.ToString();
        }

        /// <summary><paramref name="layerIndex"/> より上(合成順で後)に、表示中の生成物レイヤーがあるか(下を彫ると結果が変わる)。</summary>
        public static bool HasVisibleGeneratedLayerAbove(TerrainAsset terrain, int layerIndex)
        {
            for (int i = Math.Max(layerIndex + 1, 0); i < terrain.EditLayers.Count; i++)
            {
                TerrainEditLayer l = terrain.EditLayers[i];
                if (l.Visible && l.Kind is TerrainEditLayerKind.Splines or TerrainEditLayerKind.Patches)
                {
                    return true;
                }
            }
            return false;
        }

        /// <summary>今の中身を ZNAS(保存と同じバイト列)にする。**UI スレッドで**(アセットは UI スレッドで書き換わる)。</summary>
        public static byte[] Snapshot(TerrainAsset terrain, AssetSerializer serializer) =>
            serializer.Write(terrain, terrain.AssetId, null);

        /// <summary>
        /// スナップショットを一時ソースとして書き、cook ツールで <paramref name="outputPath"/> へ焼く(バックグラウンドで可)。
        /// </summary>
        public static AssetCookResult CookSnapshot(byte[] snapshot, string workDirectory, string outputPath, Action<string>? log = null)
        {
            Directory.CreateDirectory(workDirectory);
            string source = Path.Combine(workDirectory, Path.GetFileNameWithoutExtension(outputPath) + ".source.znasset");
            File.WriteAllBytes(source, snapshot);
            try
            {
                return AssetCookDriver.Cook(new TerrainCooker(), new AssetCookContext { AssetFilePath = source, OutputPath = outputPath }, log);
            }
            finally
            {
                TryDelete(source);
            }
        }

        /// <summary>古いライブ cook を消す(今のものと、読み直し中かもしれない直前の 1 つは残す)。</summary>
        public static void DeleteOldOutputs(string workDirectory, string current)
        {
            try
            {
                List<string> files = Directory.EnumerateFiles(workDirectory, "live*.cooked.znasset")
                    .Where(f => !string.Equals(f, current, StringComparison.OrdinalIgnoreCase))
                    .OrderBy(File.GetLastWriteTimeUtc)
                    .ToList();
                foreach (string file in files.Take(Math.Max(0, files.Count - 1)))
                {
                    TryDelete(file);
                }
            }
            catch (IOException)
            {
            }
            catch (UnauthorizedAccessException)
            {
            }
        }

        private static string ToJson(object? value)
        {
            if (value == null)
            {
                return "null";
            }
            try
            {
                return JsonSerializer.Serialize(value, value.GetType(), JsonOptions);
            }
            catch (Exception)
            {
                return value.ToString() ?? string.Empty; // シリアライズできない型は ToString で近似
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
    }
}
