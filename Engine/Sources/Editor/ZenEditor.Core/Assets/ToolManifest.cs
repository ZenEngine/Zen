using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text;

namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 純 C# cooker の <see cref="IAssetCooker.CacheStamp"/> = **変換閉包(Tool Manifest)のハッシュ**。
    /// 統一公式の C# 側実装で、native の <see cref="EngineTools.ToolStamp"/>(単一バイナリに全項が
    /// 閉じる縮退形)と同原理: 「cook を構成する成果物のバイト列が変われば stamp が変わる」。
    ///
    /// 閉包 = 宣言したアセンブリ群(型アンカーで指定=コンパイル時検査・AOT 安全)
    ///       + 外部ツールバイナリ + 焼き込む内容のハッシュ(シェーダモジュール等)。
    /// cook 意味論の変更は必ず閉包内のどれかに現れるため、**手動版号(semanticRevision)は不要**。
    /// 唯一の false hit 源は「閉包の宣言漏れ」— cook が新しいアセンブリ/ツール/内容に依存したら
    /// 呼び出し側の宣言へ足すこと。決定的ビルド前提(同一ソース → 同一バイト列 → 無駄な再 cook なし。
    /// 崩れた場合の失敗は過剰再 cook = false miss 側に倒れる)。
    /// </summary>
    public static class ToolManifest
    {
        /// <summary>
        /// 変換閉包のハッシュを計算する。アセンブリ/ツールは名前順に正規化(宣言順に依存しない)。
        /// アセンブリの実体ファイルが特定できない・ツールが存在しない場合は fail-loud
        /// (安定した誤ったキーで stale を掴む=false hit を作らない)。
        /// </summary>
        public static string Compute(
            ReadOnlySpan<Type> assemblyAnchors, ReadOnlySpan<string> toolFiles, params string[] contentStamps)
        {
            // 型アンカー → アセンブリ実体(重複は除去)。
            var assemblies = new SortedDictionary<string, string>(StringComparer.Ordinal); // 名前 → パス
            foreach (Type anchor in assemblyAnchors)
            {
                string name = anchor.Assembly.GetName().Name
                    ?? throw new InvalidOperationException($"{anchor.FullName} のアセンブリ名が取れません。");
                string location = anchor.Assembly.Location;
                if (string.IsNullOrEmpty(location) || !File.Exists(location))
                {
                    throw new InvalidOperationException(
                        $"アセンブリ '{name}' の実体ファイルが特定できません(single-file/AOT 環境では " +
                        "閉包ハッシュの取り方を再設計すること)。");
                }
                assemblies[name] = location;
            }

            var hash = AssetHash.CreateIncremental();
            foreach ((string name, string path) in assemblies)
            {
                hash.Append(Encoding.UTF8.GetBytes("asm:" + name + "="));
                hash.Append(File.ReadAllBytes(path));
            }
            foreach (string tool in toolFiles.ToArray().OrderBy(Path.GetFileName, StringComparer.OrdinalIgnoreCase))
            {
                if (!File.Exists(tool))
                {
                    throw new InvalidOperationException($"外部ツール '{tool}' が存在しません。");
                }
                hash.Append(Encoding.UTF8.GetBytes("tool:" + Path.GetFileName(tool) + "="));
                hash.Append(File.ReadAllBytes(tool));
            }
            foreach (string stamp in contentStamps) // 呼び出し側で意味を持つ順序(決定的であること)
            {
                hash.Append(Encoding.UTF8.GetBytes("content:" + stamp));
            }
            return "tm:" + hash.ToHex();
        }
    }
}
