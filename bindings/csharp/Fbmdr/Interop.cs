// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Raw C ABI structs and P/Invoke declarations (layouts match the C headers).
using System.Runtime.InteropServices;

namespace Fbmdr.Interop;

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmdrStr
{
    public byte* Ptr;
    public ulong Len;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmdrField
{
    public byte* Name;
    public ColumnType Type;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmdrColumn
{
    public byte* Name;
    public ColumnType Type;
    public void* Values;
    public byte* Validity;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmdrBatch
{
    public uint StructSize;
    public uint NumColumns;
    public ulong NumRows;
    public ulong Index;
    public ulong FirstRow;
    public FbmdrColumn* Columns;
    public void* Internal;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct FbmdrBuffer
{
    public byte* Data;
    public ulong Len;
    public ulong Cap;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct HostApi
{
    public uint AbiVersion;
    public uint StructSize;
    public delegate* unmanaged<LogLevel, byte*, void> Log;
    public delegate* unmanaged<void*, byte*, void> SetError;
    public delegate* unmanaged<FbmdrBatch*, void> BatchRetain;
    public delegate* unmanaged<FbmdrBatch*, void> BatchRelease;
    public delegate* unmanaged<void*, byte*, byte**, int> OptString;
    public delegate* unmanaged<void*, byte*, long*, int> OptInt;
    public delegate* unmanaged<void*, byte*, double*, int> OptDouble;
    public delegate* unmanaged<void*, byte*, int*, int> OptBool;
    public delegate* unmanaged<FbmdrBatch*, Encoding, ulong, ulong, FbmdrBuffer*, Status> EncodeBatch;
    public delegate* unmanaged<FbmdrBuffer*, void> BufferFree;
    public void* HttpRequest;
    public void* ParallelFor;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct ReporterInit
{
    public uint StructSize;
    public HostApi* Host;
    public void* HostCtx;
    public byte* Type;
    public byte* OptionsJson;
    public ulong OptionsJsonLen;
    public void* Options;
    public uint NumFields;
    public FbmdrField* Fields;
    public uint NumThreads;
    public void* UserData;
}

[StructLayout(LayoutKind.Sequential)]
public unsafe struct ReporterVtable
{
    public uint AbiVersion;
    public uint StructSize;
    public byte* Name;
    public ReporterCaps Caps;
    public void* UserData;
    public delegate* unmanaged<ReporterInit*, void**, Status> Create;
    public delegate* unmanaged<void*, FbmdrBatch*, Status> WriteBatch;
    public delegate* unmanaged<void*, Status> Flush;
    public delegate* unmanaged<void*, ReporterStats*, Status> Close;
    public delegate* unmanaged<void*, void> Destroy;
}

/// <summary>fbmdr_stats: 7 counters, a count, then 16 x (char[48] + ReporterStats).</summary>
[StructLayout(LayoutKind.Sequential)]
public unsafe struct NativeStats
{
    public ulong BytesIn;
    public ulong RecordsIn;
    public ulong RowsOut;
    public ulong RowsRejected;
    public ulong Batches;
    public ulong ElapsedNs;
    public ulong PeakMemory;
    public uint NumReporters;
    public uint Padding;
    public fixed byte Reporters[16 * 80];
}

/// <summary>fbmdr_license_info.</summary>
[StructLayout(LayoutKind.Sequential)]
public unsafe struct NativeLicenseInfo
{
    public uint Size;
    public int State;
    public int Usable;
    public int InGrace;
    public int ExpiringSoon;
    public int Status;
    public int MaxMajor;
    public long ExpiresAt;
    public long GraceEndsAt;
    public fixed byte Customer[128];
    public fixed byte LicenseId[64];
}

/// <summary>P/Invoke into the core library (libfbmdr). Only host applications use these;
/// reporter plugins talk to the core through the HostApi table instead.</summary>
public static unsafe class NativeMethods
{
    public const string Lib = "fbmdr";
    public const uint AbiVersion = 1;

    [DllImport(Lib)] public static extern byte* fbmdr_version();
    [DllImport(Lib)] public static extern byte* fbmdr_status_str(Status st);
    [DllImport(Lib)] public static extern byte* fbmdr_features();
    [DllImport(Lib)] public static extern void fbmdr_set_log_level(LogLevel level);
    [DllImport(Lib)] public static extern Status fbmdr_ctx_create_from_config(byte* json, nuint len, nint* ctx);
    [DllImport(Lib)] public static extern Status fbmdr_ctx_create_from_config_file(byte* path, nint* ctx);
    [DllImport(Lib)] public static extern void fbmdr_ctx_free(nint ctx);
    [DllImport(Lib)] public static extern byte* fbmdr_last_error(nint ctx);
    [DllImport(Lib)] public static extern void fbmdr_cancel(nint ctx);
    [DllImport(Lib)] public static extern Status fbmdr_ctx_set_license(nint ctx, byte* path, byte* text);
    [DllImport(Lib)] public static extern Status fbmdr_ctx_license_info(nint ctx, NativeLicenseInfo* info);
    [DllImport(Lib)] public static extern Status fbmdr_verify_license(byte* token, NativeLicenseInfo* info);
    [DllImport(Lib)] public static extern Status fbmdr_register_reporter(nint ctx, ReporterVtable* vt);
    [DllImport(Lib)] public static extern Status fbmdr_load_plugin(nint ctx, byte* path);
    [DllImport(Lib)] public static extern nuint fbmdr_reporter_count(nint ctx);
    [DllImport(Lib)] public static extern byte* fbmdr_reporter_name(nint ctx, nuint i);
    [DllImport(Lib)] public static extern Status fbmdr_report_file(nint ctx, byte* path, NativeStats* stats);
    [DllImport(Lib)] public static extern Status fbmdr_report_buffer(nint ctx, byte* data, nuint len, NativeStats* stats);
    [DllImport(Lib)] public static extern Status fbmdr_stream_open(nint ctx, nint* stream);
    [DllImport(Lib)] public static extern Status fbmdr_stream_feed(nint stream, byte* data, nuint len);
    [DllImport(Lib)] public static extern Status fbmdr_stream_close(nint stream, NativeStats* stats);
}

internal static unsafe class Utf8
{
    /// <summary>NUL-terminated UTF-8 copy in native memory (caller frees with NativeMemory.Free).</summary>
    public static byte* Alloc(string s)
    {
        int n = System.Text.Encoding.UTF8.GetByteCount(s);
        byte* p = (byte*)NativeMemory.Alloc((nuint)n + 1);
        fixed (char* c = s) System.Text.Encoding.UTF8.GetBytes(c, s.Length, p, n);
        p[n] = 0;
        return p;
    }

    public static string? ToString(byte* p) => p == null ? null : Marshal.PtrToStringUTF8((nint)p);
}
