using System;
using System.Collections.Generic;
using System.Security.Cryptography;
using System.Text;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Material.Model
{
    /// <summary>
    /// パラメータ Guid の採番と、Guid 導入前(= wire に <c>ParameterId</c> を持たない)アセットの移行。
    ///
    /// <para>
    /// 移行は<b>決定的</b>に行う: 旧アセットの唯一の同一性は表示名だったので、種別+表示名から
    /// RFC 4122 v5(名前空間付き UUID)で Guid を導出する。決定的であることが要件なのは、
    /// 同じ旧アセットをどのマシンで・何度ロードしても同じ Guid になる必要があるため
    /// (再保存を強制しなくても、ロードのたびに同じ値へ収束する)。
    /// </para>
    /// <para>
    /// <b>導出は移行の一度きり</b>で、以後 Guid は wire に実体として載り名前から独立する
    /// (= リネームしても Guid は動かない)。恒久的な identity をハッシュ由来にはしない、という
    /// <c>AssetHash</c> の方針とはこの点で矛盾しない — ここは「名前しか無い旧データへ identity を
    /// 与える初期値」であって、identity の定義そのものではない。
    /// </para>
    /// </summary>
    public static class MaterialParameterIds
    {
        /// <summary>Zen マテリアルパラメータの UUID 名前空間(移行シード専用の固定値。変更禁止)。</summary>
        private static readonly Guid Namespace = new("6f2a1d94-7c3b-4f18-9a05-2e6d8b41c7a3");

        /// <summary>
        /// Masked 時に暗黙で生えるスカラパラメータ「OpacityMaskClipValue」の well-known Guid(固定値。変更禁止)。
        /// グラフのノード由来ではなく出力ノードのプロパティ由来だが、通常のスカラパラメータとして
        /// パラメータ表/ブロックに載る = マテリアルインスタンスの override が既存機構のまま効く。
        /// </summary>
        public static readonly Guid OpacityMaskClipValueId = new("b7c40f6e-2a8d-4c11-9e73-5f0a86d1c24b");

        /// <summary>OpacityMaskClipValue の表示名(名前引き API の副索引)。</summary>
        public const string OpacityMaskClipValueName = "OpacityMaskClipValue";

        /// <summary>
        /// 未採番(<see cref="Guid.Empty"/>)のパラメータノードへ Guid を与える。既に採番済みのノードは触らない。
        /// グラフの保存/復元の両境界で呼ぶので、文書とライブグラフのどちらも常に採番済みになる。
        /// </summary>
        public static void Normalize(IEnumerable<MaterialNode> nodes)
        {
            foreach (MaterialNode node in nodes)
            {
                if (node is IParameterNode parameter && parameter.ParameterId == Guid.Empty)
                {
                    parameter.ParameterId = Seed(parameter.ParameterKind, parameter.ParameterName);
                }
            }
        }

        /// <summary>種別+表示名から決定的に導出した移行用 Guid(RFC 4122 v5 / SHA-1)。</summary>
        public static Guid Seed(string kind, string name) => CreateVersion5(Namespace, $"{kind}:{name}");

        private static Guid CreateVersion5(Guid namespaceId, string name)
        {
            byte[] namespaceBytes = namespaceId.ToByteArray(bigEndian: true);
            byte[] nameBytes = Encoding.UTF8.GetBytes(name);

            var input = new byte[namespaceBytes.Length + nameBytes.Length];
            namespaceBytes.CopyTo(input, 0);
            nameBytes.CopyTo(input, namespaceBytes.Length);

            Span<byte> hash = stackalloc byte[20];
            SHA1.HashData(input, hash);

            Span<byte> id = hash[..16];
            id[6] = (byte)((id[6] & 0x0F) | 0x50); // version 5
            id[8] = (byte)((id[8] & 0x3F) | 0x80); // variant RFC 4122
            return new Guid(id, bigEndian: true);
        }
    }
}
