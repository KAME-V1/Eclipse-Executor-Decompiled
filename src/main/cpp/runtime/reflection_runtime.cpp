#include "reflection_runtime.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace r744::reflection {
namespace {

luau::BoundApi* g_api = nullptr;
int g_next_ref = 0;

struct SeenInstance {
    int ref_id = -1;
    std::string class_name;
};

std::unordered_map<uintptr_t, SeenInstance>& seen_instances() {
    static std::unordered_map<uintptr_t, SeenInstance> seen;
    return seen;
}
std::unordered_map<uintptr_t, int>& instance_cache() {
    static std::unordered_map<uintptr_t, int> cache;
    return cache;
}
std::unordered_map<std::string, bool>& scriptable_overrides() {
    static std::unordered_map<std::string, bool> overrides;
    return overrides;
}
std::unordered_map<std::string, int>& hidden_values() {
    static std::unordered_map<std::string, int> values;
    return values;
}
std::unordered_map<std::string, int>& callback_values() {
    static std::unordered_map<std::string, int> values;
    return values;
}

luau::BoundApi& api() { return *g_api; }

[[noreturn]] int fail(State* L, const std::string& message) {
    if (g_api && api().pushstring && api().raise) {
        api().pushstring(L, message.c_str());
        api().raise(L);
    }
    throw std::runtime_error(message);
}

void ensure_api(State* L) {
    if (!g_api) fail(L, "reflection runtime is not bound");
    struct Required {
        const char* name;
        bool present;
    };
    const Required required[] = {
        {"gettop", api().gettop != nullptr},
        {"settop", api().settop != nullptr},
        {"pushvalue", api().pushvalue != nullptr},
        {"remove", api().remove != nullptr},
        {"type", api().type != nullptr},
        {"tolstring", api().tolstring != nullptr},
        {"toboolean", api().toboolean != nullptr},
        {"tonumberx", api().tonumberx != nullptr},
        {"touserdata", api().touserdata != nullptr},
        {"pushnil", api().pushnil != nullptr},
        {"pushnumber", api().pushnumber != nullptr},
        {"pushstring", api().pushstring != nullptr},
        {"pushboolean", api().pushboolean != nullptr},
        {"pushcclosurek", api().pushcclosurek != nullptr},
        {"createtable", api().createtable != nullptr},
        {"getfield", api().getfield != nullptr},
        {"setfield", api().setfield != nullptr},
        {"rawget", api().rawget != nullptr},
        {"rawset", api().rawset != nullptr},
        {"pcall", api().pcall != nullptr},
        {"raise", api().raise != nullptr},
        {"rawequal", api().rawequal != nullptr},
        {"next", api().next != nullptr},
        {"getmetatable", api().getmetatable != nullptr},
        {"setmetatable", api().setmetatable != nullptr},
        {"newuserdata", api().newuserdata != nullptr},
    };
    for (const Required& entry : required) {
        if (!entry.present)
            fail(L, std::string("bound function is not available: ") + entry.name);
    }
}

int abs_index(State* L, int index) {
    if (index > 0 || index <= luau::kRegistryIndex) return index;
    return api().gettop(L) + index + 1;
}

std::string type_name(State* L, int index) {
    switch (api().type(L, index)) {
        case luau::kTypeNil: return "nil";
        case luau::kTypeBoolean: return "boolean";
        case luau::kTypeNumber: return "number";
        case luau::kTypeString: return "string";
        case luau::kTypeTable: return "table";
        case luau::kTypeFunction: return "function";
        case luau::kTypeUserdata: return "userdata";
        case luau::kTypeThread: return "thread";
        case luau::kTypeVector: return "vector";
        default: return "none";
    }
}

std::string check_string(State* L, int index, const char* what) {
    if (api().type(L, index) != luau::kTypeString)
        fail(L, std::string("expected ") + what + ", got " + type_name(L, index));
    std::size_t len = 0;
    const char* text = api().tolstring(L, index, &len);
    return std::string(text ? text : "", text ? len : 0);
}

int index_helper(State* L) {
    std::size_t len = 0;
    const char* key = api().tolstring(L, 2, &len);
    if (!key) fail(L, "expected string key");
    api().getfield(L, 1, key);
    return 1;
}

int set_helper(State* L) {
    std::size_t len = 0;
    const char* key = api().tolstring(L, 2, &len);
    if (!key) fail(L, "expected string key");
    api().pushvalue(L, 3);
    api().setfield(L, 1, key);
    return 0;
}

bool try_getfield(State* L, int index, const char* name) {
    int target = abs_index(L, index);
    api().pushcclosurek(L, index_helper, "__index", 0, nullptr);
    api().pushvalue(L, target);
    api().pushstring(L, name);
    if (api().pcall(L, 2, 1, 0) != luau::kOk) {
        api().settop(L, -2);
        return false;
    }
    return true;
}

bool try_setfield(State* L, int index, const char* name, int value_index) {
    int target = abs_index(L, index);
    int value = abs_index(L, value_index);
    api().pushcclosurek(L, set_helper, "__newindex", 0, nullptr);
    api().pushvalue(L, target);
    api().pushstring(L, name);
    api().pushvalue(L, value);
    if (api().pcall(L, 3, 0, 0) != luau::kOk) {
        api().settop(L, -2);
        return false;
    }
    return true;
}

bool call_at(State* L, int fn_index, const std::vector<int>& args, int nresults) {
    int fn = abs_index(L, fn_index);
    std::vector<int> absolute;
    absolute.reserve(args.size());
    for (int arg : args) absolute.push_back(abs_index(L, arg));
    api().pushvalue(L, fn);
    for (int arg : absolute) api().pushvalue(L, arg);
    if (api().pcall(L, static_cast<int>(absolute.size()), nresults, 0) != luau::kOk) {
        api().settop(L, -2);
        return false;
    }
    return true;
}

bool call_method(State* L, int index, const char* name,
                 const std::vector<int>& args, int nresults) {
    int target = abs_index(L, index);
    if (!try_getfield(L, target, name)) return false;
    if (api().type(L, -1) != luau::kTypeFunction) {
        api().settop(L, -2);
        return false;
    }
    std::vector<int> all;
    all.push_back(target);
    for (int arg : args) all.push_back(abs_index(L, arg));
    int fn = api().gettop(L);
    if (!call_at(L, fn, all, nresults)) {
        api().settop(L, -2);
        return false;
    }
    if (nresults > 0) api().remove(L, api().gettop(L) - nresults);
    else api().settop(L, -2);
    return true;
}

int refs_table(State* L) {
    api().getfield(L, luau::kRegistryIndex, "eclipse.reflection.refs");
    if (api().type(L, -1) == luau::kTypeTable) return api().gettop(L);
    api().settop(L, -2);
    api().createtable(L, 0, 64);
    api().pushvalue(L, -1);
    api().setfield(L, luau::kRegistryIndex, "eclipse.reflection.refs");
    return api().gettop(L);
}

int store_ref(State* L, int index) {
    int value = abs_index(L, index);
    int table = refs_table(L);
    int id = ++g_next_ref;
    api().pushnumber(L, id);
    api().pushvalue(L, value);
    api().rawset(L, table);
    api().settop(L, table - 1);
    return id;
}

bool push_ref(State* L, int id) {
    if (id < 0) {
        api().pushnil(L);
        return false;
    }
    int table = refs_table(L);
    api().pushnumber(L, id);
    api().rawget(L, table);
    api().remove(L, table);
    return api().type(L, -1) != luau::kTypeNil;
}

void erase_ref(State* L, int id) {
    if (id < 0) return;
    int table = refs_table(L);
    api().pushnumber(L, id);
    api().pushnil(L);
    api().rawset(L, table);
    api().settop(L, table - 1);
}

struct CloneData {
    uintptr_t key = 0;
    int ref_id = -1;
};

bool is_clone(State* L, int index, CloneData* out = nullptr) {
    int target = abs_index(L, index);
    if (api().type(L, target) != luau::kTypeUserdata) return false;
    if (!api().getmetatable(L, target)) return false;
    bool marked = false;
    if (try_getfield(L, -1, "eclipse.reflection.clone")) {
        marked = api().toboolean(L, -1) != 0;
        api().settop(L, -2);
    }
    api().settop(L, -2);
    if (marked && out) {
        auto* data = static_cast<CloneData*>(api().touserdata(L, target));
        if (data) *out = *data;
    }
    return marked;
}

int push_unwrapped(State* L, int index) {
    int target = abs_index(L, index);
    CloneData clone;
    if (is_clone(L, target, &clone)) {
        if (!push_ref(L, clone.ref_id)) {
            api().settop(L, -2);
            api().pushvalue(L, target);
        }
    } else {
        api().pushvalue(L, target);
    }
    return api().gettop(L);
}

uintptr_t instance_key(State* L, int index) {
    int target = abs_index(L, index);
    CloneData clone;
    if (is_clone(L, target, &clone)) return clone.key;
    if (api().instancecachekey) {
        void* key = api().instancecachekey(L, target);
        if (key) return reinterpret_cast<uintptr_t>(key);
    }
    return reinterpret_cast<uintptr_t>(api().touserdata(L, target));
}

bool probe_string(State* L, int index, const char* name, std::string& out) {
    if (!try_getfield(L, index, name)) return false;
    bool ok = api().type(L, -1) == luau::kTypeString;
    if (ok) out = check_string(L, -1, name);
    api().settop(L, -2);
    return ok && !out.empty();
}

bool is_instance(State* L, int index, std::string* class_name = nullptr) {
    int target = abs_index(L, index);
    if (api().type(L, target) != luau::kTypeUserdata) return false;
    int unwrapped = push_unwrapped(L, target);
    std::string cls;
    std::string name;
    bool ok = probe_string(L, unwrapped, "ClassName", cls) &&
              probe_string(L, unwrapped, "Name", name);
    if (ok) {
        if (!try_getfield(L, unwrapped, "Parent")) {
            ok = false;
        } else {
            int parent_type = api().type(L, -1);
            ok = parent_type == luau::kTypeNil ||
                 parent_type == luau::kTypeUserdata;
            api().settop(L, -2);
        }
    }
    api().settop(L, unwrapped - 1);
    if (ok && class_name) *class_name = cls;
    return ok;
}

uintptr_t check_instance(State* L, int index, const char* what,
                         std::string* class_name = nullptr) {
    if (!is_instance(L, index, class_name))
        fail(L, std::string("expected ") + what + ", got " + type_name(L, index));
    return instance_key(L, index);
}

void remember_instance(State* L, int index, const std::string& class_name) {
    uintptr_t key = instance_key(L, index);
    if (!key) return;
    auto& seen = seen_instances();
    auto it = seen.find(key);
    if (it == seen.end()) {
        int unwrapped = push_unwrapped(L, index);
        int ref_id = store_ref(L, unwrapped);
        api().settop(L, unwrapped - 1);
        seen.emplace(key, SeenInstance{ref_id, class_name});
    } else if (!class_name.empty()) {
        it->second.class_name = class_name;
    }
}

bool parent_is_nil(State* L, int index) {
    int unwrapped = push_unwrapped(L, index);
    bool nil = true;
    if (try_getfield(L, unwrapped, "Parent")) {
        nil = api().type(L, -1) == luau::kTypeNil;
        api().settop(L, -2);
    }
    api().settop(L, unwrapped - 1);
    return nil;
}

std::string member_key(uintptr_t key, const std::string& property) {
    return std::to_string(key) + "|" + property;
}

const char* const kPropertyNames[] = {
    "Name", "ClassName", "Parent", "Archivable", "DataCost", "UniqueId",
    "RobloxLocked", "Tags", "Attributes", "SourceAssetId", "Sandboxed",
    "Capabilities", "PrimaryPart", "WorldPivot", "ModelStreamingMode",
    "LevelOfDetail", "Scale", "MeshSize", "TextureID", "MeshId",
    "DoubleSided", "CollisionFidelity", "RenderFidelity", "FluidFidelity",
    "Size", "Position", "Orientation", "Rotation", "CFrame", "Velocity",
    "AssemblyLinearVelocity", "AssemblyAngularVelocity", "Anchored",
    "CanCollide", "CanQuery", "CanTouch", "CastShadow", "Locked",
    "Massless", "Material", "MaterialVariant", "Color", "BrickColor",
    "Transparency", "Reflectance", "Shape", "TopSurface", "BottomSurface",
    "FrontSurface", "BackSurface", "LeftSurface", "RightSurface",
    "CustomPhysicalProperties", "CurrentPhysicalProperties", "Density",
    "Friction", "Elasticity", "FrictionWeight", "ElasticityWeight",
    "RootPriority", "CollisionGroup", "AudioCanCollide", "EnableFluidForces",
    "ReceiveAge", "NetworkOwnerV3", "ExtentsCFrame", "ExtentsSize",
    "PivotOffset", "Origin", "WorldPosition", "WorldOrientation",
    "Visible", "ZIndex", "LayoutOrder", "AnchorPoint", "AutomaticSize",
    "SizeConstraint", "BorderSizePixel", "BorderColor3", "BorderMode",
    "BackgroundColor3", "BackgroundTransparency", "ClipsDescendants",
    "Active", "Selectable", "SelectionOrder", "SelectionGroup",
    "NextSelectionUp", "NextSelectionDown", "NextSelectionLeft",
    "NextSelectionRight", "Rotation", "GuiState", "Interactable",
    "Text", "TextColor3", "TextTransparency", "TextSize", "Font",
    "FontFace", "TextScaled", "TextWrapped", "TextXAlignment",
    "TextYAlignment", "TextStrokeColor3", "TextStrokeTransparency",
    "LineHeight", "RichText", "MaxVisibleGraphemes", "ContentText",
    "TextBounds", "TextFits", "AutoButtonColor", "Modal", "Selected",
    "Image", "ImageColor3", "ImageTransparency", "ImageRectOffset",
    "ImageRectSize", "ScaleType", "SliceCenter", "SliceScale", "TileSize",
    "ResampleMode", "PlaceholderText", "PlaceholderColor3", "ClearTextOnFocus",
    "MultiLine", "ShowNativeInput", "TextEditable", "CursorPosition",
    "SelectionStart", "CanvasSize", "CanvasPosition", "ScrollBarThickness",
    "ScrollBarImageColor3", "ScrollBarImageTransparency", "ScrollingEnabled",
    "ScrollingDirection", "ElasticBehavior", "HorizontalScrollBarInset",
    "VerticalScrollBarInset", "AbsoluteSize", "AbsolutePosition",
    "AbsoluteRotation", "AbsoluteCanvasSize", "IgnoreGuiInset",
    "DisplayOrder", "Enabled", "ResetOnSpawn", "SafeAreaCompatibility",
    "ScreenInsets", "ClipToDeviceSafeArea", "DeviceSafeInsets",
    "AlwaysOnTop", "LightInfluence", "MaxDistance", "StudsOffset",
    "StudsOffsetWorldSpace", "SizeOffset", "ExtentsOffset",
    "ExtentsOffsetWorldSpace", "PlayerToHideFrom", "Adornee",
    "Health", "MaxHealth", "WalkSpeed", "JumpPower", "JumpHeight",
    "UseJumpPower", "HipHeight", "AutoRotate", "PlatformStand", "Sit",
    "Jump", "BreakJointsOnDeath", "RequiresNeck", "DisplayName",
    "DisplayDistanceType", "HealthDisplayDistance", "NameDisplayDistance",
    "NameOcclusion", "HealthDisplayType", "RigType", "MoveDirection",
    "WalkToPoint", "WalkToPart", "TargetPoint", "FloorMaterial",
    "RootPart", "LeftLeg", "RightLeg", "LeftArm", "RightArm", "Torso",
    "Head", "EvaluateStateMachine", "AutomaticScalingEnabled",
    "BodyDepthScale", "BodyHeightScale", "BodyWidthScale", "HeadScale",
    "BodyTypeScale", "BodyProportionScale", "BackAccessory",
    "FaceAccessory", "FrontAccessory", "HairAccessory", "HatAccessory",
    "NeckAccessory", "ShouldersAccessory", "WaistAccessory",
    "ClimbAnimation", "FallAnimation", "IdleAnimation", "JumpAnimation",
    "RunAnimation", "SwimAnimation", "WalkAnimation", "MoodAnimation",
    "HeadColor", "LeftArmColor", "LeftLegColor", "RightArmColor",
    "RightLegColor", "TorsoColor", "ShirtTemplate", "PantsTemplate",
    "Graphic", "Texture", "StudsPerTileU", "StudsPerTileV", "OffsetStudsU",
    "OffsetStudsV", "Face", "Shiny", "Specular", "Color3", "Offset",
    "Brightness", "Range", "Angle", "Shadows", "Spread", "Speed",
    "Direction", "Rate", "Lifetime", "Acceleration", "Drag", "LockedToPart",
    "VelocityInheritance", "EmissionDirection", "Enabled", "Heat",
    "RiseVelocity", "Size", "SecondaryColor", "Opacity", "TimeScale",
    "FlipbookLayout", "FlipbookFramerate", "FlipbookMode",
    "FlipbookStartRandom", "Squash", "TextureLength", "TextureMode",
    "TextureSpeed", "Width0", "Width1", "ZOffset", "LightEmission",
    "LightInfluence", "Attachment0", "Attachment1", "CurveSize0",
    "CurveSize1", "FaceCamera", "Segments", "Thickness",
    "SoundId", "Volume", "Pitch", "PlaybackSpeed", "Playing", "Looped",
    "TimePosition", "TimeLength", "IsLoaded", "IsPlaying", "IsPaused",
    "RollOffMode", "RollOffMaxDistance", "RollOffMinDistance",
    "EmitterSize", "SoundGroup", "PlaybackRegionsEnabled",
    "PlaybackRegion", "LoopRegion", "PlayOnRemove",
    "CameraType", "CameraSubject", "FieldOfView", "FieldOfViewMode",
    "Focus", "CFrame", "HeadLocked", "HeadScale", "DiagonalFieldOfView",
    "MaxAxisFieldOfView", "ViewportSize", "NearPlaneZ", "FarPlaneZ",
    "Ambient", "OutdoorAmbient", "Brightness", "ClockTime", "GeographicLatitude",
    "TimeOfDay", "FogColor", "FogEnd", "FogStart", "GlobalShadows",
    "ShadowSoftness", "EnvironmentDiffuseScale", "EnvironmentSpecularScale",
    "Technology", "ExposureCompensation", "ColorShift_Bottom",
    "ColorShift_Top", "SkyboxBk", "SkyboxDn", "SkyboxFt", "SkyboxLf",
    "SkyboxRt", "SkyboxUp", "CelestialBodiesShown", "MoonAngularSize",
    "MoonTextureId", "SunAngularSize", "SunTextureId", "StarCount",
    "Density", "Offset", "Color", "Decay", "Glare", "Haze", "Atmosphere",
    "Intensity", "Threshold", "Size", "Saturation", "Contrast", "TintColor",
    "DepthOfField", "FarIntensity", "FocusDistance", "InFocusRadius",
    "NearIntensity", "SunRays", "Spread", "Enabled",
    "Gravity", "FallenPartsDestroyHeight", "AllowThirdPartySales",
    "StreamingEnabled", "StreamingMinRadius", "StreamingTargetRadius",
    "StreamingPauseMode", "PhysicsSteppingMethod", "SignalBehavior",
    "TouchEventsUseCollisionGroups", "Terrain", "CurrentCamera",
    "DistributedGameTime", "PlaceId", "PlaceVersion", "GameId",
    "CreatorId", "CreatorType", "JobId", "PrivateServerId",
    "PrivateServerOwnerId", "VIPServerId", "VIPServerOwnerId",
    "ProductInfo", "CharacterAutoLoads", "RespawnTime",
    "LoadDefaultChat", "EnableBubbleChat", "BubbleChatEnabled",
    "ChatVersion", "ClassicChatEnabled", "BubbleChatSettings",
    "MaxPlayers", "PreferredPlayers", "RespectFilteringEnabled",
    "FilteringEnabled", "Character", "Team", "TeamColor", "Neutral",
    "UserId", "AccountAge", "DisplayName", "MembershipType",
    "FollowUserId", "OsPlatform", "LocaleId", "DevCameraOcclusionMode",
    "DevComputerCameraMode", "DevComputerMovementMode", "DevEnableMouseLock",
    "DevTouchCameraMode", "DevTouchMovementMode", "AutoJumpEnabled",
    "CameraMaxZoomDistance", "CameraMinZoomDistance", "CameraMode",
    "EnableMouseLockOption", "HealthDisplayDistance", "NameDisplayDistance",
    "ReplicationFocus", "SimulationRadius", "MaxSimulationRadius",
    "PhysicsRepRootPart", "LocalPlayer", "PlayerGui", "Backpack",
    "PlayerScripts", "StarterGear", "Mouse", "CharacterAppearanceId",
    "CanLoadCharacterAppearance", "HasAppearanceLoaded",
    "ToolTip", "RequiresHandle", "CanBeDropped", "ManualActivationOnly",
    "Enabled", "Grip", "GripPos", "GripRight", "GripUp", "GripForward",
    "TextureId", "AnimationId", "Priority", "Length", "IsPlaying",
    "Looped", "Speed", "TimePosition", "WeightCurrent", "WeightTarget",
    "MarkerReached", "KeyframeReached", "Stopped", "DidLoop",
    "Disabled", "Source", "LinkedSource", "RunContext", "Actor",
    "MaxActivationDistance", "CursorIcon", "MouseIcon", "ActionText",
    "ObjectText", "HoldDuration", "KeyboardKeyCode", "GamepadKeyCode",
    "RequiresLineOfSight", "Style", "ClickablePrompt", "Exclusivity",
    "MaxActivationDistance", "Enabled", "Hidden", "Archivable",
    "Value", "StringValue", "NumberValue", "BoolValue", "ObjectValue",
    "Color3Value", "Vector3Value", "CFrameValue", "IntValue",
    "BrickColorValue", "RayValue", "Duration", "BlastPressure",
    "BlastRadius", "DestroyJointRadiusPercent", "ExplosionType",
    "Position", "Visible", "TimeScale", "FreeLength", "Length",
    "MaxLength", "MinLength", "Restitution", "Stiffness", "Damping",
    "MaxForce", "MaxTorque", "Responsiveness", "RigidityEnabled",
    "LimitsEnabled", "LowerAngle", "UpperAngle", "AngularSpeed",
    "ServoMaxTorque", "TargetAngle", "CurrentAngle", "InclinationAngle",
    "TwistLimitsEnabled", "TwistLowerAngle", "TwistUpperAngle",
    "ConeAngle", "AngularVelocity", "RelativeTo", "ApplyAtCenterOfMass",
    "Force", "Torque", "Velocity", "MaxVelocity", "P", "D",
    "AttachmentPoint", "Axis", "SecondaryAxis", "CFrame", "WorldCFrame",
    "WorldAxis", "WorldSecondaryAxis", "Visible", "Part0", "Part1",
    "C0", "C1", "Transform", "CurrentAngle", "DesiredAngle",
    "MaxVelocity", "MaxForce", "F1", "F2", "F3", "F4",
    "BaseTextureId", "OverlayTextureId", "ColorMap", "MetalnessMap",
    "NormalMap", "RoughnessMap", "TexturePack", "MaterialPattern",
    "SpawnLocation", "AllowTeamChangeOnTouch", "Duration", "Neutral",
    "TeamColor", "Enabled", "HeadsUpDisplay", "MaxSteerAngle",
    "Steer", "SteerFloat", "Throttle", "ThrottleFloat", "Torque",
    "TurnSpeed", "MaxSpeed", "Occupant", "Seat", "Disabled",
    "WaterColor", "WaterReflectance", "WaterTransparency", "WaterWaveSize",
    "WaterWaveSpeed", "Decoration", "MaterialColors", "MaxExtents",
    "SmoothGrid", "PhysicsGrid", "IsSmooth", "IsLocked",
    "HttpEnabled", "AllowInsertFreeAssets", "AllowInsertFreeModels",
    "AllowLocalScriptInsert", "AllowInsertModels", "AllowInsertScripts",
    "InsertFreeAssets", "InsertFreeModels", "LoadStringEnabled",
    "Lua", "OnInvoke", "OnServerInvoke", "OnClientInvoke",
    "FireAllClients", "FireClient", "FireServer",
};

const char* const kHiddenPropertyNames[] = {
    "DataCost", "RobloxLocked", "UniqueId", "SourceAssetId", "Sandboxed",
    "Capabilities", "ReceiveAge", "NetworkOwnerV3", "SimulationRadius",
    "MaxSimulationRadius", "PhysicsRepRootPart", "ReplicationFocus",
    "ExtentsCFrame", "ExtentsSize", "MeshSize", "Source", "LinkedSource",
    "OnInvoke", "OnServerInvoke", "OnClientInvoke", "Hidden",
    "PlayerToHideFrom", "AbsoluteSize", "AbsolutePosition",
    "AbsoluteRotation", "AbsoluteCanvasSize", "TextBounds", "TextFits",
    "ContentText", "IsLoaded", "TimeLength", "Length", "Occupant",
    "RootPart", "MoveDirection", "FloorMaterial", "GuiState",
    "DistributedGameTime", "JobId", "PrivateServerId",
    "PrivateServerOwnerId", "VIPServerId", "VIPServerOwnerId",
    "CharacterAppearanceId", "HasAppearanceLoaded", "OsPlatform",
    "FollowUserId", "MembershipType", "AccountAge",
};

bool is_hidden_candidate(const std::string& property) {
    for (const char* name : kHiddenPropertyNames)
        if (property == name) return true;
    return false;
}

bool readable_property(State* L, int index, const std::string& property) {
    int unwrapped = push_unwrapped(L, index);
    bool ok = try_getfield(L, unwrapped, property.c_str());
    if (ok && api().type(L, -1) == luau::kTypeFunction) ok = false;
    if (api().gettop(L) >= unwrapped + 1) api().settop(L, -2);
    api().settop(L, unwrapped - 1);
    return ok;
}

bool scriptable_impl(State* L, int index, uintptr_t key,
                     const std::string& property) {
    auto it = scriptable_overrides().find(member_key(key, property));
    if (it != scriptable_overrides().end()) return it->second;
    if (hidden_values().count(member_key(key, property))) return false;
    if (!readable_property(L, index, property)) return false;
    return !is_hidden_candidate(property);
}

struct Collected {
    uintptr_t key = 0;
    int ref_id = -1;
    std::string class_name;
    bool parent_nil = false;
    bool is_game = false;
};

struct Collector {
    std::vector<Collected> items;
    std::unordered_map<uintptr_t, std::size_t> by_key;
    std::size_t scanned = 0;
    std::size_t probed = 0;

    void add(State* L, int index, bool is_game = false) {
        if (items.size() >= 200000 || probed >= 200000) return;
        ++probed;
        std::string class_name;
        if (!is_instance(L, index, &class_name)) return;
        uintptr_t key = instance_key(L, index);
        if (!key) return;
        auto it = by_key.find(key);
        if (it != by_key.end()) {
            if (is_game) items[it->second].is_game = true;
            return;
        }
        remember_instance(L, index, class_name);
        Collected entry;
        entry.key = key;
        entry.ref_id = seen_instances()[key].ref_id;
        entry.class_name = class_name;
        entry.parent_nil = parent_is_nil(L, index);
        entry.is_game = is_game;
        by_key.emplace(key, items.size());
        items.push_back(std::move(entry));
    }

    void scan_table(State* L, int index, int depth) {
        int table = abs_index(L, index);
        if (api().type(L, table) != luau::kTypeTable) return;
        api().pushnil(L);
        while (api().next(L, table) != 0) {
            if (++scanned > 60000) {
                api().settop(L, -3);
                return;
            }
            int value = api().gettop(L);
            int key_index = value - 1;
            std::string key_name;
            if (api().type(L, key_index) == luau::kTypeString)
                key_name = check_string(L, key_index, "key");
            bool ours = key_name.rfind("eclipse.reflection.", 0) == 0;
            if (!ours && api().type(L, value) == luau::kTypeUserdata) {
                add(L, value);
            } else if (!ours && depth < 1 &&
                       api().type(L, value) == luau::kTypeTable) {
                scan_table(L, value, depth + 1);
            }
            api().settop(L, value - 1);
        }
    }
};

std::vector<Collected> collect_all(State* L) {
    Collector collector;
    api().getfield(L, luau::kGlobalsIndex, "game");
    if (api().type(L, -1) != luau::kTypeUserdata) {
        api().settop(L, -2);
        api().getfield(L, luau::kGlobalsIndex, "Game");
    }
    if (api().type(L, -1) == luau::kTypeUserdata) {
        int game = api().gettop(L);
        collector.add(L, game, true);
        if (call_method(L, game, "GetDescendants", {}, 1)) {
            int descendants = api().gettop(L);
            if (api().type(L, descendants) == luau::kTypeTable) {
                api().pushnil(L);
                while (api().next(L, descendants) != 0) {
                    int value = api().gettop(L);
                    if (api().type(L, value) == luau::kTypeUserdata)
                        collector.add(L, value);
                    api().settop(L, value - 1);
                }
            }
            api().settop(L, descendants - 1);
        }
        api().settop(L, game - 1);
    } else {
        api().settop(L, -2);
    }

    api().pushvalue(L, luau::kRegistryIndex);
    collector.scan_table(L, api().gettop(L), 0);
    api().settop(L, -2);
    api().pushvalue(L, luau::kGlobalsIndex);
    collector.scan_table(L, api().gettop(L), 0);
    api().settop(L, -2);

    std::vector<std::pair<uintptr_t, int>> remembered;
    for (const auto& [key, seen] : seen_instances())
        remembered.emplace_back(key, seen.ref_id);
    for (const auto& [key, ref_id] : remembered) {
        (void)key;
        if (push_ref(L, ref_id) &&
            api().type(L, -1) == luau::kTypeUserdata)
            collector.add(L, api().gettop(L));
        api().settop(L, -2);
    }
    return std::move(collector.items);
}

int push_instance_array(State* L, const std::vector<Collected>& items,
                        const std::string& class_filter, int parent_filter) {
    std::vector<const Collected*> selected;
    for (const Collected& item : items) {
        if (!class_filter.empty() && item.class_name != class_filter) continue;
        if (parent_filter == 0 && item.parent_nil && !item.is_game) continue;
        if (parent_filter == 1 && (!item.parent_nil || item.is_game)) continue;
        selected.push_back(&item);
    }
    api().createtable(L, static_cast<int>(selected.size()), 0);
    int table = api().gettop(L);
    int index = 1;
    for (const Collected* item : selected) {
        api().pushnumber(L, index++);
        if (!push_ref(L, item->ref_id)) {
            api().settop(L, -3);
            --index;
            continue;
        }
        api().rawset(L, table);
    }
    return 1;
}

int clone_index(State* L) {
    CloneData clone;
    if (!is_clone(L, 1, &clone)) fail(L, "expected cloned instance");
    std::string key = check_string(L, 2, "string");
    if (!push_ref(L, clone.ref_id)) {
        api().settop(L, -2);
        fail(L, "cloned instance is no longer available");
    }
    int original = api().gettop(L);
    api().getfield(L, original, key.c_str());
    if (api().type(L, -1) == luau::kTypeFunction) {
        int fn = api().gettop(L);
        api().pushvalue(L, original);
        api().pushvalue(L, fn);
        api().pushcclosurek(
            L,
            [](State* inner) {
                int top = api().gettop(inner);
                api().pushvalue(inner, luau::upvalue_index(2));
                api().pushvalue(inner, luau::upvalue_index(1));
                for (int i = 2; i <= top; ++i) api().pushvalue(inner, i);
                int nargs = top;
                if (api().pcall(inner, nargs, -1, 0) != luau::kOk)
                    return api().raise(inner);
                return api().gettop(inner) - top;
            },
            key.c_str(), 2, nullptr);
        api().remove(L, fn);
        api().remove(L, original);
        return 1;
    }
    api().remove(L, original);
    return 1;
}

int clone_newindex(State* L) {
    CloneData clone;
    if (!is_clone(L, 1, &clone)) fail(L, "expected cloned instance");
    std::string key = check_string(L, 2, "string");
    if (!push_ref(L, clone.ref_id)) {
        api().settop(L, -2);
        fail(L, "cloned instance is no longer available");
    }
    int original = api().gettop(L);
    api().pushvalue(L, 3);
    api().setfield(L, original, key.c_str());
    api().settop(L, original - 1);
    return 0;
}

int clone_tostring(State* L) {
    CloneData clone;
    if (is_clone(L, 1, &clone) && push_ref(L, clone.ref_id)) {
        int original = api().gettop(L);
        std::string name;
        if (probe_string(L, original, "Name", name)) {
            api().settop(L, original - 1);
            api().pushstring(L, name.c_str());
            return 1;
        }
        api().settop(L, original - 1);
    } else {
        api().settop(L, -2);
    }
    api().pushstring(L, "Instance");
    return 1;
}

int clone_metatable(State* L) {
    api().getfield(L, luau::kRegistryIndex, "eclipse.reflection.clone_mt");
    if (api().type(L, -1) == luau::kTypeTable) return api().gettop(L);
    api().settop(L, -2);
    api().createtable(L, 0, 6);
    int table = api().gettop(L);
    api().pushboolean(L, 1);
    api().setfield(L, table, "eclipse.reflection.clone");
    api().pushstring(L, "Instance");
    api().setfield(L, table, "__type");
    api().pushstring(L, "The metatable is locked");
    api().setfield(L, table, "__metatable");
    api().pushcclosurek(L, clone_index, "__index", 0, nullptr);
    api().setfield(L, table, "__index");
    api().pushcclosurek(L, clone_newindex, "__newindex", 0, nullptr);
    api().setfield(L, table, "__newindex");
    api().pushcclosurek(L, clone_tostring, "__tostring", 0, nullptr);
    api().setfield(L, table, "__tostring");
    api().pushvalue(L, table);
    api().setfield(L, luau::kRegistryIndex, "eclipse.reflection.clone_mt");
    return table;
}

void push_local_player(State* L) {
    api().getfield(L, luau::kGlobalsIndex, "game");
    if (api().type(L, -1) == luau::kTypeUserdata) {
        int game = api().gettop(L);
        if (try_getfield(L, game, "Players")) {
            int players = api().gettop(L);
            if (try_getfield(L, players, "LocalPlayer")) {
                api().remove(L, players);
                api().remove(L, game);
                return;
            }
            api().settop(L, players - 1);
        }
        api().settop(L, game - 1);
    } else {
        api().settop(L, -2);
    }
    api().pushnil(L);
}

int fire_signal(State* L, int signal_index, const std::vector<int>& args) {
    int signal = abs_index(L, signal_index);
    std::vector<int> absolute;
    for (int arg : args) absolute.push_back(abs_index(L, arg));

    api().getfield(L, luau::kGlobalsIndex, "getconnections");
    if (api().type(L, -1) == luau::kTypeFunction) {
        int fn = api().gettop(L);
        if (call_at(L, fn, {signal}, 1)) {
            int connections = api().gettop(L);
            int fired = 0;
            if (api().type(L, connections) == luau::kTypeTable) {
                api().pushnil(L);
                while (api().next(L, connections) != 0) {
                    int connection = api().gettop(L);
                    if (try_getfield(L, connection, "Fire") &&
                        api().type(L, -1) == luau::kTypeFunction) {
                        int fire = api().gettop(L);
                        std::vector<int> call_args;
                        call_args.push_back(connection);
                        call_args.insert(call_args.end(), absolute.begin(),
                                         absolute.end());
                        if (call_at(L, fire, call_args, 0)) ++fired;
                        api().settop(L, fire - 1);
                    } else if (api().gettop(L) >= connection + 1) {
                        api().settop(L, connection);
                    }
                    api().settop(L, connection - 1);
                }
            }
            api().settop(L, connections - 1);
            api().settop(L, fn - 1);
            return fired;
        }
        api().settop(L, fn - 1);
    } else {
        api().settop(L, -2);
    }

    api().getfield(L, luau::kGlobalsIndex, "firesignal");
    if (api().type(L, -1) == luau::kTypeFunction) {
        int fn = api().gettop(L);
        std::vector<int> call_args;
        call_args.push_back(signal);
        call_args.insert(call_args.end(), absolute.begin(), absolute.end());
        bool ok = call_at(L, fn, call_args, 0);
        api().settop(L, fn - 1);
        return ok ? 1 : 0;
    }
    api().settop(L, -2);

    if (try_getfield(L, signal, "Fire")) {
        if (api().type(L, -1) == luau::kTypeFunction) {
            int fn = api().gettop(L);
            std::vector<int> call_args;
            call_args.push_back(signal);
            call_args.insert(call_args.end(), absolute.begin(), absolute.end());
            bool ok = call_at(L, fn, call_args, 0);
            api().settop(L, fn - 1);
            return ok ? 1 : 0;
        }
        api().settop(L, -2);
    }
    return -1;
}

int fire_instance_signal(State* L, const char* expected_class,
                         const char* signal_name, int arg_index,
                         bool local_player_arg) {
    std::string class_name;
    uintptr_t key = check_instance(L, 1, expected_class, &class_name);
    remember_instance(L, 1, class_name);
    (void)key;
    int unwrapped = push_unwrapped(L, 1);
    if (!try_getfield(L, unwrapped, signal_name)) {
        api().settop(L, unwrapped - 1);
        fail(L, std::string("expected ") + expected_class + ", got " + class_name);
    }
    int signal = api().gettop(L);
    int argument = 0;
    if (local_player_arg) {
        push_local_player(L);
        argument = api().gettop(L);
    } else {
        argument = abs_index(L, arg_index);
    }
    int fired = fire_signal(L, signal, {argument});
    api().settop(L, unwrapped - 1);
    if (fired < 0)
        fail(L, "signal firing is not bound: getconnections/firesignal unavailable");
    return 0;
}

void check_optional_number(State* L, int index, const char* what) {
    int type = api().type(L, index);
    if (type == luau::kTypeNone || type == luau::kTypeNil) return;
    int is_number = 0;
    api().tonumberx(L, index, &is_number);
    if (!is_number)
        fail(L, std::string("expected ") + what + ", got " + type_name(L, index));
}

}

void bind(luau::BoundApi& bound_api) { g_api = &bound_api; }
bool bound() { return g_api != nullptr; }
std::size_t remembered_instances() { return seen_instances().size(); }

void reset(State* L) {
    if (L && g_api && api().pushnil && api().setfield) {
        api().pushnil(L);
        api().setfield(L, luau::kRegistryIndex, "eclipse.reflection.refs");
    }
    seen_instances().clear();
    instance_cache().clear();
    scriptable_overrides().clear();
    hidden_values().clear();
    callback_values().clear();
    g_next_ref = 0;
}

int getinstances(State* L) {
    ensure_api(L);
    return push_instance_array(L, collect_all(L), "", 0);
}

int getnilinstances(State* L) {
    ensure_api(L);
    return push_instance_array(L, collect_all(L), "", 1);
}

int getinstancesbyclass(State* L) {
    ensure_api(L);
    std::string class_name = check_string(L, 1, "string");
    return push_instance_array(L, collect_all(L), class_name, -1);
}

int cloneref(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    remember_instance(L, 1, class_name);
    int unwrapped = push_unwrapped(L, 1);
    int ref_id = store_ref(L, unwrapped);
    api().settop(L, unwrapped - 1);
    void* memory = api().newuserdata(L, sizeof(CloneData), 0);
    if (!memory) fail(L, "userdata allocation is not bound");
    auto* data = new (memory) CloneData();
    data->key = key;
    data->ref_id = ref_id;
    int clone = api().gettop(L);
    int metatable = clone_metatable(L);
    api().setmetatable(L, clone);
    api().settop(L, metatable - 1);
    return 1;
}

int compareinstances(State* L) {
    ensure_api(L);
    bool same = false;
    if (is_instance(L, 1) && is_instance(L, 2)) {
        uintptr_t a = instance_key(L, 1);
        uintptr_t b = instance_key(L, 2);
        same = (a != 0 && a == b) || api().rawequal(L, 1, 2) != 0;
        std::string class_a;
        std::string class_b;
        if (is_instance(L, 1, &class_a)) remember_instance(L, 1, class_a);
        if (is_instance(L, 2, &class_b)) remember_instance(L, 2, class_b);
    }
    api().pushboolean(L, same ? 1 : 0);
    return 1;
}

int getinstancecache(State* L) {
    ensure_api(L);
    api().createtable(L, 0, static_cast<int>(seen_instances().size()));
    int table = api().gettop(L);
    for (const auto& [key, seen] : seen_instances()) {
        if (!push_ref(L, seen.ref_id)) {
            api().settop(L, -2);
            continue;
        }
        auto cached = instance_cache().find(key);
        int value_ref = cached != instance_cache().end() ? cached->second
                                                          : seen.ref_id;
        if (!push_ref(L, value_ref)) {
            api().settop(L, -3);
            continue;
        }
        api().rawset(L, table);
    }
    return 1;
}

int cache_invalidate(State* L) {
    ensure_api(L);
    uintptr_t key = check_instance(L, 1, "Instance");
    instance_cache().erase(key);
    auto it = seen_instances().find(key);
    if (it != seen_instances().end()) {
        erase_ref(L, it->second.ref_id);
        seen_instances().erase(it);
    }
    return 0;
}

int cache_iscached(State* L) {
    ensure_api(L);
    bool cached = false;
    if (is_instance(L, 1)) {
        uintptr_t key = instance_key(L, 1);
        cached = instance_cache().count(key) || seen_instances().count(key);
    }
    api().pushboolean(L, cached ? 1 : 0);
    return 1;
}

int cache_replace(State* L) {
    ensure_api(L);
    std::string class_a;
    std::string class_b;
    uintptr_t key = check_instance(L, 1, "Instance", &class_a);
    check_instance(L, 2, "Instance", &class_b);
    remember_instance(L, 1, class_a);
    remember_instance(L, 2, class_b);
    int unwrapped = push_unwrapped(L, 2);
    instance_cache()[key] = store_ref(L, unwrapped);
    api().settop(L, unwrapped - 1);
    return 0;
}

int getproperties(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    remember_instance(L, 1, class_name);
    int unwrapped = push_unwrapped(L, 1);
    api().createtable(L, 0, 64);
    int table = api().gettop(L);
    std::set<std::string> done;
    for (const char* name : kPropertyNames) {
        if (!done.insert(name).second) continue;
        if (is_hidden_candidate(name)) continue;
        auto override_it = scriptable_overrides().find(member_key(key, name));
        if (override_it != scriptable_overrides().end() && !override_it->second)
            continue;
        if (!try_getfield(L, unwrapped, name)) continue;
        int value = api().gettop(L);
        int value_type = api().type(L, value);
        if (value_type == luau::kTypeNil ||
            value_type == luau::kTypeFunction) {
            api().settop(L, value - 1);
            continue;
        }
        api().pushstring(L, name);
        api().pushvalue(L, value);
        api().rawset(L, table);
        api().settop(L, value - 1);
    }
    std::string prefix = std::to_string(key) + "|";
    for (const auto& [member, ref_id] : callback_values()) {
        if (member.rfind(prefix, 0) != 0) continue;
        std::string name = member.substr(prefix.size());
        api().pushstring(L, name.c_str());
        if (!push_ref(L, ref_id)) {
            api().settop(L, -3);
            continue;
        }
        api().rawset(L, table);
    }
    api().remove(L, unwrapped);
    return 1;
}

int gethiddenproperties(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    remember_instance(L, 1, class_name);
    int unwrapped = push_unwrapped(L, 1);
    api().createtable(L, 0, 32);
    int table = api().gettop(L);
    std::set<std::string> done;
    for (const char* name : kHiddenPropertyNames) {
        if (!done.insert(name).second) continue;
        auto stored = hidden_values().find(member_key(key, name));
        if (stored != hidden_values().end()) {
            api().pushstring(L, name);
            if (!push_ref(L, stored->second)) {
                api().settop(L, -3);
                continue;
            }
            api().rawset(L, table);
            continue;
        }
        if (!try_getfield(L, unwrapped, name)) continue;
        int value = api().gettop(L);
        if (api().type(L, value) == luau::kTypeNil ||
            api().type(L, value) == luau::kTypeFunction) {
            api().settop(L, value - 1);
            continue;
        }
        api().pushstring(L, name);
        api().pushvalue(L, value);
        api().rawset(L, table);
        api().settop(L, value - 1);
    }
    std::string prefix = std::to_string(key) + "|";
    for (const auto& [member, ref_id] : hidden_values()) {
        if (member.rfind(prefix, 0) != 0) continue;
        std::string name = member.substr(prefix.size());
        if (!done.insert(name).second) continue;
        api().pushstring(L, name.c_str());
        if (!push_ref(L, ref_id)) {
            api().settop(L, -3);
            continue;
        }
        api().rawset(L, table);
    }
    api().remove(L, unwrapped);
    return 1;
}

int gethiddenproperty(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    std::string property = check_string(L, 2, "string");
    remember_instance(L, 1, class_name);
    auto stored = hidden_values().find(member_key(key, property));
    if (stored != hidden_values().end()) {
        if (!push_ref(L, stored->second)) {
            api().settop(L, -2);
            api().pushnil(L);
        }
        api().pushboolean(L, 1);
        return 2;
    }
    int unwrapped = push_unwrapped(L, 1);
    if (!try_getfield(L, unwrapped, property.c_str())) {
        api().settop(L, unwrapped - 1);
        fail(L, property + " is not a valid member of " + class_name);
    }
    api().remove(L, unwrapped);
    api().pushboolean(L, scriptable_impl(L, 1, key, property) ? 0 : 1);
    return 2;
}

int sethiddenproperty(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    std::string property = check_string(L, 2, "string");
    if (api().type(L, 3) == luau::kTypeNone)
        fail(L, "expected value, got none");
    remember_instance(L, 1, class_name);
    bool was_hidden = !scriptable_impl(L, 1, key, property);
    int unwrapped = push_unwrapped(L, 1);
    bool written = try_setfield(L, unwrapped, property.c_str(), 3);
    api().settop(L, unwrapped - 1);
    std::string member = member_key(key, property);
    if (written) {
        auto stored = hidden_values().find(member);
        if (stored != hidden_values().end()) {
            erase_ref(L, stored->second);
            hidden_values().erase(stored);
        }
        api().pushboolean(L, was_hidden ? 1 : 0);
    } else {
        auto stored = hidden_values().find(member);
        if (stored != hidden_values().end()) erase_ref(L, stored->second);
        hidden_values()[member] = store_ref(L, 3);
        api().pushboolean(L, 1);
    }
    return 1;
}

int isscriptable(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    std::string property = check_string(L, 2, "string");
    remember_instance(L, 1, class_name);
    api().pushboolean(L, scriptable_impl(L, 1, key, property) ? 1 : 0);
    return 1;
}

int setscriptable(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    std::string property = check_string(L, 2, "string");
    if (api().type(L, 3) != luau::kTypeBoolean)
        fail(L, "expected boolean, got " + type_name(L, 3));
    remember_instance(L, 1, class_name);
    bool previous = scriptable_impl(L, 1, key, property);
    scriptable_overrides()[member_key(key, property)] =
        api().toboolean(L, 3) != 0;
    api().pushboolean(L, previous ? 1 : 0);
    return 1;
}

int getcallbackvalue(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    std::string property = check_string(L, 2, "string");
    remember_instance(L, 1, class_name);
    auto stored = callback_values().find(member_key(key, property));
    if (stored != callback_values().end()) {
        if (!push_ref(L, stored->second)) {
            api().settop(L, -2);
            api().pushnil(L);
        }
        return 1;
    }
    int unwrapped = push_unwrapped(L, 1);
    if (try_getfield(L, unwrapped, property.c_str())) {
        api().remove(L, unwrapped);
        return 1;
    }
    api().settop(L, unwrapped - 1);
    api().pushnil(L);
    return 1;
}

int setcallbackvalue(State* L) {
    ensure_api(L);
    std::string class_name;
    uintptr_t key = check_instance(L, 1, "Instance", &class_name);
    std::string property = check_string(L, 2, "string");
    int value_type = api().type(L, 3);
    if (value_type != luau::kTypeFunction && value_type != luau::kTypeNil)
        fail(L, "expected function, got " + type_name(L, 3));
    remember_instance(L, 1, class_name);
    std::string member = member_key(key, property);
    auto stored = callback_values().find(member);
    if (stored != callback_values().end()) {
        erase_ref(L, stored->second);
        callback_values().erase(stored);
    }
    if (value_type == luau::kTypeFunction)
        callback_values()[member] = store_ref(L, 3);
    int unwrapped = push_unwrapped(L, 1);
    try_setfield(L, unwrapped, property.c_str(), 3);
    api().settop(L, unwrapped - 1);
    api().pushboolean(L, 1);
    return 1;
}

int fireclickdetector(State* L) {
    ensure_api(L);
    check_optional_number(L, 2, "number");
    return fire_instance_signal(L, "ClickDetector", "MouseClick", 0, true);
}

int fireproximityprompt(State* L) {
    ensure_api(L);
    check_optional_number(L, 2, "number");
    return fire_instance_signal(L, "ProximityPrompt", "Triggered", 0, true);
}

int firetouchinterest(State* L) {
    ensure_api(L);
    check_instance(L, 2, "BasePart");
    bool ended = false;
    int toggle_type = api().type(L, 3);
    if (toggle_type == luau::kTypeNumber) {
        int is_number = 0;
        double value = api().tonumberx(L, 3, &is_number);
        ended = value != 0;
    } else if (toggle_type == luau::kTypeBoolean) {
        ended = api().toboolean(L, 3) != 0;
    } else if (toggle_type != luau::kTypeNone &&
               toggle_type != luau::kTypeNil) {
        fail(L, "expected number, got " + type_name(L, 3));
    }
    return fire_instance_signal(L, "BasePart",
                                ended ? "TouchEnded" : "Touched", 2, false);
}

namespace {

constexpr Function kFunctions[] = {
    {"getinstances", "get_instances", getinstances},
    {"get_instances", "get_instances", getinstances},
    {"getnilinstances", "get_nil_instances", getnilinstances},
    {"get_nil_instances", "get_nil_instances", getnilinstances},
    {"getinstancesbyclass", "getinstancesbyclass", getinstancesbyclass},
    {"cloneref", "cloneref", cloneref},
    {"clonereference", "cloneref", cloneref},
    {"compareinstances", "compareinstances", compareinstances},
    {"getinstancecache", "getinstancecache", getinstancecache},
    {nullptr, "invalidate", cache_invalidate},
    {nullptr, "iscached", cache_iscached},
    {nullptr, "replace", cache_replace},
    {"getproperties", "get_properties", getproperties},
    {"get_properties", "get_properties", getproperties},
    {"gethiddenproperty", "get_hidden_prop", gethiddenproperty},
    {"gethiddenprop", "get_hidden_prop", gethiddenproperty},
    {"get_hidden_property", "get_hidden_prop", gethiddenproperty},
    {"get_hidden_prop", "get_hidden_prop", gethiddenproperty},
    {"gethiddenproperties", "get_hidden_properties", gethiddenproperties},
    {"get_hidden_properties", "get_hidden_properties", gethiddenproperties},
    {"sethiddenproperty", "set_hidden_prop", sethiddenproperty},
    {"sethiddenprop", "set_hidden_prop", sethiddenproperty},
    {"set_hidden_property", "set_hidden_prop", sethiddenproperty},
    {"set_hidden_prop", "set_hidden_prop", sethiddenproperty},
    {"isscriptable", "is_scriptable", isscriptable},
    {"is_scriptable", "is_scriptable", isscriptable},
    {"setscriptable", "set_scriptable", setscriptable},
    {"set_scriptable", "set_scriptable", setscriptable},
    {"getcallbackvalue", "get_callback_member", getcallbackvalue},
    {"getcallbackmember", "get_callback_member", getcallbackvalue},
    {"get_callback_value", "get_callback_member", getcallbackvalue},
    {"get_callback_member", "get_callback_member", getcallbackvalue},
    {"setcallbackvalue", "set_callback_member", setcallbackvalue},
    {"setcallbackmember", "set_callback_member", setcallbackvalue},
    {"set_callback_value", "set_callback_member", setcallbackvalue},
    {"set_callback_member", "set_callback_member", setcallbackvalue},
    {"fireclickdetector", "fireclickdetector", fireclickdetector},
    {"fireproximityprompt", "fireproximityprompt", fireproximityprompt},
    {"firetouchinterest", "firetouchinterest", firetouchinterest},
};

}

std::span<const Function> functions() { return kFunctions; }

bool install(State* L, luau::BoundApi& bound_api, int table_index,
             std::string& error) {
    bind(bound_api);
    if (!L || !bound_api.pushcclosurek || !bound_api.setfield ||
        !bound_api.gettop) {
        error = "reflection runtime bound functions are not available";
        return false;
    }
    int table = abs_index(L, table_index);
    for (const Function& function : kFunctions) {
        if (!function.name) continue;
        bound_api.pushcclosurek(L, function.fn, function.name, 0, nullptr);
        bound_api.setfield(L, table, function.name);
    }
    if (bound_api.getfield && bound_api.type && bound_api.settop) {
        bound_api.getfield(L, table, "cache");
        if (bound_api.type(L, -1) == luau::kTypeTable) {
            int cache = bound_api.gettop(L);
            const std::pair<const char*, luau::CFunction> entries[] = {
                {"invalidate", cache_invalidate},
                {"iscached", cache_iscached},
                {"replace", cache_replace},
                {"getinstancesbyclass", getinstancesbyclass},
            };
            for (const auto& [name, fn] : entries) {
                bound_api.pushcclosurek(L, fn, name, 0, nullptr);
                bound_api.setfield(L, cache, name);
            }
        }
        bound_api.settop(L, -2);
    }
    error.clear();
    return true;
}

bool handle_host_call(State* L, std::string_view impl_key, std::string& error) {
    if (!g_api) {
        error = "reflection runtime is not bound";
        return false;
    }
    for (const Function& function : kFunctions) {
        if (impl_key != function.impl_key) continue;
        ensure_api(L);
        int results = function.fn(L);
        int remove_count = api().gettop(L) - results;
        for (int i = 0; i < remove_count; ++i) api().remove(L, 1);
        error.clear();
        return true;
    }
    error.clear();
    return false;
}

}
