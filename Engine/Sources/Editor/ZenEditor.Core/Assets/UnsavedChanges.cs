using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Services;

namespace ZenEditor.Core.Assets
{
    /// <summary>未保存の編集 1 件(終了時の確認に出す一覧の行)。</summary>
    /// <param name="Id">保存対象のアセット。レベルがまだファイルを持たない(名前未定)なら無効 id。</param>
    /// <param name="DisplayName">一覧に出す名前。</param>
    /// <param name="IsLevel">レベル(= 常設タブ)か。名前未定のときに「名前を付けて保存」が要る側。</param>
    public readonly record struct UnsavedItem(AssetId Id, string DisplayName, bool IsLevel);

    /// <summary>
    /// 「未保存の変更があります」の対象を集める(終了・再起動の前に聞くため)。
    ///
    /// <para>
    /// dirty の真実は 2 か所にある: レベルは <see cref="EntityDocument.IsDirty"/>(編集セッションが持つ)、
    /// それ以外のアセットは <see cref="IAssetManager.DirtyAssets"/>。Save All と同じ集合を見る
    /// (片方だけ見ると「保存したのにまだ聞かれる」「聞かれずに消える」になる)。
    /// </para>
    ///
    /// <para>UI を持たない純関数にしてある —— ダイアログの有無に関わらず同じ集合をテストできる。</para>
    /// </summary>
    public static class UnsavedChanges
    {
        /// <param name="nameOf">
        /// id → 表示名。解決できなければ null(呼び出し側がレジストリのファイル名を返す。索引未反映なら id を出す)。
        /// </param>
        public static IReadOnlyList<UnsavedItem> Collect(
            ISceneService scene, IAssetManager assets, Func<AssetId, string?>? nameOf = null)
        {
            var items = new List<UnsavedItem>();
            var seen = new HashSet<AssetId>();

            // レベル: document が dirty の真実(AssetManager は保存済みレベルの id しか知らない)。
            if (scene.ActiveDocument is { IsDirty: true })
            {
                AssetId levelId = scene.ActiveSceneId;
                // ファイルを持たないレベルは名称未設定(保存時に名前を聞く)。
                string name = (levelId.IsValid ? nameOf?.Invoke(levelId) : null) ?? "Untitled";
                items.Add(new UnsavedItem(levelId, name, IsLevel: true));
                if (levelId.IsValid)
                {
                    seen.Add(levelId);
                }
            }

            foreach (AssetId id in assets.DirtyAssets)
            {
                if (!seen.Add(id))
                {
                    continue; // レベルで数えた分(Save All と同じ重複排除)
                }
                items.Add(new UnsavedItem(id, nameOf?.Invoke(id) ?? id.ToString(), IsLevel: false));
            }
            return items;
        }

        /// <summary>確認ダイアログの本文(件数が多いときは先頭だけ並べ、残りは件数で示す)。</summary>
        public static string Describe(IReadOnlyList<UnsavedItem> items, int maxLines = 10)
        {
            if (items.Count == 0)
            {
                return string.Empty;
            }
            IEnumerable<string> lines = items.Take(maxLines).Select(i => "・" + i.DisplayName);
            string listed = string.Join("\n", lines);
            return items.Count > maxLines
                ? $"{listed}\n…ほか {items.Count - maxLines} 件"
                : listed;
        }
    }
}
