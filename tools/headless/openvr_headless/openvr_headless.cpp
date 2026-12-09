// Headless OpenVR runtime: an openvr_api.dll that stands in for SteamVR in automated tests.
//
// The mod (and dxvk) reach OpenVR only through the exports of openvr_api.dll. This one hands out
// its own IVRSystem, IVRCompositor, IVRInput, IVROverlay ... (stubs.h, generated from openvr.h):
// a headset and two controllers whose poses and buttons come from a TCP control connection on
// 127.0.0.1, and a compositor that saves the submitted eye textures as PNG on request. No headset,
// no SteamVR. Only with L4D2VR_HEADLESS=1; otherwise it passes every call on to the real OpenVR
// (openvr_api_real.dll next to it). Protocol and usage: tools/headless/README.md.
#define VR_API_EXPORT
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#define VK_NO_PROTOTYPES
#include "vulkan/vulkan.h"
#include "stubs.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace vr;

namespace
{
    // ---------------------------------------------------------------- log

    std::mutex g_LogMutex;

    void Log(const char *format, ...)
    {
        std::lock_guard<std::mutex> lock(g_LogMutex);
        static FILE *file = fopen("openvr_headless.log", "w");
        if (!file)
            return;
        va_list args;
        va_start(args, format);
        vfprintf(file, format, args);
        va_end(args);
        fputc('\n', file);
        fflush(file);
    }

    // ---------------------------------------------------------------- state

    struct Pose
    {
        float position[3];
        float angles[3]; // pitch, yaw, roll in degrees
    };

    constexpr TrackedDeviceIndex_t kLeftHand = 1;
    constexpr TrackedDeviceIndex_t kRightHand = 2;
    constexpr uint32_t kDevices = 3;

    std::mutex g_Mutex;
    std::condition_variable g_Changed;
    Pose g_Poses[kDevices] = {
        { { 0.0f, 1.6f, 0.0f }, { 0, 0, 0 } },
        { { -0.2f, 1.3f, -0.3f }, { 0, 0, 0 } },
        { { 0.2f, 1.3f, -0.3f }, { 0, 0, 0 } },
    };
    uint64_t g_Frame = 0;
    float g_FrameRate = 90.0f;

    // A pose moving evenly from one to another over some frames ("glide").
    struct Glide
    {
        bool active = false;
        Pose from{}, to{};
        uint64_t start = 0, frames = 1;
    } g_Glides[3];

    // Called with g_Mutex held, once per frame.
    void AdvanceGlides()
    {
        for (uint32_t d = 0; d < 3; ++d)
        {
            Glide &glide = g_Glides[d];
            if (!glide.active)
                continue;
            const float t = (std::min)(1.0f, float(g_Frame - glide.start) / float(glide.frames));
            for (int i = 0; i < 3; ++i)
            {
                g_Poses[d].position[i] = glide.from.position[i] + t * (glide.to.position[i] - glide.from.position[i]);
                g_Poses[d].angles[i] = glide.from.angles[i] + t * (glide.to.angles[i] - glide.from.angles[i]);
            }
            glide.active = t < 1.0f;
        }
    }
    uint32_t g_RenderWidth = 1832, g_RenderHeight = 1920;
    ETrackingUniverseOrigin g_TrackingSpace = TrackingUniverseStanding;
    // Like SteamVR: the seated space has its origin at the calibrated sitting head (here 1.2 m above
    // the floor), and after SetTrackingSpace the poses stay in the former space for a while.
    // Poses set by the control connection and stored overlay transforms are standing.
    constexpr float kSeatedOriginHeight = 1.2f;
    constexpr uint64_t kTrackingSpaceLag = 30; // frames
    ETrackingUniverseOrigin g_PoseSpace = TrackingUniverseStanding;
    uint64_t g_PoseSpaceFrom = 0; // frame from which the poses are in g_TrackingSpace

    float SpaceHeight(ETrackingUniverseOrigin space) { return space == TrackingUniverseSeated ? kSeatedOriginHeight : 0.0f; }

    // Actions: name -> handle, and the values set by the control connection.
    std::map<std::string, VRActionHandle_t> g_ActionHandles;
    std::map<VRActionHandle_t, std::string> g_ActionNames;
    std::map<std::string, bool> g_Buttons;            // lower case name -> pressed
    std::map<std::string, std::pair<float, float>> g_Axes;
    std::map<VRActionHandle_t, bool> g_ButtonNow, g_ButtonBefore;
    std::map<std::string, uint64_t> g_PathHandles;

    // Overlays
    struct Overlay
    {
        std::string key;
        bool visible = false;
        Texture_t texture{};
        bool hasTexture = false;
        // Set with SetOverlayRaw: drawn into the eyes of a screenshot (CompositeRawOverlays).
        std::vector<uint8_t> raw; // RGBA
        uint32_t rawWidth = 0, rawHeight = 0;
        bool hasTransform = false;
        bool headRelative = false; // transform relative to the HMD (e.g. a vignette)
        bool premultiplied = false; // VROverlayFlags_IsPremultiplied
        // A head-relative overlay's texture read for the pending screenshot (RGBA, full size):
        // drawn into its eyes in place (CompositeTextureOverlay).
        std::vector<uint8_t> shotPixels;
        uint32_t shotWidth = 0, shotHeight = 0;
        HmdMatrix34_t transform{};
        float widthInMeters = 1.0f;
        float alpha = 1.0f;
        uint32_t sortOrder = 0; // higher is drawn over lower
        // Laser mouse (UpdateLaser): what SteamVR needs to turn a hit into mouse coordinates.
        bool mouseInput = false; // VROverlayInputMethod_Mouse
        uint32_t textureWidth = 0, textureHeight = 0;
        VRTextureBounds_t bounds{ 0, 0, 1, 1 };
        float texelAspect = 1.0f;
        HmdVector2_t mouseScale{ { 1, 1 } };
        std::vector<VREvent_t> events; // for PollNextOverlayEvent, oldest first
        bool laserOn = false, laserDown = false;
        float laserX = -1, laserY = -1;
    };
    std::map<VROverlayHandle_t, Overlay> g_Overlays;

    // Laser mouse, as SteamVR's on an overlay with VROverlayInputMethod_Mouse: the trigger of the
    // pointing controller (g_LaserDown) and its thumbstick (g_LaserScroll, steps, + = up).
    bool g_LaserDown = false;
    int g_LaserScroll = 0;

    // Screenshot request: the next submitted eyes (and visible overlays) are saved.
    struct Screenshot
    {
        bool pending = false;
        std::string name;
        int scale = 2;
        std::vector<std::string> files;
        std::vector<std::string> errors;
        bool eyeDone[2] = { false, false };
        bool windowDone = false; // the back buffer (HeadlessSaveWindowShot)
    } g_Shot;
    // Recording (record/recorded): every submitted pair of eyes of the next frames, kept in memory
    // and written afterwards, so that the frame rate stays as it is (g_Mutex).
    struct RecordedFrame
    {
        uint64_t frame = 0;
        uint32_t width = 0, height = 0;
        std::vector<uint8_t> eye[2];
    };
    struct Recording
    {
        std::string name;
        int scale = 4;
        int remaining = 0;
        std::vector<RecordedFrame> frames;
        std::vector<std::string> errors;
    } g_Record;
    // dxvk asks for window shots (patched d3d9.dll): screenshots wait for the back buffer too.
    std::atomic<bool> g_WindowShots{ false };

    // Ends the pending screenshot once it has everything (g_Mutex held).
    void FinishShotIfDone()
    {
        if (g_Shot.pending && g_Shot.eyeDone[0] && g_Shot.eyeDone[1] && (g_Shot.windowDone || !g_WindowShots))
        {
            g_Shot.pending = false;
            g_Changed.notify_all();
        }
    }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
        return s;
    }

    // An action matches a name given by the control connection if the name is its full path or
    // its last part ("Jump" for /actions/main/in/Jump), ignoring case.
    bool Matches(const std::string &action, const std::string &name)
    {
        const std::string a = Lower(action), n = Lower(name);
        if (a == n)
            return true;
        return a.size() > n.size() && a.compare(a.size() - n.size(), n.size(), n) == 0 && a[a.size() - n.size() - 1] == '/';
    }

    template <typename T> bool Lookup(const std::map<std::string, T> &values, const std::string &action, T &out)
    {
        for (const auto &entry : values)
            if (Matches(action, entry.first))
            {
                out = entry.second;
                return true;
            }
        return false;
    }

    // ---------------------------------------------------------------- bindings

    // The controllers' type (Prop_ControllerType_String) and with it the default bindings of the
    // action manifest that apply, as SteamVR picks them: L4D2VR_HEADLESS_CONTROLLER, default
    // oculus_touch (Quest).
    std::string g_ControllerType = "oculus_touch";
    // Lower case action path -> input source paths bound to it ("/user/hand/right/input/trigger"),
    // in the order of the bindings file.
    std::map<std::string, std::vector<std::string>> g_Origins;

    // Just enough JSON for action manifests and bindings files.
    struct Json
    {
        std::string text; // strings
        std::vector<Json> items; // arrays
        std::vector<std::pair<std::string, Json>> members; // objects

        const Json *Get(const char *key) const
        {
            for (const auto &member : members)
                if (member.first == key)
                    return &member.second;
            return nullptr;
        }
    };

    void SkipSpace(const char *&p)
    {
        while (*p && isspace((unsigned char)*p))
            ++p;
    }

    bool ParseString(const char *&p, std::string &out)
    {
        if (*p != '"')
            return false;
        for (++p; *p && *p != '"'; ++p)
        {
            if (*p == '\\' && p[1])
                ++p;
            out += *p;
        }
        if (*p != '"')
            return false;
        ++p;
        return true;
    }

    bool ParseJson(const char *&p, Json &out)
    {
        SkipSpace(p);
        if (*p == '{' || *p == '[')
        {
            const bool object = *p == '{';
            const char close = object ? '}' : ']';
            ++p;
            SkipSpace(p);
            while (*p && *p != close)
            {
                std::string key;
                if (object)
                {
                    if (!ParseString(p, key))
                        return false;
                    SkipSpace(p);
                    if (*p++ != ':')
                        return false;
                }
                Json value;
                if (!ParseJson(p, value))
                    return false;
                if (object)
                    out.members.emplace_back(key, std::move(value));
                else
                    out.items.push_back(std::move(value));
                SkipSpace(p);
                if (*p == ',')
                    ++p;
                SkipSpace(p);
            }
            if (*p != close)
                return false;
            ++p;
            return true;
        }
        if (*p == '"')
            return ParseString(p, out.text);
        // Numbers, true, false, null: as text.
        while (*p && !strchr(",}] \t\r\n", *p))
            out.text += *p++;
        return !out.text.empty();
    }

    bool ReadJson(const std::string &path, Json &out)
    {
        FILE *file = fopen(path.c_str(), "rb");
        if (!file)
            return false;
        std::string text;
        char buffer[4096];
        for (size_t n; (n = fread(buffer, 1, sizeof(buffer), file)) > 0;)
            text.append(buffer, n);
        fclose(file);
        const char *p = text.c_str();
        return ParseJson(p, out);
    }

    // The default bindings of g_ControllerType in the action manifest, as g_Origins.
    void LoadBindings(const std::string &manifestPath)
    {
        Json manifest, bindings;
        const size_t slash = manifestPath.find_last_of("\\/");
        const std::string folder = slash == std::string::npos ? "" : manifestPath.substr(0, slash + 1);
        std::string url;
        if (ReadJson(manifestPath, manifest))
            if (const Json *defaults = manifest.Get("default_bindings"))
                for (const Json &entry : defaults->items)
                    if (const Json *type = entry.Get("controller_type"); type && type->text == g_ControllerType)
                        if (const Json *file = entry.Get("binding_url"))
                            url = file->text;
        if (url.empty() || !ReadJson(folder + url, bindings) || !bindings.Get("bindings"))
        {
            Log("[input] no default bindings for %s in %s", g_ControllerType.c_str(), manifestPath.c_str());
            return;
        }
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Origins.clear();
        size_t count = 0;
        for (const auto &set : bindings.Get("bindings")->members)
        {
            const Json *sources = set.second.Get("sources");
            for (const Json &source : sources ? sources->items : std::vector<Json>())
            {
                const Json *path = source.Get("path"), *inputs = source.Get("inputs");
                if (!path || !inputs)
                    continue;
                for (const auto &input : inputs->members)
                {
                    const Json *output = input.second.Get("output");
                    if (!output)
                        continue;
                    auto &origins = g_Origins[Lower(output->text)];
                    if (std::find(origins.begin(), origins.end(), path->text) == origins.end())
                    {
                        origins.push_back(path->text);
                        ++count;
                    }
                }
            }
        }
        Log("[input] default bindings %s (%s): %zu actions, %zu origins", url.c_str(), g_ControllerType.c_str(), g_Origins.size(), count);
    }

    // The handle of an input source path, as GetInputSourceHandle (g_Mutex held).
    VRInputValueHandle_t PathHandle(const std::string &path)
    {
        return g_PathHandles.emplace(path, g_PathHandles.size() + 1).first->second;
    }

    // An origin's path ("/user/hand/left/input/x"): the hand's path, device and input name.
    bool SplitOrigin(VRInputValueHandle_t origin, std::string &hand, TrackedDeviceIndex_t &device, std::string &input)
    {
        for (const auto &entry : g_PathHandles)
        {
            if (entry.second != origin)
                continue;
            const std::string &path = entry.first;
            const size_t at = path.find("/input/");
            if (at == std::string::npos)
                return false;
            hand = path.substr(0, at);
            input = path.substr(at + 7);
            device = hand == "/user/hand/left" ? kLeftHand : hand == "/user/hand/right" ? kRightHand : k_unTrackedDeviceIndexInvalid;
            return device != k_unTrackedDeviceIndexInvalid;
        }
        return false;
    }

    HmdMatrix34_t PoseMatrix(const Pose &pose)
    {
        const float d = 3.14159265358979f / 180.0f;
        const float cp = cosf(pose.angles[0] * d), sp = sinf(pose.angles[0] * d);
        const float cy = cosf(pose.angles[1] * d), sy = sinf(pose.angles[1] * d);
        const float cr = cosf(pose.angles[2] * d), sr = sinf(pose.angles[2] * d);
        // R = Ry(yaw) * Rx(pitch) * Rz(roll); OpenVR: +Y up, -Z forward, yaw left, pitch up.
        const float ry[3][3] = { { cy, 0, sy }, { 0, 1, 0 }, { -sy, 0, cy } };
        const float rx[3][3] = { { 1, 0, 0 }, { 0, cp, -sp }, { 0, sp, cp } };
        const float rz[3][3] = { { cr, -sr, 0 }, { sr, cr, 0 }, { 0, 0, 1 } };
        float ryx[3][3], r[3][3];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                ryx[i][j] = ry[i][0] * rx[0][j] + ry[i][1] * rx[1][j] + ry[i][2] * rx[2][j];
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                r[i][j] = ryx[i][0] * rz[0][j] + ryx[i][1] * rz[1][j] + ryx[i][2] * rz[2][j];
        HmdMatrix34_t m{};
        for (int i = 0; i < 3; ++i)
        {
            for (int j = 0; j < 3; ++j)
                m.m[i][j] = r[i][j];
            m.m[i][3] = pose.position[i];
        }
        return m;
    }

    void FillPoses(TrackedDevicePose_t *poses, uint32_t count)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (g_Frame >= g_PoseSpaceFrom)
            g_PoseSpace = g_TrackingSpace;
        for (uint32_t i = 0; i < count; ++i)
        {
            poses[i] = {};
            if (i >= kDevices)
                continue;
            poses[i].mDeviceToAbsoluteTracking = PoseMatrix(g_Poses[i]);
            poses[i].mDeviceToAbsoluteTracking.m[1][3] -= SpaceHeight(g_PoseSpace);
            poses[i].eTrackingResult = TrackingResult_Running_OK;
            poses[i].bPoseIsValid = true;
            poses[i].bDeviceIsConnected = true;
        }
    }

    // ---------------------------------------------------------------- PNG

    uint32_t Crc(const uint8_t *data, size_t size, uint32_t crc = 0)
    {
        static uint32_t table[256];
        static bool init = false;
        if (!init)
        {
            for (uint32_t n = 0; n < 256; ++n)
            {
                uint32_t c = n;
                for (int k = 0; k < 8; ++k)
                    c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                table[n] = c;
            }
            init = true;
        }
        crc = ~crc;
        for (size_t i = 0; i < size; ++i)
            crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
        return ~crc;
    }

    void Put32(std::vector<uint8_t> &out, uint32_t v)
    {
        for (int s = 24; s >= 0; s -= 8)
            out.push_back((uint8_t)(v >> s));
    }

    void Chunk(std::vector<uint8_t> &png, const char *type, const std::vector<uint8_t> &data)
    {
        Put32(png, (uint32_t)data.size());
        std::vector<uint8_t> body(type, type + 4);
        body.insert(body.end(), data.begin(), data.end());
        png.insert(png.end(), body.begin(), body.end());
        Put32(png, Crc(body.data(), body.size()));
    }

    // RGB (or RGBA with channels 4), 8 bit, zlib with stored (uncompressed) blocks: no dependencies.
    bool WritePng(const std::string &path, const std::vector<uint8_t> &rgb, uint32_t width, uint32_t height, int channels = 3)
    {
        std::vector<uint8_t> raw;
        raw.reserve((size_t)(width * channels + 1) * height);
        for (uint32_t y = 0; y < height; ++y)
        {
            raw.push_back(0);
            raw.insert(raw.end(), rgb.begin() + (size_t)y * width * channels, rgb.begin() + (size_t)(y + 1) * width * channels);
        }
        std::vector<uint8_t> z = { 0x78, 0x01 };
        uint32_t a = 1, b = 0;
        for (uint8_t v : raw)
        {
            a = (a + v) % 65521;
            b = (b + a) % 65521;
        }
        for (size_t pos = 0; pos < raw.size() || raw.empty();)
        {
            const size_t len = std::min<size_t>(65535, raw.size() - pos);
            const bool last = pos + len == raw.size();
            z.push_back(last ? 1 : 0);
            z.push_back((uint8_t)len);
            z.push_back((uint8_t)(len >> 8));
            z.push_back((uint8_t)~len);
            z.push_back((uint8_t)(~len >> 8));
            z.insert(z.end(), raw.begin() + pos, raw.begin() + pos + len);
            pos += len;
            if (last)
                break;
        }
        Put32(z, (b << 16) | a);

        std::vector<uint8_t> png = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        std::vector<uint8_t> header;
        Put32(header, width);
        Put32(header, height);
        header.insert(header.end(), { 8, (uint8_t)(channels == 4 ? 6 : 2), 0, 0, 0 });
        Chunk(png, "IHDR", header);
        Chunk(png, "IDAT", z);
        Chunk(png, "IEND", {});

        FILE *file = fopen(path.c_str(), "wb");
        if (!file)
            return false;
        const bool ok = fwrite(png.data(), 1, png.size(), file) == png.size();
        fclose(file);
        return ok;
    }

    // ---------------------------------------------------------------- Vulkan readback

    // Copies a submitted Vulkan texture into host memory on the queue the application passed,
    // as the real runtime does in Submit. The image is read in its current layout (GENERAL).
    // channels 4: RGBA.
    std::string ReadVulkanTexture(const VRVulkanTextureData_t &tex, std::vector<uint8_t> &rgb, uint32_t &width, uint32_t &height, int scale, int channels = 3)
    {
        static HMODULE vulkan = LoadLibraryA("vulkan-1.dll");
        if (!vulkan)
            return "vulkan-1.dll not loaded";
        auto gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(vulkan, "vkGetInstanceProcAddr");
        VkInstance instance = (VkInstance)tex.m_pInstance;
        VkDevice device = (VkDevice)tex.m_pDevice;
        VkQueue queue = (VkQueue)tex.m_pQueue;
        auto gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
        auto getMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties");
        if (!gdpa || !getMemoryProperties)
            return "Vulkan functions not found";
#define DEVICE_FN(name) auto name = (PFN_##name)gdpa(device, #name)
        DEVICE_FN(vkCreateCommandPool);
        DEVICE_FN(vkDestroyCommandPool);
        DEVICE_FN(vkAllocateCommandBuffers);
        DEVICE_FN(vkBeginCommandBuffer);
        DEVICE_FN(vkEndCommandBuffer);
        DEVICE_FN(vkCmdPipelineBarrier);
        DEVICE_FN(vkCmdCopyImageToBuffer);
        DEVICE_FN(vkQueueSubmit);
        DEVICE_FN(vkCreateFence);
        DEVICE_FN(vkDestroyFence);
        DEVICE_FN(vkWaitForFences);
        DEVICE_FN(vkCreateBuffer);
        DEVICE_FN(vkDestroyBuffer);
        DEVICE_FN(vkGetBufferMemoryRequirements);
        DEVICE_FN(vkAllocateMemory);
        DEVICE_FN(vkFreeMemory);
        DEVICE_FN(vkBindBufferMemory);
        DEVICE_FN(vkMapMemory);
        DEVICE_FN(vkUnmapMemory);
#undef DEVICE_FN

        const VkFormat format = (VkFormat)tex.m_nFormat;
        const bool bgra = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
        const bool rgba = format == VK_FORMAT_R8G8B8A8_UNORM || format == VK_FORMAT_R8G8B8A8_SRGB;
        if (!bgra && !rgba)
            return "unsupported format " + std::to_string(tex.m_nFormat);
        if (tex.m_nSampleCount > 1)
            return "multisampled texture";

        const VkDeviceSize size = (VkDeviceSize)tex.m_nWidth * tex.m_nHeight * 4;
        VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        bufferInfo.size = size;
        bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VkBuffer buffer = VK_NULL_HANDLE;
        if (vkCreateBuffer(device, &bufferInfo, nullptr, &buffer) != VK_SUCCESS)
            return "vkCreateBuffer failed";
        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(device, buffer, &requirements);
        VkPhysicalDeviceMemoryProperties properties;
        getMemoryProperties((VkPhysicalDevice)tex.m_pPhysicalDevice, &properties);
        uint32_t type = UINT32_MAX;
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < properties.memoryTypeCount && type == UINT32_MAX; ++i)
            if ((requirements.memoryTypeBits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted)
                type = i;
        VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        allocInfo.allocationSize = requirements.size;
        allocInfo.memoryTypeIndex = type;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        if (type == UINT32_MAX || vkAllocateMemory(device, &allocInfo, nullptr, &memory) != VK_SUCCESS)
        {
            vkDestroyBuffer(device, buffer, nullptr);
            return "no host visible memory";
        }
        vkBindBufferMemory(device, buffer, memory, 0);

        VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        poolInfo.queueFamilyIndex = tex.m_nQueueFamilyIndex;
        VkCommandPool pool = VK_NULL_HANDLE;
        vkCreateCommandPool(device, &poolInfo, nullptr, &pool);
        VkCommandBufferAllocateInfo cmdInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        cmdInfo.commandPool = pool;
        cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cmdInfo.commandBufferCount = 1;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(device, &cmdInfo, &cmd);
        VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &begin);
        VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
        barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        VkBufferImageCopy region{};
        region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        region.imageSubresource.layerCount = 1;
        region.imageExtent = { tex.m_nWidth, tex.m_nHeight, 1 };
        // The layout SteamVR expects at Submit (the mod's D3D9VR::BeginSubmit).
        vkCmdCopyImageToBuffer(cmd, (VkImage)tex.m_nImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buffer, 1, &region);
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        vkEndCommandBuffer(cmd);

        VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(device, &fenceInfo, nullptr, &fence);
        VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        std::string error;
        if (vkQueueSubmit(queue, 1, &submit, fence) != VK_SUCCESS)
            error = "vkQueueSubmit failed";
        else if (vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) != VK_SUCCESS)
            error = "readback timed out";

        if (error.empty())
        {
            void *mapped = nullptr;
            vkMapMemory(device, memory, 0, size, 0, &mapped);
            const uint8_t *px = (const uint8_t *)mapped;
            scale = std::max(1, scale);
            width = tex.m_nWidth / scale;
            height = tex.m_nHeight / scale;
            channels = channels == 4 ? 4 : 3;
            rgb.assign((size_t)width * height * channels, 0);
            const int r = bgra ? 2 : 0, b = bgra ? 0 : 2;
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {
                    uint32_t sum[4] = { 0, 0, 0, 0 };
                    for (int sy = 0; sy < scale; ++sy)
                        for (int sx = 0; sx < scale; ++sx)
                        {
                            const uint8_t *p = px + ((size_t)(y * scale + sy) * tex.m_nWidth + (x * scale + sx)) * 4;
                            sum[0] += p[r];
                            sum[1] += p[1];
                            sum[2] += p[b];
                            sum[3] += p[3];
                        }
                    uint8_t *out = &rgb[((size_t)y * width + x) * channels];
                    for (int c = 0; c < channels; ++c)
                        out[c] = (uint8_t)(sum[c] / (scale * scale));
                }
            vkUnmapMemory(device, memory);
        }

        vkDestroyFence(device, fence, nullptr);
        vkDestroyCommandPool(device, pool, nullptr);
        vkDestroyBuffer(device, buffer, nullptr);
        vkFreeMemory(device, memory, nullptr);
        return error;
    }

    // ---------------------------------------------------------------- stale check

    // L4D2VR_HEADLESS_STALECHECK=1: whether a submitted eye is finished when Submit is called. Each
    // eye is read twice: first at once, not ordered after the game's work (on dxvk's transfer queue),
    // as SteamVR under Linux apparently reads it (without a wait for the GPU it showed old frames and
    // white time portals, 74b7ecb); then ordered after that work (graphics queue): the finished eye.
    // Different contents count as stale. The transfer queue reads the image without an ownership
    // transfer (undefined by the spec, works on NVIDIA). Submit runs while the mod has dxvk's queues
    // locked (D3D9VR::BeginSubmit). Moving views only: a still view looks the same when stale.
    class StaleCheck
    {
    public:
        const bool enabled = getenv("L4D2VR_HEADLESS_STALECHECK") && atoi(getenv("L4D2VR_HEADLESS_STALECHECK")) != 0;
        std::atomic<uint64_t> checked{ 0 }, stale{ 0 };
        std::string error;

        void Check(EVREye eye, const VRVulkanTextureData_t &tex)
        {
            if (!error.empty() || (!ready && !Init(tex)))
                return;
            const VkFormat format = (VkFormat)tex.m_nFormat;
            if (format != VK_FORMAT_B8G8R8A8_UNORM && format != VK_FORMAT_B8G8R8A8_SRGB &&
                format != VK_FORMAT_R8G8B8A8_UNORM && format != VK_FORMAT_R8G8B8A8_SRGB)
                return;
            if (tex.m_nSampleCount > 1 || (VkDevice)tex.m_pDevice != device)
                return;
            const VkDeviceSize size = (VkDeviceSize)tex.m_nWidth * tex.m_nHeight * 4;
            if (size != bufferSize && !Allocate(size))
                return;

            Copy(read[0], transfer, tex);
            Copy(read[1], graphics, tex);

            const uint32_t *a = (const uint32_t *)read[0].mapped, *b = (const uint32_t *)read[1].mapped;
            const size_t count = (size_t)(size / 4);
            size_t differ = 0, sampled = 0;
            for (size_t i = 0; i < count; i += 7, ++sampled)
                differ += a[i] != b[i];
            ++checked;
            if (differ)
            {
                const uint64_t n = ++stale;
                if (n <= 20)
                    Log("[stale] frame %llu %s eye: %.1f %% of the pixels not finished at Submit", (unsigned long long)g_Frame,
                        eye == Eye_Left ? "left" : "right", 100.0 * differ / sampled);
            }
        }

    private:
        struct Readback
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            void *mapped = nullptr;
            VkCommandPool pool = VK_NULL_HANDLE;
            VkFence fence = VK_NULL_HANDLE;
            uint32_t family = 0;
        };

        bool ready = false;
        VkDevice device = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        VkQueue graphics = VK_NULL_HANDLE, transfer = VK_NULL_HANDLE;
        uint32_t graphicsFamily = 0, transferFamily = 0;
        VkDeviceSize bufferSize = 0;
        Readback read[2];
        PFN_vkGetPhysicalDeviceMemoryProperties getMemoryProperties = nullptr;
#define STALE_FN(name) PFN_##name name = nullptr
        STALE_FN(vkCreateCommandPool);
        STALE_FN(vkResetCommandPool);
        STALE_FN(vkAllocateCommandBuffers);
        STALE_FN(vkBeginCommandBuffer);
        STALE_FN(vkEndCommandBuffer);
        STALE_FN(vkCmdPipelineBarrier);
        STALE_FN(vkCmdCopyImageToBuffer);
        STALE_FN(vkQueueSubmit);
        STALE_FN(vkCreateFence);
        STALE_FN(vkResetFences);
        STALE_FN(vkWaitForFences);
        STALE_FN(vkCreateBuffer);
        STALE_FN(vkDestroyBuffer);
        STALE_FN(vkGetBufferMemoryRequirements);
        STALE_FN(vkAllocateMemory);
        STALE_FN(vkFreeMemory);
        STALE_FN(vkBindBufferMemory);
        STALE_FN(vkMapMemory);
        STALE_FN(vkGetDeviceQueue);
#undef STALE_FN

        bool Fail(const std::string &what)
        {
            error = what;
            Log("[stale] check off: %s", what.c_str());
            return false;
        }

        bool Init(const VRVulkanTextureData_t &tex)
        {
            HMODULE vulkan = LoadLibraryA("vulkan-1.dll");
            if (!vulkan)
                return Fail("vulkan-1.dll not loaded");
            auto gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(vulkan, "vkGetInstanceProcAddr");
            VkInstance instance = (VkInstance)tex.m_pInstance;
            device = (VkDevice)tex.m_pDevice;
            physical = (VkPhysicalDevice)tex.m_pPhysicalDevice;
            graphics = (VkQueue)tex.m_pQueue;
            graphicsFamily = tex.m_nQueueFamilyIndex;
            auto gdpa = (PFN_vkGetDeviceProcAddr)gipa(instance, "vkGetDeviceProcAddr");
            auto familyProperties = (PFN_vkGetPhysicalDeviceQueueFamilyProperties)gipa(instance, "vkGetPhysicalDeviceQueueFamilyProperties");
            getMemoryProperties = (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(instance, "vkGetPhysicalDeviceMemoryProperties");
            if (!gdpa || !familyProperties || !getMemoryProperties)
                return Fail("Vulkan functions not found");
#define STALE_FN(name) name = (PFN_##name)gdpa(device, #name)
            STALE_FN(vkCreateCommandPool);
            STALE_FN(vkResetCommandPool);
            STALE_FN(vkAllocateCommandBuffers);
            STALE_FN(vkBeginCommandBuffer);
            STALE_FN(vkEndCommandBuffer);
            STALE_FN(vkCmdPipelineBarrier);
            STALE_FN(vkCmdCopyImageToBuffer);
            STALE_FN(vkQueueSubmit);
            STALE_FN(vkCreateFence);
            STALE_FN(vkResetFences);
            STALE_FN(vkWaitForFences);
            STALE_FN(vkCreateBuffer);
            STALE_FN(vkDestroyBuffer);
            STALE_FN(vkGetBufferMemoryRequirements);
            STALE_FN(vkAllocateMemory);
            STALE_FN(vkFreeMemory);
            STALE_FN(vkBindBufferMemory);
            STALE_FN(vkMapMemory);
            STALE_FN(vkGetDeviceQueue);
#undef STALE_FN

            // dxvk's transfer queue: a family with transfer but neither graphics nor compute, else
            // one with compute but not graphics (DxvkAdapter::findQueueFamilies).
            uint32_t count = 0;
            familyProperties(physical, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            familyProperties(physical, &count, families.data());
            const VkQueueFlags all = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT;
            uint32_t found = UINT32_MAX;
            for (uint32_t i = 0; i < count && found == UINT32_MAX; ++i)
                if ((families[i].queueFlags & all) == VK_QUEUE_TRANSFER_BIT)
                    found = i;
            for (uint32_t i = 0; i < count && found == UINT32_MAX; ++i)
                if ((families[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == VK_QUEUE_COMPUTE_BIT)
                    found = i;
            if (found == UINT32_MAX || found == graphicsFamily)
                return Fail("no queue family apart from the graphics one");
            transferFamily = found;
            vkGetDeviceQueue(device, transferFamily, 0, &transfer);
            if (!transfer)
                return Fail("no transfer queue");

            read[0].family = transferFamily;
            read[1].family = graphicsFamily;
            for (Readback &r : read)
            {
                VkCommandPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
                poolInfo.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
                poolInfo.queueFamilyIndex = r.family;
                VkFenceCreateInfo fenceInfo{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
                if (vkCreateCommandPool(device, &poolInfo, nullptr, &r.pool) != VK_SUCCESS ||
                    vkCreateFence(device, &fenceInfo, nullptr, &r.fence) != VK_SUCCESS)
                    return Fail("command pool or fence");
            }
            Log("[stale] check on: graphics family %u, transfer family %u", graphicsFamily, transferFamily);
            ready = true;
            return true;
        }

        bool Allocate(VkDeviceSize size)
        {
            VkPhysicalDeviceMemoryProperties properties;
            getMemoryProperties(physical, &properties);
            for (Readback &r : read)
            {
                if (r.buffer)
                {
                    vkDestroyBuffer(device, r.buffer, nullptr);
                    vkFreeMemory(device, r.memory, nullptr);
                    r.buffer = VK_NULL_HANDLE;
                }
                VkBufferCreateInfo bufferInfo{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bufferInfo.size = size;
                bufferInfo.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                if (vkCreateBuffer(device, &bufferInfo, nullptr, &r.buffer) != VK_SUCCESS)
                    return Fail("vkCreateBuffer");
                VkMemoryRequirements requirements;
                vkGetBufferMemoryRequirements(device, r.buffer, &requirements);
                const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
                uint32_t type = UINT32_MAX;
                for (uint32_t i = 0; i < properties.memoryTypeCount && type == UINT32_MAX; ++i)
                    if ((requirements.memoryTypeBits & (1u << i)) && (properties.memoryTypes[i].propertyFlags & wanted) == wanted)
                        type = i;
                VkMemoryAllocateInfo allocInfo{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                allocInfo.allocationSize = requirements.size;
                allocInfo.memoryTypeIndex = type;
                if (type == UINT32_MAX || vkAllocateMemory(device, &allocInfo, nullptr, &r.memory) != VK_SUCCESS)
                    return Fail("no host visible memory");
                vkBindBufferMemory(device, r.buffer, r.memory, 0);
                vkMapMemory(device, r.memory, 0, size, 0, &r.mapped);
            }
            bufferSize = size;
            return true;
        }

        // Copies the image into r's buffer on queue and waits for that copy only.
        void Copy(Readback &r, VkQueue queue, const VRVulkanTextureData_t &tex)
        {
            vkResetCommandPool(device, r.pool, 0);
            VkCommandBufferAllocateInfo cmdInfo{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            cmdInfo.commandPool = r.pool;
            cmdInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cmdInfo.commandBufferCount = 1;
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            vkAllocateCommandBuffers(device, &cmdInfo, &cmd);
            VkCommandBufferBeginInfo begin{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            vkBeginCommandBuffer(cmd, &begin);
            VkMemoryBarrier barrier{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
            VkBufferImageCopy region{};
            region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            region.imageSubresource.layerCount = 1;
            region.imageExtent = { tex.m_nWidth, tex.m_nHeight, 1 };
            vkCmdCopyImageToBuffer(cmd, (VkImage)tex.m_nImage, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, r.buffer, 1, &region);
            barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
            vkEndCommandBuffer(cmd);
            vkResetFences(device, 1, &r.fence);
            VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &cmd;
            if (vkQueueSubmit(queue, 1, &submit, r.fence) != VK_SUCCESS ||
                vkWaitForFences(device, 1, &r.fence, VK_TRUE, 5000000000ull) != VK_SUCCESS)
                Fail("readback failed");
        }
    };
    StaleCheck g_StaleCheck;

    // About a Quest 2: tangents of the half angles, outer side wider. Eye distance 64 mm.
    void ProjectionRaw(EVREye eye, float &left, float &right, float &top, float &bottom)
    {
        left = eye == Eye_Left ? -1.30f : -1.10f;
        right = eye == Eye_Left ? 1.10f : 1.30f;
        top = -1.35f;
        bottom = 1.25f;
    }
    constexpr float kHalfIpd = 0.032f;

    // ---------------------------------------------------------------- laser mouse

    // The quad of an overlay in its own space: width × height meters, centered, +Y up. The height
    // follows the shown part of the texture and the texel aspect; the transform may scale it
    // further (as the mod's menu transform does), applied in RayHit.
    bool OverlaySize(const Overlay &overlay, float &width, float &height)
    {
        const float texelsWide = overlay.textureWidth * fabsf(overlay.bounds.uMax - overlay.bounds.uMin);
        const float texelsHigh = overlay.textureHeight * fabsf(overlay.bounds.vMax - overlay.bounds.vMin);
        if (texelsWide <= 0 || texelsHigh <= 0 || overlay.texelAspect <= 0)
            return false;
        width = overlay.widthInMeters;
        height = width * texelsHigh / texelsWide / overlay.texelAspect;
        return true;
    }

    // Where a ray hits a visible overlay with an absolute transform (flat: SteamVR's curvature is
    // left out). u, v run across the quad from its top left (0…1).
    bool RayHit(const Overlay &overlay, const float source[3], const float direction[3], float &u, float &v, float &distance)
    {
        float width, height;
        if (!overlay.visible || !overlay.hasTransform || overlay.headRelative || !OverlaySize(overlay, width, height))
            return false;
        // source + t·direction = transform·(x, y, 0, 1), for x, y, t (Cramer's rule).
        const HmdMatrix34_t &m = overlay.transform;
        const float a[3][3] = { { m.m[0][0], m.m[0][1], -direction[0] }, { m.m[1][0], m.m[1][1], -direction[1] }, { m.m[2][0], m.m[2][1], -direction[2] } };
        const float b[3] = { source[0] - m.m[0][3], source[1] - m.m[1][3], source[2] - m.m[2][3] };
        auto det = [](const float c[3][3]) {
            return c[0][0] * (c[1][1] * c[2][2] - c[1][2] * c[2][1]) - c[0][1] * (c[1][0] * c[2][2] - c[1][2] * c[2][0]) +
                   c[0][2] * (c[1][0] * c[2][1] - c[1][1] * c[2][0]);
        };
        const float d = det(a);
        if (fabsf(d) < 1e-9f)
            return false;
        float solution[3];
        for (int k = 0; k < 3; ++k)
        {
            float c[3][3];
            memcpy(c, a, sizeof(c));
            for (int i = 0; i < 3; ++i)
                c[i][k] = b[i];
            solution[k] = det(c) / d;
        }
        if (solution[2] <= 0)
            return false;
        u = solution[0] / width + 0.5f;
        v = 0.5f - solution[1] / height;
        distance = solution[2] * sqrtf(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
        return u >= 0 && u <= 1 && v >= 0 && v <= 1;
    }

    // A controller's ray: from its position along its -Z.
    bool ControllerHit(const Overlay &overlay, TrackedDeviceIndex_t hand, float &u, float &v, float &distance)
    {
        const HmdMatrix34_t m = PoseMatrix(g_Poses[hand]);
        const float source[3] = { m.m[0][3], m.m[1][3], m.m[2][3] };
        const float direction[3] = { -m.m[0][2], -m.m[1][2], -m.m[2][2] };
        return RayHit(overlay, source, direction, u, v, distance);
    }

    // Mouse coordinates as SteamVR's (openvr.h: "bottom left of the texture is 0,0"), in the texture
    // with its bounds applied, times the mouse scale. The mod's conversion in game
    // (VR::ProcessMenuInput) relies on the bounds being applied.
    void MouseCoordinates(const Overlay &overlay, float u, float v, float &x, float &y)
    {
        const float textureU = overlay.bounds.uMin + u * (overlay.bounds.uMax - overlay.bounds.uMin);
        const float textureV = overlay.bounds.vMin + v * (overlay.bounds.vMax - overlay.bounds.vMin);
        x = textureU * overlay.mouseScale.v[0];
        y = (1 - textureV) * overlay.mouseScale.v[1];
    }

    // Once per frame (g_Mutex held): the right controller's laser, else the left one's, on each
    // overlay with mouse input; queues the events SteamVR would send.
    void UpdateLaser()
    {
        for (auto &entry : g_Overlays)
        {
            Overlay &overlay = entry.second;
            if (!overlay.mouseInput)
                continue;
            float u = 0, v = 0, distance = 0;
            TrackedDeviceIndex_t hand = kRightHand;
            const bool hit = ControllerHit(overlay, kRightHand, u, v, distance) || ControllerHit(overlay, hand = kLeftHand, u, v, distance);
            auto push = [&](EVREventType type) -> VREvent_t & {
                if (overlay.events.size() >= 256)
                    overlay.events.erase(overlay.events.begin());
                VREvent_t event{};
                event.eventType = type;
                event.trackedDeviceIndex = hand;
                overlay.events.push_back(event);
                return overlay.events.back();
            };
            auto mouse = [&](EVREventType type) {
                VREvent_t &event = push(type);
                event.data.mouse.x = overlay.laserX;
                event.data.mouse.y = overlay.laserY;
                event.data.mouse.button = type == VREvent_MouseMove && !overlay.laserDown ? 0 : VRMouseButton_Left;
            };
            if (!hit)
            {
                if (overlay.laserDown)
                    mouse(VREvent_MouseButtonUp);
                if (overlay.laserOn)
                    Log("[laser] off %s", overlay.key.c_str());
                overlay.laserOn = overlay.laserDown = false;
                continue;
            }
            float x, y;
            MouseCoordinates(overlay, u, v, x, y);
            if (!overlay.laserOn)
                Log("[laser] on %s (%s hand) at %.0f, %.0f", overlay.key.c_str(), hand == kRightHand ? "right" : "left", x, y);
            overlay.laserOn = true;
            if (x != overlay.laserX || y != overlay.laserY)
            {
                overlay.laserX = x;
                overlay.laserY = y;
                mouse(VREvent_MouseMove);
            }
            if (g_LaserDown != overlay.laserDown)
            {
                overlay.laserDown = g_LaserDown;
                mouse(g_LaserDown ? VREvent_MouseButtonDown : VREvent_MouseButtonUp);
                Log("[laser] button %s on %s at %.0f, %.0f", g_LaserDown ? "down" : "up", overlay.key.c_str(), x, y);
            }
            for (; g_LaserScroll != 0; g_LaserScroll -= g_LaserScroll > 0 ? 1 : -1)
            {
                VREvent_t &event = push(VREvent_ScrollDiscrete);
                event.data.scroll.ydelta = g_LaserScroll > 0 ? 1.0f : -1.0f;
                event.data.scroll.viewportscale = 1.0f;
                Log("[laser] scroll %+.0f on %s at %.0f, %.0f", event.data.scroll.ydelta, overlay.key.c_str(), x, y);
            }
        }
        g_LaserScroll = 0; // nothing hit: the thumbstick does nothing
    }

    // Points a controller at a spot of the visible overlay with mouse input (u, v from its top
    // left, 0…1), from where it is (g_Mutex held).
    std::string Aim(TrackedDeviceIndex_t hand, float u, float v)
    {
        for (const auto &entry : g_Overlays)
        {
            const Overlay &overlay = entry.second;
            float width, height;
            if (!overlay.mouseInput || !overlay.visible || !overlay.hasTransform || overlay.headRelative || !OverlaySize(overlay, width, height))
                continue;
            const HmdMatrix34_t &m = overlay.transform;
            const float x = (u - 0.5f) * width, y = (0.5f - v) * height;
            float direction[3];
            for (int i = 0; i < 3; ++i)
                direction[i] = m.m[i][0] * x + m.m[i][1] * y + m.m[i][3] - g_Poses[hand].position[i];
            const float length = sqrtf(direction[0] * direction[0] + direction[1] * direction[1] + direction[2] * direction[2]);
            if (length < 1e-6f)
                return "err controller in the overlay";
            const float r = 180.0f / 3.14159265358979f;
            // Forward of PoseMatrix: (-sin yaw cos pitch, sin pitch, -cos yaw cos pitch).
            g_Poses[hand].angles[0] = asinf(direction[1] / length) * r;
            g_Poses[hand].angles[1] = atan2f(-direction[0], -direction[2]) * r;
            g_Poses[hand].angles[2] = 0;
            g_Glides[hand].active = false;
            return "ok " + overlay.key;
        }
        return "err no visible overlay with mouse input";
    }

    // Draws a head-relative overlay with a texture (e.g. the HUD) into an eye image where it is: a
    // flat quad (no curvature), sampled bilinearly from shotPixels within its texture bounds. The
    // eye's axes are the head's, side meters along its x (g_Mutex held).
    void CompositeTextureOverlay(const Overlay &overlay, float side, float tanHalfX, float tanHalfY, std::vector<uint8_t> &rgb, uint32_t width, uint32_t height)
    {
        float quadWidth, quadHeight;
        if (!OverlaySize(overlay, quadWidth, quadHeight))
            return;
        const HmdMatrix34_t &m = overlay.transform;
        const float center[3] = { m.m[0][3] - side, m.m[1][3], m.m[2][3] };
        const float axisX[3] = { m.m[0][0], m.m[1][0], m.m[2][0] }, axisY[3] = { m.m[0][1], m.m[1][1], m.m[2][1] };
        const float normal[3] = { m.m[0][2], m.m[1][2], m.m[2][2] };
        auto dot = [](const float *a, const float *b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; };
        const float centerAlongNormal = dot(center, normal);
        const VRTextureBounds_t &bounds = overlay.bounds;
        const uint32_t tw = overlay.shotWidth, th = overlay.shotHeight;
        auto texel = [&](int x, int y, int c) { return overlay.shotPixels[((size_t)std::clamp(y, 0, (int)th - 1) * tw + std::clamp(x, 0, (int)tw - 1)) * 4 + c] / 255.0f; };
        int minX = INT_MAX, minY = INT_MAX, maxX = -1, maxY = -1;
        for (uint32_t y = 0; y < height; ++y)
            for (uint32_t x = 0; x < width; ++x)
            {
                const float ray[3] = { (2 * (x + 0.5f) / width - 1) * tanHalfX, -(2 * (y + 0.5f) / height - 1) * tanHalfY, -1 };
                const float along = dot(ray, normal);
                if (fabsf(along) < 1e-6f)
                    continue;
                const float t = centerAlongNormal / along;
                if (t <= 0)
                    continue;
                const float hit[3] = { ray[0] * t - center[0], ray[1] * t - center[1], ray[2] * t - center[2] };
                const float u = dot(hit, axisX) / quadWidth + 0.5f, v = 0.5f - dot(hit, axisY) / quadHeight;
                if (u < 0 || u >= 1 || v < 0 || v >= 1)
                    continue;
                const float tx = (bounds.uMin + u * (bounds.uMax - bounds.uMin)) * tw - 0.5f;
                const float ty = (bounds.vMin + v * (bounds.vMax - bounds.vMin)) * th - 0.5f;
                const int x0 = (int)floorf(tx), y0 = (int)floorf(ty);
                const float fx = tx - x0, fy = ty - y0;
                float src[4];
                for (int c = 0; c < 4; ++c)
                    src[c] = (texel(x0, y0, c) * (1 - fx) + texel(x0 + 1, y0, c) * fx) * (1 - fy) + (texel(x0, y0 + 1, c) * (1 - fx) + texel(x0 + 1, y0 + 1, c) * fx) * fy;
                const float a = src[3] * overlay.alpha;
                if (a <= 0 && overlay.premultiplied && src[0] + src[1] + src[2] <= 0)
                    continue;
                uint8_t *dst = &rgb[((size_t)y * width + x) * 3];
                for (int c = 0; c < 3; ++c)
                {
                    const float color = overlay.premultiplied ? src[c] * overlay.alpha : src[c] * a;
                    dst[c] = (uint8_t)std::clamp(dst[c] * (1 - a) + color * 255.0f + 0.5f, 0.0f, 255.0f);
                }
                minX = (std::min)(minX, (int)x), maxX = (std::max)(maxX, (int)x);
                minY = (std::min)(minY, (int)y), maxY = (std::max)(maxY, (int)y);
            }
        Log("[shot] overlay %s in the %s eye: quad %.3f x %.3f m at %.3f, %.3f, %.3f of the head, content x %d..%d, y %d..%d of %ux%u",
            overlay.key.c_str(), side < 0 ? "left" : "right", quadWidth, quadHeight, m.m[0][3], m.m[1][3], m.m[2][3], minX, maxX, minY, maxY, width, height);
    }

    // Draws the visible overlays set with SetOverlayRaw (e.g. an aim dot) into an eye image, as the
    // compositor would show them. Assumes the eye image is a symmetric frustum covering the whole
    // field of view (as the mod renders it; the bounds of Submit only crop it). Each overlay is
    // drawn as a square facing the eye, at its center (g_Mutex held).
    void CompositeRawOverlays(EVREye eye, std::vector<uint8_t> &rgb, uint32_t width, uint32_t height)
    {
        float l, r, t, b;
        ProjectionRaw(Eye_Left, l, r, t, b);
        const float tanHalfX = (std::max)((std::max)(-l, r), (std::max)(r, -l)); // both eyes mirrored
        const float tanHalfY = (std::max)(-t, b);
        const HmdMatrix34_t head = PoseMatrix(g_Poses[0]);
        const float side = eye == Eye_Left ? -kHalfIpd : kHalfIpd;
        const float eyePos[3] = { head.m[0][3] + head.m[0][0] * side, head.m[1][3] + head.m[1][0] * side, head.m[2][3] + head.m[2][0] * side };
        std::vector<const Overlay *> sorted;
        for (const auto &entry : g_Overlays)
            sorted.push_back(&entry.second);
        std::stable_sort(sorted.begin(), sorted.end(), [](const Overlay *a, const Overlay *b) { return a->sortOrder < b->sortOrder; });
        for (const Overlay *drawn : sorted)
        {
            const Overlay &overlay = *drawn;
            if (overlay.visible && overlay.hasTransform && overlay.headRelative && !overlay.shotPixels.empty())
            {
                CompositeTextureOverlay(overlay, side, tanHalfX, tanHalfY, rgb, width, height);
                continue;
            }
            if (!overlay.visible || overlay.raw.empty() || !overlay.hasTransform)
                continue;
            float center[3];
            for (int i = 0; i < 3; ++i)
                center[i] = overlay.headRelative
                    ? head.m[i][0] * overlay.transform.m[0][3] + head.m[i][1] * overlay.transform.m[1][3] + head.m[i][2] * overlay.transform.m[2][3] + head.m[i][3]
                    : overlay.transform.m[i][3];
            float d[3], p[3];
            for (int i = 0; i < 3; ++i)
                d[i] = center[i] - eyePos[i];
            for (int i = 0; i < 3; ++i) // into the eye's axes: transpose of the head rotation
                p[i] = head.m[0][i] * d[0] + head.m[1][i] * d[1] + head.m[2][i] * d[2];
            if (-p[2] <= 0.001f)
                continue;
            const float tanX = p[0] / -p[2], tanDown = -p[1] / -p[2];
            const float cx = (0.5f + 0.5f * tanX / tanHalfX) * width, cy = (0.5f + 0.5f * tanDown / tanHalfY) * height;
            const float distance = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
            const float size = (std::max)(1.0f, overlay.widthInMeters / distance * width / (2 * tanHalfX));
            for (int y = (int)floorf(cy - size / 2); y < (int)ceilf(cy + size / 2); ++y)
                for (int x = (int)floorf(cx - size / 2); x < (int)ceilf(cx + size / 2); ++x)
                {
                    if (x < 0 || y < 0 || x >= (int)width || y >= (int)height)
                        continue;
                    const uint32_t sx = (std::min)(overlay.rawWidth - 1, (uint32_t)((x - (cx - size / 2)) / size * overlay.rawWidth));
                    const uint32_t sy = (std::min)(overlay.rawHeight - 1, (uint32_t)((y - (cy - size / 2)) / size * overlay.rawHeight));
                    const uint8_t *src = &overlay.raw[(sy * overlay.rawWidth + sx) * 4];
                    const float a = src[3] / 255.0f * overlay.alpha;
                    uint8_t *dst = &rgb[((size_t)y * width + x) * 3];
                    for (int c = 0; c < 3; ++c)
                        dst[c] = (uint8_t)(dst[c] * (1 - a) + src[c] * a);
                }
            Log("[shot] overlay %s in the %s eye at %.1f, %.1f (%.1f px)", overlay.key.c_str(), eye == Eye_Left ? "left" : "right", cx, cy, size);
        }
    }

    // Saves a texture for the pending screenshot (g_Mutex held); an eye gets the raw overlays.
    // An overlay (channels 4) is saved with its alpha.
    void SaveTexture(const Texture_t *texture, const std::string &part, int eye = -1, int channels = 3)
    {
        const std::string file = "headless\\" + g_Shot.name + "_" + part + ".png";
        if (!texture || texture->eType != TextureType_Vulkan || !texture->handle)
        {
            g_Shot.errors.push_back(part + ": not a Vulkan texture");
            return;
        }
        std::vector<uint8_t> rgb;
        uint32_t width = 0, height = 0;
        const std::string error = ReadVulkanTexture(*(const VRVulkanTextureData_t *)texture->handle, rgb, width, height, g_Shot.scale, channels);
        if (error.empty() && eye >= 0)
            CompositeRawOverlays((EVREye)eye, rgb, width, height);
        if (!error.empty())
            g_Shot.errors.push_back(part + ": " + error);
        else if (!WritePng(file, rgb, width, height, channels))
            g_Shot.errors.push_back(part + ": can't write " + file);
        else
            g_Shot.files.push_back(file);
        Log("[shot] %s: %s", part.c_str(), error.empty() ? file.c_str() : error.c_str());
    }

    // ---------------------------------------------------------------- interfaces

    class System : public headless::StubIVRSystem
    {
    public:
        void GetRecommendedRenderTargetSize(uint32_t *width, uint32_t *height) override
        {
            *width = g_RenderWidth;
            *height = g_RenderHeight;
        }

        void GetProjectionRaw(EVREye eye, float *left, float *right, float *top, float *bottom) override
        {
            ProjectionRaw(eye, *left, *right, *top, *bottom);
        }

        HmdMatrix44_t GetProjectionMatrix(EVREye eye, float zNear, float zFar) override
        {
            float l, r, t, b;
            GetProjectionRaw(eye, &l, &r, &t, &b);
            HmdMatrix44_t m{};
            m.m[0][0] = 2 / (r - l);
            m.m[0][2] = (r + l) / (r - l);
            m.m[1][1] = 2 / (b - t);
            m.m[1][2] = (b + t) / (b - t);
            m.m[2][2] = -zFar / (zFar - zNear);
            m.m[2][3] = -zFar * zNear / (zFar - zNear);
            m.m[3][2] = -1;
            return m;
        }

        HmdMatrix34_t GetEyeToHeadTransform(EVREye eye) override
        {
            HmdMatrix34_t m{};
            m.m[0][0] = m.m[1][1] = m.m[2][2] = 1;
            m.m[0][3] = eye == Eye_Left ? -kHalfIpd : kHalfIpd;
            return m;
        }

        void GetDeviceToAbsoluteTrackingPose(ETrackingUniverseOrigin, float, TrackedDevicePose_t *poses, uint32_t count) override
        {
            FillPoses(poses, count);
        }

        TrackedDeviceIndex_t GetTrackedDeviceIndexForControllerRole(ETrackedControllerRole role) override
        {
            return role == TrackedControllerRole_LeftHand ? kLeftHand : role == TrackedControllerRole_RightHand ? kRightHand : k_unTrackedDeviceIndexInvalid;
        }

        ETrackedControllerRole GetControllerRoleForTrackedDeviceIndex(TrackedDeviceIndex_t index) override
        {
            return index == kLeftHand ? TrackedControllerRole_LeftHand : index == kRightHand ? TrackedControllerRole_RightHand : TrackedControllerRole_Invalid;
        }

        ETrackedDeviceClass GetTrackedDeviceClass(TrackedDeviceIndex_t index) override
        {
            return index == 0 ? TrackedDeviceClass_HMD : index < kDevices ? TrackedDeviceClass_Controller : TrackedDeviceClass_Invalid;
        }

        bool IsTrackedDeviceConnected(TrackedDeviceIndex_t index) override { return index < kDevices; }

        uint32_t GetStringTrackedDeviceProperty(TrackedDeviceIndex_t device, ETrackedDeviceProperty property, char *value, uint32_t size, ETrackedPropertyError *error) override
        {
            const bool hand = device == kLeftHand || device == kRightHand;
            const std::string text = hand && property == Prop_ControllerType_String ? g_ControllerType : "Headless";
            if (error)
                *error = TrackedProp_Success;
            if (value && size)
                strncpy_s(value, size, text.c_str(), _TRUNCATE);
            return (uint32_t)text.size() + 1;
        }

        bool PollNextEvent(VREvent_t *, uint32_t) override { return false; }
        bool PollNextEventWithPose(ETrackingUniverseOrigin, VREvent_t *, uint32_t, TrackedDevicePose_t *) override { return false; }
        bool IsInputAvailable() override { return true; }
        bool ShouldApplicationPause() override { return false; }
        const char *GetRuntimeVersion() override { return "headless"; }
    };

    class Compositor : public headless::StubIVRCompositor
    {
    public:
        void SetTrackingSpace(ETrackingUniverseOrigin origin) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (origin != g_TrackingSpace)
                g_PoseSpaceFrom = g_Frame + kTrackingSpaceLag;
            g_TrackingSpace = origin;
            Log("tracking space %s, poses follow at frame %llu", origin == TrackingUniverseSeated ? "seated" : "standing",
                (unsigned long long)g_PoseSpaceFrom);
        }
        ETrackingUniverseOrigin GetTrackingSpace() override { return g_TrackingSpace; }

        // Paces frames like a headset at g_FrameRate.
        EVRCompositorError WaitGetPoses(TrackedDevicePose_t *render, uint32_t renderCount, TrackedDevicePose_t *game, uint32_t gameCount) override
        {
            using clock = std::chrono::steady_clock;
            static clock::time_point next = clock::now();
            const auto period = std::chrono::duration_cast<clock::duration>(std::chrono::duration<double>(1.0 / g_FrameRate));
            next = std::max(next + period, clock::now() - period);
            std::this_thread::sleep_until(next);

            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                AdvanceGlides();
                UpdateLaser();
            }
            if (render)
                FillPoses(render, renderCount);
            if (game)
                FillPoses(game, gameCount);
            {
                std::lock_guard<std::mutex> lock(g_Mutex);
                ++g_Frame;
            }
            g_Changed.notify_all();
            return VRCompositorError_None;
        }

        EVRCompositorError GetLastPoses(TrackedDevicePose_t *render, uint32_t renderCount, TrackedDevicePose_t *game, uint32_t gameCount) override
        {
            if (render)
                FillPoses(render, renderCount);
            if (game)
                FillPoses(game, gameCount);
            return VRCompositorError_None;
        }

        EVRCompositorError Submit(EVREye eye, const Texture_t *texture, const VRTextureBounds_t *, EVRSubmitFlags) override
        {
            if (g_StaleCheck.enabled && texture && texture->eType == TextureType_Vulkan && texture->handle)
                g_StaleCheck.Check(eye, *(const VRVulkanTextureData_t *)texture->handle);
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (g_Shot.pending && !g_Shot.eyeDone[eye])
            {
                // Visible overlays with a texture: the menu as _overlay, others as _overlay_KEY, with
                // alpha; head-relative ones are also drawn into the eyes.
                if (eye == Eye_Left)
                    for (auto &entry : g_Overlays)
                    {
                        Overlay &overlay = entry.second;
                        overlay.shotPixels.clear();
                        if (!overlay.visible || !overlay.hasTexture)
                            continue;
                        SaveTexture(&overlay.texture, overlay.key == "MenuOverlayKey" ? "overlay" : "overlay_" + overlay.key, -1, 4);
                        if (overlay.headRelative && overlay.texture.eType == TextureType_Vulkan && overlay.texture.handle)
                        {
                            const std::string error = ReadVulkanTexture(*(const VRVulkanTextureData_t *)overlay.texture.handle, overlay.shotPixels,
                                overlay.shotWidth, overlay.shotHeight, 1, 4);
                            if (!error.empty())
                                overlay.shotPixels.clear();
                        }
                    }
                SaveTexture(texture, eye == Eye_Left ? "left" : "right", eye);
                g_Shot.eyeDone[eye] = true;
                FinishShotIfDone();
            }
            if (g_Record.remaining > 0 && texture && texture->eType == TextureType_Vulkan && texture->handle)
            {
                if (eye == Eye_Left || g_Record.frames.empty())
                {
                    g_Record.frames.emplace_back();
                    g_Record.frames.back().frame = g_Frame;
                }
                RecordedFrame &recorded = g_Record.frames.back();
                const std::string error = ReadVulkanTexture(*(const VRVulkanTextureData_t *)texture->handle, recorded.eye[eye],
                    recorded.width, recorded.height, g_Record.scale);
                if (!error.empty())
                    g_Record.errors.push_back(error);
                if (eye == Eye_Right && --g_Record.remaining == 0)
                    g_Changed.notify_all();
            }
            return VRCompositorError_None;
        }

        uint32_t GetVulkanInstanceExtensionsRequired(char *value, uint32_t size) override
        {
            if (value && size)
                value[0] = 0;
            return 1;
        }

        uint32_t GetVulkanDeviceExtensionsRequired(VkPhysicalDevice_T *, char *value, uint32_t size) override
        {
            if (value && size)
                value[0] = 0;
            return 1;
        }

        void PostPresentHandoff() override {}
        bool CanRenderScene() override { return true; }
    };

    class Input : public headless::StubIVRInput
    {
    public:
        EVRInputError SetActionManifestPath(const char *path) override
        {
            Log("[input] action manifest %s", path);
            LoadBindings(path);
            return VRInputError_None;
        }

        // The input sources bound to the action in the default bindings; the rest of the array 0.
        // SteamVR also reports none while its dashboard has the input (not simulated).
        EVRInputError GetActionOrigins(VRActionSetHandle_t, VRActionHandle_t action, VRInputValueHandle_t *origins, uint32_t count) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            const auto name = g_ActionNames.find(action);
            if (name == g_ActionNames.end())
                return VRInputError_InvalidHandle;
            for (uint32_t i = 0; i < count; ++i)
                origins[i] = k_ulInvalidInputValueHandle;
            const auto bound = g_Origins.find(Lower(name->second));
            if (bound == g_Origins.end())
                return VRInputError_None;
            for (uint32_t i = 0; i < count && i < bound->second.size(); ++i)
                origins[i] = PathHandle(bound->second[i]);
            return VRInputError_None;
        }

        // The hand's path and device. No model component: SteamVR gives none for the Touch
        // controllers (seen in Portal: Revolution VR); for other types unknown, none either.
        EVRInputError GetOriginTrackedDeviceInfo(VRInputValueHandle_t origin, InputOriginInfo_t *info, uint32_t size) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            std::string hand, input;
            TrackedDeviceIndex_t device;
            if (!info || size < sizeof(InputOriginInfo_t) || !SplitOrigin(origin, hand, device, input))
                return VRInputError_InvalidHandle;
            memset(info, 0, sizeof(InputOriginInfo_t));
            info->devicePath = PathHandle(hand);
            info->trackedDeviceIndex = device;
            return VRInputError_None;
        }

        // English names in SteamVR's style, "Right Hand Oculus Touch B Button" with all parts.
        // Assumed, not taken from SteamVR: "Joystick" for Touch as in Portal: Revolution VR's log.
        EVRInputError GetOriginLocalizedName(VRInputValueHandle_t origin, char *text, uint32_t size, int32_t sections) override
        {
            static const std::map<std::string, std::string> kInputs = {
                { "a", "A Button" }, { "b", "B Button" }, { "x", "X Button" }, { "y", "Y Button" },
                { "trigger", "Trigger" }, { "grip", "Grip" }, { "joystick", "Joystick" }, { "thumbstick", "Thumbstick" },
                { "trackpad", "Trackpad" }, { "application_menu", "Menu" }, { "system", "System" },
            };
            static const std::map<std::string, std::string> kTypes = {
                { "oculus_touch", "Oculus Touch" }, { "knuckles", "Index Controller" }, { "vive_cosmos_controller", "VIVE Cosmos Controller" },
            };
            std::lock_guard<std::mutex> lock(g_Mutex);
            std::string hand, input;
            TrackedDeviceIndex_t device;
            if (!text || !size || !SplitOrigin(origin, hand, device, input))
                return VRInputError_InvalidHandle;
            std::string name;
            const auto add = [&name](const std::string &part) { name += (name.empty() ? "" : " ") + part; };
            if (sections & VRInputString_Hand)
                add(device == kLeftHand ? "Left Hand" : "Right Hand");
            if (sections & VRInputString_ControllerType)
                add(kTypes.count(g_ControllerType) ? kTypes.at(g_ControllerType) : g_ControllerType);
            if (sections & VRInputString_InputSource)
                add(kInputs.count(input) ? kInputs.at(input) : input);
            if (name.size() + 1 > size)
                return VRInputError_BufferTooSmall;
            strcpy_s(text, size, name.c_str());
            return VRInputError_None;
        }

        EVRInputError GetActionSetHandle(const char *name, VRActionSetHandle_t *handle) override
        {
            return GetActionHandle(name, handle);
        }

        // Logged when a vibration starts (after 0.2 s without one) or its amplitude changes.
        EVRInputError TriggerHapticVibrationAction(VRActionHandle_t action, float start, float duration, float frequency, float amplitude, VRInputValueHandle_t) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            if (!g_ActionNames.count(action))
                return VRInputError_InvalidHandle;
            static std::map<VRActionHandle_t, std::pair<float, ULONGLONG>> last;
            const ULONGLONG now = GetTickCount64();
            auto &[lastAmplitude, lastAt] = last[action];
            if (now - lastAt > 200 || fabsf(amplitude - lastAmplitude) > 0.01f)
                Log("[haptic] %s amplitude %.3f, %.3f s at %.0f Hz (start %.3f)", g_ActionNames[action].c_str(), amplitude, duration, frequency, start);
            lastAmplitude = amplitude;
            lastAt = now;
            return VRInputError_None;
        }

        EVRInputError GetActionHandle(const char *name, VRActionHandle_t *handle) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_ActionHandles.find(name);
            if (it == g_ActionHandles.end())
            {
                const VRActionHandle_t next = g_ActionHandles.size() + 1;
                it = g_ActionHandles.emplace(name, next).first;
                g_ActionNames[next] = name;
            }
            *handle = it->second;
            return VRInputError_None;
        }

        EVRInputError GetInputSourceHandle(const char *path, VRInputValueHandle_t *handle) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_PathHandles.emplace(path, g_PathHandles.size() + 1).first;
            *handle = it->second;
            return VRInputError_None;
        }

        // Button changes count from one update to the next, as with SteamVR.
        EVRInputError UpdateActionState(VRActiveActionSet_t *, uint32_t, uint32_t) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            g_ButtonBefore = g_ButtonNow;
            for (const auto &action : g_ActionNames)
            {
                bool pressed = false;
                Lookup(g_Buttons, action.second, pressed);
                g_ButtonNow[action.first] = pressed;
            }
            return VRInputError_None;
        }

        EVRInputError GetDigitalActionData(VRActionHandle_t action, InputDigitalActionData_t *data, uint32_t size, VRInputValueHandle_t) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            memset(data, 0, size);
            data->bActive = true;
            data->bState = g_ButtonNow[action];
            data->bChanged = data->bState != g_ButtonBefore[action];
            return VRInputError_None;
        }

        EVRInputError GetAnalogActionData(VRActionHandle_t action, InputAnalogActionData_t *data, uint32_t size, VRInputValueHandle_t) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            memset(data, 0, size);
            data->bActive = true;
            std::pair<float, float> value(0.0f, 0.0f);
            Lookup(g_Axes, g_ActionNames[action], value);
            data->x = value.first;
            data->y = value.second;
            return VRInputError_None;
        }
    };

    class OverlayApi : public headless::StubIVROverlay
    {
    public:
        EVROverlayError CreateOverlay(const char *key, const char *, VROverlayHandle_t *handle) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            *handle = g_Overlays.size() + 1;
            g_Overlays[*handle].key = key;
            return VROverlayError_None;
        }

        EVROverlayError FindOverlay(const char *key, VROverlayHandle_t *handle) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            for (const auto &overlay : g_Overlays)
                if (overlay.second.key == key)
                {
                    *handle = overlay.first;
                    return VROverlayError_None;
                }
            return VROverlayError_UnknownOverlay;
        }

        EVROverlayError ShowOverlay(VROverlayHandle_t handle) override { return SetVisible(handle, true); }
        EVROverlayError HideOverlay(VROverlayHandle_t handle) override { return SetVisible(handle, false); }

        bool IsOverlayVisible(VROverlayHandle_t handle) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            return it != g_Overlays.end() && it->second.visible;
        }

        EVROverlayError SetOverlayTexture(VROverlayHandle_t handle, const Texture_t *texture) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            it->second.texture = *texture;
            it->second.hasTexture = true;
            if (texture->eType == TextureType_Vulkan && texture->handle)
            {
                const auto *data = (const VRVulkanTextureData_t *)texture->handle;
                it->second.textureWidth = data->m_nWidth;
                it->second.textureHeight = data->m_nHeight;
            }
            return VROverlayError_None;
        }

        bool PollNextOverlayEvent(VROverlayHandle_t handle, VREvent_t *event, uint32_t size) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end() || it->second.events.empty() || !event)
                return false;
            memcpy(event, &it->second.events.front(), (std::min)((size_t)size, sizeof(VREvent_t)));
            it->second.events.erase(it->second.events.begin());
            return true;
        }

        bool ComputeOverlayIntersection(VROverlayHandle_t handle, const VROverlayIntersectionParams_t *params, VROverlayIntersectionResults_t *results) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            float u, v, distance;
            if (it == g_Overlays.end() || !params)
                return false;
            float source[3] = { params->vSource.v[0], params->vSource.v[1] + SpaceHeight(params->eOrigin), params->vSource.v[2] };
            if (!RayHit(it->second, source, params->vDirection.v, u, v, distance))
                return false;
            if (results)
            {
                for (int i = 0; i < 3; ++i)
                {
                    results->vPoint.v[i] = params->vSource.v[i] + params->vDirection.v[i] * distance;
                    results->vNormal.v[i] = it->second.transform.m[i][2];
                }
                results->vUVs.v[0] = u;
                results->vUVs.v[1] = 1 - v;
                results->fDistance = distance;
            }
            return true;
        }

        // Kept for overlays drawn into screenshots (CompositeRawOverlays).
        EVROverlayError SetOverlayRaw(VROverlayHandle_t handle, void *buffer, uint32_t width, uint32_t height, uint32_t bytesPerPixel) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            if (bytesPerPixel != 4 || !buffer || !width || !height)
                return VROverlayError_InvalidParameter;
            const uint8_t *pixels = static_cast<const uint8_t *>(buffer);
            it->second.raw.assign(pixels, pixels + (size_t)width * height * 4);
            it->second.rawWidth = width;
            it->second.rawHeight = height;
            return VROverlayError_None;
        }

        EVROverlayError SetOverlayTransformAbsolute(VROverlayHandle_t handle, ETrackingUniverseOrigin origin, const HmdMatrix34_t *transform) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            it->second.transform = *transform;
            it->second.transform.m[1][3] += SpaceHeight(origin); // stored standing
            it->second.hasTransform = true;
            it->second.headRelative = false;
            return VROverlayError_None;
        }

        // Only the HMD; drawn into screenshots as an overlay facing the eye (CompositeRawOverlays).
        EVROverlayError SetOverlayTransformTrackedDeviceRelative(VROverlayHandle_t handle, TrackedDeviceIndex_t device, const HmdMatrix34_t *transform) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            if (device != k_unTrackedDeviceIndex_Hmd)
                return VROverlayError_InvalidParameter;
            it->second.transform = *transform;
            it->second.hasTransform = true;
            it->second.headRelative = true;
            return VROverlayError_None;
        }

        EVROverlayError SetOverlaySortOrder(VROverlayHandle_t handle, uint32_t sortOrder) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            it->second.sortOrder = sortOrder;
            return VROverlayError_None;
        }

        EVROverlayError SetOverlayWidthInMeters(VROverlayHandle_t handle, float width) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            it->second.widthInMeters = width;
            return VROverlayError_None;
        }

        EVROverlayError SetOverlayAlpha(VROverlayHandle_t handle, float alpha) override
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            it->second.alpha = alpha;
            return VROverlayError_None;
        }

        const char *GetOverlayErrorNameFromEnum(EVROverlayError error) override
        {
            return error == VROverlayError_None ? "VROverlayError_None" : "VROverlayError (headless)";
        }

        // Only IsPremultiplied matters (CompositeTextureOverlay); others are accepted and ignored.
        EVROverlayError SetOverlayFlag(VROverlayHandle_t handle, VROverlayFlags flag, bool enabled) override
        {
            if (flag != VROverlayFlags_IsPremultiplied)
                return VROverlayError_None;
            const bool premultiplied = enabled;
            return Set(handle, [premultiplied](Overlay &overlay) { overlay.premultiplied = premultiplied; });
        }
        EVROverlayError SetOverlayInputMethod(VROverlayHandle_t handle, VROverlayInputMethod method) override
        {
            return Set(handle, [&](Overlay &overlay) { overlay.mouseInput = method == VROverlayInputMethod_Mouse; });
        }
        EVROverlayError SetOverlayMouseScale(VROverlayHandle_t handle, const HmdVector2_t *scale) override
        {
            return Set(handle, [&](Overlay &overlay) { overlay.mouseScale = *scale; });
        }
        EVROverlayError SetOverlayCurvature(VROverlayHandle_t, float) override { return VROverlayError_None; }
        EVROverlayError SetOverlayTexelAspect(VROverlayHandle_t handle, float aspect) override
        {
            return Set(handle, [&](Overlay &overlay) { overlay.texelAspect = aspect; });
        }
        EVROverlayError SetOverlayTextureBounds(VROverlayHandle_t handle, const VRTextureBounds_t *bounds) override
        {
            return Set(handle, [&](Overlay &overlay) { overlay.bounds = *bounds; });
        }

        template <typename F> EVROverlayError Set(VROverlayHandle_t handle, F change)
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            change(it->second);
            return VROverlayError_None;
        }

    private:
        EVROverlayError SetVisible(VROverlayHandle_t handle, bool visible)
        {
            std::lock_guard<std::mutex> lock(g_Mutex);
            auto it = g_Overlays.find(handle);
            if (it == g_Overlays.end())
                return VROverlayError_UnknownOverlay;
            if (it->second.visible != visible)
                Log("[overlay] %s %s", it->second.key.c_str(), visible ? "shown" : "hidden");
            it->second.visible = visible;
            return VROverlayError_None;
        }
    };

    class Applications : public headless::StubIVRApplications
    {
    public:
        EVRApplicationError AddApplicationManifest(const char *path, bool) override
        {
            Log("[apps] manifest %s", path);
            return VRApplicationError_None;
        }
    };

    class RenderModels : public headless::StubIVRRenderModels
    {
    public:
        bool GetComponentStateForDevicePath(const char *, const char *, VRInputValueHandle_t, const RenderModel_ControllerMode_State_t *, RenderModel_ComponentState_t *) override { return false; }
    };

    System g_System;
    Compositor g_Compositor;
    Input g_Input;
    OverlayApi g_Overlay;
    Applications g_Applications;
    RenderModels g_RenderModels;
    headless::StubIVRChaperone g_Chaperone;
    headless::StubIVRSettings g_Settings;

    // ---------------------------------------------------------------- control connection

    bool WaitFrames(std::unique_lock<std::mutex> &lock, uint64_t frames, int timeoutMs = 30000)
    {
        const uint64_t target = g_Frame + frames;
        return g_Changed.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] { return g_Frame >= target; });
    }

    std::string Command(const std::string &line)
    {
        std::istringstream in(line);
        std::string cmd;
        in >> cmd;
        cmd = Lower(cmd);
        std::unique_lock<std::mutex> lock(g_Mutex);

        if (cmd == "hmd" || cmd == "hand")
        {
            uint32_t device = 0;
            if (cmd == "hand")
            {
                std::string side;
                in >> side;
                side = Lower(side);
                if (side != "left" && side != "right")
                    return "err hand left|right x y z pitch yaw roll";
                device = side == "left" ? kLeftHand : kRightHand;
            }
            Pose pose{};
            if (!(in >> pose.position[0] >> pose.position[1] >> pose.position[2]))
                return "err " + cmd + " x y z [pitch yaw roll]";
            in >> pose.angles[0] >> pose.angles[1] >> pose.angles[2];
            g_Poses[device] = pose;
            g_Glides[device].active = false;
            return "ok";
        }
        if (cmd == "glide")
        {
            std::string which;
            in >> which;
            which = Lower(which);
            const uint32_t device = which == "hmd" ? 0 : which == "left" ? kLeftHand : which == "right" ? kRightHand : kDevices;
            Pose pose{};
            uint64_t frames = 0;
            if (device == kDevices || !(in >> pose.position[0] >> pose.position[1] >> pose.position[2] >> pose.angles[0] >> pose.angles[1]
                                        >> pose.angles[2] >> frames) || frames == 0)
                return "err glide hmd|left|right x y z pitch yaw roll frames";
            g_Glides[device] = { true, g_Poses[device], pose, g_Frame, frames };
            return "ok";
        }
        if (cmd == "button")
        {
            std::string name;
            int value = 1;
            if (!(in >> name))
                return "err button NAME 0|1";
            in >> value;
            g_Buttons[name] = value != 0;
            return "ok";
        }
        if (cmd == "press")
        {
            std::string name;
            uint64_t frames = 5;
            if (!(in >> name))
                return "err press NAME [frames]";
            in >> frames;
            g_Buttons[name] = true;
            const bool ok = WaitFrames(lock, frames);
            g_Buttons[name] = false;
            return ok ? "ok" : "err no frames";
        }
        if (cmd == "axis")
        {
            std::string name;
            float x = 0, y = 0;
            if (!(in >> name >> x))
                return "err axis NAME x [y]";
            in >> y;
            g_Axes[name] = { x, y };
            return "ok";
        }
        if (cmd == "wait")
        {
            uint64_t frames = 1;
            in >> frames;
            return WaitFrames(lock, frames, 120000) ? "ok frame " + std::to_string(g_Frame) : "err no frames";
        }
        if (cmd == "fps")
        {
            float fps = 0;
            if (!(in >> fps) || fps < 1)
                return "err fps N";
            g_FrameRate = fps;
            return "ok";
        }
        if (cmd == "screenshot")
        {
            std::string name;
            int scale = 2;
            if (!(in >> name))
                return "err screenshot NAME [scale]";
            in >> scale;
            CreateDirectoryA("headless", nullptr);
            g_Shot = Screenshot();
            g_Shot.pending = true;
            g_Shot.name = name;
            g_Shot.scale = scale;
            if (!g_Changed.wait_for(lock, std::chrono::seconds(20), [] { return !g_Shot.pending; }))
            {
                g_Shot.pending = false;
                return "err no frame submitted";
            }
            std::string reply = g_Shot.errors.empty() ? "ok" : "err";
            for (const auto &file : g_Shot.files)
                reply += " " + file;
            for (const auto &error : g_Shot.errors)
                reply += " [" + error + "]";
            return reply;
        }
        if (cmd == "record")
        {
            std::string name;
            int frames = 0, scale = 4;
            if (!(in >> name >> frames) || frames <= 0)
                return "err record NAME FRAMES [scale]";
            in >> scale;
            g_Record = Recording();
            g_Record.name = name;
            g_Record.scale = (std::max)(scale, 1);
            g_Record.remaining = frames;
            return "ok";
        }
        if (cmd == "recorded")
        {
            if (!g_Changed.wait_for(lock, std::chrono::seconds(60), [] { return g_Record.remaining <= 0; }))
            {
                g_Record.remaining = 0;
                return "err not all frames submitted, " + std::to_string(g_Record.frames.size()) + " recorded";
            }
            CreateDirectoryA("headless", nullptr);
            int written = 0;
            for (size_t i = 0; i < g_Record.frames.size(); ++i)
            {
                const RecordedFrame &recorded = g_Record.frames[i];
                char number[16];
                snprintf(number, sizeof(number), "%03zu", i);
                for (int eye = 0; eye < 2; ++eye)
                    if (!recorded.eye[eye].empty() &&
                        WritePng("headless\\" + g_Record.name + "_" + number + (eye == 0 ? "_left.png" : "_right.png"), recorded.eye[eye], recorded.width, recorded.height))
                        ++written;
            }
            std::string reply = "ok " + std::to_string(written) + " images, frames";
            for (const auto &recorded : g_Record.frames)
                reply += " " + std::to_string(recorded.frame);
            for (const auto &error : g_Record.errors)
                reply += " [" + error + "]";
            g_Record = Recording();
            return reply;
        }
        if (cmd == "laser")
        {
            std::string what;
            in >> what;
            what = Lower(what);
            if (what == "down" || what == "up")
            {
                g_LaserDown = what == "down";
                return WaitFrames(lock, 2) ? "ok" : "err no frames";
            }
            if (what == "click")
            {
                uint64_t frames = 5;
                in >> frames;
                g_LaserDown = true;
                const bool ok = WaitFrames(lock, frames);
                g_LaserDown = false;
                return ok && WaitFrames(lock, 2) ? "ok" : "err no frames";
            }
            if (!what.empty())
                return "err laser [down|up|click [frames]]";
            std::ostringstream out;
            out << "ok";
            for (const auto &overlay : g_Overlays)
                if (overlay.second.laserOn)
                    out << " " << overlay.second.key << " " << (int)overlay.second.laserX << " " << (int)overlay.second.laserY;
            return out.str() == "ok" ? "ok off" : out.str();
        }
        if (cmd == "scroll")
        {
            int steps = 0;
            if (!(in >> steps))
                return "err scroll N (+ up, - down)";
            g_LaserScroll += steps;
            return WaitFrames(lock, 2) ? "ok" : "err no frames";
        }
        if (cmd == "aim")
        {
            std::string side;
            float u = 0, v = 0;
            if (!(in >> side >> u >> v) || (Lower(side) != "left" && Lower(side) != "right"))
                return "err aim left|right u v";
            const std::string reply = Aim(Lower(side) == "left" ? kLeftHand : kRightHand, u, v);
            return reply.compare(0, 2, "ok") == 0 && !WaitFrames(lock, 2) ? "err no frames" : reply;
        }
        if (cmd == "status")
        {
            std::ostringstream out;
            out << "ok frame " << g_Frame << " actions " << g_ActionHandles.size();
            if (g_StaleCheck.enabled)
                out << " stale " << g_StaleCheck.stale << "/" << g_StaleCheck.checked;
            out << " overlays";
            for (const auto &overlay : g_Overlays)
            {
                out << " " << overlay.second.key << (overlay.second.visible ? ":visible" : ":hidden");
                // Where an absolute overlay is, standing (meters above the floor).
                if (overlay.second.hasTransform && !overlay.second.headRelative)
                    out << "@" << overlay.second.transform.m[0][3] << "," << overlay.second.transform.m[1][3] << ","
                        << overlay.second.transform.m[2][3];
                // A head-relative one: where in the head's space, and its width in meters.
                if (overlay.second.hasTransform && overlay.second.headRelative)
                    out << "@head:" << overlay.second.transform.m[0][3] << "," << overlay.second.transform.m[1][3] << ","
                        << overlay.second.transform.m[2][3] << ",w" << overlay.second.widthInMeters;
            }
            return out.str();
        }
        if (cmd == "actions")
        {
            std::string reply = "ok";
            for (const auto &action : g_ActionHandles)
                reply += " " + action.first;
            return reply;
        }
        return "err unknown command: hmd hand glide button press axis aim laser scroll wait fps screenshot status actions";
    }

    void Serve(SOCKET client)
    {
        std::string buffer;
        char chunk[1024];
        int n;
        while ((n = recv(client, chunk, sizeof(chunk), 0)) > 0)
        {
            buffer.append(chunk, n);
            size_t end;
            while ((end = buffer.find('\n')) != std::string::npos)
            {
                std::string line = buffer.substr(0, end);
                buffer.erase(0, end + 1);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                if (line.empty())
                    continue;
                const std::string reply = Command(line) + "\n";
                Log("[control] %s -> %s", line.c_str(), reply.c_str());
                send(client, reply.data(), (int)reply.size(), 0);
            }
        }
        closesocket(client);
    }

    void ControlServer()
    {
        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        int port = 29540;
        if (const char *env = getenv("L4D2VR_HEADLESS_PORT"))
            port = atoi(env);
        SOCKET server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        BOOL reuse = TRUE;
        setsockopt(server, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons((u_short)port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (bind(server, (sockaddr *)&addr, sizeof(addr)) != 0 || listen(server, 4) != 0)
        {
            Log("[control] can't listen on 127.0.0.1:%d", port);
            return;
        }
        Log("[control] listening on 127.0.0.1:%d", port);
        for (;;)
        {
            SOCKET client = accept(server, nullptr, nullptr);
            if (client == INVALID_SOCKET)
                break;
            std::thread(Serve, client).detach();
        }
    }

    std::once_flag g_Started;
}

void LogUnimplemented(const char *method)
{
    static std::mutex mutex;
    static std::set<std::string> seen;
    std::lock_guard<std::mutex> lock(mutex);
    if (seen.insert(method).second)
        Log("[stub] %s (not implemented, returns zero)", method);
}

// ---------------------------------------------------------------- proxy

namespace
{
    // Headless only with L4D2VR_HEADLESS=1 (set by tools/headless/run.sh). Otherwise every call goes
    // to the real OpenVR, openvr_api_real.dll next to this DLL: a game started the usual way
    // (Steam) plays with SteamVR, no switching needed.
    bool Headless()
    {
        static const bool headless = [] {
            const char *env = getenv("L4D2VR_HEADLESS");
            return env && strcmp(env, "1") == 0;
        }();
        return headless;
    }

    template <typename F> F Real(const char *name)
    {
        static HMODULE real = [] {
            HMODULE self = nullptr;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)&Headless, &self);
            char path[MAX_PATH] = "";
            GetModuleFileNameA(self, path, MAX_PATH);
            char *slash = strrchr(path, '\\');
            strcpy_s(slash ? slash + 1 : path, MAX_PATH - (slash ? slash + 1 - path : 0), "openvr_api_real.dll");
            HMODULE module = LoadLibraryA(path);
            if (!module)
                OutputDebugStringA("openvr_api (headless proxy): openvr_api_real.dll not found\n");
            return module;
        }();
        return real ? (F)GetProcAddress(real, name) : nullptr;
    }
}

#define FORWARD(name, fallback, ...)                                     \
    if (!Headless())                                                     \
    {                                                                    \
        auto real = Real<decltype(&::name)>(#name);                      \
        return real ? real(__VA_ARGS__) : fallback;                      \
    }

// ---------------------------------------------------------------- exports

extern "C"
{
    __declspec(dllexport) const char *VR_CALLTYPE VR_RuntimePath();
    __declspec(dllexport) const char *VR_CALLTYPE VR_GetStringForHmdError(EVRInitError error);

    VR_INTERFACE uint32_t VR_CALLTYPE VR_InitInternal2(EVRInitError *error, EVRApplicationType type, const char *startupInfo)
    {
        if (!Headless())
        {
            auto real = Real<decltype(&::VR_InitInternal2)>("VR_InitInternal2");
            if (real)
                return real(error, type, startupInfo);
            if (error)
                *error = VRInitError_Init_InstallationNotFound;
            return 0;
        }
        std::call_once(g_Started, [] {
            if (const char *env = getenv("L4D2VR_HEADLESS_SIZE"))
                sscanf_s(env, "%ux%u", &g_RenderWidth, &g_RenderHeight);
            if (const char *env = getenv("L4D2VR_HEADLESS_CONTROLLER"))
                g_ControllerType = env;
            Log("[init] headless OpenVR runtime, render target %ux%u, controllers %s", g_RenderWidth, g_RenderHeight, g_ControllerType.c_str());
            std::thread(ControlServer).detach();
        });
        Log("[init] application type %d", (int)type);
        if (error)
            *error = VRInitError_None;
        return 1;
    }

    __declspec(dllexport) uint32_t VR_CALLTYPE VR_InitInternal(EVRInitError *error, EVRApplicationType type)
    {
        FORWARD(VR_InitInternal, 0u, error, type);
        return VR_InitInternal2(error, type, nullptr);
    }

    VR_INTERFACE void VR_CALLTYPE VR_ShutdownInternal()
    {
        if (!Headless())
        {
            if (auto real = Real<decltype(&::VR_ShutdownInternal)>("VR_ShutdownInternal"))
                real();
            return;
        }
        Log("[init] shutdown");
    }

    VR_INTERFACE bool VR_CALLTYPE VR_IsHmdPresent()
    {
        FORWARD(VR_IsHmdPresent, false);
        return true;
    }

    VR_INTERFACE bool VR_CALLTYPE VR_IsRuntimeInstalled()
    {
        FORWARD(VR_IsRuntimeInstalled, false);
        return true;
    }

    VR_INTERFACE uint32_t VR_CALLTYPE VR_GetInitToken()
    {
        FORWARD(VR_GetInitToken, 0u);
        return 1;
    }

    const char *VR_CALLTYPE VR_RuntimePath()
    {
        FORWARD(VR_RuntimePath, nullptr);
        return "headless";
    }

    const char *VR_CALLTYPE VR_GetStringForHmdError(EVRInitError error)
    {
        FORWARD(VR_GetStringForHmdError, "openvr_api_real.dll not found", error);
        return VR_GetVRInitErrorAsEnglishDescription(error);
    }

    VR_INTERFACE bool VR_GetRuntimePath(char *buffer, uint32_t size, uint32_t *required)
    {
        FORWARD(VR_GetRuntimePath, false, buffer, size, required);
        const char path[] = "headless";
        if (required)
            *required = sizeof(path);
        if (buffer && size)
            strncpy_s(buffer, size, path, _TRUNCATE);
        return true;
    }

    VR_INTERFACE const char *VR_CALLTYPE VR_GetVRInitErrorAsSymbol(EVRInitError error)
    {
        FORWARD(VR_GetVRInitErrorAsSymbol, "VRInitError_Init_InstallationNotFound", error);
        return error == VRInitError_None ? "VRInitError_None" : "VRInitError_Unknown";
    }

    VR_INTERFACE const char *VR_CALLTYPE VR_GetVRInitErrorAsEnglishDescription(EVRInitError error)
    {
        FORWARD(VR_GetVRInitErrorAsEnglishDescription, "openvr_api_real.dll not found next to openvr_api.dll (headless proxy)", error);
        return error == VRInitError_None ? "No error (headless runtime)" : "Interface not available in the headless runtime";
    }

    VR_INTERFACE void *VR_CALLTYPE VR_GetGenericInterface(const char *version, EVRInitError *error)
    {
        FORWARD(VR_GetGenericInterface, nullptr, version, error);
        struct Entry { const char *version; void *instance; };
        static const Entry entries[] = {
            { IVRSystem_Version, static_cast<IVRSystem *>(&g_System) },
            { IVRCompositor_Version, static_cast<IVRCompositor *>(&g_Compositor) },
            { IVRInput_Version, static_cast<IVRInput *>(&g_Input) },
            { IVROverlay_Version, static_cast<IVROverlay *>(&g_Overlay) },
            { IVRApplications_Version, static_cast<IVRApplications *>(&g_Applications) },
            { IVRRenderModels_Version, static_cast<IVRRenderModels *>(&g_RenderModels) },
            { IVRChaperone_Version, static_cast<IVRChaperone *>(&g_Chaperone) },
            { IVRSettings_Version, static_cast<IVRSettings *>(&g_Settings) },
        };
        for (const Entry &entry : entries)
            if (strcmp(version, entry.version) == 0)
            {
                if (error)
                    *error = VRInitError_None;
                return entry.instance;
            }
        Log("[init] interface %s not available", version);
        if (error)
            *error = VRInitError_Init_InterfaceNotFound;
        return nullptr;
    }

    VR_INTERFACE bool VR_CALLTYPE VR_IsInterfaceVersionValid(const char *version)
    {
        FORWARD(VR_IsInterfaceVersionValid, false, version);
        EVRInitError error;
        return VR_GetGenericInterface(version, &error) != nullptr;
    }

    // For the patched dxvk (Present): whether a screenshot waits for the back buffer.
    __declspec(dllexport) int HeadlessWindowShotWanted()
    {
        if (!Headless())
            return 0;
        g_WindowShots = true;
        std::lock_guard<std::mutex> lock(g_Mutex);
        return g_Shot.pending && !g_Shot.windowDone ? 1 : 0;
    }

    // The back buffer (32-bit BGRA rows of pitch bytes), or an error: NAME_window.png, full size.
    __declspec(dllexport) void HeadlessSaveWindowShot(const uint8_t *bgra, uint32_t width, uint32_t height, uint32_t pitch, const char *error)
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        if (!g_Shot.pending || g_Shot.windowDone)
            return;
        const std::string file = "headless\\" + g_Shot.name + "_window.png";
        if (error || !bgra)
            g_Shot.errors.push_back(std::string("window: ") + (error ? error : "no image"));
        else
        {
            std::vector<uint8_t> rgb((size_t)width * height * 3);
            for (uint32_t y = 0; y < height; ++y)
                for (uint32_t x = 0; x < width; ++x)
                {
                    const uint8_t *p = bgra + (size_t)y * pitch + x * 4;
                    uint8_t *out = &rgb[((size_t)y * width + x) * 3];
                    out[0] = p[2];
                    out[1] = p[1];
                    out[2] = p[0];
                }
            if (WritePng(file, rgb, width, height))
                g_Shot.files.push_back(file);
            else
                g_Shot.errors.push_back("window: can't write " + file);
        }
        Log("[shot] window %ux%u: %s", width, height, error ? error : file.c_str());
        g_Shot.windowDone = true;
        FinishShotIfDone();
    }
}
