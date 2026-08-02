using System.Collections.Generic;

namespace ZenEditor.Core.Serialization
{
    /// <summary>
    /// デシリアライズ 1 回分の文脈。<see cref="IPostDeserialize.OnAfterDeserialize"/> に渡され、
    /// 移行フックが「このデータがいつの規約で保存されたか」を問い合わせる口になる。
    ///
    /// 現在の内容はサブシステム版(ZNAS 封筒 CustomVersions セクション由来)のみ。
    /// 封筒を持たない裸の ZTFS(IPC 等)や旧ファイルでは記録が無く、全システム 0(最古)を返す
    /// — 「欠落 = 最古」規約により、版分岐は常に安全側(移行を実行する側)へ倒れる。
    /// </summary>
    public readonly struct DeserializeContext
    {
        private readonly IReadOnlyDictionary<uint, uint>? _customVersions;

        public DeserializeContext(IReadOnlyDictionary<uint, uint>? customVersions) =>
            _customVersions = customVersions;

        /// <summary>サブシステム(systemId)の保存時版。記録が無ければ 0 = 最古。</summary>
        public uint Version(uint systemId) =>
            _customVersions != null && _customVersions.TryGetValue(systemId, out uint version) ? version : 0;
    }
}
