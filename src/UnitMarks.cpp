// SPDX-License-Identifier: GPL-3.0-only
#include "UnitMarks.h"
#include <cstddef>

namespace
{
constexpr unsigned VehicleTypeOffset = 0x6C4u;
constexpr unsigned BuildingTypeOffset = 0x520u;
constexpr unsigned BuildingVtable = 0x7E3EBCu;
constexpr unsigned AircraftVtable = 0x7E22A4u;
constexpr unsigned InLimboOffset = 0x81u;
constexpr unsigned CloakStateOffset = 0x220u;
constexpr int CloakRippleVisual = 4;
constexpr unsigned UnitArrayAddress = 0x8B4108u;
constexpr unsigned BuildingArrayAddress = 0xA8EB40u;
constexpr unsigned InfantryArrayAddress = 0xA83DE8u;
constexpr unsigned AircraftArrayAddress = 0xA8E390u;
constexpr unsigned MapCellsAddress = 0x87F924u;
constexpr unsigned ShroudShapeAddress = 0x89E794u;
constexpr unsigned CellAltFlagsOffset = 0x12Cu;
constexpr unsigned CellMappedFlag = 0x08u;
constexpr unsigned MapSide = 512;
constexpr int LeptonsPerCell = 256;

enum class TileVisibility { Missing, Revealed, Shrouded };

struct ObjectArray
{
    const void* vtable;
    void* const* items;
    int capacity;
    unsigned flags;
    int count;
};

struct SyHookDecl
{
    unsigned int addr;
    unsigned int size;
    const char* name;
    unsigned int pad;
};

static_assert(sizeof(SyHookDecl) == 16, "Syringe hook records must be 16 bytes");
static_assert(sizeof(SyringeHandshakeInfo) == 32, "Syringe handshake must be 32 bytes");
static_assert(offsetof(ObjectArray, items) == 4 && offsetof(ObjectArray, count) == 16,
              "Game object arrays must match DynamicVectorClass");
static_assert(sizeof(SyringeRegisters) == 0x28 && offsetof(SyringeRegisters, esi) == 0x0C &&
              offsetof(SyringeRegisters, ebp) == 0x10 && offsetof(SyringeRegisters, esp) == 0x14 &&
              offsetof(SyringeRegisters, ebx) == 0x18 && offsetof(SyringeRegisters, ecx) == 0x20,
              "Syringe register layout must match the 32-bit loader");

static SyHookDecl g_hooks[] __attribute__((section(".syhks00"), used, aligned(16))) =
{
    /* UnitClass::DrawIt, after the vehicle sprite. */
    { 0x73D408u, 5u, "UnitMarks_Draw", 0u },
    /* TechnoClass::DrawExtras, just before the native talk bubble. */
    { 0x6F5E8Du, 6u, "UnitMarks_DrawExtras", 0u },
    /* After the tactical and shroud passes, before the composite surface is presented. */
    { 0x4F4562u, 6u, "UnitMarks_DrawSpeechOverlay", 0u },
    /* InfantryTypeClass::LoadFromINI entry. */
    { 0x5240A0u, 6u, "UnitMarks_ReadHero", 0u },
    /* Scenario cleanup, CellClass::GetCoords result, and RadarEventClass::Create. */
    { 0x685651u, 6u, "UnitMarks_ResetImpactMarkers", 0u },
    { 0x48687Eu, 5u, "UnitMarks_ObserveSuperweaponLaunch", 0u },
    { 0x65FA70u, 6u, "UnitMarks_ObserveSuperweaponImpact", 0u },
    /* BulletClass::Detonate handles Boid Blitz, which has no radar event. */
    { 0x4690B0u, 6u, "UnitMarks_ObserveBoidBlitzDetonation", 0u },
};

using VisibleToFn = unsigned char (__attribute__((thiscall)) *)(void*, void*);
using GetDisguiseFn = void* (__attribute__((thiscall)) *)(void*, int);
using VisualFn = int (__attribute__((thiscall)) *)(void*, int, void*);
using LoadShapeFn = void* (__fastcall *)(const char*, bool);
using ResolveShapeFn = void* (__attribute__((thiscall)) *)(void*);
using ShapeFrameBoundsFn = RectangleStruct* (__attribute__((thiscall)) *)(void*, RectangleStruct*, int);
using CreatePaletteFn = void (__fastcall *)(const char*, void**, void**);
using FreeGameMemoryFn = void (__cdecl *)(void*);
using GetCoordsFn = WorldPoint* (__attribute__((thiscall)) *)(const void*, WorldPoint*);
using ProjectFn = bool (__attribute__((thiscall)) *)(void*, const WorldPoint*, Point2D*);
using SurfaceSizeFn = int (__attribute__((thiscall)) *)(void*);
using DrawShapeFn = void (__fastcall *)(void*, void*, void*, int,
    const Point2D*, const RectangleStruct*, int, int, int, int, int, int,
    void*, int, int, int);

/* Match the displayed type chosen by UnitClass::DrawIt at 0x73D2CA. */
const void* DisplayedType(void* unit, unsigned typeOffset)
{
    void** vt = *(void***)unit;
    void* house = *(void**)ENGINE_ADDRESS(0xA83D4Cu);
    if (!vt || !house) return NULL;
    VisibleToFn visibleTo = (VisibleToFn)vt[0x440u / 4u];
    GetDisguiseFn getDisguise = (GetDisguiseFn)vt[0xCCu / 4u];
    if (!visibleTo || !getDisguise) return NULL;
    if (!visibleTo(unit, house)) return getDisguise(unit, 1);
    return Game::ObjectType(unit, typeOffset);
}

WorldPoint ObjectCoords(const void* object)
{
    const auto* vtable = *static_cast<void* const* const*>(object);
    WorldPoint world{};
    reinterpret_cast<GetCoordsFn>(vtable[0x48u / 4u])(object, &world);
    return world;
}

TileVisibility VisibilityAt(const WorldPoint& world)
{
    const auto* cells = *static_cast<const void* const* const*>(ENGINE_ADDRESS(MapCellsAddress));
    if (!cells || world.X < 0 || world.Y < 0) return TileVisibility::Missing;
    const unsigned x = world.X / LeptonsPerCell;
    const unsigned y = world.Y / LeptonsPerCell;
    if (x >= MapSide || y >= MapSide) return TileVisibility::Missing;
    const auto* cell = static_cast<const unsigned char*>(cells[y * MapSide + x]);
    if (!cell) return TileVisibility::Missing;
    return cell[CellAltFlagsOffset] & CellMappedFlag ? TileVisibility::Revealed : TileVisibility::Shrouded;
}

bool IsTranslucentShroud()
{
    // The renderer stores its active SHROUD.SHP here, including SA_Main's replacement.
    void* shape = *static_cast<void**>(ENGINE_ADDRESS(ShroudShapeAddress));
    static void* previousShape = nullptr;
    static bool translucent = false;
    if (shape == previousShape) return translucent;
    previousShape = shape;
    translucent = false;
    if (!shape) return false;
    const auto* data = static_cast<const unsigned char*>(
        reinterpret_cast<ResolveShapeFn>(ENGINE_ADDRESS(0x69E580u))(shape));
    if (!data) return false;

    // The workspace's translucent SHP (embedded or loose) uses a 127 mask in frame 0.
    // Check the frame table and uncompressed frame layout before reading its center.
    constexpr unsigned Width = 60, Height = 30, FrameCount = 96;
    constexpr unsigned FirstFramePixels = 8 + FrameCount * 24;
    const auto* header = reinterpret_cast<const unsigned short*>(data);
    if (header[0] == 0 && header[1] == Width && header[2] == Height && header[3] == FrameCount &&
        header[4] == 0 && header[5] == 0 && header[6] == Width && header[7] == Height &&
        data[16] == 0 && *reinterpret_cast<const unsigned*>(data + 28) == FirstFramePixels)
    {
        translucent = data[FirstFramePixels + (Height / 2) * Width + Width / 2] == 127;
    }
    return translucent;
}

bool HasSpeechMarker(const void* object, ObjectKind kind)
{
    switch (kind)
    {
    case ObjectKind::Vehicle: return HasSpeechMark(Game::ObjectType(object, VehicleTypeOffset), kind);
    case ObjectKind::Building: return HasSpeechMark(Game::ObjectType(object, BuildingTypeOffset), kind);
    case ObjectKind::Infantry: return HasSpeechMark(Game::ObjectType(object, Game::InfantryTypeOffset), kind);
    default: return false;
    }
}

Mark RedMarker(void* object, ObjectKind kind, bool speech)
{
    Mark mark = Mark::None;
    switch (kind)
    {
    case ObjectKind::Vehicle:
    {
        const void* actual = Game::ObjectType(object, VehicleTypeOffset);
        const void* displayed = speech ? actual : DisplayedType(object, VehicleTypeOffset);
        if (displayed) mark = VehicleMark(object, displayed, actual);
        return speech && mark != Mark::PassengerDanger ? Mark::None : mark;
    }
    case ObjectKind::Building:
        if (speech) return Mark::None;
        if (const void* displayed = DisplayedType(object, BuildingTypeOffset))
            mark = BuildingMark(object, displayed);
        break;
    case ObjectKind::Infantry:
    {
        const void* type = Game::ObjectType(object, Game::InfantryTypeOffset);
        return InfantryMark(type);
    }
    case ObjectKind::Aircraft:
        if (HasMarkedPassenger(object, false)) mark = Mark::PassengerDanger;
        break;
    }
    return mark;
}

bool NeedsRedOverlay(void* object, ObjectKind kind, Mark mark)
{
    if (kind == ObjectKind::Infantry && mark == Mark::Alert) return true;
    // Cloaked buildings and detected cloaked units can still report a normal sprite.
    const auto* bytes = static_cast<const unsigned char*>(object);
    if (*reinterpret_cast<const int*>(bytes + CloakStateOffset) != 0) return true;
    const auto* vtable = *static_cast<void* const* const*>(object);
    const auto visual = reinterpret_cast<VisualFn>(vtable[0x68u / 4u]);
    return !visual || visual(object, 0, nullptr) >= CloakRippleVisual;
}

/* CreateFromFile adds the conversion to the engine's live ConvertClass list.
 * Recheck it after renderer changes and free only our separately allocated PAL. */
void* MarkPalette()
{
    static void* convert = NULL;
    static void* colors = NULL;
    static int index = -1;

    void** entries = *(void***)ENGINE_ADDRESS(0x89ECFCu);
    int count = *(int*)ENGINE_ADDRESS(0x89ED08u);
    if (convert && entries && count > 0 && count <= 16384)
    {
        if (index >= 0 && index < count && entries[index] == convert) return convert;
        for (int i = 0; i < count; ++i)
        {
            if (entries[i] != convert) continue;
            index = i;
            return convert;
        }
    }
    if (!*(void**)ENGINE_ADDRESS(0x887310u)) return NULL;
    if (colors) ((FreeGameMemoryFn)ENGINE_ADDRESS(0x7C8B3Du))(colors);
    colors = convert = NULL;
    index = -1;
    ((CreatePaletteFn)ENGINE_ADDRESS(0x72ADE0u))("MARKPAL.PAL", &colors, &convert);
    return convert;
}

void DrawMarkerSprite(void* surface, void* palette, void* shape, int frame,
                      const Point2D* location, const RectangleStruct* bounds)
{
    // Center the sprite on its canvas, with no depth test against the world.
    ((DrawShapeFn)ENGINE_ADDRESS(0x4AED70u))(surface, palette, shape, frame, location, bounds,
        0x600, 0, 0, 0, 1000, 0, NULL, 0, 0, 0);
}

void DrawMark(Mark mark, void* surface, const Point2D* location, const RectangleStruct* bounds,
              bool placeTipOnCell = false)
{
    if (mark == Mark::None || !surface || !location || !bounds) return;

    void* shape = ((LoadShapeFn)ENGINE_ADDRESS(0x5B40B0u))(
        mark == Mark::Alert ? "ALERTMARK.SHP" : "DANGERMARK.SHP", false);
    if (!shape) return;
    shape = ((ResolveShapeFn)ENGINE_ADDRESS(0x69E580u))(shape);
    if (!shape) return;
    const auto* header = static_cast<const short*>(shape);
    const short frameCount = header[3];
    if (frameCount <= 0) return;
    void* palette = MarkPalette();
    if (!palette) return;

    const int frame = frameCount > 2 ? 2 : 0;
    Point2D anchor = *location;
    if (placeTipOnCell)
    {
        RectangleStruct pixels{};
        const auto frameBounds = reinterpret_cast<ShapeFrameBoundsFn>(ENGINE_ADDRESS(0x69E7E0u));
        frameBounds(shape, &pixels, frame);
        // The danger pin ends at the bottom center of its cropped frame.
        // DrawSHP centers the full canvas, so move that tip onto the projected cell.
        anchor.X += header[1] / 2 - pixels.X - pixels.Width / 2;
        anchor.Y += header[2] / 2 - pixels.Y - (pixels.Height - 1);
        location = &anchor;
    }
    DrawMarkerSprite(surface, palette, shape, frame, location, bounds);
}

bool ProjectMarker(void* tactical, const WorldPoint& world, Point2D& pixel)
{
    const auto project = reinterpret_cast<ProjectFn>(ENGINE_ADDRESS(0x6D2140u));
    return project(tactical, &world, &pixel);
}

void DrawObjectMarkers(const ObjectArray& objects, ObjectKind kind, void* tactical, void* surface,
                       void* palette, void* shape, const RectangleStruct& view, bool translucent)
{
    if (!objects.items || objects.count <= 0 || objects.count > objects.capacity) return;
    const RectangleStruct bounds{0, 0, view.Width, view.Height};
    for (int i = 0; i < objects.count; ++i)
    {
        auto* object = static_cast<unsigned char*>(objects.items[i]);
        // InLimbo also covers objects that are not currently placed on the map.
        if (!object || object[InLimboOffset] || !Game::IsAlive(object)) continue;
        const bool speech = HasSpeechMarker(object, kind);
        const bool drawSpeech = speech && shape && palette;
        const Mark red = RedMarker(object, kind, speech);
        if (!drawSpeech && red == Mark::None) continue;
        const WorldPoint world = ObjectCoords(object);
        const auto visibility = VisibilityAt(world);
        if (visibility == TileVisibility::Missing || (visibility == TileVisibility::Shrouded && !translucent))
            continue;
        // Native object hooks draw the remaining red markers on revealed cells.
        const bool drawRed = red != Mark::None && (visibility == TileVisibility::Shrouded ||
            NeedsRedOverlay(object, kind, red));
        if (!drawSpeech && !drawRed) continue;
        Point2D pixel{};
        if (!ProjectMarker(tactical, world, pixel)) continue;
        pixel.X -= view.X;
        pixel.Y -= view.Y;
        if (drawSpeech) DrawMarkerSprite(surface, palette, shape, 2, &pixel, &bounds);
        if (drawRed)
        {
            if (speech) pixel.X += 30;
            DrawMark(red, surface, &pixel, &bounds);
        }
    }
}
}

extern "C" __declspec(dllexport) DWORD __cdecl UnitMarks_DrawSpeechOverlay(const SyringeRegisters*)
{
    if (!*static_cast<const unsigned char*>(ENGINE_ADDRESS(0xA8ED5Cu))) return 0;
    void* tactical = *static_cast<void**>(ENGINE_ADDRESS(0x887324u));
    void* surface = *static_cast<void**>(ENGINE_ADDRESS(0x88731Cu));
    if (!tactical || !surface) return 0;

    auto view = *static_cast<const RectangleStruct*>(ENGINE_ADDRESS(0x886FA0u));
    auto* vtable = *static_cast<void***>(surface);
    const int width = reinterpret_cast<SurfaceSizeFn>(vtable[0x7Cu / 4u])(surface);
    const int height = reinterpret_cast<SurfaceSizeFn>(vtable[0x80u / 4u])(surface);
    if (view.Width > width) view.Width = width;
    if (view.Height > height) view.Height = height;
    if (view.Width <= 0 || view.Height <= 0) return 0;

    void* palette = *static_cast<void**>(ENGINE_ADDRESS(0x87F6C4u));
    void* shape = *static_cast<void**>(ENGINE_ADDRESS(0xAC1484u));
    if (shape && palette)
    {
        shape = ((ResolveShapeFn)ENGINE_ADDRESS(0x69E580u))(shape);
        if (shape && static_cast<const short*>(shape)[3] < 3) shape = nullptr;
    }
    const bool translucent = IsTranslucentShroud();
    DrawObjectMarkers(*static_cast<const ObjectArray*>(ENGINE_ADDRESS(UnitArrayAddress)),
                      ObjectKind::Vehicle, tactical, surface, palette, shape, view, translucent);
    DrawObjectMarkers(*static_cast<const ObjectArray*>(ENGINE_ADDRESS(BuildingArrayAddress)),
                      ObjectKind::Building, tactical, surface, palette, shape, view, translucent);
    DrawObjectMarkers(*static_cast<const ObjectArray*>(ENGINE_ADDRESS(InfantryArrayAddress)),
                      ObjectKind::Infantry, tactical, surface, palette, shape, view, translucent);
    DrawObjectMarkers(*static_cast<const ObjectArray*>(ENGINE_ADDRESS(AircraftArrayAddress)),
                      ObjectKind::Aircraft, tactical, surface, nullptr, nullptr, view, translucent);

    WorldPoint impacts[MaxImpactMarkers];
    const unsigned count = CollectImpactMarkers(impacts);
    for (unsigned i = 0; i < count; ++i)
    {
        Point2D pixel{};
        // CoordsToClient and DrawSHP both use the composite surface coordinates.
        if (ProjectMarker(tactical, impacts[i], pixel))
            DrawMark(Mark::Danger, surface, &pixel, &view, true);
    }
    return 0;
}

extern "C" __declspec(dllexport) DWORD __cdecl UnitMarks_Draw(const SyringeRegisters* regs)
{
    if (!regs) return 0;
    auto* unit = reinterpret_cast<void*>(regs->esi);
    auto* stack = reinterpret_cast<const char*>(regs->esp);
    auto* bounds = reinterpret_cast<const RectangleStruct*>(regs->ebx);
    if (!unit || !stack || !bounds) return 0;
    const bool speech = HasSpeechMarker(unit, ObjectKind::Vehicle);
    const Mark mark = RedMarker(unit, ObjectKind::Vehicle, speech);
    if (mark == Mark::None || NeedsRedOverlay(unit, ObjectKind::Vehicle, mark) ||
        VisibilityAt(ObjectCoords(unit)) != TileVisibility::Revealed) return 0;
    Point2D location = *reinterpret_cast<const Point2D*>(stack + 0x30u);
    if (speech)
    {
        // The Nautilus and any other speech-marked transport can draw both icons.
        location.X += 30;
    }
    DrawMark(mark, *static_cast<void**>(ENGINE_ADDRESS(0x887314u)),
             &location, bounds);
    return 0;
}

extern "C" __declspec(dllexport) DWORD __cdecl UnitMarks_DrawExtras(const SyringeRegisters* regs)
{
    if (!regs) return 0;
    auto* obj = reinterpret_cast<void*>(regs->ebp);
    auto* stack = reinterpret_cast<const char*>(regs->esp);
    if (!obj || !stack) return 0;
    void** vt = *(void***)obj;
    const bool infantry = vt == ENGINE_ADDRESS(Game::InfantryVtable);
    const bool building = vt == ENGINE_ADDRESS(BuildingVtable);
    const bool aircraft = vt == ENGINE_ADDRESS(AircraftVtable);
    if (!infantry && !building && !aircraft) return 0;
    const unsigned char* bytes = (const unsigned char*)obj;
    if (bytes[InLimboOffset] || !Game::IsAlive(obj)) return 0;

    const auto kind = building ? ObjectKind::Building : infantry ? ObjectKind::Infantry : ObjectKind::Aircraft;
    const Mark mark = RedMarker(obj, kind, HasSpeechMarker(obj, kind));
    if (mark == Mark::None || NeedsRedOverlay(obj, kind, mark) ||
        VisibilityAt(ObjectCoords(obj)) != TileVisibility::Revealed) return 0;
    DrawMark(mark, *static_cast<void**>(ENGINE_ADDRESS(0x887314u)),
             *reinterpret_cast<const Point2D* const*>(stack + 0x9Cu),
             *reinterpret_cast<const RectangleStruct* const*>(stack + 0xA0u));
    return 0;
}

extern "C" __declspec(dllexport) DWORD __cdecl UnitMarks_ReadHero(const SyringeRegisters* regs)
{
    if (!regs || !regs->ecx || !regs->esp) return 0;
    auto* type = reinterpret_cast<const void*>(regs->ecx);
    auto* stack = reinterpret_cast<void* const*>(regs->esp);
    void* ini = stack[1];
    if (ini) LoadHeroRule(type, ini);
    return 0;
}

extern "C" __declspec(dllexport) HRESULT __cdecl SyringeHandshake(SyringeHandshakeInfo* info)
{
    /* Fixed addresses are for this exact YR 1.001 executable. */
    if (!info || info->cbSize < (int)sizeof(SyringeHandshakeInfo) ||
        info->exeFilesize != 4816864u || info->exeTimestamp != 0x3BDF544Eu ||
        info->exeCRC != 0x1B499086u)
        return S_FALSE;
    return S_OK;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(instance);
    return TRUE;
}
