namespace ZenEditor.Reflection.Runtime
{
    /// <summary>
    /// ランタイム同期の方向(WPF の BindingMode 流)。proxy(<see cref="RuntimeObject"/>)= ターゲット、
    /// ランタイム実体 = ソースとみなす。
    /// </summary>
    public enum SyncMode
    {
        /// <summary>ソース→ターゲットのみ(runtime→proxy)。読み取り専用ミラー/インスペクタ表示。</summary>
        OneWay,

        /// <summary>双方向(runtime⇔proxy)。</summary>
        TwoWay,

        /// <summary>ターゲット→ソースのみ(proxy→runtime)。マニピュレータ等、ツールが駆動する。</summary>
        OneWayToSource,
    }
}
