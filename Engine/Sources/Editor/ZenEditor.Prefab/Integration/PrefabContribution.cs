using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Prefab.Cook;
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
        private readonly IPrefabSource _source;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;

        // ctor で保存イベントを購読する(= 伝播の起点)。生成させるためだけに受け取る。

        public PrefabContribution(
            IAssetTypeRegistry types,
            IPrefabSource source,
            IAssetRegistry registry,
            IContentMount mount,
            EntityFactory? entities = null)
        {
            _types = types;
            // cook は保存済みの内容だけを見る(Prefab エディタで編集中の未保存テンプレートを焼かない)。
            _source = source is PrefabSource disk ? disk.Saved : source;
            _registry = registry;
            _mount = mount;
            _entities = entities;
        }

        public void Contribute()
        {
            RegisterPrefabType();
            RegisterLevelCooker();
        }

        /// <summary>
        /// Level 型(Core が登録)に cooker を後付けする。Level は Prefab と同じ EntityAsset なので cook も同じ道
        /// (<see cref="LevelCooker"/>)。descriptor は init-only なので複製して再登録する(RegisterType は上書き)。
        /// RuntimeUsesCookedOutput は false のまま: エディタ接続時のレベルは SceneSync が流すので cook-on-resolve に
        /// 乗せない。スタンドアロン用の cooked は <c>zen cook --runtime</c> で明示的に焼く。
        /// </summary>
        private void RegisterLevelCooker()
        {
            if (_entities == null)
            {
                return; // スキーマ無し(EntityFactory 無し)では実体化できない = cook 不可
            }
            var cooker = new LevelCooker(_types, _source, _entities);
            if (_types.TryGetType(typeof(LevelAsset), out AssetTypeDescriptor existing))
            {
                _types.RegisterType(new AssetTypeDescriptor
                {
                    Type = existing.Type,
                    DisplayName = existing.DisplayName,
                    Icon = existing.Icon,
                    Factory = existing.Factory,
                    Cooker = cooker,
                    RuntimeUsesCookedOutput = existing.RuntimeUsesCookedOutput,
                    Thumbnail = existing.Thumbnail,
                    AccentColor = existing.AccentColor,
                });
            }
            else
            {
                // Core の登録より先に呼ばれた場合の保険(貢献の列挙順は DI 登録順 = Core が先のはず)。
                _types.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(LevelAsset),
                    DisplayName = "Level",
                    AccentColor = "#C9A13B",
                    Factory = new LevelFactory(),
                    Cooker = cooker,
                });
            }
        }

        private void RegisterPrefabType() =>
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(PrefabAsset),
                DisplayName = "Prefab",
                AccentColor = "#4F8FF7",
                Factory = new PrefabFactory(_entities), // Factory が非 null → ContentBrowser の "New Asset" に出る

                // cook = ネストと上書きを解決したフラットなエンティティ列 → **C++ のタグ付きバイナリ**。
                // 形式の変換はネイティブ(Zen-PrefabCookHost.dll)。C# はマージ結果を中間 JSON にするだけ
                // (C# の TaggedBinarySerializer は ZTBS = エディタ同期用の別形式なので、cooked を書けない)。
                Cooker = _entities != null
                    ? new PrefabCooker(_types, _source, _entities)
                    : null,

                // ランタイム(ResPrefab)はオーサリング形式を読まない。cook 出力を登録する。
                RuntimeUsesCookedOutput = true,
            });
    }
}
