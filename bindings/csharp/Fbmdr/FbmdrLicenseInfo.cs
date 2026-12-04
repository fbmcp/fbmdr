// Copyright (c) 2026 Ioannis Brant-Ioannidis
// SPDX-License-Identifier: MIT

using Fbmdr.Interop;

namespace Fbmdr;

/// <summary>License validation state reported by fbmdr (matches C FBMDR_LICENSE_STATE_*).</summary>
public enum FbmdrLicenseState
{
    Valid = 0,
    ExpiringSoon = 1,
    GracePeriod = 2,
    Missing = 3,
    InvalidFormat = 4,
    UnknownKey = 5,
    InvalidSignature = 6,
    WrongProduct = 7,
    UnsupportedVersion = 8,
    Revoked = 9,
    ClockSkew = 10,
    NotYetValid = 11,
    Expired = 12,
}

/// <summary>License status details returned by fbmdr.</summary>
public sealed record FbmdrLicenseInfo(
    FbmdrLicenseState State,
    bool Usable,
    bool InGrace,
    bool ExpiringSoon,
    int Status,
    int MaxMajor,
    long ExpiresAt,
    long GraceEndsAt,
    string Customer,
    string LicenseId)
{
    internal static unsafe FbmdrLicenseInfo From(NativeLicenseInfo* n) => new(
        (FbmdrLicenseState)n->State,
        n->Usable != 0,
        n->InGrace != 0,
        n->ExpiringSoon != 0,
        n->Status,
        n->MaxMajor,
        n->ExpiresAt,
        n->GraceEndsAt,
        Read(n->Customer, 128),
        Read(n->LicenseId, 64));

    private static unsafe string Read(byte* p, int cap)
    {
        int len = 0;
        while (len < cap && p[len] != 0) len++;
        return System.Text.Encoding.UTF8.GetString(p, len);
    }
}
