#include "protected_path.h"

#include <aclapi.h>
#include <sddl.h>
#include <shlobj.h>

#include <string>

namespace memory_cleanup {
namespace {

enum class PathCheckKind {
    Executable,
    ImmediateParentDir,
    AncestorDir,
    VolumeRootDir,
};

// Strictly privileged identities only (excludes WinCreatorOwnerRightsSid, which delegates to the object owner).
bool IsPrivilegedSid(PSID sid) {
    if (!sid || !IsValidSid(sid)) return false;
    if (IsWellKnownSid(sid, WinLocalSystemSid) ||
        IsWellKnownSid(sid, WinBuiltinAdministratorsSid)) {
        return true;
    }
    // NT SERVICE\TrustedInstaller
    PSID tiSid = nullptr;
    bool isTi = false;
    if (ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &tiSid) && tiSid) {
        isTi = EqualSid(sid, tiSid) != FALSE;
        LocalFree(tiSid);
    }
    return isTi;
}

bool CheckPathSecurity(const wchar_t* path, PathCheckKind kind) {
    if (!path || !*path) return false;

    const DWORD attrs = GetFileAttributesW(path);
    if (attrs == INVALID_FILE_ATTRIBUTES) return false;
    const bool isDirectory = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (isDirectory != (kind != PathCheckKind::Executable)) return false;
    if (kind != PathCheckKind::VolumeRootDir && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return false;

    PSID ownerSid = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    const DWORD res = GetNamedSecurityInfoW(
        path,
        SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION,
        &ownerSid,
        nullptr,
        &dacl,
        nullptr,
        &sd);
    if (res != ERROR_SUCCESS || !sd) return false;

    // Both the object owner and the DACL must be present and restricted to privileged trustees.
    if (!ownerSid || !IsPrivilegedSid(ownerSid) || !dacl) {
        LocalFree(sd);
        return false;
    }

    DWORD forbiddenMask = 0;
    switch (kind) {
        case PathCheckKind::Executable:
            forbiddenMask = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                            DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
            break;
        case PathCheckKind::ImmediateParentDir:
            forbiddenMask = FILE_ADD_FILE | FILE_ADD_SUBDIRECTORY | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                            FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
            break;
        case PathCheckKind::AncestorDir:
            // Renaming/replacing an ancestor requires DELETE on it or FILE_DELETE_CHILD on its parent.
            forbiddenMask = FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_ALL;
            break;
        case PathCheckKind::VolumeRootDir:
            // A volume root cannot be deleted or renamed; only child replacement and ACL takeover matter.
            forbiddenMask = FILE_DELETE_CHILD | WRITE_DAC | WRITE_OWNER | GENERIC_ALL;
            break;
    }

    ACL_SIZE_INFORMATION aclInfo{};
    if (!GetAclInformation(dacl, &aclInfo, sizeof(aclInfo), AclSizeInformation)) {
        LocalFree(sd);
        return false;
    }

    bool safe = true;
    for (DWORD i = 0; i < aclInfo.AceCount; ++i) {
        void* acePtr = nullptr;
        if (!GetAce(dacl, i, &acePtr) || !acePtr) {
            safe = false;
            break;
        }
        const auto* header = static_cast<const ACE_HEADER*>(acePtr);
        if (header->AceFlags & INHERIT_ONLY_ACE) continue;
        if (header->AceType == ACCESS_DENIED_ACE_TYPE ||
            header->AceType == ACCESS_DENIED_OBJECT_ACE_TYPE ||
            header->AceType == ACCESS_DENIED_CALLBACK_ACE_TYPE ||
            header->AceType == ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE) continue;
        // Evaluate ordinary allow entries and fail closed for permission entries we cannot interpret.
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
            safe = false;
            break;
        }

        const auto* allowed = static_cast<const ACCESS_ALLOWED_ACE*>(acePtr);
        DWORD mask = allowed->Mask;
        GENERIC_MAPPING mapping{
            FILE_GENERIC_READ,
            FILE_GENERIC_WRITE,
            FILE_GENERIC_EXECUTE,
            FILE_ALL_ACCESS | FILE_DELETE_CHILD
        };
        MapGenericMask(&mask, &mapping);

        if ((mask & forbiddenMask) != 0) {
            PSID sid = const_cast<PSID>(reinterpret_cast<const void*>(&allowed->SidStart));
            if (!IsPrivilegedSid(sid)) {
                safe = false;
                break;
            }
        }
    }

    LocalFree(sd);
    return safe;
}

bool CheckProgramFilesAncestors(std::wstring directory) {
    if (directory.size() < 4 || directory[1] != L':' || directory[2] != L'\\') return false;
    if (!CheckPathSecurity(directory.c_str(), PathCheckKind::ImmediateParentDir)) return false;
    for (;;) {
        const size_t separator = directory.find_last_of(L'\\');
        if (separator == 2) {
            directory.resize(3);
            return CheckPathSecurity(directory.c_str(), PathCheckKind::VolumeRootDir);
        }
        directory.resize(separator);
        if (!CheckPathSecurity(directory.c_str(), PathCheckKind::AncestorDir)) return false;
    }
}

bool ExistsOrMissing(const std::wstring& path, bool& exists) {
    exists = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (exists) return true;
    const DWORD error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

}  // namespace

bool IsServiceInstallPathProtected(bool requireBinary) {
    wchar_t path[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PROGRAM_FILES, nullptr, SHGFP_TYPE_CURRENT, path))) return false;
    const std::wstring programFiles(path);
    if (!CheckProgramFilesAncestors(programFiles)) return false;

    // Match the fixed destination in WirelessBattery.iss. Nothing here comes from the client.
    const std::wstring directory = programFiles + L"\\Wireless Battery Cleanup Service";
    bool exists = false;
    if (!ExistsOrMissing(directory, exists)) return false;
    if (!exists) return !requireBinary;
    if (!CheckPathSecurity(directory.c_str(), PathCheckKind::ImmediateParentDir)) return false;

    const std::wstring binary = directory + L"\\WirelessBatteryCleanup.exe";
    if (!ExistsOrMissing(binary, exists)) return false;
    if (!exists) return !requireBinary;
    return CheckPathSecurity(binary.c_str(), PathCheckKind::Executable);
}

}  // namespace memory_cleanup
