using System;
using System.Collections.Generic;

namespace ZenEditor.ContentBrowser.ViewModels
{
    /// <summary>
    /// グリッド表示の並び順(通常表示・検索結果で共有する唯一の projection)。
    /// フォルダ先頭 → 名前の自然順(<c>1,2,10</c> が <c>1,10,2</c> にならない) → 仮想パス(ordinal)で安定化。
    /// </summary>
    public sealed class AssetDisplayComparer : IComparer<AssetViewItem>
    {
        public static readonly AssetDisplayComparer Instance = new();

        public int Compare(AssetViewItem? a, AssetViewItem? b)
        {
            if (ReferenceEquals(a, b))
            {
                return 0;
            }
            if (a is null)
            {
                return -1;
            }
            if (b is null)
            {
                return 1;
            }

            // フォルダ先頭。
            if (a.IsFolder != b.IsFolder)
            {
                return a.IsFolder ? -1 : 1;
            }

            int byName = NaturalStringComparer.Compare(a.DisplayName, b.DisplayName);
            if (byName != 0)
            {
                return byName;
            }

            // 表示名が同じ(拡張子違い等)ときの安定タイブレーク。
            return string.CompareOrdinal(a.VirtualPath, b.VirtualPath);
        }
    }

    /// <summary>
    /// 文字列の自然順比較(数字の連なりを数値として比較)。純マネージド・アロケーションなし
    /// (部分文字列を切り出さず文字を直接歩く)。大小文字は不変カルチャで無視。
    /// </summary>
    public static class NaturalStringComparer
    {
        public static int Compare(string? a, string? b)
        {
            if (ReferenceEquals(a, b))
            {
                return 0;
            }
            a ??= string.Empty;
            b ??= string.Empty;

            int ia = 0, ib = 0;
            while (ia < a.Length && ib < b.Length)
            {
                char ca = a[ia];
                char cb = b[ib];
                bool da = ca >= '0' && ca <= '9';
                bool db = cb >= '0' && cb <= '9';

                if (da && db)
                {
                    // 先頭ゼロを飛ばして有効桁だけを比較する。
                    int za = ia;
                    while (ia < a.Length && a[ia] == '0') { ia++; }
                    int zb = ib;
                    while (ib < b.Length && b[ib] == '0') { ib++; }

                    int sa = ia; // 有効桁の開始。
                    while (ia < a.Length && a[ia] >= '0' && a[ia] <= '9') { ia++; }
                    int sb = ib;
                    while (ib < b.Length && b[ib] >= '0' && b[ib] <= '9') { ib++; }

                    int lenA = ia - sa; // 有効桁数。
                    int lenB = ib - sb;
                    if (lenA != lenB)
                    {
                        return lenA - lenB; // 桁数が多い方が大きい数。
                    }
                    for (int k = 0; k < lenA; k++)
                    {
                        int d = a[sa + k] - b[sb + k];
                        if (d != 0)
                        {
                            return d; // 同桁数なら辞書順=数値順。
                        }
                    }
                    // 数値としては等価。先頭ゼロが少ない方を先にして安定させる(例: "1" < "01")。
                    int diff = (sa - za) - (sb - zb);
                    if (diff != 0)
                    {
                        return diff;
                    }
                }
                else if (da != db)
                {
                    // 一方だけ数字。文字として比較する。
                    return CompareChar(ca, cb);
                }
                else
                {
                    int d = CompareChar(ca, cb);
                    if (d != 0)
                    {
                        return d;
                    }
                    ia++;
                    ib++;
                }
            }

            // 走り切った方(短い方)を先に。
            return (a.Length - ia) - (b.Length - ib);
        }

        private static int CompareChar(char a, char b)
        {
            if (a == b)
            {
                return 0;
            }
            char ua = char.ToUpperInvariant(a);
            char ub = char.ToUpperInvariant(b);
            if (ua != ub)
            {
                return ua - ub;
            }
            return a - b; // 大文字化して同じなら元の順で安定化。
        }
    }
}
