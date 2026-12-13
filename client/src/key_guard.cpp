#include "key_guard.hpp"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>

#  include <atomic>
#  include <cstdint>
#  include <cstring>

namespace vimp {

namespace {

using GetAsyncKeyStateFn = SHORT(WINAPI*)(int);

std::atomic<bool> g_active{false};
std::atomic<GetAsyncKeyStateFn> g_original{nullptr};
std::atomic<uint8_t> g_held[256];   // pressed while the guard was on: hidden until released
void** g_slot = nullptr;

SHORT WINAPI hooked_get_async_key_state(int vk)
{
    const auto original = g_original.load(std::memory_order_acquire);
    const SHORT real = original ? original(vk) : 0;
    if (vk < 0 || vk > 255)
        return real;
    const bool down = (real & 0x8000) != 0;
    auto& held = g_held[static_cast<std::size_t>(vk)];
    if (g_active.load(std::memory_order_acquire)) {
        if (down)
            held.store(1, std::memory_order_relaxed);
        return 0;
    }
    if (held.load(std::memory_order_relaxed)) {
        if (down)
            return 0;
        held.store(0, std::memory_order_relaxed);
    }
    return real;
}

void** find_import_slot(HMODULE module, const char* dll, const char* function)
{
    auto* base = reinterpret_cast<uint8_t*>(module);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return nullptr;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return nullptr;
    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0 || dir.Size == 0)
        return nullptr;
    for (auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress); desc->Name;
         ++desc) {
        const char* name = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(name, dll) != 0)
            continue;
        const DWORD names_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + names_rva);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                continue;
            auto* by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            if (std::strcmp(reinterpret_cast<const char*>(by_name->Name), function) == 0)
                return reinterpret_cast<void**>(&slots->u1.Function);
        }
    }
    return nullptr;
}

bool write_slot(void** slot, void* value)
{
    DWORD old = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old))
        return false;
    *slot = value;
    DWORD unused = 0;
    VirtualProtect(slot, sizeof(void*), old, &unused);
    return true;
}

} // namespace

std::string KeyGuard::install()
{
    if (g_slot)
        return "ya instalado";
    HMODULE exe = GetModuleHandleW(nullptr);
    if (!exe)
        return "no encontre el ejecutable";
    void** slot = find_import_slot(exe, "user32.dll", "GetAsyncKeyState");
    if (!slot)
        return "el ejecutable no importa GetAsyncKeyState (el juego puede seguir viendo las teclas)";
    // Chain to whatever is there now (the real function, or VISE Menu's own guard).
    g_original.store(reinterpret_cast<GetAsyncKeyStateFn>(*slot), std::memory_order_release);
    if (!write_slot(slot, reinterpret_cast<void*>(&hooked_get_async_key_state)))
        return "no pude escribir la tabla de importaciones";
    g_slot = slot;
    // Someone may have chained on top of us; never let this module unload under them.
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                       reinterpret_cast<LPCWSTR>(&hooked_get_async_key_state), &self);
    return "instalado";
}

void KeyGuard::uninstall()
{
    g_active.store(false, std::memory_order_release);
    for (auto& h : g_held)
        h.store(0, std::memory_order_relaxed);
    if (!g_slot)
        return;
    // Put the original back only if nobody chained on top of us; otherwise our
    // hook stays (inactive, pinned) and simply forwards.
    if (*g_slot == reinterpret_cast<void*>(&hooked_get_async_key_state))
        write_slot(g_slot, reinterpret_cast<void*>(g_original.load(std::memory_order_acquire)));
    g_slot = nullptr;
}

void KeyGuard::set_active(bool active) { g_active.store(active, std::memory_order_release); }

bool KeyGuard::installed() const { return g_slot != nullptr; }

} // namespace vimp

#else

namespace vimp {
std::string KeyGuard::install() { return "solo en Windows"; }
void KeyGuard::uninstall() {}
void KeyGuard::set_active(bool) {}
bool KeyGuard::installed() const { return false; }
} // namespace vimp

#endif
