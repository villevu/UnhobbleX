// Compare the entire on-disk x86 runtime before touching any hook site.
// Keep the independent in-memory signature checks in each adapter.
#pragma once
#include <windows.h>
#include <wincrypt.h>
#include "runtime_283.h"

static int runtime_matches_path(const wchar_t* path, DWORD bytes, const char* sha)
{
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    LARGE_INTEGER size;
    BYTE block[8192], digest[32];
    DWORD got, total = 0, len = sizeof digest;
    int match = 0;
    if (!GetFileSizeEx(f, &size) || size.QuadPart != bytes ||
        !CryptAcquireContextW(&provider, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) ||
        !CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash)) goto done;
    while (total < bytes) {
        if (!ReadFile(f, block, sizeof block, &got, NULL) || !got ||
            !CryptHashData(hash, block, got, 0)) goto done;
        total += got;
    }
    if (!CryptGetHashParam(hash, HP_HASHVAL, digest, &len, 0) || len != sizeof digest) goto done;
    for (unsigned i = 0; i < len; ++i) {
        static const char hex[] = "0123456789abcdef";
        if (sha[2*i] != hex[digest[i] >> 4] || sha[2*i+1] != hex[digest[i] & 15]) goto done;
    }
    match = 1;
done:
    if (hash) CryptDestroyHash(hash);
    if (provider) CryptReleaseContext(provider, 0);
    CloseHandle(f);
    return match;
}

static int runtime_matches_module(HMODULE module, DWORD bytes, const char* sha)
{
    wchar_t path[1024];
    DWORD n = GetModuleFileNameW(module, path, _countof(path));
    return n && n < _countof(path) && runtime_matches_path(path, bytes, sha);
}
