// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using Fbmdr.Interop;

namespace Fbmdr;

/// <summary>
/// Turns C# Reporter classes into fbmdr reporter vtables (the C ABI).
///
/// Runtime registration (host app):
///   ctx.RegisterReporter(ReporterExport.CreateVtable&lt;MyReporter&gt;("my_reporter"));
///
/// NativeAOT plugin (a native .dylib/.so/.dll loaded by any fbmdr host):
///   [UnmanagedCallersOnly(EntryPoint = "fbmdr_plugin_init")]
///   public static unsafe Status Init(nint host, nint* list, nuint* count) =>
///       ReporterExport.PluginInit(host, list, count, ReporterExport.CreateVtable&lt;MyReporter&gt;("my_reporter"));
/// </summary>
public static unsafe class ReporterExport
{
    private static readonly object Lock = new();
    private static readonly List<nint> Keep = new(); // vtables live for the process lifetime

    public static nint CreateVtable<T>(string name, ReporterCaps caps = ReporterCaps.None) where T : Reporter, new() =>
        CreateVtable(name, static () => new T(), caps);

    /// <summary>Allocate a native vtable whose functions create reporters with factory.</summary>
    public static nint CreateVtable(string name, Func<Reporter> factory, ReporterCaps caps = ReporterCaps.None)
    {
        var vt = (ReporterVtable*)NativeMemory.AllocZeroed((nuint)sizeof(ReporterVtable));
        vt->AbiVersion = NativeMethods.AbiVersion;
        vt->StructSize = (uint)sizeof(ReporterVtable);
        vt->Name = Utf8.Alloc(name);
        vt->Caps = caps;
        vt->UserData = (void*)GCHandle.ToIntPtr(GCHandle.Alloc(factory));
        vt->Create = &Create;
        vt->WriteBatch = &WriteBatch;
        vt->Flush = &Flush;
        vt->Close = &Close;
        vt->Destroy = &Destroy;
        lock (Lock) Keep.Add((nint)vt);
        return (nint)vt;
    }

    /// <summary>Implements fbmdr_plugin_init for a NativeAOT plugin.</summary>
    public static Status PluginInit(nint host, nint* list, nuint* count, params nint[] vtables)
    {
        try
        {
            var h = (HostApi*)host;
            if (h == null || h->AbiVersion != NativeMethods.AbiVersion) return Status.Abi;
            var arr = (nint*)NativeMemory.Alloc((nuint)(vtables.Length * sizeof(nint)));
            for (int i = 0; i < vtables.Length; ++i) arr[i] = vtables[i];
            *list = (nint)arr;
            *count = (nuint)vtables.Length;
            return Status.Ok;
        }
        catch
        {
            return Status.Internal;
        }
    }

    private static Reporter Get(void* state) => (Reporter)GCHandle.FromIntPtr((nint)state).Target!;

    private static Status Fail(ReporterContext? ctx, Exception e, HostApi* host = null, void* hostCtx = null)
    {
        Status st = e is ReporterException re ? re.Status : Status.Reporter;
        string msg = $"{e.GetType().Name}: {e.Message}";
        try
        {
            if (ctx != null) ctx.SetError(msg);
            else if (host != null)
            {
                byte* m = Utf8.Alloc(msg);
                host->SetError(hostCtx, m);
                NativeMemory.Free(m);
            }
        }
        catch
        {
            // never let anything escape to native code
        }
        return st;
    }

    [UnmanagedCallersOnly]
    private static Status Create(ReporterInit* init, void** state)
    {
        *state = null;
        try
        {
            var factory = (Func<Reporter>)GCHandle.FromIntPtr((nint)init->UserData).Target!;
            Reporter r = factory();
            var ctx = new ReporterContext(init);
            r.Attach(ctx);
            try
            {
                r.Open();
            }
            catch (Exception e)
            {
                return Fail(ctx, e);
            }
            *state = (void*)GCHandle.ToIntPtr(GCHandle.Alloc(r));
            return Status.Ok;
        }
        catch (Exception e)
        {
            return Fail(null, e, init->Host, init->HostCtx);
        }
    }

    [UnmanagedCallersOnly]
    private static Status WriteBatch(void* state, FbmdrBatch* batch)
    {
        Reporter? r = null;
        try
        {
            r = Get(state);
            r.Write(new BatchView(batch));
            return Status.Ok;
        }
        catch (Exception e)
        {
            return Fail(r?.AttachedContext, e);
        }
    }

    [UnmanagedCallersOnly]
    private static Status Flush(void* state)
    {
        Reporter? r = null;
        try
        {
            r = Get(state);
            r.Flush();
            return Status.Ok;
        }
        catch (Exception e)
        {
            return Fail(r?.AttachedContext, e);
        }
    }

    [UnmanagedCallersOnly]
    private static Status Close(void* state, ReporterStats* stats)
    {
        Reporter? r = null;
        try
        {
            r = Get(state);
            ReporterStats s = *stats;
            r.Close(ref s);
            *stats = s;
            return Status.Ok;
        }
        catch (Exception e)
        {
            return Fail(r?.AttachedContext, e);
        }
    }

    [UnmanagedCallersOnly]
    private static void Destroy(void* state)
    {
        try
        {
            if (state == null) return;
            var h = GCHandle.FromIntPtr((nint)state);
            if (h.Target is IDisposable d) d.Dispose();
            h.Free();
        }
        catch
        {
        }
    }
}
