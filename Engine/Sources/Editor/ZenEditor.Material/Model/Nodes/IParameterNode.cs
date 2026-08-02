using System;

namespace ZenEditor.Material.Model.Nodes
{
    /// <summary>
    /// 名前付きパラメータを公開するノード(スカラ・テクスチャ等)の共通面。
    ///
    /// <para>
    /// <b>同一性は <see cref="ParameterId"/>(Guid)、<see cref="ParameterName"/> は表示名。</b>
    /// リネームしてもパラメータは同じものであり続ける — インスタンスの override は Guid でキーするので
    /// リネームの影響を受けず、修復パスも要らない。名前は UI 表示とスクリプト API の副索引としてだけ使う
    /// (cook 産物のパラメータ表が name → Guid を解決する)。
    /// </para>
    /// </summary>
    public interface IParameterNode
    {
        /// <summary>永続的な同一性。<see cref="Guid.Empty"/> はまだ採番されていないことを表す。</summary>
        Guid ParameterId { get; set; }

        /// <summary>表示名。生成シェーダには一切現れない(= リネームは再コンパイルを起こさない)。</summary>
        string ParameterName { get; }

        /// <summary>採番の名前空間を分ける種別キー(同名のスカラとテクスチャを別物として扱うため)。</summary>
        string ParameterKind { get; }
    }
}
