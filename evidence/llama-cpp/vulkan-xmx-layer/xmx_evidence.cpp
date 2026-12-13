// Explicit, process-local diagnostic layer for the A770 experiment.
// Capture only modules with OpCooperativeMatrixMulAddKHR and required SIMD8.
#define VK_NO_PROTOTYPES
#include <vulkan/vk_layer.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <vector>

namespace {
using namespace std;
namespace fs = std::filesystem;
mutex state_lock, output_lock;
atomic<unsigned> sequence{0};
struct Instance { VkInstance instance; PFN_vkGetInstanceProcAddr next; PFN_GetPhysicalDeviceProcAddr physical; };
struct Device { VkDevice device; PFN_vkGetDeviceProcAddr next; bool executable_info; };
unordered_map<void *, Instance> instances;
unordered_map<void *, Device> devices;
unordered_map<VkShaderModule, unsigned> shaders;
unordered_map<VkPipeline, unsigned> pipes;
unordered_map<VkCommandBuffer, unsigned> bound;
unordered_map<unsigned, unsigned> dispatches;

template<class T> void *key(T handle) { return *reinterpret_cast<void *const *>(handle); }
template<class T> Instance get_instance(T handle) { lock_guard guard(state_lock); return instances.at(key(handle)); }
template<class T> Device get_device(T handle) { lock_guard guard(state_lock); return devices.at(key(handle)); }
template<class T> T proc(const Device &d, const char *name) { return reinterpret_cast<T>(d.next(d.device, name)); }
const fs::path &output_dir() {
    static const fs::path dir = [] {
        auto env = getenv("GGML_XMX_EVIDENCE_DIR");
        auto p = fs::absolute(env && *env ? env : "xmx-evidence");
        fs::create_directories(p); return p;
    }();
    return dir;
}
void log_line(const string &s) {
    lock_guard guard(output_lock);
    ofstream(output_dir() / "trace.txt", ios::app) << s << '\n';
}
void write_bytes(const string &name, const void *data, size_t size) {
    ofstream file(output_dir() / name, ios::binary);
    file.write(static_cast<const char *>(data), size);
}
template<class T> const T *chain(const void *p, VkStructureType id) {
    auto node = static_cast<const VkBaseInStructure *>(p);
    while (node && node->sType != id) node = node->pNext;
    return reinterpret_cast<const T *>(node);
}
template<class T> T *loader_link(const void *p, VkStructureType id) {
    for (auto node = static_cast<const VkBaseInStructure *>(p); node; node = node->pNext) {
        if (node->sType == id) {
            auto entry = reinterpret_cast<T *>(const_cast<VkBaseInStructure *>(node));
            if (entry->function == VK_LAYER_LINK_INFO) return entry;
        }
    }
    return nullptr;
}
VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *ac, VkInstance *out) {
    auto entry = loader_link<VkLayerInstanceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO);
    if (!entry) return VK_ERROR_INITIALIZATION_FAILED;
    auto link = entry->u.pLayerInfo;
    entry->u.pLayerInfo = link->pNext;
    auto next = link->pfnNextGetInstanceProcAddr;
    auto physical = link->pfnNextGetPhysicalDeviceProcAddr;
    auto create = reinterpret_cast<PFN_vkCreateInstance>(next(VK_NULL_HANDLE, "vkCreateInstance"));
    auto r = create(ci, ac, out);
    if (r == VK_SUCCESS) {
        lock_guard guard(state_lock);
        instances[key(*out)] = {*out, next, physical};
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *ac, VkDevice *out) {
    const auto i = get_instance(physical);
    auto entry = loader_link<VkLayerDeviceCreateInfo>(ci->pNext, VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO);
    if (!entry) return VK_ERROR_INITIALIZATION_FAILED;
    auto link = entry->u.pLayerInfo;
    auto next = link->pfnNextGetDeviceProcAddr;
    entry->u.pLayerInfo = link->pNext;
    auto create = reinterpret_cast<PFN_vkCreateDevice>(link->pfnNextGetInstanceProcAddr(i.instance, "vkCreateDevice"));
    auto r = create(physical, ci, ac, out);
    if (r == VK_SUCCESS) {
        auto f = chain<VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR>(ci->pNext, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR);
        bool enabled = f && f->pipelineExecutableInfo;
        { lock_guard guard(state_lock); devices[key(*out)] = {*out, next, enabled}; }
        log_line("device created; pipelineExecutableInfo=" + to_string(enabled));
    }
    return r;
}
VKAPI_ATTR VkResult VKAPI_CALL shader(VkDevice device, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *ac, VkShaderModule *out) {
    auto d = get_device(device);
    auto r = proc<PFN_vkCreateShaderModule>(d, "vkCreateShaderModule")(device, ci, ac, out);
    if (r != VK_SUCCESS) return r;
    unsigned id = 0;
    for (size_t i=5; i<ci->codeSize/4;) {
        uint32_t w = ci->pCode[i];
        if (!(w >> 16)) break;
        if ((w & 0xffffu) == 4459) {
            id = ++sequence;
            write_bytes("shader-" + to_string(id) + ".spv", ci->pCode, ci->codeSize);
            break;
        }
        i += w >> 16;
    }
    { lock_guard guard(state_lock); shaders[*out] = id; }
    return r;
}
void dump_representations(const Device &d, VkPipeline p, unsigned id) {
    auto props = proc<PFN_vkGetPipelineExecutablePropertiesKHR>(d, "vkGetPipelineExecutablePropertiesKHR");
    auto reps = proc<PFN_vkGetPipelineExecutableInternalRepresentationsKHR>(d, "vkGetPipelineExecutableInternalRepresentationsKHR");
    if (!props || !reps) return;
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = p;
    uint32_t n = 0;
    if (props(d.device, &info, &n, nullptr) != VK_SUCCESS || !n) return;
    vector<VkPipelineExecutablePropertiesKHR> executables(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR});
    if (props(d.device, &info, &n, executables.data()) != VK_SUCCESS) return;
    for (unsigned j=0; j<n; j++) {
        const string prefix = "pipeline-" + to_string(id) + "-exec-" + to_string(j);
        VkPipelineExecutableInfoKHR ei{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        ei.pipeline = p; ei.executableIndex = j;
        uint32_t count = 0;
        if (reps(d.device, &ei, &count, nullptr) != VK_SUCCESS) continue;
        log_line(prefix + " subgroup=" + to_string(executables[j].subgroupSize) + " name=" + executables[j].name + " representations=" + to_string(count));
        if (!count) continue;
        vector<VkPipelineExecutableInternalRepresentationKHR> meta(count, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR});
        if (reps(d.device, &ei, &count, meta.data()) != VK_SUCCESS) continue;
        vector<vector<char>> bytes(count);
        for (unsigned k=0; k<count; k++) { bytes[k].resize(meta[k].dataSize); meta[k].pData = bytes[k].data(); }
        if (reps(d.device, &ei, &count, meta.data()) != VK_SUCCESS) continue;
        for (unsigned k=0; k<count; k++) {
            string name = prefix + "-rep-" + to_string(k) + (meta[k].isText ? ".txt" : ".bin");
            write_bytes(name, bytes[k].data(), meta[k].dataSize);
            log_line(name + " name=" + meta[k].name + " description=" + meta[k].description);
        }
    }
}
VKAPI_ATTR VkResult VKAPI_CALL pipelines(VkDevice device, VkPipelineCache cache, uint32_t n,
        const VkComputePipelineCreateInfo *infos, const VkAllocationCallbacks *ac, VkPipeline *out) {
    auto d = get_device(device);
    auto create = proc<PFN_vkCreateComputePipelines>(d, "vkCreateComputePipelines");
    static const bool verbose = getenv("GGML_XMX_EVIDENCE_VERBOSE") != nullptr;
    // ggml compiles one pipeline per call. Other uses pass through untouched.
    if (n != 1) return create(device, cache, n, infos, ac, out);
    auto ci = *infos;
    auto subgroup = chain<VkPipelineShaderStageRequiredSubgroupSizeCreateInfo>(
        ci.stage.pNext, VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO);
    unsigned shader_id;
    { lock_guard guard(state_lock); shader_id = shaders[ci.stage.module]; }
    if (verbose) {
        ostringstream vmsg;
        vmsg << "BEFORE create shader_id=" << shader_id << " mod=" << ci.stage.module << " req_sg=" << (subgroup ? subgroup->requiredSubgroupSize : 0);
        auto spec = ci.stage.pSpecializationInfo;
        if (spec) for (unsigned k=0; k<spec->mapEntryCount; k++) {
            auto &e = spec->pMapEntries[k];
            if (e.size == 4 && e.offset + 4 <= spec->dataSize) {
                uint32_t val; memcpy(&val, static_cast<const char *>(spec->pData) + e.offset, 4);
                vmsg << " c" << e.constantID << "=" << val;
            }
        }
        log_line(vmsg.str());
    }
    if (!shader_id || !subgroup || subgroup->requiredSubgroupSize != 8 ||
        chain<VkPipelineCreateFlags2CreateInfo>(ci.pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)) {
        auto rr = create(device, cache, n, infos, ac, out);
        if (verbose) log_line("AFTER non-sg8 create shader_id=" + to_string(shader_id) + " r=" + to_string(rr));
        return rr;
    }
    unsigned id = ++sequence;
    if (d.executable_info) ci.flags |= VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    VkPipelineCache separate_cache = VK_NULL_HANDLE;
    if (!cache) {
        VkPipelineCacheCreateInfo cc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        proc<PFN_vkCreatePipelineCache>(d, "vkCreatePipelineCache")(device, &cc, nullptr, &separate_cache);
    }
    auto r = create(device, separate_cache ? separate_cache : cache, 1, &ci, ac, out);
    if (r == VK_SUCCESS) {
        { lock_guard guard(state_lock); pipes[*out] = id; }
        ostringstream msg;
        msg << "pipeline-" << id << " shader-" << shader_id << ".spv requested subgroup=8";
        auto spec = ci.stage.pSpecializationInfo;
        if (spec) for (unsigned k=0; k<spec->mapEntryCount; k++) {
            auto &e = spec->pMapEntries[k];
            if (e.size == 4 && e.offset + 4 <= spec->dataSize) {
                uint32_t val; memcpy(&val, static_cast<const char *>(spec->pData) + e.offset, 4);
                msg << " c" << e.constantID << "=" << val;
            }
        }
        log_line(msg.str());
        if (d.executable_info) dump_representations(d, *out, id);
        if (separate_cache) {
            auto data = proc<PFN_vkGetPipelineCacheData>(d, "vkGetPipelineCacheData");
            size_t size = 0;
            if (data(device, separate_cache, &size, nullptr) == VK_SUCCESS && size) {
                vector<char> bytes(size);
                if (data(device, separate_cache, &size, bytes.data()) == VK_SUCCESS)
                    write_bytes("pipeline-" + to_string(id) + ".cache", bytes.data(), size);
            }
        }
    } else log_line("pipeline-" + to_string(id) + " creation result=" + to_string(r));
    if (separate_cache) proc<PFN_vkDestroyPipelineCache>(d, "vkDestroyPipelineCache")(device, separate_cache, nullptr);
    return r;
}
VKAPI_ATTR void VKAPI_CALL bind(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p) {
    auto d = get_device(cb);
    if (bp == VK_PIPELINE_BIND_POINT_COMPUTE) {
        lock_guard guard(state_lock);
        auto it = pipes.find(p); bound[cb] = it == pipes.end() ? 0 : it->second;
    }
    proc<PFN_vkCmdBindPipeline>(d, "vkCmdBindPipeline")(cb, bp, p);
}
static string last_dispatch_str;
VKAPI_ATTR void VKAPI_CALL dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) {
    static const bool verbose = getenv("GGML_XMX_EVIDENCE_VERBOSE") != nullptr;
    auto d = get_device(cb);
    unsigned id;
    {
        lock_guard guard(state_lock);
        id = bound[cb];
        last_dispatch_str = "pipe=" + to_string(id) + " groups=" + to_string(x) + "," + to_string(y) + "," + to_string(z);
        if (!verbose && id && ++dispatches[id] > 1) id = 0;
    }
    if (!verbose && id) log_line("first recorded dispatch pipeline-" + to_string(id) + " groups=" + to_string(x) + "," + to_string(y) + "," + to_string(z));
    proc<PFN_vkCmdDispatch>(d, "vkCmdDispatch")(cb, x,y,z);
}
VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue q, uint32_t cnt, const VkSubmitInfo *si, VkFence f) {
    auto d = get_device(q);
    return proc<PFN_vkQueueSubmit>(d, "vkQueueSubmit")(q, cnt, si, f);
}
VKAPI_ATTR VkResult VKAPI_CALL wait_fences(VkDevice dev, uint32_t cnt, const VkFence *f, VkBool32 all, uint64_t timeout) {
    static const bool verbose = getenv("GGML_XMX_EVIDENCE_VERBOSE") != nullptr;
    auto d = get_device(dev);
    auto t0 = chrono::steady_clock::now();
    auto r = proc<PFN_vkWaitForFences>(d, "vkWaitForFences")(dev, cnt, f, all, timeout);
    if (verbose) {
        double ms = chrono::duration<double, milli>(chrono::steady_clock::now() - t0).count();
        if (ms >= 5.0) {
            string ld; { lock_guard guard(state_lock); ld = last_dispatch_str; }
            log_line("SLOW ms=" + to_string(ms) + " last=" + ld + " r=" + to_string(r));
        }
    }
    return r;
}
PFN_vkVoidFunction device_intercept(const char *name) {
#define MATCH(symbol, fn) if (strcmp(name, #symbol) == 0) return reinterpret_cast<PFN_vkVoidFunction>(fn)
    MATCH(vkCreateShaderModule, shader);
    MATCH(vkCreateComputePipelines, pipelines);
    MATCH(vkCmdBindPipeline, bind);
    MATCH(vkCmdDispatch, dispatch);
    MATCH(vkQueueSubmit, submit);
    MATCH(vkWaitForFences, wait_fences);
    return nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gdpa(VkDevice device, const char *name) {
    MATCH(vkGetDeviceProcAddr, gdpa);
    if (auto f = device_intercept(name)) return f;
    return device ? get_device(device).next(device, name) : nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL gipa(VkInstance instance, const char *name) {
    MATCH(vkGetInstanceProcAddr, gipa);
    MATCH(vkGetDeviceProcAddr, gdpa);
    MATCH(vkCreateInstance, create_instance);
    MATCH(vkCreateDevice, create_device);
    if (auto f = device_intercept(name)) return f;
    return instance ? get_instance(instance).next(instance, name) : nullptr;
}
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL phys(VkInstance instance, const char *name) {
    if (!instance) return nullptr;
    auto i = get_instance(instance);
    return i.physical ? i.physical(instance, name) : nullptr;
}
}
#pragma comment(linker, "/export:vkNegotiateLoaderLayerInterfaceVersion")
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vkNegotiateLoaderLayerInterfaceVersion(VkNegotiateLayerInterface *v) {
    if (!v || v->loaderLayerInterfaceVersion < 2) return VK_ERROR_INITIALIZATION_FAILED;
    v->loaderLayerInterfaceVersion = 2; v->pfnGetDeviceProcAddr = gdpa;
    v->pfnGetInstanceProcAddr = gipa; v->pfnGetPhysicalDeviceProcAddr = phys;
    return VK_SUCCESS;
}
