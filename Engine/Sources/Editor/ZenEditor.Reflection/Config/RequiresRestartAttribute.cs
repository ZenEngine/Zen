using System;

namespace ZenEditor.Reflection.Config
{
    /// <summary>
    /// この設定は**変更しても即座には効かない**ことを表す(起動時にしか読まれない値: 起動引数・exe パス・
    /// コンパイル時に決まる経路の切替など)。UI は行に「要再起動」のバッジを出す。
    ///
    /// <para>
    /// 説明文(<see cref="System.ComponentModel.DescriptionAttribute"/>)に「次回起動から有効」と書く運用の置き換え。
    /// 文章だと表示が説明の末尾に埋もれ、書き忘れても誰も気づかない。属性にしておけば、
    /// 「どの設定が再起動を要するか」を機械的に列挙できる(再起動を促す導線を後から足せる)。
    /// </para>
    ///
    /// <para>
    /// <see cref="RestartScope"/> は**必須**。既定値を置くと、付ける側が「どこまで再起動すれば効くのか」を
    /// 考えずに済んでしまい、UI が案内する再起動先を間違える(ランタイムだけ再起動して直らない、など)。
    /// </para>
    ///
    /// <para>
    /// ConfigReflector がメタ <c>RequiresRestart</c>(<c>Runtime</c> / <c>RuntimeAndEditor</c>)へ写し、
    /// DetailPanel の行が見る。
    /// </para>
    /// </summary>
    [AttributeUsage(AttributeTargets.Property | AttributeTargets.Field, AllowMultiple = false)]
    public sealed class RequiresRestartAttribute : Attribute
    {
        public RequiresRestartAttribute(RestartScope scope) => Scope = scope;

        /// <summary>どこまで再起動すると反映されるか。</summary>
        public RestartScope Scope { get; }
    }

    /// <summary>再起動の範囲。</summary>
    public enum RestartScope
    {
        /// <summary>
        /// 埋め込みランタイム(ビューポートの Zen-Entry)の再起動で反映される。エディタは開いたままでよい。
        /// 起動引数・ランタイム exe のパスなど。
        /// </summary>
        Runtime,

        /// <summary>
        /// エディタ本体の再起動が要る(ランタイムはその子プロセスなので一緒に上がり直す)。
        /// エディタの起動時にしか読まない値(プラグインの有効・無効、UI 言語など)。
        /// </summary>
        RuntimeAndEditor,
    }
}
