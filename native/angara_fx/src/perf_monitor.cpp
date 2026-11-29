#include "perf_monitor.h"
#include <godot_cpp/core/class_db.hpp>
#include <algorithm>
#include <cmath>
#include <mutex>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <dxgi1_4.h>
#endif

namespace godot {

void NBNativePerfMonitor::_bind_methods() {
    ClassDB::bind_static_method("NBNativePerfMonitor", D_METHOD("sample"), &NBNativePerfMonitor::sample);
}

#ifdef _WIN32
namespace {

struct WinPerfState {
    bool cpu_init = false;
    uint64_t prev_sys_idle = 0;
    uint64_t prev_sys_kernel = 0;
    uint64_t prev_sys_user = 0;
    uint64_t prev_proc_kernel = 0;
    uint64_t prev_proc_user = 0;
    uint64_t prev_wall_100ns = 0;
    uint32_t logical_cpus = 1;

    bool pdh_tried = false;
    PDH_HQUERY pdh_query = nullptr;
    PDH_HCOUNTER pdh_gpu_counter = nullptr;
    bool pdh_primed = false;

    bool dxgi_tried = false;
    IDXGIAdapter3 *adapter3 = nullptr;
    double dedicated_vram_mb = 0.0;

    static uint64_t ft_to_u64(const FILETIME &ft) {
        return (uint64_t(ft.dwHighDateTime) << 32) | uint64_t(ft.dwLowDateTime);
    }

    void ensure_pdh() {
        if (pdh_tried) return;
        pdh_tried = true;
        if (PdhOpenQueryW(nullptr, 0, &pdh_query) != ERROR_SUCCESS) {
            pdh_query = nullptr;
            return;
        }
        if (PdhAddEnglishCounterW(pdh_query, L"\\GPU Engine(*)\\Utilization Percentage", 0, &pdh_gpu_counter) != ERROR_SUCCESS) {
            PdhCloseQuery(pdh_query);
            pdh_query = nullptr;
            pdh_gpu_counter = nullptr;
            return;
        }
        if (PdhCollectQueryData(pdh_query) == ERROR_SUCCESS) {
            pdh_primed = true;
        }
    }

    void ensure_dxgi() {
        if (dxgi_tried) return;
        dxgi_tried = true;
        IDXGIFactory4 *factory = nullptr;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void **>(&factory))) || !factory) {
            return;
        }
        IDXGIAdapter1 *best = nullptr;
        SIZE_T best_vram = 0;
        for (UINT idx = 0;; ++idx) {
            IDXGIAdapter1 *cand = nullptr;
            if (factory->EnumAdapters1(idx, &cand) == DXGI_ERROR_NOT_FOUND) break;
            if (!cand) continue;
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(cand->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
                if (desc.DedicatedVideoMemory >= best_vram) {
                    if (best) best->Release();
                    best = cand;
                    best_vram = desc.DedicatedVideoMemory;
                    continue;
                }
            }
            cand->Release();
        }
        if (best) {
            best->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void **>(&adapter3));
            dedicated_vram_mb = double(best_vram) / (1024.0 * 1024.0);
            best->Release();
        }
        factory->Release();
    }

    double sample_gpu_pdh() {
        ensure_pdh();
        if (!pdh_query || !pdh_gpu_counter) return -1.0;
        if (PdhCollectQueryData(pdh_query) != ERROR_SUCCESS) return -1.0;
        if (!pdh_primed) {
            pdh_primed = true;
            return -1.0;
        }
        DWORD buf_size = 0;
        DWORD item_count = 0;
        PDH_STATUS st = PdhGetFormattedCounterArrayW(pdh_gpu_counter, PDH_FMT_DOUBLE, &buf_size, &item_count, nullptr);
        if (st != static_cast<PDH_STATUS>(PDH_MORE_DATA) || buf_size == 0) return -1.0;

        std::vector<uint8_t> storage(buf_size);
        auto *items = reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W *>(storage.data());
        st = PdhGetFormattedCounterArrayW(pdh_gpu_counter, PDH_FMT_DOUBLE, &buf_size, &item_count, items);
        if (st != ERROR_SUCCESS) return -1.0;

        double sum_3d = 0.0;
        double max_any = 0.0;
        bool saw_3d = false;
        for (DWORD i = 0; i < item_count; ++i) {
            if (items[i].FmtValue.CStatus != ERROR_SUCCESS && items[i].FmtValue.CStatus != PDH_CSTATUS_NEW_DATA)
                continue;
            double v = items[i].FmtValue.doubleValue;
            if (!std::isfinite(v) || v < 0.0) continue;
            if (items[i].szName && wcsstr(items[i].szName, L"engtype_3D") != nullptr) {
                sum_3d += v;
                saw_3d = true;
            }
            if (v > max_any) max_any = v;
        }
        double pct = saw_3d ? sum_3d : max_any;
        return std::clamp(pct, 0.0, 100.0);
    }

    Dictionary sample_all() {
        Dictionary out;
        double cpu_sys = -1.0;
        double cpu_proc = -1.0;

        FILETIME ft_idle{}, ft_kernel{}, ft_user{};
        FILETIME ft_create{}, ft_exit{}, ft_pkernel{}, ft_puser{};
        FILETIME ft_now{};
        GetSystemTimeAsFileTime(&ft_now);
        const bool ok_sys = GetSystemTimes(&ft_idle, &ft_kernel, &ft_user) != 0;
        const bool ok_proc = GetProcessTimes(GetCurrentProcess(), &ft_create, &ft_exit, &ft_pkernel, &ft_puser) != 0;

        if (!cpu_init) {
            SYSTEM_INFO si{};
            GetSystemInfo(&si);
            logical_cpus = std::max<uint32_t>(1, si.dwNumberOfProcessors);
            if (ok_sys) {
                prev_sys_idle = ft_to_u64(ft_idle);
                prev_sys_kernel = ft_to_u64(ft_kernel);
                prev_sys_user = ft_to_u64(ft_user);
            }
            if (ok_proc) {
                prev_proc_kernel = ft_to_u64(ft_pkernel);
                prev_proc_user = ft_to_u64(ft_puser);
            }
            prev_wall_100ns = ft_to_u64(ft_now);
            cpu_init = true;
        } else {
            if (ok_sys) {
                uint64_t cur_idle = ft_to_u64(ft_idle);
                uint64_t cur_kernel = ft_to_u64(ft_kernel);
                uint64_t cur_user = ft_to_u64(ft_user);
                uint64_t d_idle = cur_idle - prev_sys_idle;
                uint64_t d_total = (cur_kernel - prev_sys_kernel) + (cur_user - prev_sys_user);
                if (d_total > 0) {
                    cpu_sys = std::clamp(100.0 * double(d_total - std::min(d_idle, d_total)) / double(d_total), 0.0, 100.0);
                }
                prev_sys_idle = cur_idle;
                prev_sys_kernel = cur_kernel;
                prev_sys_user = cur_user;
            }
            uint64_t cur_wall = ft_to_u64(ft_now);
            uint64_t d_wall = cur_wall - prev_wall_100ns;
            if (ok_proc && d_wall > 0) {
                uint64_t cur_pk = ft_to_u64(ft_pkernel);
                uint64_t cur_pu = ft_to_u64(ft_puser);
                uint64_t d_proc = (cur_pk - prev_proc_kernel) + (cur_pu - prev_proc_user);
                cpu_proc = std::clamp(100.0 * double(d_proc) / (double(d_wall) * double(logical_cpus)), 0.0, 100.0);
                prev_proc_kernel = cur_pk;
                prev_proc_user = cur_pu;
            }
            prev_wall_100ns = cur_wall;
        }

        double gpu_pct = sample_gpu_pdh();
        double vram_used_mb = -1.0;
        double vram_budget_mb = -1.0;
        ensure_dxgi();
        if (adapter3) {
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
                vram_used_mb = double(info.CurrentUsage) / (1024.0 * 1024.0);
                vram_budget_mb = double(info.Budget) / (1024.0 * 1024.0);
            }
        }

        out["available"] = true;
        out["cpu_system_pct"] = cpu_sys;
        out["cpu_process_pct"] = cpu_proc;
        out["gpu_util_pct"] = gpu_pct;
        out["vram_used_mb"] = vram_used_mb;
        out["vram_budget_mb"] = vram_budget_mb;
        out["vram_dedicated_mb"] = dedicated_vram_mb;
        return out;
    }
};

std::mutex g_perf_mutex;
WinPerfState g_perf_state;

} // namespace
#endif

Dictionary NBNativePerfMonitor::sample() {
#ifdef _WIN32
    std::lock_guard<std::mutex> lock(g_perf_mutex);
    return g_perf_state.sample_all();
#else
    Dictionary out;
    out["available"] = false;
    out["cpu_system_pct"] = -1.0;
    out["cpu_process_pct"] = -1.0;
    out["gpu_util_pct"] = -1.0;
    out["vram_used_mb"] = -1.0;
    out["vram_budget_mb"] = -1.0;
    out["vram_dedicated_mb"] = 0.0;
    return out;
#endif
}

} // namespace godot
