// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;
using System.Text;
using Fbmdr;

namespace GroupCountPlugin;

/// <summary>
/// Counts rows per distinct value of one column and writes a JSON summary
/// ({"value": count, ...}) to options.path, or to stdout.
/// </summary>
public sealed class GroupCountReporter : Reporter
{
    private int _column = -1;
    private string _columnName = "";
    private string? _path;
    private long _rows;
    private readonly Dictionary<string, long> _counts = new();

    public override void Open()
    {
        _columnName = Context.RequireString("column");
        _path = Context.GetString("path");
        for (int i = 0; i < Context.Fields.Count; ++i)
            if (Context.Fields[i].Name == _columnName) _column = i;
        if (_column < 0) throw new ReporterException($"column '{_columnName}' is not in the schema", Status.Config);
    }

    public override void Write(BatchView batch)
    {
        ColumnView col = batch.Column(_column);
        for (long r = 0; r < batch.RowCount; ++r)
        {
            string key = col.IsNull(r) ? "(null)" : col.Type switch
            {
                ColumnType.String or ColumnType.Json => col.GetString(r),
                ColumnType.Bool => col.GetBool(r) ? "true" : "false",
                _ => col.AsDouble(r).ToString(System.Globalization.CultureInfo.InvariantCulture),
            };
            _counts[key] = _counts.TryGetValue(key, out long n) ? n + 1 : 1;
        }
        _rows += batch.RowCount;
    }

    public override void Close(ref ReporterStats stats)
    {
        var sb = new StringBuilder();
        sb.Append("{\"column\":\"").Append(_columnName).Append("\",\"rows\":").Append(_rows).Append(",\"groups\":{");
        bool first = true;
        foreach (var kv in _counts.OrderByDescending(kv => kv.Value).ThenBy(kv => kv.Key, StringComparer.Ordinal))
        {
            if (!first) sb.Append(',');
            first = false;
            sb.Append('"').Append(kv.Key.Replace("\\", "\\\\").Replace("\"", "\\\"")).Append("\":").Append(kv.Value);
        }
        sb.Append("}}\n");
        if (string.IsNullOrEmpty(_path)) Console.Out.Write(sb.ToString());
        else File.WriteAllText(_path, sb.ToString());
        stats.RowsWritten = (ulong)_rows;
        Context.Log(LogLevel.Info, $"cs_group_count: {_counts.Count} groups over {_rows} rows");
    }
}

/// <summary>The native entry point fbmdr looks for in the plugin library.</summary>
public static unsafe class PluginEntry
{
    [UnmanagedCallersOnly(EntryPoint = "fbmdr_plugin_init")]
    public static Status Init(nint host, nint* list, nuint* count) =>
        ReporterExport.PluginInit(host, list, count, ReporterExport.CreateVtable<GroupCountReporter>("cs_group_count"));
}
