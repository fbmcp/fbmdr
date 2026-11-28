// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.InteropServices;
using Fbmdr.Interop;

namespace Fbmdr;

/// <summary>
/// Zero-copy view of a batch of rows. Only valid during Reporter.Write:
/// do not keep it (or spans from it) after Write returns.
/// </summary>
public readonly unsafe ref struct BatchView
{
    private readonly FbmdrBatch* _b;

    internal BatchView(FbmdrBatch* b) => _b = b;

    /// <summary>Number of rows in this batch.</summary>
    public long RowCount => (long)_b->NumRows;

    /// <summary>0-based sequence number of this batch.</summary>
    public long Index => (long)_b->Index;

    /// <summary>Global index of the first row of this batch.</summary>
    public long FirstRow => (long)_b->FirstRow;

    public int ColumnCount => (int)_b->NumColumns;

    public ColumnView Column(int i)
    {
        if ((uint)i >= _b->NumColumns) throw new ArgumentOutOfRangeException(nameof(i));
        return new ColumnView(&_b->Columns[i], _b->NumRows);
    }

    /// <summary>Index of the column with this name, or -1.</summary>
    public int FindColumn(string name)
    {
        for (int i = 0; i < (int)_b->NumColumns; ++i)
            if (Utf8.ToString(_b->Columns[i].Name) == name) return i;
        return -1;
    }

    /// <summary>Raw pointer for advanced use (e.g. host encode helpers).</summary>
    public nint RawPointer => (nint)_b;
}

/// <summary>Typed, zero-copy access to one column.</summary>
public readonly unsafe ref struct ColumnView
{
    private readonly FbmdrColumn* _c;
    private readonly ulong _rows;

    internal ColumnView(FbmdrColumn* c, ulong rows)
    {
        _c = c;
        _rows = rows;
    }

    public string Name => Utf8.ToString(_c->Name) ?? "";
    public ColumnType Type => _c->Type;
    public bool HasNulls => _c->Validity != null;

    public bool IsNull(long row) => _c->Validity != null && ((_c->Validity[row >> 3] >> (int)(row & 7)) & 1) == 0;

    public bool GetBool(long row) => ((byte*)_c->Values)[row] != 0;
    public int GetInt32(long row) => ((int*)_c->Values)[row];
    public long GetInt64(long row) => ((long*)_c->Values)[row];
    public float GetFloat(long row) => ((float*)_c->Values)[row];
    public double GetDouble(long row) => ((double*)_c->Values)[row];

    /// <summary>Timestamp column value (UTC).</summary>
    public DateTime GetTimestamp(long row) => DateTime.UnixEpoch.AddTicks(((long*)_c->Values)[row] * 10);

    /// <summary>UTF-8 bytes of a String or Json value, without copying.</summary>
    public ReadOnlySpan<byte> GetUtf8(long row)
    {
        FbmdrStr s = ((FbmdrStr*)_c->Values)[row];
        return new ReadOnlySpan<byte>(s.Ptr, checked((int)s.Len));
    }

    public string GetString(long row) => System.Text.Encoding.UTF8.GetString(GetUtf8(row));

    /// <summary>Any numeric column as double (0 for null).</summary>
    public double AsDouble(long row)
    {
        if (IsNull(row)) return 0;
        return Type switch
        {
            ColumnType.Bool => GetBool(row) ? 1 : 0,
            ColumnType.Int32 => GetInt32(row),
            ColumnType.Int64 or ColumnType.Timestamp => GetInt64(row),
            ColumnType.Float32 => GetFloat(row),
            ColumnType.Float64 => GetDouble(row),
            _ => 0,
        };
    }

    /// <summary>The whole column as a span (Int64 / Timestamp columns).</summary>
    public ReadOnlySpan<long> Int64Values => Type is ColumnType.Int64 or ColumnType.Timestamp
        ? new ReadOnlySpan<long>(_c->Values, checked((int)_rows))
        : throw new InvalidOperationException($"column '{Name}' is {Type}, not Int64");

    /// <summary>The whole column as a span (Float64 columns).</summary>
    public ReadOnlySpan<double> DoubleValues => Type == ColumnType.Float64
        ? new ReadOnlySpan<double>(_c->Values, checked((int)_rows))
        : throw new InvalidOperationException($"column '{Name}' is {Type}, not Float64");
}
