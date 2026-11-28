// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using Fbmdr.Interop;

namespace Fbmdr;

/// <summary>Throw from a reporter to fail with a specific status.</summary>
public class ReporterException : Exception
{
    public Status Status { get; }

    public ReporterException(string message, Status status = Status.Reporter) : base(message) => Status = status;
}

/// <summary>A schema field the reporter receives.</summary>
public readonly record struct Field(string Name, ColumnType Type);

/// <summary>What a reporter gets when it opens: options, schema and host helpers.</summary>
public sealed unsafe class ReporterContext
{
    private readonly HostApi* _host;
    private readonly void* _hostCtx;
    private readonly void* _options;

    internal ReporterContext(ReporterInit* init)
    {
        _host = init->Host;
        _hostCtx = init->HostCtx;
        _options = init->Options;
        Type = Utf8.ToString(init->Type) ?? "";
        OptionsJson = System.Text.Encoding.UTF8.GetString(init->OptionsJson, checked((int)init->OptionsJsonLen));
        NumThreads = (int)init->NumThreads;
        var fields = new Field[init->NumFields];
        for (int i = 0; i < fields.Length; ++i)
            fields[i] = new Field(Utf8.ToString(init->Fields[i].Name) ?? "", init->Fields[i].Type);
        Fields = fields;
    }

    /// <summary>The reporter type name from the config.</summary>
    public string Type { get; }

    /// <summary>The reporter's whole config object as JSON text.</summary>
    public string OptionsJson { get; }

    public IReadOnlyList<Field> Fields { get; }
    public int NumThreads { get; }

    /// <summary>String option (dotted keys like "retry.max" work), or the default.</summary>
    public string? GetString(string key, string? def = null)
    {
        byte* k = Utf8.Alloc(key);
        try
        {
            byte* v = null;
            return _host->OptString(_options, k, &v) != 0 ? Utf8.ToString(v) : def;
        }
        finally { System.Runtime.InteropServices.NativeMemory.Free(k); }
    }

    public long GetInt(string key, long def = 0)
    {
        byte* k = Utf8.Alloc(key);
        try
        {
            long v = def;
            _host->OptInt(_options, k, &v);
            return v;
        }
        finally { System.Runtime.InteropServices.NativeMemory.Free(k); }
    }

    public double GetDouble(string key, double def = 0)
    {
        byte* k = Utf8.Alloc(key);
        try
        {
            double v = def;
            _host->OptDouble(_options, k, &v);
            return v;
        }
        finally { System.Runtime.InteropServices.NativeMemory.Free(k); }
    }

    public bool GetBool(string key, bool def = false)
    {
        byte* k = Utf8.Alloc(key);
        try
        {
            int v = def ? 1 : 0;
            _host->OptBool(_options, k, &v);
            return v != 0;
        }
        finally { System.Runtime.InteropServices.NativeMemory.Free(k); }
    }

    public string RequireString(string key) =>
        GetString(key) ?? throw new ReporterException($"missing required option '{key}'", Status.Config);

    /// <summary>Log through the core's logger.</summary>
    public void Log(LogLevel level, string message)
    {
        byte* m = Utf8.Alloc(message);
        try { _host->Log(level, m); }
        finally { System.Runtime.InteropServices.NativeMemory.Free(m); }
    }

    /// <summary>Encode rows with the core's fast native encoders (JSON array, NDJSON or CSV).</summary>
    public byte[] Encode(BatchView batch, Encoding encoding, long begin, long end)
    {
        FbmdrBuffer buf = default;
        Status st = _host->EncodeBatch((FbmdrBatch*)batch.RawPointer, encoding, (ulong)begin, (ulong)end, &buf);
        if (st != Status.Ok) throw new ReporterException("encode failed", st);
        try { return new ReadOnlySpan<byte>(buf.Data, checked((int)buf.Len)).ToArray(); }
        finally { _host->BufferFree(&buf); }
    }

    internal void SetError(string message)
    {
        byte* m = Utf8.Alloc(message);
        try { _host->SetError(_hostCtx, m); }
        finally { System.Runtime.InteropServices.NativeMemory.Free(m); }
    }
}

/// <summary>
/// Base class for reporters written in C#. Override Write, and optionally
/// Open, Flush and Close. Exceptions become fbmdr errors with their message.
/// Write is called by one thread at a time.
/// </summary>
public abstract class Reporter
{
    /// <summary>Set before Open is called.</summary>
    protected ReporterContext Context { get; private set; } = null!;

    internal void Attach(ReporterContext ctx) => Context = ctx;
    internal ReporterContext AttachedContext => Context;

    public virtual void Open() { }
    public abstract void Write(BatchView batch);
    public virtual void Flush() { }
    public virtual void Close(ref ReporterStats stats) { }
}
