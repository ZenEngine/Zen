using System;
using System.CommandLine;
using System.IO;
using System.Linq;
using System.Text.Json;
using ZenEditor.Operations;

namespace ZenEditor.CLI
{
    /// <summary>
    /// 実行結果の出力規約(Docs/Design/Operations.md §3)。
    /// 人間向け: Info 診断は stdout、Warning/Error は stderr、結果は <see cref="IHasSummary.Summary"/> または整形 JSON。
    /// <c>--json</c>: 退避した生 stdout に envelope を **1 個だけ** 書く(Console.Out は stderr へ向いている)。
    /// </summary>
    internal sealed class CliOutput
    {
        private readonly bool _json;
        private readonly Stream? _rawStdout;

        public CliOutput(bool json, Stream? rawStdout)
        {
            _json = json;
            _rawStdout = rawStdout;
        }

        /// <summary>出力して終了コードを返す。</summary>
        public int Write(OperationOutcome outcome)
        {
            if (_json)
            {
                WriteRaw(JsonSerializer.SerializeToUtf8Bytes(Envelope(outcome), OperationSchema.Json));
            }
            else
            {
                WriteHuman(outcome);
            }
            return outcome.ExitCode;
        }

        /// <summary>
        /// System.CommandLine の引数エラー。--json では envelope(operation は解決できた範囲のコマンド名)+終了コード 2、
        /// 人間向けは既定の表示(エラー + help)。
        /// </summary>
        public int WriteParseErrors(ParseResult parsed)
        {
            if (!_json)
            {
                parsed.Invoke();
                return OperationExitCode.InvalidArguments;
            }
            string message = string.Join(" ", parsed.Errors.Select(e => e.Message));
            var envelope = new
            {
                ok = false,
                operation = parsed.CommandResult.Command.Name,
                error = new { code = OperationExitCode.InvalidArguments, kind = OperationErrorKind.InvalidArguments, message },
                diagnostics = Array.Empty<object>(),
            };
            WriteRaw(JsonSerializer.SerializeToUtf8Bytes(envelope, OperationSchema.Json));
            return OperationExitCode.InvalidArguments;
        }

        public static object Envelope(OperationOutcome outcome) => new
        {
            ok = outcome.Ok,
            operation = outcome.Descriptor.Name,
            host = outcome.Host,
            result = outcome.Result,
            error = outcome.Error == null ? null : new
            {
                code = outcome.Error.ExitCode,
                kind = outcome.Error.Kind,
                message = outcome.Error.Message,
                type = outcome.Error.Type,
                hint = outcome.Error.Hint,
            },
            change = (outcome.Result as IHasChange)?.Change,
            diagnostics = outcome.Diagnostics.Select(d => new { level = d.Level, message = d.Message }).ToArray(),
        };

        private void WriteRaw(byte[] bytes)
        {
            Stream stdout = _rawStdout ?? Console.OpenStandardOutput();
            stdout.Write(bytes, 0, bytes.Length);
            stdout.WriteByte((byte)'\n');
            stdout.Flush();
        }

        private static void WriteHuman(OperationOutcome outcome)
        {
            foreach (OperationDiagnostic d in outcome.Diagnostics)
            {
                switch (d.Level)
                {
                    case DiagnosticLevel.Info:
                        Console.Out.WriteLine(d.Message);
                        break;
                    case DiagnosticLevel.Warning:
                        Console.Error.WriteLine("warning: " + d.Message);
                        break;
                    default:
                        Console.Error.WriteLine("error: " + d.Message);
                        break;
                }
            }

            if (outcome.Error != null)
            {
                Console.Error.WriteLine("error: " + outcome.Error.Message);
                return;
            }
            switch (outcome.Result)
            {
                case null:
                    break;
                case IHasSummary summary:
                    Console.Out.WriteLine(summary.Summary);
                    break;
                default:
                    Console.Out.WriteLine(JsonSerializer.Serialize(outcome.Result, outcome.Result.GetType(), OperationSchema.JsonIndented));
                    break;
            }
        }
    }
}
