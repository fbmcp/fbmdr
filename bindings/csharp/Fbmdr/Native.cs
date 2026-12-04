// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

// Mirror of include/fbmdr_reporter.h and include/fbmdr.h. Layouts must match
// the C structs exactly (sequential layout, natural alignment, 64-bit).
using System.Runtime.InteropServices;

namespace Fbmdr;

public enum Status
{
    Ok = 0,
    InvalidArg = 1,
    Config = 2,
    Io = 3,
    Parse = 4,
    Type = 5,
    NoMemory = 6,
    NotFound = 7,
    Abi = 8,
    Reporter = 9,
    Http = 10,
    Cancelled = 11,
    Unsupported = 12,
    Internal = 13,
    LicenseMissing = 14,
    LicenseInvalid = 15,
    LicenseExpired = 16,
}

public enum ColumnType
{
    Bool = 0,
    Int32 = 1,
    Int64 = 2,
    Float32 = 3,
    Float64 = 4,
    Timestamp = 5,
    String = 6,
    Json = 7,
}

public enum LogLevel
{
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
}

public enum Encoding
{
    JsonArray = 0,
    Ndjson = 1,
    Csv = 2,
}

[Flags]
public enum ReporterCaps : uint
{
    None = 0,
    ThreadSafe = 1,
    RetainsBatches = 2,
    Unordered = 4,
}

/// <summary>Statistics a reporter reports when it closes.</summary>
[StructLayout(LayoutKind.Sequential)]
public struct ReporterStats
{
    public ulong RowsWritten;
    public ulong BytesWritten;
    public ulong Requests;
    public ulong Failures;
}
