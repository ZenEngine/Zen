using System;
using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.UI.Panes
{
    /// <summary>
    /// ペイン 1 個分の ViewModel と、その寿命を握る DI スコープ。ペインを閉じたら <see cref="Dispose"/> で
    /// スコープごと破棄する(VM とその子 VM の Dispose はスコープが呼ぶ)。
    /// root provider から transient を解決すると MS.DI が破棄対象として provider 終了まで保持するため、
    /// 「閉じたら解放」を成立させるにはペイン単位のスコープが必要。
    /// </summary>
    public sealed class PaneLease<T> : IDisposable where T : class
    {
        private readonly IDisposable? _scope;
        private bool _disposed;

        public T Value { get; }

        public PaneLease(T value, IDisposable? scope)
        {
            Value = value;
            _scope = scope;
        }

        public void Dispose()
        {
            if (_disposed)
            {
                return;
            }
            _disposed = true;
            _scope?.Dispose();
        }
    }

    /// <summary>ペイン VM をスコープ付きで生成する工場。複数ペイン化されたパネル(Content Browser / Outliner)が使う。</summary>
    public interface IPaneFactory<T> where T : class
    {
        PaneLease<T> Create();
    }

    /// <summary><see cref="IServiceScopeFactory"/> で新規スコープを切り、そこから <typeparamref name="T"/> を解決する標準実装。</summary>
    public sealed class ScopedPaneFactory<T> : IPaneFactory<T> where T : class
    {
        private readonly IServiceScopeFactory _scopes;

        public ScopedPaneFactory(IServiceScopeFactory scopes)
        {
            _scopes = scopes;
        }

        public PaneLease<T> Create()
        {
            IServiceScope scope = _scopes.CreateScope();
            try
            {
                return new PaneLease<T>(scope.ServiceProvider.GetRequiredService<T>(), scope);
            }
            catch
            {
                scope.Dispose();
                throw;
            }
        }
    }

    /// <summary>テスト・スタブ用: デリゲートから作る工場(スコープなし。Value が IDisposable なら lease 破棄で Dispose)。</summary>
    public sealed class DelegatePaneFactory<T> : IPaneFactory<T> where T : class
    {
        private readonly Func<T> _create;

        public DelegatePaneFactory(Func<T> create)
        {
            _create = create;
        }

        public PaneLease<T> Create()
        {
            T value = _create();
            return new PaneLease<T>(value, value as IDisposable);
        }
    }
}
