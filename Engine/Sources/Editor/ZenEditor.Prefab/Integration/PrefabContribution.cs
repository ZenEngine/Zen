using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Prefab.Integration
{
    /// <summary>
    /// Prefab のアセット型を中央レジストリへ自己登録する(DI 構築後)。
    /// <c>CoreModule</c> は触らない —— Core は Prefab を知らないまま、このモジュールを外せば機能ごと消える。
    /// </summary>
    public sealed class PrefabContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;
        private readonly EntityFactory? _entities;

        // ctor で保存イベントを購読する(= 伝播の起点)。生成させるためだけに受け取る。
        private readonly PrefabInstanceService _instances;

        public PrefabContribution(
            IAssetTypeRegistry types,
            PrefabInstanceService instances,
            EntityFactory? entities = null)
        {
            _types = types;
            _instances = instances;
            _entities = entities;
        }

        public void Contribute() =>
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(PrefabAsset),
                DisplayName = "Prefab",
                Factory = new PrefabFactory(_entities), // Factory が非 null → ContentBrowser の "New Asset" に出る

                // cook(ランタイム Spawn 用)は**まだ登録しない**。
                //
                // cooked の形式は **C++ のタグ付きバイナリ**(LoadTagged。ResUiLayout と同じシッピング形式)で、
                // C# はその形式を書けない(C# の TaggedBinarySerializer は ZTBS = エディタ同期用の別形式)。
                // したがって cook はネイティブの cook host(Zen-UiLayoutCookHost と同型)へ委譲する必要がある。
                // SceneSync/ZTBS の語彙をランタイムへ持ち込んではいけない(エディタ専用の適用器を
                // ランタイムへ引き上げる羽目になる)。実装は P3 で入れる。
            });
    }
}
