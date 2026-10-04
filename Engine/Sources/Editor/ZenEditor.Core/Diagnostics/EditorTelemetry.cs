using System.Collections.Generic;
using System.Diagnostics;
using System.Diagnostics.Metrics;

namespace ZenEditor.Core.Diagnostics
{
    /// <summary>
    /// エディタの計測点(span = <see cref="ActivitySource"/> / 量 = <see cref="Meter"/>)の**定義の 1 か所**
    /// (Docs/Design/EditorPerfMeasurement.md §2)。
    ///
    /// <para>
    /// 計測点はコードに常駐させる。リスナー(ベンチの <c>ActivityListener</c>、dotnet-trace 等)が居なければ
    /// <c>StartActivity</c> は null を返すだけ。タグやカウンタの値を作る処理は <c>activity?.SetTag</c> /
    /// <see cref="Counter{T}.Enabled"/> の内側に置き、リスナー無しで文字列生成などをしない。
    /// </para>
    /// <para>
    /// span は段階の単位で置く(コンポーネント 1 個ごとなど、数が爆発する単位には置かない。量はカウンタで数える)。
    /// span 名は下の定数だけを使う(ベンチの集計・文書と名前を揃える)。
    /// </para>
    /// </summary>
    public static class EditorTelemetry
    {
        public const string LevelSourceName = "Zen.Editor.Level";
        public const string CookSourceName = "Zen.Editor.Cook";
        public const string SceneSyncSourceName = "Zen.Editor.SceneSync";
        public const string MeterName = "Zen.Editor";

        /// <summary>
        /// ベンチ等が購読する全ソース名。**ソースより先に初期化する**: ActivitySource の生成時に既存リスナーの
        /// ShouldListenTo が呼ばれ、そこからこの一覧を読むことがある(静的初期化の途中 = 後ろの宣言はまだ null)。
        /// </summary>
        public static IReadOnlyList<string> SourceNames { get; } = new[] { LevelSourceName, CookSourceName, SceneSyncSourceName };

        /// <summary>レベルを開く(読み込み・Hydrate・document 構築)。</summary>
        public static readonly ActivitySource Level = new(LevelSourceName);

        /// <summary>cook-on-resolve と cook の手順。</summary>
        public static readonly ActivitySource Cook = new(CookSourceName);

        /// <summary>ランタイムへの同期(スナップショット)。</summary>
        public static readonly ActivitySource SceneSync = new(SceneSyncSourceName);

        public static readonly Meter Meter = new(MeterName);

        /// <summary>内容ハッシュのために読んだバイト数。tag <c>purpose</c> = src / dep / product / ddc / cas / other。</summary>
        public static readonly Counter<long> HashedBytes = Meter.CreateCounter<long>("zen.editor.hash.bytes", "By");

        /// <summary>
        /// ソースの識別値(<c>SourceIdentity</c>)を求めた回数。tag <c>how</c> = stamped(封筒の記録を読んだだけ)/
        /// computed(.znasset だが未記録 = その場で計算)/ file(.znasset でない = ファイル全体)。
        /// </summary>
        public static readonly Counter<long> SourceIdentityLookups = Meter.CreateCounter<long>("zen.editor.source_identity.lookups");

        /// <summary>オブジェクト参照の索引(<c>SceneObjectIndex</c>)を作った回数。全エンティティを歩くので回数が多いと遅い。</summary>
        public static readonly Counter<long> SceneObjectIndexBuilds = Meter.CreateCounter<long>("zen.editor.scenesync.object_index_builds");

        // ===== span 名(EditorPerfMeasurement.md §2.1) =====

        public static class Spans
        {
            public const string LevelOpen = "Level.Open";
            public const string AssetRead = "Asset.Read";
            public const string LevelHydrate = "Level.Hydrate";
            public const string LevelBuildDocument = "Level.BuildDocument";
            public const string LevelExtension = "Level.Extension";
            public const string SceneSyncSnapshot = "SceneSync.Snapshot";
            public const string CookResolve = "Cook.Resolve";
            public const string CookStaticKey = "Cook.StaticKey";
            public const string CookFreshCheck = "Cook.FreshCheck";
            public const string CookEnsure = "Cook.Ensure";
            public const string CookWaitLock = "Cook.WaitLock";
            public const string CookDdcRestore = "Cook.DdcRestore";
            public const string CookRun = "Cook.Run";
            public const string CookVerify = "Cook.Verify";
            public const string CookPublish = "Cook.Publish";
            public const string CookDdcStore = "Cook.DdcStore";
        }

        /// <summary>ハッシュで読んだバイト数を数える(リスナーが居なければ何もしない)。</summary>
        public static void CountHashedBytes(long bytes, string purpose)
        {
            if (HashedBytes.Enabled)
            {
                HashedBytes.Add(bytes, new KeyValuePair<string, object?>("purpose", purpose));
            }
        }

        /// <summary>ソースの識別値を求めた回数を数える(<see cref="SourceIdentityLookups"/>)。</summary>
        public static void CountSourceIdentity(string how)
        {
            if (SourceIdentityLookups.Enabled)
            {
                SourceIdentityLookups.Add(1, new KeyValuePair<string, object?>("how", how));
            }
        }
    }
}
