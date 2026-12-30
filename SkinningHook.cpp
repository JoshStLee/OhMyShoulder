#include "SkinningHook.h"

#include "nvse/GameAPI.h"
#include "nvse/PluginAPI.h"
#include "nvse/SafeWrite.h"
#include "third_party/Detours/detours.h"
#include <d3d9.h>
#include <cctype>
#include <mutex>
#include <string>
#include <vector>

#include <atomic>
#include <cstdint>

extern NVSEInterface* g_nvseInterface;

namespace {
    // FalloutNV 1.4.0.525 addresses, cross-checked against NVGX's GameNi definitions.
    constexpr UInt32 kNiD3DShaderConstantMapVtable = 0x010EF544;
    constexpr UInt32 kSetShaderConstantsSlot = 30;
    constexpr UInt32 kCreateVertexShaderAddress = 0x00BE0FE0;
    using CreateVertexShader = void*(__thiscall*)(void*, char*, char*, char*, char*);
    CreateVertexShader g_originalCreateVertexShader = reinterpret_cast<CreateVertexShader>(kCreateVertexShaderAddress);
    std::mutex g_shaderCaptureMutex;
    std::vector<std::string> g_capturedShaderNames;

    std::string SafeShaderFileName(const char* a_name)
    {
        std::string result = a_name && *a_name ? a_name : "unnamed";
        for (char& ch : result) {
            const auto c = static_cast<unsigned char>(ch);
            if (!std::isalnum(c) && ch != '_' && ch != '-' && ch != '.') ch = '_';
        }
        return result;
    }

    bool GetCaptureDirectory(char* a_path, size_t a_capacity)
    {
        HMODULE module = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(&InstallVertexShaderCaptureHook), &module) ||
            !GetModuleFileNameA(module, a_path, static_cast<DWORD>(a_capacity))) {
            return false;
        }
        char* separator = strrchr(a_path, '\\');
        if (!separator) return false;
        separator[1] = '\0';
        if (strcat_s(a_path, a_capacity, "OhMyShoulder_ShaderDump\\") != 0) return false;
        if (!CreateDirectoryA(a_path, nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
        return true;
    }

    void CaptureOriginalVertexShader(const char* a_name, void* a_shader)
    {
        if (!a_shader) return;
        const std::string shaderName = SafeShaderFileName(a_name);
        {
            std::lock_guard<std::mutex> lock(g_shaderCaptureMutex);
            for (const auto& captured : g_capturedShaderNames) {
                if (_stricmp(captured.c_str(), shaderName.c_str()) == 0) return;
            }
            g_capturedShaderNames.push_back(shaderName);
        }

        // NVGX's NiD3DVertexShader layout stores the live IDirect3DVertexShader9 at +0x34.
        auto* handle = *reinterpret_cast<IDirect3DVertexShader9**>(static_cast<UInt8*>(a_shader) + 0x34);
        if (!handle) {
            _MESSAGE("[OhMyShoulder] vertex shader %s has no D3D9 handle", shaderName.c_str());
            return;
        }

        UINT byteCount = 0;
        HRESULT hr = handle->GetFunction(nullptr, &byteCount);
        if (FAILED(hr) || byteCount < sizeof(DWORD) || byteCount % sizeof(DWORD) != 0) {
            _MESSAGE("[OhMyShoulder] could not read original vertex shader %s: GetFunction size query returned 0x%08X (%u bytes)",
                shaderName.c_str(), static_cast<UInt32>(hr), byteCount);
            return;
        }

        std::vector<DWORD> bytecode(byteCount / sizeof(DWORD));
        hr = handle->GetFunction(bytecode.data(), &byteCount);
        if (FAILED(hr)) {
            _MESSAGE("[OhMyShoulder] could not read original vertex shader %s: GetFunction returned 0x%08X",
                shaderName.c_str(), static_cast<UInt32>(hr));
            return;
        }

        char directory[MAX_PATH]{};
        if (!GetCaptureDirectory(directory, sizeof(directory))) {
            _MESSAGE("[OhMyShoulder] could not create the vertex shader capture directory");
            return;
        }
        char filePath[MAX_PATH]{};
        if (strcpy_s(filePath, directory) != 0 || strcat_s(filePath, shaderName.c_str()) != 0 || strcat_s(filePath, ".bin") != 0) {
            _MESSAGE("[OhMyShoulder] vertex shader capture path was too long for %s", shaderName.c_str());
            return;
        }

        HANDLE file = CreateFileA(filePath, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            _MESSAGE("[OhMyShoulder] could not write vertex shader capture %s (error %lu)", filePath, GetLastError());
            return;
        }
        DWORD written = 0;
        const DWORD expected = static_cast<DWORD>(bytecode.size() * sizeof(DWORD));
        const BOOL writeOk = WriteFile(file, bytecode.data(), expected, &written, nullptr);
        CloseHandle(file);
        if (!writeOk || written != expected) {
            _MESSAGE("[OhMyShoulder] incomplete vertex shader capture %s (%lu/%lu bytes)", filePath, written, expected);
            return;
        }

        const DWORD version = bytecode.front();
        _MESSAGE("[OhMyShoulder] captured original vertex shader %s: vs_%u_%u, %u bytes -> %s",
            shaderName.c_str(), (version >> 8) & 0xFF, version & 0xFF, expected, filePath);
    }

    void* __fastcall CreateVertexShaderHook(void* a_this, void*, char* a_fileName, char* a_arg2, char* a_shaderType, char* a_shaderName)
    {
        void* shader = g_originalCreateVertexShader(a_this, a_fileName, a_arg2, a_shaderType, a_shaderName);
        CaptureOriginalVertexShader(a_shaderName, shader);
        return shader;
    }
    constexpr UInt32 kSkinShaderVtable = 0x010BB980;
    constexpr UInt32 kSetupTransformationsSlot = 24;
    constexpr UInt32 kSetupTransformationsAltSlot = 25;
    constexpr UInt32 kSetupShaderProgramsSlot = 26;
    constexpr UInt32 kSetupTransformationsAddress = kSkinShaderVtable + kSetupTransformationsSlot * sizeof(UInt32);
    constexpr UInt32 kSetupTransformationsAltAddress = kSkinShaderVtable + kSetupTransformationsAltSlot * sizeof(UInt32);
    constexpr UInt32 kSetupShaderProgramsAddress = kSkinShaderVtable + kSetupShaderProgramsSlot * sizeof(UInt32);
    constexpr UInt32 kSetShaderConstantsAddress = kNiD3DShaderConstantMapVtable + kSetShaderConstantsSlot * sizeof(UInt32);

    using SetShaderConstants = UInt32(__thiscall*)(
        void*, void*, void*, const void*, const void*, void*, const void*, const void*, const void*, const void*, UInt32, bool);

    SetShaderConstants g_originalSetShaderConstants{};
    using SetupTransformations = UInt32(__thiscall*)(void*, void*, const void*, const void*, void*, const void*, const void*, const void*, const void*);
    SetupTransformations g_originalSetupTransformations{};
    SetupTransformations g_originalSetupTransformationsAlt{};
    SetupTransformations g_originalSetupShaderPrograms{};
    std::atomic<UInt32> g_loggedTransformCalls[3]{};
    std::atomic<UInt32> g_loggedSkinnedCalls{};

    UInt32 __fastcall SetShaderConstantsHook(
        void* a_this,
        void*,
        void* a_shaderProgram,
        void* a_geometry,
        const void* a_skin,
        const void* a_partition,
        void* a_bufferData,
        const void* a_properties,
        const void* a_effects,
        const void* a_world,
        const void* a_worldBound,
        UInt32 a_pass,
        bool a_global)
    {
        if (a_skin) {
            const auto seen = g_loggedSkinnedCalls.fetch_add(1, std::memory_order_relaxed);
            if (seen < 8) {
                _MESSAGE("[OhMyShoulder] skinned SetShaderConstants #%u: geometry=%08X skin=%08X partition=%08X pass=%u",
                    seen + 1,
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)),
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_skin)),
                    static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_partition)),
                    a_pass);
            }
        }

        return g_originalSetShaderConstants(
            a_this, a_shaderProgram, a_geometry, a_skin, a_partition, a_bufferData,
            a_properties, a_effects, a_world, a_worldBound, a_pass, a_global);
    }

    void LogSetupCall(const char* a_method, UInt32 a_slot, void* a_geometry, const void* a_skin, const void* a_partition)
    {
        const UInt32 counterIndex = a_slot - kSetupTransformationsSlot;
        const auto seen = g_loggedTransformCalls[counterIndex].fetch_add(1, std::memory_order_relaxed);
        if (seen >= 24) {
            return;
        }

        UInt32 skinBoneCount = 0;
        UInt16 partitionBoneCount = 0;
        if (a_skin) {
            skinBoneCount = *reinterpret_cast<const UInt32*>(static_cast<const UInt8*>(a_skin) + 0x1C);
        }
        if (a_partition) {
            partitionBoneCount = *reinterpret_cast<const UInt16*>(static_cast<const UInt8*>(a_partition) + 0x20);
        }
        _MESSAGE("[OhMyShoulder] SkinShader slot %u (%s) #%u: geometry=%08X skin=%08X bones=%u partition=%08X partitionBones=%u",
            a_slot, a_method, seen + 1,
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)),
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_skin)), skinBoneCount,
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_partition)), partitionBoneCount);
    }

    UInt32 __fastcall SetupTransformationsHook(void* a_this, void*, void* a_geometry, const void* a_skin, const void* a_partition,
        void* a_rendererData, const void* a_properties, const void* a_effects, const void* a_world, const void* a_worldBound)
    {
        LogSetupCall("SetupTransformations", kSetupTransformationsSlot, a_geometry, a_skin, a_partition);
        return g_originalSetupTransformations(a_this, a_geometry, a_skin, a_partition, a_rendererData, a_properties, a_effects, a_world, a_worldBound);
    }

    UInt32 __fastcall SetupTransformationsAltHook(void* a_this, void*, void* a_geometry, const void* a_skin, const void* a_partition,
        void* a_rendererData, const void* a_properties, const void* a_effects, const void* a_world, const void* a_worldBound)
    {
        LogSetupCall("SetupTransformationsAlt", kSetupTransformationsAltSlot, a_geometry, a_skin, a_partition);
        const UInt32 result = g_originalSetupTransformationsAlt(a_this, a_geometry, a_skin, a_partition, a_rendererData, a_properties, a_effects, a_world, a_worldBound);
        static std::atomic<UInt32> loggedMatrixSnapshots{};
        if (a_skin) {
            const auto* skinBytes = static_cast<const UInt8*>(a_skin);
            const UInt32 boneCount = *reinterpret_cast<const UInt32*>(skinBytes + 0x1C);
            const UInt32 boneRegisters = *reinterpret_cast<const UInt32*>(skinBytes + 0x20);
            const UInt32 boneSize = *reinterpret_cast<const UInt32*>(skinBytes + 0x24);
            const auto* matrices = *reinterpret_cast<const float* const*>(skinBytes + 0x28);
            if (matrices && boneCount) {
                const auto seen = loggedMatrixSnapshots.fetch_add(1, std::memory_order_relaxed);
                if (seen < 8) {
                    _MESSAGE("[OhMyShoulder] post-SetupTransformationsAlt bones: geometry=%08X skin=%08X count=%u registers=%u boneSize=%u matrices=%08X first3x4=[%.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f | %.5f %.5f %.5f %.5f] result=%u",
                        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_geometry)),
                        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(a_skin)), boneCount, boneRegisters, boneSize,
                        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(matrices)),
                        matrices[0], matrices[1], matrices[2], matrices[3],
                        matrices[4], matrices[5], matrices[6], matrices[7],
                        matrices[8], matrices[9], matrices[10], matrices[11], result);
                }
            }
        }
        return result;
    }

    UInt32 __fastcall SetupShaderProgramsHook(void* a_this, void*, void* a_geometry, const void* a_skin, const void* a_partition,
        void* a_rendererData, const void* a_properties, const void* a_effects, const void* a_world, const void* a_worldBound)
    {
        LogSetupCall("SetupShaderPrograms", kSetupShaderProgramsSlot, a_geometry, a_skin, a_partition);
        return g_originalSetupShaderPrograms(a_this, a_geometry, a_skin, a_partition, a_rendererData, a_properties, a_effects, a_world, a_worldBound);
    }
    bool IsGameCodeAddress(UInt32 a_address)
    {
        const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(GetModuleHandleA(nullptr));
        if (!dos || dos->e_magic != IMAGE_DOS_SIGNATURE) {
            return false;
        }
        const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(reinterpret_cast<const UInt8*>(dos) + dos->e_lfanew);
        if (nt->Signature != IMAGE_NT_SIGNATURE) {
            return false;
        }
        const UInt32 begin = reinterpret_cast<UInt32>(dos);
        const UInt32 end = begin + nt->OptionalHeader.SizeOfImage;
        return a_address >= begin && a_address < end;
    }
}

void InstallVertexShaderCaptureHook()
{
#if !defined(NOGORE)
    if (!g_nvseInterface || g_nvseInterface->runtimeVersion != RUNTIME_VERSION_1_4_0_525) {
        _MESSAGE("[OhMyShoulder] original vertex shader capture skipped: only FalloutNV 1.4.0.525 is supported");
        return;
    }

    DetourTransactionBegin();
    DetourUpdateThread(GetCurrentThread());
    const LONG attachResult = DetourAttach(reinterpret_cast<PVOID*>(&g_originalCreateVertexShader),
        reinterpret_cast<PVOID>(&CreateVertexShaderHook));
    const LONG commitResult = attachResult == NO_ERROR ? DetourTransactionCommit() : DetourTransactionAbort();
    if (attachResult != NO_ERROR || commitResult != NO_ERROR) {
        _MESSAGE("[OhMyShoulder] original vertex shader capture hook failed (attach=%ld commit=%ld)", attachResult, commitResult);
        return;
    }
    _MESSAGE("[OhMyShoulder] hooked the game's CreateVertexShader at %08X to capture original D3D9 bytecode", kCreateVertexShaderAddress);
#endif
}
void InstallSkinningHook()
{
    static bool installed = false;
    if (installed) {
        return;
    }

#if defined(NOGORE)
    _MESSAGE("[OhMyShoulder] initial skinning probe is disabled for the NoGore executable; its addresses need separate verification");
    return;
#else
    if (!g_nvseInterface || g_nvseInterface->runtimeVersion != RUNTIME_VERSION_1_4_0_525) {
        _MESSAGE("[OhMyShoulder] skinning probe skipped: this build only has verified addresses for FalloutNV 1.4.0.525");
        return;
    }

    const UInt32 original = *reinterpret_cast<const UInt32*>(kSetShaderConstantsAddress);
    if (!original || !IsGameCodeAddress(original)) {
        _MESSAGE("[OhMyShoulder] skinning probe skipped: NiD3DShaderConstantMap vtable slot verification failed (got %08X)", original);
        return;
    }

    g_originalSetShaderConstants = reinterpret_cast<SetShaderConstants>(
        DetourVtable(kSetShaderConstantsAddress, reinterpret_cast<UInt32>(&SetShaderConstantsHook)));
    if (!g_originalSetShaderConstants) {
        _MESSAGE("[OhMyShoulder] skinning probe failed: could not save the original SetShaderConstants function");
        return;
    }

    const UInt32 setupSlots[] = { kSetupTransformationsSlot, kSetupTransformationsAltSlot, kSetupShaderProgramsSlot };
    const UInt32 setupAddresses[] = { kSetupTransformationsAddress, kSetupTransformationsAltAddress, kSetupShaderProgramsAddress };
    const UInt32 setupHooks[] = {
        reinterpret_cast<UInt32>(&SetupTransformationsHook),
        reinterpret_cast<UInt32>(&SetupTransformationsAltHook),
        reinterpret_cast<UInt32>(&SetupShaderProgramsHook)
    };
    SetupTransformations* setupOriginals[] = {
        &g_originalSetupTransformations, &g_originalSetupTransformationsAlt, &g_originalSetupShaderPrograms
    };
    const char* setupNames[] = { "SetupTransformations", "SetupTransformationsAlt", "SetupShaderPrograms" };
    for (UInt32 i = 0; i < 3; ++i) {
        const UInt32 target = *reinterpret_cast<const UInt32*>(setupAddresses[i]);
        if (!target || !IsGameCodeAddress(target)) {
            _MESSAGE("[OhMyShoulder] SkinShader::%s probe skipped: slot verification failed (got %08X)", setupNames[i], target);
            continue;
        }
        *setupOriginals[i] = reinterpret_cast<SetupTransformations>(DetourVtable(setupAddresses[i], setupHooks[i]));
        _MESSAGE("[OhMyShoulder] installed the SkinShader::%s probe: vtable=%08X slot=%u original=%08X",
            setupNames[i], kSkinShaderVtable, setupSlots[i],
            static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(*setupOriginals[i])));
    }
    installed = true;
    _MESSAGE("[OhMyShoulder] installed the SetShaderConstants probe: vtable=%08X slot=%u original=%08X",
        kNiD3DShaderConstantMapVtable, kSetShaderConstantsSlot,
        static_cast<UInt32>(reinterpret_cast<std::uintptr_t>(g_originalSetShaderConstants)));
#endif
}