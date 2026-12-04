// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Reflection;
using System.Runtime.InteropServices;
using Fbmdr.Interop;

namespace Fbmdr;

public class FbmdrException : Exception
{
    public Status Status { get; }

    public FbmdrException(Status status, string message) : base($"{message} ({status})") => Status = status;
}

public readonly record struct ReporterResult(string Name, ReporterStats Stats);

public sealed record ReportStats(
    ulong BytesIn, ulong RecordsIn, ulong RowsOut, ulong RowsRejected, ulong Batches,
    TimeSpan Elapsed, ulong PeakMemory, IReadOnlyList<ReporterResult> Reporters);

/// <summary>
/// A report configuration loaded into the native core (libfbmdr).
/// Set FBMDR_LIBRARY to a full path to load the core from a custom location.
/// </summary>
public sealed unsafe class FbmdrContext : IDisposable
{
    private nint _ctx;

    static FbmdrContext()
    {
        NativeLibrary.SetDllImportResolver(typeof(FbmdrContext).Assembly, Resolve);
    }

    // FBMDR_LIBRARY, then runtimes/<rid>/native/ next to the program (where hosts copy the library),
    // then .NET's default probing (app directory, system paths).
    private static nint Resolve(string name, Assembly asm, DllImportSearchPath? path)
    {
        if (name != NativeMethods.Lib) return 0;
        string? custom = Environment.GetEnvironmentVariable("FBMDR_LIBRARY");
        if (!string.IsNullOrEmpty(custom) && NativeLibrary.TryLoad(custom, out nint h)) return h;
        string bundled = Path.Combine(AppContext.BaseDirectory, "runtimes", RuntimeIdentifier(), "native", LibraryFileName);
        if (File.Exists(bundled) && NativeLibrary.TryLoad(bundled, out h)) return h;
        return 0;
    }

    private static string LibraryFileName =>
        OperatingSystem.IsWindows() ? "fbmdr.dll" : OperatingSystem.IsMacOS() ? "libfbmdr.dylib" : "libfbmdr.so";

    private static string RuntimeIdentifier()
    {
        string os = OperatingSystem.IsWindows() ? "win" : OperatingSystem.IsMacOS() ? "osx" : "linux";
        string arch = RuntimeInformation.ProcessArchitecture switch
        {
            Architecture.X64 => "x64",
            Architecture.Arm64 => "arm64",
            Architecture other => other.ToString().ToLowerInvariant(),
        };
        return $"{os}-{arch}";
    }

    private FbmdrContext(nint ctx) => _ctx = ctx;

    public static string Version => Utf8.ToString(NativeMethods.fbmdr_version()) ?? "";
    public static string Features => Utf8.ToString(NativeMethods.fbmdr_features()) ?? "";
    public static void SetLogLevel(LogLevel level) => NativeMethods.fbmdr_set_log_level(level);

    public static FbmdrContext FromConfig(string json)
    {
        byte[] b = System.Text.Encoding.UTF8.GetBytes(json);
        nint ctx;
        Status st;
        fixed (byte* p = b) st = NativeMethods.fbmdr_ctx_create_from_config(p, (nuint)b.Length, &ctx);
        if (st != Status.Ok) throw new FbmdrException(st, Utf8.ToString(NativeMethods.fbmdr_last_error(0)) ?? "");
        return new FbmdrContext(ctx);
    }

    public static FbmdrContext FromConfigFile(string path)
    {
        byte* p = Utf8.Alloc(path);
        try
        {
            nint ctx;
            Status st = NativeMethods.fbmdr_ctx_create_from_config_file(p, &ctx);
            if (st != Status.Ok) throw new FbmdrException(st, Utf8.ToString(NativeMethods.fbmdr_last_error(0)) ?? "");
            return new FbmdrContext(ctx);
        }
        finally { NativeMemory.Free(p); }
    }

    private nint Handle => _ctx != 0 ? _ctx : throw new ObjectDisposedException(nameof(FbmdrContext));

    private void Check(Status st)
    {
        if (st != Status.Ok) throw new FbmdrException(st, Utf8.ToString(NativeMethods.fbmdr_last_error(_ctx)) ?? "");
    }

    /// <summary>
    /// Uses this license instead of the one found at creation: the token text, else the file at <paramref name="path"/>.
    /// Both null finds it again (FBMDR_LICENSE, FBMDR_LICENSE_FILE, fbmdr.lic). Returns the license's state; reports
    /// fail with <see cref="Status.LicenseMissing"/>, <see cref="Status.LicenseInvalid"/> or
    /// <see cref="Status.LicenseExpired"/> while it is not usable.
    /// </summary>
    public FbmdrLicenseInfo SetLicense(string? path, string? text = null)
    {
        byte* p = path is null ? null : Utf8.Alloc(path);
        byte* t = text is null ? null : Utf8.Alloc(text);
        try { _ = NativeMethods.fbmdr_ctx_set_license(Handle, p, t); }
        finally
        {
            if (p != null) NativeMemory.Free(p);
            if (t != null) NativeMemory.Free(t);
        }
        return GetLicenseInfo();
    }

    /// <summary>The license state of this context.</summary>
    public FbmdrLicenseInfo GetLicenseInfo()
    {
        NativeLicenseInfo n = default;
        n.Size = (uint)sizeof(NativeLicenseInfo);
        Check(NativeMethods.fbmdr_ctx_license_info(Handle, &n));
        return FbmdrLicenseInfo.From(&n);
    }

    /// <summary>Verifies an fbmdr license token offline with fbmdr's built-in keys.</summary>
    public static FbmdrLicenseInfo VerifyLicense(string? token)
    {
        NativeLicenseInfo n = default;
        n.Size = (uint)sizeof(NativeLicenseInfo);
        byte* t = token is null ? null : Utf8.Alloc(token);
        try
        {
            Status st = NativeMethods.fbmdr_verify_license(t, &n);
            if (st != Status.Ok) throw new FbmdrException(st, "fbmdr_verify_license failed");
        }
        finally
        {
            if (t != null) NativeMemory.Free(t);
        }
        return FbmdrLicenseInfo.From(&n);
    }

    /// <summary>Register a reporter vtable (see ReporterExport.CreateVtable).</summary>
    public void RegisterReporter(nint vtable) => Check(NativeMethods.fbmdr_register_reporter(Handle, (ReporterVtable*)vtable));

    public void RegisterReporter<T>(string name) where T : Reporter, new() =>
        RegisterReporter(ReporterExport.CreateVtable<T>(name));

    public void LoadPlugin(string path)
    {
        byte* p = Utf8.Alloc(path);
        try { Check(NativeMethods.fbmdr_load_plugin(Handle, p)); }
        finally { NativeMemory.Free(p); }
    }

    public IReadOnlyList<string> ReporterTypes
    {
        get
        {
            var list = new List<string>();
            nuint n = NativeMethods.fbmdr_reporter_count(Handle);
            for (nuint i = 0; i < n; ++i) list.Add(Utf8.ToString(NativeMethods.fbmdr_reporter_name(_ctx, i)) ?? "");
            return list;
        }
    }

    public ReportStats ReportFile(string path)
    {
        byte* p = Utf8.Alloc(path);
        try
        {
            NativeStats s;
            Check(NativeMethods.fbmdr_report_file(Handle, p, &s));
            return Convert(&s);
        }
        finally { NativeMemory.Free(p); }
    }

    public ReportStats ReportBuffer(ReadOnlySpan<byte> data)
    {
        NativeStats s;
        fixed (byte* p = data) Check(NativeMethods.fbmdr_report_buffer(Handle, p, (nuint)data.Length, &s));
        return Convert(&s);
    }

    /// <summary>Stream input of any size, in pieces of any size.</summary>
    public ReportStats ReportStream(Stream input, int bufferSize = 1 << 20)
    {
        nint stream;
        Check(NativeMethods.fbmdr_stream_open(Handle, &stream));
        var buf = new byte[bufferSize];
        int n;
        while ((n = input.Read(buf, 0, buf.Length)) > 0)
        {
            Status st;
            fixed (byte* p = buf) st = NativeMethods.fbmdr_stream_feed(stream, p, (nuint)n);
            if (st != Status.Ok) break;
        }
        NativeStats s;
        Check(NativeMethods.fbmdr_stream_close(stream, &s));
        return Convert(&s);
    }

    /// <summary>Stop a running report (thread-safe).</summary>
    public void Cancel() => NativeMethods.fbmdr_cancel(Handle);

    private static ReportStats Convert(NativeStats* s)
    {
        var reps = new List<ReporterResult>();
        for (int i = 0; i < (int)s->NumReporters; ++i)
        {
            byte* r = s->Reporters + i * 80;
            string name = Marshal.PtrToStringUTF8((nint)r) ?? "";
            reps.Add(new ReporterResult(name, *(ReporterStats*)(r + 48)));
        }
        return new ReportStats(s->BytesIn, s->RecordsIn, s->RowsOut, s->RowsRejected, s->Batches,
            TimeSpan.FromTicks((long)(s->ElapsedNs / 100)), s->PeakMemory, reps);
    }

    public void Dispose()
    {
        if (_ctx != 0) NativeMethods.fbmdr_ctx_free(_ctx);
        _ctx = 0;
    }
}
