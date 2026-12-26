#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <initializer_list>
#include "MinHook.h"

namespace addr
{
    constexpr uintptr_t LocalPlayerPed = 0xB7CD98; // CWorld::Players[0].ped
    constexpr uintptr_t GameState = 0xC8D4C0;
    constexpr uintptr_t GetWeaponInfo = 0x743C60;
    constexpr uintptr_t PadGetTarget = 0x540670;
    constexpr uintptr_t Pad0 = 0xB73458;
    constexpr uintptr_t TheCamera = 0xB6F028;
    constexpr uintptr_t SetNewPlayerWeaponMode = 0x50BFB0;
    constexpr uintptr_t ClearPlayerWeaponMode = 0x50AB10;
    constexpr uintptr_t WeaponFire = 0x742300;
    constexpr uintptr_t DrawCrossHairs = 0x58E020;
    constexpr uintptr_t GameProcess = 0x53BEE0;
    constexpr uintptr_t MenuActive = 0xBA67A4;
    constexpr uintptr_t RsGlobal = 0xC17040;
    constexpr uintptr_t ModelInfoPtrs = 0xA9B0C8;
    constexpr uintptr_t TxdPool = 0xC8800C;
    constexpr uintptr_t FindNamedTexture = 0x7F39F0;
    constexpr uintptr_t SpriteDraw = 0x728350;
    constexpr uintptr_t SpriteDrawRect = 0x727B60;
    constexpr uintptr_t RequestModel = 0x4087E0;
    constexpr uintptr_t LoadAllRequestedModels = 0x40EA10;
}

constexpr int WEAPON_COUNTRY = 33;
constexpr int WEAPON_SNIPER = 34;
constexpr short CAM_SNIPER = 7;
constexpr short CAM_M16 = 34;
constexpr int PED_IDLE = 1;
constexpr int PED_SNIPER_MODE = 12;
constexpr uint32_t FLAG_FIRST_PERSON = 0x4;
constexpr DWORD MAX_FRAME_GAP_MS = 500;
constexpr char SCOPE_TEXTURE[] = "SNIPERcrosshair";

struct Rect { float x1, y2, x2, y1; };
struct Color { uint8_t r, g, b, a; };
struct Sprite { void* texture; };

template <typename T>
static T& Mem(uintptr_t address)
{
    return *reinterpret_cast<T*>(address);
}

static uint32_t g_originalFlags = 0;
static bool g_flagPatched = false;
static bool g_scopeActive = false;
static bool g_waitRelease = false;
static DWORD g_lastTick = 0;

using GameProcess_t = void(__cdecl*)();
static GameProcess_t g_originalGameProcess = nullptr;

using SetWeaponMode_t = void(__thiscall*)(void*, short, short, short);
static SetWeaponMode_t g_originalSetWeaponMode = nullptr;

using WeaponFire_t = bool(__thiscall*)(void*, void*, void*, void*, void*, void*, void*);
static WeaponFire_t g_originalWeaponFire = nullptr;

using DrawCrossHairs_t = void(__cdecl*)();
static DrawCrossHairs_t g_originalDrawCrossHairs = nullptr;

static uint8_t* LocalPed()
{
    return Mem<uint8_t*>(addr::LocalPlayerPed);
}

static uint8_t* WeaponInfo(int type)
{
    return reinterpret_cast<uint8_t*(__cdecl*)(int, int)>(addr::GetWeaponInfo)(type, 1);
}

static int ActiveWeapon(uint8_t* ped)
{
    const uint8_t slot = ped[0x718];
    if (slot >= 13)
        return 0;
    return *reinterpret_cast<int*>(ped + 0x5A0 + slot * 0x1C);
}

static short ActiveCamMode()
{
    const uint8_t index = Mem<uint8_t>(addr::TheCamera + 0x59);
    if (index >= 3)
        return 0;
    return Mem<short>(addr::TheCamera + 0x174 + index * 0x238 + 0xC);
}

static void SetWeaponCamMode(short mode)
{
    g_originalSetWeaponMode(reinterpret_cast<void*>(addr::TheCamera), mode, 0, 0);
}

static bool AimHeld()
{
    return reinterpret_cast<bool(__thiscall*)(void*)>(addr::PadGetTarget)(reinterpret_cast<void*>(addr::Pad0));
}

static bool IsGameFocused()
{
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

static bool IsSampInputOpen()
{
    static uint8_t* base = nullptr;
    static uintptr_t inputOffset = 0;
    static uintptr_t dialogOffset = 0;

    if (!base)
    {
        base = reinterpret_cast<uint8_t*>(GetModuleHandleA("samp.dll"));
        if (!base)
            return false;

        const auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
        const auto nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
        switch (nt->OptionalHeader.AddressOfEntryPoint)
        {
        case 0x31DF13: inputOffset = 0x21A0E8; dialogOffset = 0x21A0B8; break;
        case 0xCC4D0:  inputOffset = 0x26E8CC; dialogOffset = 0x26E898; break;
        case 0xCBC90:  inputOffset = 0x26EB84; dialogOffset = 0x26EB50; break;
        }
    }

    if (!inputOffset)
        return false;

    const uint8_t* input = *reinterpret_cast<uint8_t**>(base + inputOffset);
    const uint8_t* dialog = *reinterpret_cast<uint8_t**>(base + dialogOffset);
    return (input && *reinterpret_cast<const BOOL*>(input + 0x14E0)) ||
           (dialog && *reinterpret_cast<const BOOL*>(dialog + 0x28));
}

static void SetFirstPersonFlag(bool enable)
{
    if (enable == g_flagPatched)
        return;

    uint8_t* info = WeaponInfo(WEAPON_COUNTRY);
    if (!info)
        return;

    uint32_t& flags = *reinterpret_cast<uint32_t*>(info + 0x18);
    if (enable)
    {
        g_originalFlags = flags;
        flags |= FLAG_FIRST_PERSON;
    }
    else
    {
        flags = (flags & ~FLAG_FIRST_PERSON) | (g_originalFlags & FLAG_FIRST_PERSON);
    }
    g_flagPatched = enable;
}

static void ResetScope(uint8_t* ped)
{
    if (!g_scopeActive)
        return;

    reinterpret_cast<void(__thiscall*)(void*)>(addr::ClearPlayerWeaponMode)(reinterpret_cast<void*>(addr::TheCamera));

    if (ped)
    {
        int& state = *reinterpret_cast<int*>(ped + 0x530);
        if (state == PED_SNIPER_MODE)
            state = PED_IDLE;
    }
    g_scopeActive = false;
}

static void* ModelTxd(int weaponType)
{
    const uint8_t* info = WeaponInfo(weaponType);
    if (!info)
        return nullptr;

    const int model = *reinterpret_cast<const int*>(info + 0xC);
    if (model <= 0 || model >= 20000)
        return nullptr;

    const uint8_t* modelInfo = Mem<uint8_t*>(addr::ModelInfoPtrs + model * 4);
    if (!modelInfo)
        return nullptr;

    const short txdIndex = *reinterpret_cast<const short*>(modelInfo + 0xA);
    uint8_t* pool = Mem<uint8_t*>(addr::TxdPool);
    if (txdIndex < 0 || !pool)
        return nullptr;

    uint8_t* objects = *reinterpret_cast<uint8_t**>(pool);
    return *reinterpret_cast<void**>(objects + txdIndex * 0xC);
}

static void EnsureFallbackTxd()
{
    if (ModelTxd(WEAPON_SNIPER))
        return;

    const uint8_t* info = WeaponInfo(WEAPON_SNIPER);
    if (!info)
        return;

    const int model = *reinterpret_cast<const int*>(info + 0xC);
    if (model <= 0)
        return;

    reinterpret_cast<void(__cdecl*)(int, int)>(addr::RequestModel)(model, 2);
    reinterpret_cast<void(__cdecl*)(bool)>(addr::LoadAllRequestedModels)(false);
}

static void* FindScopeTexture()
{
    const auto find = reinterpret_cast<void*(__cdecl*)(void*, const char*)>(addr::FindNamedTexture);
    for (int weapon : { WEAPON_COUNTRY, WEAPON_SNIPER })
    {
        if (void* txd = ModelTxd(weapon))
        {
            if (void* texture = find(txd, SCOPE_TEXTURE))
                return texture;
        }
    }
    return nullptr;
}

static void UpdateScope()
{
    const DWORD now = GetTickCount();
    const bool stalled = g_lastTick != 0 && now - g_lastTick > MAX_FRAME_GAP_MS;
    g_lastTick = now;

    uint8_t* ped = LocalPed();
    if (!ped)
    {
        g_scopeActive = false;
        SetFirstPersonFlag(false);
        return;
    }

    const bool inVehicle = (*reinterpret_cast<uint32_t*>(ped + 0x46C) & 0x100) != 0;
    const bool alive = *reinterpret_cast<float*>(ped + 0x540) > 0.0f;
    const bool holding = ActiveWeapon(ped) == WEAPON_COUNTRY;
    const bool interrupted = stalled || Mem<uint8_t>(addr::MenuActive) != 0 || !IsGameFocused() || IsSampInputOpen();
    const bool aim = AimHeld();

    if (interrupted)
        g_waitRelease = true;
    else if (!aim)
        g_waitRelease = false;

    const bool allowed = holding && alive && !inVehicle && !interrupted && !g_waitRelease;
    SetFirstPersonFlag(allowed);

    if (holding && !interrupted)
        EnsureFallbackTxd();

    if (allowed && aim && ActiveCamMode() == CAM_SNIPER)
        g_scopeActive = true;
    else
        ResetScope(ped);
}

static void __cdecl HookGameProcess()
{
    UpdateScope();
    g_originalGameProcess();
}

static void __fastcall HookSetWeaponMode(void* camera, void*, short mode, short minZoom, short maxZoom)
{
    if (mode == CAM_M16 && g_flagPatched)
    {
        uint8_t* ped = LocalPed();
        if (ped && ActiveWeapon(ped) == WEAPON_COUNTRY)
        {
            mode = CAM_SNIPER;
            g_scopeActive = true;
        }
    }
    g_originalSetWeaponMode(camera, mode, minZoom, maxZoom);
}

static bool __fastcall HookWeaponFire(int* weapon, void*, void* shooter, void* origin, void* muzzle,
                                      void* targetEntity, void* target, void* driveByOrigin)
{
    const bool scoped = g_scopeActive && *weapon == WEAPON_COUNTRY && shooter == LocalPed() &&
                        ActiveCamMode() == CAM_SNIPER;

    if (scoped)
        SetWeaponCamMode(CAM_M16);

    const bool result = g_originalWeaponFire(
        weapon, shooter, origin, muzzle, targetEntity, target, driveByOrigin);

    if (scoped)
        SetWeaponCamMode(CAM_SNIPER);

    return result;
}

static void DrawScope()
{
    const auto drawRect = reinterpret_cast<void(__cdecl*)(const Rect&, const Color&)>(addr::SpriteDrawRect);
    const auto drawSprite = reinterpret_cast<void(__thiscall*)(Sprite*, const Rect&, const Color&)>(addr::SpriteDraw);

    const float width = static_cast<float>(Mem<int>(addr::RsGlobal + 4));
    const float height = static_cast<float>(Mem<int>(addr::RsGlobal + 8));
    const float cx = width / 2.0f;
    const float cy = height / 2.0f;
    const float sx = 210.0f * width / 640.0f;
    const float sy = 210.0f * height / 448.0f;

    const Color black{ 0, 0, 0, 255 };
    const Color white{ 255, 255, 255, 255 };

    drawRect(Rect{ 0.0f, cy - sy, width, 0.0f }, black);
    drawRect(Rect{ 0.0f, height, width, cy + sy }, black);
    drawRect(Rect{ 0.0f, height, cx - sx, 0.0f }, black);
    drawRect(Rect{ cx + sx, height, width, 0.0f }, black);

    Sprite sprite{ FindScopeTexture() };
    if (!sprite.texture)
    {
        drawRect(Rect{ cx - sx, cy + 1.0f, cx + sx, cy - 1.0f }, black);
        drawRect(Rect{ cx - 1.0f, cy + sy, cx + 1.0f, cy - sy }, black);
        return;
    }

    drawSprite(&sprite, Rect{ cx - sx, cy, cx, cy - sy }, white);
    drawSprite(&sprite, Rect{ cx + sx, cy, cx, cy - sy }, white);
    drawSprite(&sprite, Rect{ cx - sx, cy, cx, cy + sy }, white);
    drawSprite(&sprite, Rect{ cx + sx, cy, cx, cy + sy }, white);
}

static void __cdecl HookDrawCrossHairs()
{
    uint8_t* ped = LocalPed();
    if (g_scopeActive && ped && ActiveWeapon(ped) == WEAPON_COUNTRY && ActiveCamMode() == CAM_SNIPER)
    {
        DrawScope();
        return;
    }
    g_originalDrawCrossHairs();
}

static bool IsSupportedGame()
{
    const uint32_t signature = Mem<uint32_t>(0x401000);
    return signature == 0x53EC8B55 || signature == 0x16197BE9;
}

template <typename T>
static bool Hook(uintptr_t target, const void* detour, T& original, const char* error)
{
    void* address = reinterpret_cast<void*>(target);
    if (MH_CreateHook(address, const_cast<void*>(detour), reinterpret_cast<void**>(&original)) == MH_OK &&
        MH_EnableHook(address) == MH_OK)
        return true;

    OutputDebugStringA(error);
    return false;
}

static DWORD WINAPI Install(LPVOID)
{
    if (!IsSupportedGame())
    {
        OutputDebugStringA("[RifleScope] Unsupported gta_sa.exe, GTA SA 1.0 US required\n");
        return 0;
    }

    // Install after the game (and SA-MP) finished initialising, on top of their hooks
    while (Mem<int>(addr::GameState) != 9 || !LocalPed())
        Sleep(100);
    Sleep(2000);

    if (MH_Initialize() != MH_OK)
    {
        OutputDebugStringA("[RifleScope] MinHook init failed\n");
        return 0;
    }

    // The game process hook goes last: it enables the scope logic
    if (Hook(addr::SetNewPlayerWeaponMode, reinterpret_cast<const void*>(&HookSetWeaponMode),
             g_originalSetWeaponMode, "[RifleScope] Camera mode hook failed\n") &&
        Hook(addr::WeaponFire, reinterpret_cast<const void*>(&HookWeaponFire),
             g_originalWeaponFire, "[RifleScope] Weapon fire hook failed\n") &&
        Hook(addr::DrawCrossHairs, reinterpret_cast<const void*>(&HookDrawCrossHairs),
             g_originalDrawCrossHairs, "[RifleScope] Crosshair hook failed\n") &&
        Hook(addr::GameProcess, reinterpret_cast<const void*>(&HookGameProcess),
             g_originalGameProcess, "[RifleScope] Game process hook failed\n"))
    {
        OutputDebugStringA("[RifleScope] Installed\n");
    }
    return 0;
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(module);
        if (HANDLE thread = CreateThread(nullptr, 0, Install, nullptr, 0, nullptr))
            CloseHandle(thread);
    }
    return TRUE;
}
