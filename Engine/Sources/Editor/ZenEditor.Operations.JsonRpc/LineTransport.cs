using System;
using System.IO;
using System.Text;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;

namespace ZenEditor.Operations.JsonRpc
{
    /// <summary>
    /// 行区切り JSON の読み書き。読みは上限(<see cref="JsonRpcLimits.MaxMessageBytes"/>)を超えたら null を返し、
    /// 呼び出し側が切断する。書きは 1 行ずつ直列化(ロック)。
    /// </summary>
    internal sealed class LineTransport : IDisposable
    {
        private readonly Stream _stream;
        private readonly SemaphoreSlim _writeLock = new(1, 1);
        private readonly byte[] _readBuffer = new byte[64 * 1024];
        private int _readLength;
        private int _readOffset;

        public LineTransport(Stream stream) => _stream = stream;

        /// <summary>1 行読む。切断で null、上限超過で <see cref="MessageTooLargeException"/>。</summary>
        public async Task<string?> ReadLineAsync(CancellationToken ct)
        {
            var line = new MemoryStream();
            while (true)
            {
                if (_readOffset >= _readLength)
                {
                    _readLength = await _stream.ReadAsync(_readBuffer, ct).ConfigureAwait(false);
                    _readOffset = 0;
                    if (_readLength <= 0)
                    {
                        return line.Length == 0 ? null : Encoding.UTF8.GetString(line.GetBuffer(), 0, (int)line.Length);
                    }
                }
                int newline = Array.IndexOf(_readBuffer, (byte)'\n', _readOffset, _readLength - _readOffset);
                int take = newline < 0 ? _readLength - _readOffset : newline - _readOffset;
                if (line.Length + take > JsonRpcLimits.MaxMessageBytes)
                {
                    throw new MessageTooLargeException();
                }
                line.Write(_readBuffer, _readOffset, take);
                _readOffset += take;
                if (newline >= 0)
                {
                    _readOffset++; // '\n'
                    return Encoding.UTF8.GetString(line.GetBuffer(), 0, (int)line.Length).TrimEnd('\r');
                }
            }
        }

        public async Task WriteAsync(JsonNode message, CancellationToken ct)
        {
            string json = message.ToJsonString();
            int length = Encoding.UTF8.GetByteCount(json);
            if (length > JsonRpcLimits.MaxMessageBytes)
            {
                throw new MessageTooLargeException();
            }
            byte[] line = new byte[length + 1]; // 本文 + 改行を 1 回で書く
            Encoding.UTF8.GetBytes(json, 0, json.Length, line, 0);
            line[length] = (byte)'\n';
            // キャンセルは書き込みの順番待ちの間だけ効かせる。書き始めた 1 行は最後まで書く
            // (途中で止めると改行の無い行が残り、次の要求がそこへつながって接続全体が壊れる)。
            await _writeLock.WaitAsync(ct).ConfigureAwait(false);
            try
            {
                await _stream.WriteAsync(line, CancellationToken.None).ConfigureAwait(false);
                await _stream.FlushAsync(CancellationToken.None).ConfigureAwait(false);
            }
            finally
            {
                _writeLock.Release();
            }
        }

        public void Dispose()
        {
            _stream.Dispose();
            _writeLock.Dispose();
        }
    }

    public sealed class MessageTooLargeException : Exception
    {
        public MessageTooLargeException() : base($"JSON-RPC message exceeds {JsonRpcLimits.MaxMessageBytes} bytes.")
        {
        }
    }
}
