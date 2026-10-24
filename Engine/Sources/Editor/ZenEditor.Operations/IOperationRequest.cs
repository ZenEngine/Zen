using System.Threading.Tasks;

namespace ZenEditor.Operations
{
    /// <summary>
    /// operation の入力。<typeparamref name="TResponse"/> が出力。<see cref="OperationAttribute"/> と対で宣言する。
    /// record であること(JSON 化・CLI 束縛の対象になる)。
    /// </summary>
    public interface IOperationRequest<TResponse>
    {
    }

    /// <summary>
    /// CLI の人間向け出力に 1 行要約を出したい response が実装する(未実装なら整形 JSON が出る)。
    /// </summary>
    public interface IHasSummary
    {
        string Summary { get; }
    }

    /// <summary>
    /// operation の実装。契約(request record)とは別のアセンブリに置き、実行できる側が DI 登録する。
    /// ハンドラは stdout/stderr に書かず、進捗・警告は <see cref="OperationContext"/> に積む。
    /// 失敗は <see cref="OperationException"/> を投げる。
    /// </summary>
    public interface IOperationHandler<in TRequest, TResponse> : IOperationHandler
        where TRequest : IOperationRequest<TResponse>
    {
        Task<TResponse> HandleAsync(TRequest request, OperationContext context);

        async Task<object?> IOperationHandler.HandleObjectAsync(object request, OperationContext context)
            => await HandleAsync((TRequest)request, context).ConfigureAwait(false);
    }

    /// <summary>型消去した実行口(invoker が反射なしで呼ぶため)。作者は使わない。</summary>
    public interface IOperationHandler
    {
        Task<object?> HandleObjectAsync(object request, OperationContext context);
    }
}
