using System.Text;

namespace ZenShaderBuild;

internal static class ResponseFileExpander
{
    public static List<string> Expand(IEnumerable<string> args)
    {
        List<string> result = [];
        foreach (string arg in args)
        {
            if (arg.Length >= 2 && arg[0] == '@')
            {
                if (arg[1] == '@')
                {
                    result.Add(arg[1..]);
                    continue;
                }

                string responsePath = arg[1..];
                string content = File.ReadAllText(responsePath, Encoding.UTF8);
                result.AddRange(Tokenize(content, responsePath));
                continue;
            }

            result.Add(arg);
        }
        return result;
    }

    private static List<string> Tokenize(string content, string responsePath)
    {
        if (content.Length > 0 && content[0] == '\uFEFF')
        {
            content = content[1..];
        }

        List<string> args = [];
        StringBuilder token = new();
        bool inQuote = false;
        bool escaping = false;
        bool inComment = false;
        int line = 1;

        void Flush()
        {
            if (token.Length > 0)
            {
                args.Add(token.ToString());
                token.Clear();
            }
        }

        for (int index = 0; index < content.Length; ++index)
        {
            char c = content[index];
            if (inComment)
            {
                if (c == '\n')
                {
                    inComment = false;
                    ++line;
                }
                continue;
            }
            if (escaping)
            {
                token.Append(c);
                escaping = false;
                continue;
            }
            if (c == '\\' && inQuote && index + 1 < content.Length)
            {
                char next = content[index + 1];
                if (next == '"' || next == '\\')
                {
                    escaping = true;
                    continue;
                }
            }
            if (c == '"')
            {
                inQuote = !inQuote;
                continue;
            }
            if (!inQuote && c == '#')
            {
                Flush();
                inComment = true;
                continue;
            }
            if (!inQuote && (char.IsWhiteSpace(c) || c == ';'))
            {
                if (c == '\n')
                {
                    ++line;
                }
                Flush();
                continue;
            }
            token.Append(c);
        }

        if (inQuote)
        {
            throw new InvalidDataException($"Unterminated quote in response file: {responsePath}:{line}");
        }
        if (escaping)
        {
            token.Append('\\');
        }
        Flush();
        return args;
    }
}
