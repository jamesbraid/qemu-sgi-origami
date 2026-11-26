/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * The test viewer's side of a win32.handle slot: open the lent NT handle on
 * a D3D12 device of the producer's adapter and read the buffer back. A slot
 * is a default-heap buffer, so it cannot be mapped as a file mapping can.
 */
#ifndef TESTS_QTEST_DISPLAY_SHM_VIEWER_D3D12_H
#define TESTS_QTEST_DISPLAY_SHM_VIEWER_D3D12_H

#define COBJMACROS
#include <d3d12.h>
#include <dxgi1_4.h>

typedef struct VD3d {
    ID3D12Device *dev;
    ID3D12CommandQueue *queue;
    ID3D12CommandAllocator *alloc;
    ID3D12GraphicsCommandList *list;
    ID3D12Fence *fence;
    HANDLE event;
    uint64_t fence_value;
    uint64_t luid;
    /* The last frame read, so a pixel loop reads the GPU once */
    uint32_t region;
    uint64_t serial;
    uint8_t *pixels;
    size_t size;
} VD3d;

static inline void v_d3d_free(VD3d *d)
{
    if (!d) {
        return;
    }
    if (d->event) {
        CloseHandle(d->event);
    }
    if (d->fence) {
        ID3D12Fence_Release(d->fence);
    }
    if (d->list) {
        ID3D12GraphicsCommandList_Release(d->list);
    }
    if (d->alloc) {
        ID3D12CommandAllocator_Release(d->alloc);
    }
    if (d->queue) {
        ID3D12CommandQueue_Release(d->queue);
    }
    if (d->dev) {
        ID3D12Device_Release(d->dev);
    }
    g_free(d->pixels);
    g_free(d);
}

/* A device on the adapter with this LUID (HighPart << 32 | LowPart). */
static inline VD3d *v_d3d_new(uint64_t luid)
{
    VD3d *d = g_new0(VD3d, 1);
    IDXGIFactory4 *factory = NULL;
    IDXGIAdapter *adapter = NULL;
    LUID id = { .LowPart = (DWORD)luid, .HighPart = (LONG)(luid >> 32) };
    D3D12_COMMAND_QUEUE_DESC qd = { .Type = D3D12_COMMAND_LIST_TYPE_COPY };
    bool ok = false;

    d->luid = luid;
    if (SUCCEEDED(CreateDXGIFactory1(&IID_IDXGIFactory4,
                                     (void **)&factory)) &&
        SUCCEEDED(IDXGIFactory4_EnumAdapterByLuid(factory, id,
                                                  &IID_IDXGIAdapter,
                                                  (void **)&adapter)) &&
        SUCCEEDED(D3D12CreateDevice((IUnknown *)adapter,
                                    D3D_FEATURE_LEVEL_11_0,
                                    &IID_ID3D12Device, (void **)&d->dev)) &&
        SUCCEEDED(ID3D12Device_CreateCommandQueue(d->dev, &qd,
                                                  &IID_ID3D12CommandQueue,
                                                  (void **)&d->queue)) &&
        SUCCEEDED(ID3D12Device_CreateCommandAllocator(
                      d->dev, D3D12_COMMAND_LIST_TYPE_COPY,
                      &IID_ID3D12CommandAllocator, (void **)&d->alloc)) &&
        SUCCEEDED(ID3D12Device_CreateCommandList(
                      d->dev, 0, D3D12_COMMAND_LIST_TYPE_COPY, d->alloc, NULL,
                      &IID_ID3D12GraphicsCommandList, (void **)&d->list)) &&
        SUCCEEDED(ID3D12GraphicsCommandList_Close(d->list)) &&
        SUCCEEDED(ID3D12Device_CreateFence(d->dev, 0, D3D12_FENCE_FLAG_NONE,
                                           &IID_ID3D12Fence,
                                           (void **)&d->fence))) {
        d->event = CreateEvent(NULL, FALSE, FALSE, NULL);
        ok = d->event != NULL;
    }
    if (adapter) {
        IDXGIAdapter_Release(adapter);
    }
    if (factory) {
        IDXGIFactory4_Release(factory);
    }
    if (!ok) {
        v_d3d_free(d);
        return NULL;
    }
    return d;
}

/* Copy @size bytes of the shared buffer @nt into d->pixels. */
static inline bool v_d3d_read(VD3d *d, HANDLE nt, size_t size)
{
    D3D12_HEAP_PROPERTIES hp = { .Type = D3D12_HEAP_TYPE_READBACK };
    D3D12_RESOURCE_DESC rd = {
        .Dimension = D3D12_RESOURCE_DIMENSION_BUFFER, .Width = size,
        .Height = 1, .DepthOrArraySize = 1, .MipLevels = 1,
        .SampleDesc = { .Count = 1 }, .Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
    };
    ID3D12Resource *src = NULL, *dst = NULL;
    ID3D12CommandList *lists[1];
    void *map = NULL;
    D3D12_RANGE all = { .Begin = 0, .End = size };
    D3D12_RANGE none = { };
    bool ok = false;

    if (FAILED(ID3D12Device_OpenSharedHandle(d->dev, nt, &IID_ID3D12Resource,
                                             (void **)&src))) {
        return false;
    }
    if (SUCCEEDED(ID3D12Device_CreateCommittedResource(
                      d->dev, &hp, D3D12_HEAP_FLAG_NONE, &rd,
                      D3D12_RESOURCE_STATE_COPY_DEST, NULL,
                      &IID_ID3D12Resource, (void **)&dst)) &&
        SUCCEEDED(ID3D12CommandAllocator_Reset(d->alloc)) &&
        SUCCEEDED(ID3D12GraphicsCommandList_Reset(d->list, d->alloc, NULL))) {
        ID3D12GraphicsCommandList_CopyBufferRegion(d->list, dst, 0, src, 0,
                                                   size);
        lists[0] = (ID3D12CommandList *)d->list;
        if (SUCCEEDED(ID3D12GraphicsCommandList_Close(d->list))) {
            ID3D12CommandQueue_ExecuteCommandLists(d->queue, 1, lists);
            d->fence_value++;
            if (SUCCEEDED(ID3D12CommandQueue_Signal(d->queue, d->fence,
                                                    d->fence_value)) &&
                SUCCEEDED(ID3D12Fence_SetEventOnCompletion(
                              d->fence, d->fence_value, d->event)) &&
                WaitForSingleObject(d->event, 30000) == WAIT_OBJECT_0 &&
                SUCCEEDED(ID3D12Resource_Map(dst, 0, &all, &map))) {
                g_free(d->pixels);
                d->pixels = g_memdup2(map, size);
                d->size = size;
                ID3D12Resource_Unmap(dst, 0, &none);
                ok = true;
            }
        }
    }
    if (dst) {
        ID3D12Resource_Release(dst);
    }
    ID3D12Resource_Release(src);
    return ok;
}

#endif
