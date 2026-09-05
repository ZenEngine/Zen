using System.Threading.Tasks;
namespace ZenEditor.Core.Assets
{
    /// <summary>
    /// 空アセットの新規作成("New > Material" 等)。インポート(ソース→アセット)とは別概念にして、
    /// UE の UFactory が両方を兼ねる責務過多を避ける。型/表示名/アイコンは <see cref="AssetTypeDescriptor"/>
    /// が持つので、ファクトリは「作る」ことだけに専念する。設定が要るものは reflected options で。
    /// </summary>
    public interface IAssetFactory
    {
        /// <summary>作成時設定(親マテリアル選択等)。null は設定なし。</summary>
        object? CreateDefaultOptions();

        /// <summary>
        /// "New Asset" のとき、<see cref="CreateDefaultOptions"/> の値をユーザーに編集させる(例: 行構造体の選択)。
        /// options はその場で書き換える。false = キャンセル(作らない)。既定は無対話で true。
        /// Core は UI を持たないので、対話が要る factory は自ドメインの契約(インターフェース)を定義し、
        /// エディタ側モジュールがそれを実装・DI 登録する(ヘッドレス構成では未登録 = 既定のまま進む)。
        /// </summary>
        Task<bool> ConfigureAsync(object? options, string targetFolderVirtual) => Task.FromResult(true);

        Asset Create(object? options);
    }
}
