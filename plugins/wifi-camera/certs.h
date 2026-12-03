#pragma once
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <ncrypt.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace certs {

constexpr wchar_t kCaSubject[] = L"Lenscord Local CA";
constexpr wchar_t kCaKey[] = L"LenscordLocalCA";
constexpr wchar_t kLeafSubject[] = L"Lenscord WLAN-Kamera";
constexpr wchar_t kLeafKey[] = L"LenscordWlanServer";
constexpr wchar_t kOldKey[] = L"LenscordWlanKamera";

inline std::vector<std::array<uint8_t, 4>> LocalIPv4() {
    std::vector<std::array<uint8_t, 4>> out;
    ULONG size = 16384;
    std::vector<uint8_t> buf(size);
    auto* list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_MULTICAST, nullptr, list, &size);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        list = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        r = GetAdaptersAddresses(AF_INET, GAA_FLAG_SKIP_DNS_SERVER | GAA_FLAG_SKIP_MULTICAST, nullptr, list, &size);
    }
    if (r != NO_ERROR) return out;
    for (auto* a = list; a; a = a->Next) {
        if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            const auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
            std::array<uint8_t, 4> ip;
            std::memcpy(ip.data(), &sin->sin_addr, 4);
            if (ip[0] == 169 && ip[1] == 254) continue;
            if (std::find(out.begin(), out.end(), ip) == out.end()) out.push_back(ip);
        }
    }
    return out;
}

struct Encoded {
    BYTE* data = nullptr;
    DWORD size = 0;
    ~Encoded() {
        if (data) LocalFree(data);
    }
};

inline bool Encode(LPCSTR type, const void* value, Encoded& out) {
    return CryptEncodeObjectEx(X509_ASN_ENCODING, type, value, CRYPT_ENCODE_ALLOC_FLAG, nullptr, &out.data, &out.size) != FALSE;
}

inline NCRYPT_KEY_HANDLE CreateKey(const wchar_t* name) {
    NCRYPT_PROV_HANDLE prov = 0;
    NCRYPT_KEY_HANDLE key = 0;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) return 0;
    if (NCryptCreatePersistedKey(prov, &key, NCRYPT_RSA_ALGORITHM, name, 0, NCRYPT_OVERWRITE_KEY_FLAG) == ERROR_SUCCESS) {
        DWORD bits = 2048;
        NCryptSetProperty(key, NCRYPT_LENGTH_PROPERTY, reinterpret_cast<PBYTE>(&bits), sizeof(bits), 0);
        DWORD usage = NCRYPT_ALLOW_ALL_USAGES;
        NCryptSetProperty(key, NCRYPT_KEY_USAGE_PROPERTY, reinterpret_cast<PBYTE>(&usage), sizeof(usage), 0);
        if (NCryptFinalizeKey(key, 0) != ERROR_SUCCESS) {
            NCryptFreeObject(key);
            key = 0;
        }
    }
    NCryptFreeObject(prov);
    return key;
}

inline void DeleteKey(const wchar_t* name) {
    NCRYPT_PROV_HANDLE prov = 0;
    NCRYPT_KEY_HANDLE key = 0;
    if (NCryptOpenStorageProvider(&prov, MS_KEY_STORAGE_PROVIDER, 0) != ERROR_SUCCESS) return;
    if (NCryptOpenKey(prov, &key, name, 0, 0) == ERROR_SUCCESS) NCryptDeleteKey(key, 0);
    NCryptFreeObject(prov);
}

inline std::vector<BYTE> PublicKeyInfo(NCRYPT_KEY_HANDLE key) {
    DWORD size = 0;
    CryptExportPublicKeyInfoEx(key, 0, X509_ASN_ENCODING, nullptr, 0, nullptr, nullptr, &size);
    std::vector<BYTE> buf(size);
    if (!CryptExportPublicKeyInfoEx(key, 0, X509_ASN_ENCODING, nullptr, 0, nullptr, reinterpret_cast<CERT_PUBLIC_KEY_INFO*>(buf.data()), &size))
        buf.clear();
    return buf;
}

inline std::vector<BYTE> KeyId(const CERT_PUBLIC_KEY_INFO* info) {
    std::vector<BYTE> id(20);
    DWORD len = static_cast<DWORD>(id.size());
    CryptHashPublicKeyInfo(0, CALG_SHA1, 0, X509_ASN_ENCODING, const_cast<CERT_PUBLIC_KEY_INFO*>(info), id.data(), &len);
    id.resize(len);
    return id;
}

inline std::vector<BYTE> NameBlob(const wchar_t* cn) {
    std::wstring x500 = std::wstring(L"CN=\"") + cn + L"\"";
    DWORD size = 0;
    CertStrToNameW(X509_ASN_ENCODING, x500.c_str(), CERT_X500_NAME_STR, nullptr, nullptr, &size, nullptr);
    std::vector<BYTE> buf(size);
    CertStrToNameW(X509_ASN_ENCODING, x500.c_str(), CERT_X500_NAME_STR, nullptr, buf.data(), &size, nullptr);
    return buf;
}

inline FILETIME Now(int daysOffset) {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER v{ft.dwLowDateTime, ft.dwHighDateTime};
    v.QuadPart += static_cast<long long>(daysOffset) * 24 * 3600 * 10000000LL;
    return {v.LowPart, v.HighPart};
}

inline bool HasKey(PCCERT_CONTEXT c) {
    DWORD size = 0;
    return CertGetCertificateContextProperty(c, CERT_KEY_PROV_INFO_PROP_ID, nullptr, &size) != FALSE;
}

inline PCCERT_CONTEXT FindValid(HCERTSTORE store, const wchar_t* subject) {
    PCCERT_CONTEXT best = nullptr, c = nullptr;
    const FILETIME now = Now(0);
    while ((c = CertFindCertificateInStore(store, X509_ASN_ENCODING, 0, CERT_FIND_SUBJECT_STR_W, subject, c))) {
        if (!HasKey(c) || CompareFileTime(&now, &c->pCertInfo->NotAfter) >= 0) continue;
        if (!best || CompareFileTime(&c->pCertInfo->NotAfter, &best->pCertInfo->NotAfter) > 0) {
            if (best) CertFreeCertificateContext(best);
            best = CertDuplicateCertificateContext(c);
        }
    }
    return best;
}

inline void DeleteAll(HCERTSTORE store, const wchar_t* subject) {
    std::vector<PCCERT_CONTEXT> found;
    PCCERT_CONTEXT c = nullptr;
    while ((c = CertFindCertificateInStore(store, X509_ASN_ENCODING, 0, CERT_FIND_SUBJECT_STR_W, subject, c)))
        found.push_back(CertDuplicateCertificateContext(c));
    for (PCCERT_CONTEXT f : found) CertDeleteCertificateFromStore(f);
}

inline PCCERT_CONTEXT CreateCa(HCERTSTORE store) {
    NCRYPT_KEY_HANDLE key = CreateKey(kCaKey);
    if (!key) return nullptr;
    const std::vector<BYTE> pki = PublicKeyInfo(key);
    const std::vector<BYTE> keyId = pki.empty() ? std::vector<BYTE>() : KeyId(reinterpret_cast<const CERT_PUBLIC_KEY_INFO*>(pki.data()));

    CERT_BASIC_CONSTRAINTS2_INFO bc{TRUE, TRUE, 0};
    BYTE usageBits = CERT_KEY_CERT_SIGN_KEY_USAGE | CERT_CRL_SIGN_KEY_USAGE;
    CRYPT_BIT_BLOB usage{1, &usageBits, 1};

    BYTE nets[4][8] = {{10, 0, 0, 0, 255, 0, 0, 0}, {172, 16, 0, 0, 255, 240, 0, 0}, {192, 168, 0, 0, 255, 255, 0, 0}, {127, 0, 0, 0, 255, 0, 0, 0}};
    CERT_GENERAL_SUBTREE permitted[5]{};
    for (int i = 0; i < 4; ++i) {
        permitted[i].Base.dwAltNameChoice = CERT_ALT_NAME_IP_ADDRESS;
        permitted[i].Base.IPAddress = {8, nets[i]};
    }
    permitted[4].Base.dwAltNameChoice = CERT_ALT_NAME_DNS_NAME;
    permitted[4].Base.pwszDNSName = const_cast<LPWSTR>(L"lenscord.invalid");
    CERT_NAME_CONSTRAINTS_INFO nc{5, permitted, 0, nullptr};
    CRYPT_DATA_BLOB ski{static_cast<DWORD>(keyId.size()), const_cast<BYTE*>(keyId.data())};

    Encoded bcEnc, usageEnc, ncEnc, skiEnc;
    if (!Encode(X509_BASIC_CONSTRAINTS2, &bc, bcEnc) || !Encode(X509_KEY_USAGE, &usage, usageEnc) ||
        !Encode(X509_NAME_CONSTRAINTS, &nc, ncEnc) || !Encode(X509_OCTET_STRING, &ski, skiEnc)) {
        NCryptFreeObject(key);
        return nullptr;
    }
    CERT_EXTENSION ext[4] = {{const_cast<LPSTR>(szOID_BASIC_CONSTRAINTS2), TRUE, {bcEnc.size, bcEnc.data}},
                             {const_cast<LPSTR>(szOID_KEY_USAGE), TRUE, {usageEnc.size, usageEnc.data}},
                             {const_cast<LPSTR>(szOID_NAME_CONSTRAINTS), TRUE, {ncEnc.size, ncEnc.data}},
                             {const_cast<LPSTR>(szOID_SUBJECT_KEY_IDENTIFIER), FALSE, {skiEnc.size, skiEnc.data}}};
    CERT_EXTENSIONS exts{4, ext};

    std::vector<BYTE> name = NameBlob(kCaSubject);
    CERT_NAME_BLOB subject{static_cast<DWORD>(name.size()), name.data()};
    CRYPT_KEY_PROV_INFO kpi{};
    kpi.pwszContainerName = const_cast<LPWSTR>(kCaKey);
    kpi.pwszProvName = const_cast<LPWSTR>(MS_KEY_STORAGE_PROVIDER);
    CRYPT_ALGORITHM_IDENTIFIER alg{const_cast<LPSTR>(szOID_RSA_SHA256RSA), {0, nullptr}};
    SYSTEMTIME start, end;
    FILETIME fs = Now(-1), fe = Now(3650);
    FileTimeToSystemTime(&fs, &start);
    FileTimeToSystemTime(&fe, &end);
    PCCERT_CONTEXT created = CertCreateSelfSignCertificate(key, &subject, 0, &kpi, &alg, &start, &end, &exts);
    NCryptFreeObject(key);
    if (!created) return nullptr;
    PCCERT_CONTEXT stored = nullptr;
    CertAddCertificateContextToStore(store, created, CERT_STORE_ADD_REPLACE_EXISTING, &stored);
    CertFreeCertificateContext(created);
    return stored;
}

inline bool LeafCovers(PCCERT_CONTEXT leaf, PCCERT_CONTEXT ca, const std::vector<std::array<uint8_t, 4>>& ips) {
    if (!CertCompareCertificateName(X509_ASN_ENCODING, &leaf->pCertInfo->Issuer, &ca->pCertInfo->Subject)) return false;
    const FILETIME soon = Now(14);
    if (CompareFileTime(&soon, &leaf->pCertInfo->NotAfter) >= 0) return false;
    PCERT_EXTENSION ext = CertFindExtension(szOID_SUBJECT_ALT_NAME2, leaf->pCertInfo->cExtension, leaf->pCertInfo->rgExtension);
    if (!ext) return false;
    CERT_ALT_NAME_INFO* info = nullptr;
    DWORD size = 0;
    if (!CryptDecodeObjectEx(X509_ASN_ENCODING, X509_ALTERNATE_NAME, ext->Value.pbData, ext->Value.cbData, CRYPT_DECODE_ALLOC_FLAG,
                             nullptr, &info, &size))
        return false;
    bool all = true;
    for (const auto& ip : ips) {
        bool found = false;
        for (DWORD i = 0; i < info->cAltEntry; ++i) {
            const auto& e = info->rgAltEntry[i];
            if (e.dwAltNameChoice == CERT_ALT_NAME_IP_ADDRESS && e.IPAddress.cbData == 4 && std::memcmp(e.IPAddress.pbData, ip.data(), 4) == 0)
                found = true;
        }
        all = all && found;
    }
    LocalFree(info);
    return all;
}

inline PCCERT_CONTEXT CreateLeaf(HCERTSTORE store, PCCERT_CONTEXT ca, const std::vector<std::array<uint8_t, 4>>& ips) {
    HCRYPTPROV_OR_NCRYPT_KEY_HANDLE caKey = 0;
    DWORD keySpec = 0;
    BOOL mustFree = FALSE;
    if (!CryptAcquireCertificatePrivateKey(ca, CRYPT_ACQUIRE_ONLY_NCRYPT_KEY_FLAG, nullptr, &caKey, &keySpec, &mustFree)) return nullptr;
    NCRYPT_KEY_HANDLE key = CreateKey(kLeafKey);
    if (!key) {
        if (mustFree) NCryptFreeObject(caKey);
        return nullptr;
    }
    std::vector<BYTE> pki = PublicKeyInfo(key);
    NCryptFreeObject(key);
    if (pki.empty()) {
        if (mustFree) NCryptFreeObject(caKey);
        return nullptr;
    }
    auto* pkInfo = reinterpret_cast<CERT_PUBLIC_KEY_INFO*>(pki.data());
    const std::vector<BYTE> leafId = KeyId(pkInfo);
    const std::vector<BYTE> caId = KeyId(&ca->pCertInfo->SubjectPublicKeyInfo);

    std::vector<std::array<uint8_t, 4>> all = ips;
    const std::array<uint8_t, 4> loopback{127, 0, 0, 1};
    if (std::find(all.begin(), all.end(), loopback) == all.end()) all.push_back(loopback);
    std::vector<CERT_ALT_NAME_ENTRY> names(all.size());
    for (size_t i = 0; i < all.size(); ++i) {
        names[i].dwAltNameChoice = CERT_ALT_NAME_IP_ADDRESS;
        names[i].IPAddress = {4, all[i].data()};
    }
    CERT_ALT_NAME_INFO san{static_cast<DWORD>(names.size()), names.data()};
    LPSTR serverAuth = const_cast<LPSTR>(szOID_PKIX_KP_SERVER_AUTH);
    CERT_ENHKEY_USAGE eku{1, &serverAuth};
    BYTE usageBits = CERT_DIGITAL_SIGNATURE_KEY_USAGE | CERT_KEY_ENCIPHERMENT_KEY_USAGE;
    CRYPT_BIT_BLOB usage{1, &usageBits, 5};
    CERT_BASIC_CONSTRAINTS2_INFO bc{FALSE, FALSE, 0};
    CRYPT_DATA_BLOB ski{static_cast<DWORD>(leafId.size()), const_cast<BYTE*>(leafId.data())};
    CERT_AUTHORITY_KEY_ID2_INFO aki{};
    aki.KeyId = {static_cast<DWORD>(caId.size()), const_cast<BYTE*>(caId.data())};

    Encoded sanEnc, ekuEnc, usageEnc, bcEnc, skiEnc, akiEnc;
    bool ok = Encode(X509_ALTERNATE_NAME, &san, sanEnc) && Encode(X509_ENHANCED_KEY_USAGE, &eku, ekuEnc) &&
              Encode(X509_KEY_USAGE, &usage, usageEnc) && Encode(X509_BASIC_CONSTRAINTS2, &bc, bcEnc) &&
              Encode(X509_OCTET_STRING, &ski, skiEnc) && Encode(X509_AUTHORITY_KEY_ID2, &aki, akiEnc);
    PCCERT_CONTEXT stored = nullptr;
    if (ok) {
        CERT_EXTENSION ext[6] = {{const_cast<LPSTR>(szOID_SUBJECT_ALT_NAME2), FALSE, {sanEnc.size, sanEnc.data}},
                                 {const_cast<LPSTR>(szOID_ENHANCED_KEY_USAGE), FALSE, {ekuEnc.size, ekuEnc.data}},
                                 {const_cast<LPSTR>(szOID_KEY_USAGE), TRUE, {usageEnc.size, usageEnc.data}},
                                 {const_cast<LPSTR>(szOID_BASIC_CONSTRAINTS2), TRUE, {bcEnc.size, bcEnc.data}},
                                 {const_cast<LPSTR>(szOID_SUBJECT_KEY_IDENTIFIER), FALSE, {skiEnc.size, skiEnc.data}},
                                 {const_cast<LPSTR>(szOID_AUTHORITY_KEY_IDENTIFIER2), FALSE, {akiEnc.size, akiEnc.data}}};
        BYTE serial[16];
        BCryptGenRandom(nullptr, serial, sizeof(serial), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
        serial[15] &= 0x7F;
        std::vector<BYTE> subjectName = NameBlob(kLeafSubject);
        CERT_INFO info{};
        info.dwVersion = CERT_V3;
        info.SerialNumber = {sizeof(serial), serial};
        info.SignatureAlgorithm.pszObjId = const_cast<LPSTR>(szOID_RSA_SHA256RSA);
        info.Issuer = ca->pCertInfo->Subject;
        info.NotBefore = Now(-1);
        info.NotAfter = Now(790);
        info.Subject = {static_cast<DWORD>(subjectName.size()), subjectName.data()};
        info.SubjectPublicKeyInfo = *pkInfo;
        info.cExtension = 6;
        info.rgExtension = ext;
        CRYPT_ALGORITHM_IDENTIFIER alg{const_cast<LPSTR>(szOID_RSA_SHA256RSA), {0, nullptr}};
        DWORD size = 0;
        CryptSignAndEncodeCertificate(caKey, keySpec, X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info, &alg, nullptr, nullptr, &size);
        std::vector<BYTE> der(size);
        if (size && CryptSignAndEncodeCertificate(caKey, keySpec, X509_ASN_ENCODING, X509_CERT_TO_BE_SIGNED, &info, &alg, nullptr, der.data(), &size)) {
            PCCERT_CONTEXT leaf = CertCreateCertificateContext(X509_ASN_ENCODING, der.data(), size);
            if (leaf) {
                CRYPT_KEY_PROV_INFO kpi{};
                kpi.pwszContainerName = const_cast<LPWSTR>(kLeafKey);
                kpi.pwszProvName = const_cast<LPWSTR>(MS_KEY_STORAGE_PROVIDER);
                CertSetCertificateContextProperty(leaf, CERT_KEY_PROV_INFO_PROP_ID, 0, &kpi);
                DeleteAll(store, kLeafSubject);
                CertAddCertificateContextToStore(store, leaf, CERT_STORE_ADD_REPLACE_EXISTING, &stored);
                CertFreeCertificateContext(leaf);
            }
        }
    }
    if (mustFree) NCryptFreeObject(caKey);
    return stored;
}

struct Bundle {
    PCCERT_CONTEXT ca = nullptr;
    PCCERT_CONTEXT leaf = nullptr;
    std::string error;
    void Release() {
        if (leaf) CertFreeCertificateContext(leaf);
        if (ca) CertFreeCertificateContext(ca);
        leaf = ca = nullptr;
    }
};

inline Bundle Ensure(const std::vector<std::array<uint8_t, 4>>& ips) {
    Bundle b;
    HCERTSTORE store = CertOpenStore(CERT_STORE_PROV_SYSTEM_W, 0, 0, CERT_SYSTEM_STORE_CURRENT_USER, L"MY");
    if (!store) {
        b.error = "Zertifikatspeicher nicht verfügbar";
        return b;
    }
    b.ca = FindValid(store, kCaSubject);
    if (!b.ca) {
        DeleteAll(store, kCaSubject);
        b.ca = CreateCa(store);
    }
    if (b.ca) {
        b.leaf = FindValid(store, kLeafSubject);
        if (!b.leaf || !LeafCovers(b.leaf, b.ca, ips)) {
            if (b.leaf) CertFreeCertificateContext(b.leaf);
            b.leaf = CreateLeaf(store, b.ca, ips);
            DeleteKey(kOldKey);
        }
    }
    if (!b.ca || !b.leaf) {
        b.error = "Zertifikat konnte nicht erstellt werden";
        b.Release();
    }
    CertCloseStore(store, 0);
    return b;
}

}
