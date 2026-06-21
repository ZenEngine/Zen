using Grpc.Net.Client;
using Microsoft.AspNetCore.Builder;
using Microsoft.AspNetCore.Hosting;
using Microsoft.AspNetCore.Server.Kestrel.Core;
using Microsoft.Extensions.DependencyInjection;
using Microsoft.Extensions.Hosting;
using Microsoft.Extensions.Logging;
using ZenEditor.Ipc.Protocol;

namespace ZenEditor.Ipc
{
    /// <summary>
    /// エディタ⇔ランタイムの gRPC 接続を束ねる。
    ///  - エディタ側サーバ（EditorNotifications, runtime→editor）を Kestrel(h2c) でホスト。
    ///  - ランタイム側サーバ（RuntimeControl, editor→runtime）へのクライアントを提供。
    /// ランタイム未起動でも例外で落ちないよう全てベストエフォート。
    /// </summary>
    public sealed class RuntimeIpc : IAsyncDisposable
    {
        public int EditorServerPort { get; init; } = 51234;
        public string RuntimeAddress { get; init; } = "http://127.0.0.1:51235";

        public EditorNotificationsServiceImpl Notifications { get; } = new();

        private WebApplication? _server;
        private GrpcChannel? _channel;
        private RuntimeControl.RuntimeControlClient? _client;

        static RuntimeIpc()
        {
            // ローカルループバックでの平文 HTTP/2 (h2c) を許可。
            AppContext.SetSwitch("System.Net.Http.SocketsHttpHandler.Http2UnencryptedSupport", true);
        }

        public async Task StartServerAsync()
        {
            try
            {
                var builder = WebApplication.CreateBuilder();
                builder.Logging.ClearProviders();
                builder.WebHost.ConfigureKestrel(options =>
                {
                    options.ListenLocalhost(EditorServerPort, listen => listen.Protocols = HttpProtocols.Http2);
                });
                builder.Services.AddGrpc();
                builder.Services.AddSingleton(Notifications);

                WebApplication app = builder.Build();
                app.MapGrpcService<EditorNotificationsServiceImpl>();

                _server = app;
                await app.StartAsync();
            }
            catch
            {
                _server = null; // ホストできなくてもエディタは継続。
            }
        }

        private RuntimeControl.RuntimeControlClient Client
        {
            get
            {
                if (_client == null)
                {
                    _channel = GrpcChannel.ForAddress(RuntimeAddress);
                    _client = new RuntimeControl.RuntimeControlClient(_channel);
                }
                return _client;
            }
        }

        /// <summary>エディタ→ランタイム: GameObject 生成要求。失敗時は 0 を返す。</summary>
        public async Task<ulong> CreateGameObjectAsync(string name)
        {
            try
            {
                CreateGameObjectResponse response =
                    await Client.CreateGameObjectAsync(new CreateGameObjectRequest { Name = name });
                return response.Id;
            }
            catch
            {
                return 0; // ランタイム未接続でも握りつぶす。
            }
        }

        /// <summary>エディタ→ランタイム: リモートオブジェクトのプロパティ書き込み(ベストエフォート)。</summary>
        public async Task SetPropertyAsync(long handle, string property, PropertyValue value)
        {
            try
            {
                await Client.SetPropertyAsync(new SetPropertyRequest
                {
                    InstanceId = handle,
                    Property = property,
                    Value = value,
                });
            }
            catch
            {
                // ランタイム未接続でも握りつぶす。
            }
        }

        /// <summary>エディタ→ランタイム: インスタンス生成要求(ベストエフォート)。</summary>
        public async Task CreateInstanceAsync(CreateInstanceRequest request)
        {
            try { await Client.CreateInstanceAsync(request); } catch { }
        }

        /// <summary>エディタ→ランタイム: インスタンス破棄要求(ベストエフォート)。</summary>
        public async Task DestroyInstanceAsync(long handle)
        {
            try { await Client.DestroyInstanceAsync(new DestroyInstanceRequest { InstanceId = handle }); } catch { }
        }

        public async ValueTask DisposeAsync()
        {
            _channel?.Dispose();
            if (_server != null)
            {
                try { await _server.StopAsync(TimeSpan.FromSeconds(2)); } catch { }
                await _server.DisposeAsync();
            }
        }
    }
}
