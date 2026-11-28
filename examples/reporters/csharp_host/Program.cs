// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using Fbmdr;

// A reporter written in C#, registered with the core at runtime.
// It sums "amount" per "active" flag using zero-copy column spans.
sealed class AmountByFlag : Reporter
{
    private int _amount = -1, _flag = -1;
    private double _sumTrue, _sumFalse;
    private long _rows;

    public override void Open()
    {
        for (int i = 0; i < Context.Fields.Count; ++i)
        {
            if (Context.Fields[i].Name == "amount") _amount = i;
            if (Context.Fields[i].Name == "active") _flag = i;
        }
        if (_amount < 0 || _flag < 0) throw new ReporterException("needs 'amount' and 'active' fields", Status.Config);
    }

    public override void Write(BatchView batch)
    {
        ColumnView amount = batch.Column(_amount), flag = batch.Column(_flag);
        ReadOnlySpan<double> values = amount.DoubleValues; // no copy
        for (int r = 0; r < values.Length; ++r)
        {
            if (amount.IsNull(r) || flag.IsNull(r)) continue;
            if (flag.GetBool(r)) _sumTrue += values[r];
            else _sumFalse += values[r];
        }
        _rows += batch.RowCount;
    }

    public override void Close(ref ReporterStats stats)
    {
        Console.WriteLine($"C# reporter: {_rows} rows, amount(active)={_sumTrue:F2}, amount(inactive)={_sumFalse:F2}");
        stats.RowsWritten = (ulong)_rows;
    }
}

static class Program
{
    static int Main(string[] args)
    {
        if (args.Length < 1)
        {
            Console.Error.WriteLine("usage: CSharpHost <input.json|ndjson> [out.csv]");
            return 2;
        }
        string csv = args.Length > 1 ? args[1] : Path.Combine(Path.GetTempPath(), "fbmdr_csharp_host.csv");
        string config = $$"""
        {
          "input": {
            "fields": [
              { "name": "id",     "type": "int64" },
              { "name": "user",   "path": "$.user.name" },
              { "name": "amount", "type": "float64" },
              { "name": "active", "type": "bool" }
            ]
          },
          "reporters": [
            { "type": "amount_by_flag" },
            { "type": "csv", "path": {{System.Text.Json.JsonSerializer.Serialize(csv)}} }
          ]
        }
        """;
        try
        {
            Console.WriteLine($"fbmdr {FbmdrContext.Version} ({FbmdrContext.Features})");
            using var ctx = FbmdrContext.FromConfig(config);
            ctx.RegisterReporter<AmountByFlag>("amount_by_flag");
            ReportStats st = ctx.ReportFile(args[0]);
            Console.WriteLine($"{st.RowsOut} rows in {st.Elapsed.TotalMilliseconds:F0} ms");
            foreach (var r in st.Reporters) Console.WriteLine($"  {r.Name}: {r.Stats.RowsWritten} rows, {r.Stats.BytesWritten} bytes");
            return 0;
        }
        catch (FbmdrException e)
        {
            Console.Error.WriteLine($"error: {e.Message}");
            return 1;
        }
    }
}
