#include "vsync_provider.h"

#ifdef WB_PLATFORM_WINDOWS
#if 1
#include <windows.h>
#include <winternl.h>
#endif
#if defined(__has_include) && __has_include(<d3dkmthk.h>)
#include <d3dkmthk.h>
#define WB_HAS_D3DKMT 1
#else
#define WB_HAS_D3DKMT 0
#endif
#include <ntstatus.h>
#include <dwmapi.h>
#endif

namespace wb {

#ifdef WB_PLATFORM_WINDOWS
struct VsyncProviderWin32 : public VsyncProvider {
#if WB_HAS_D3DKMT
    D3DKMT_WAITFORVERTICALBLANKEVENT wait_vblank {};
#endif
    bool available = false;

    VsyncProviderWin32() {
#if WB_HAS_D3DKMT
        DISPLAY_DEVICE dd {};
        dd.cb = sizeof(DISPLAY_DEVICE);

        // Find primary display device
        DWORD deviceNum = 0;
        while (EnumDisplayDevices(NULL, deviceNum, &dd, 0)) {
            if (dd.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE)
                break;
            deviceNum++;
        }

        HDC hdc = CreateDC(NULL, dd.DeviceName, NULL, NULL);
        if (hdc == NULL) {
            return;
        }

        D3DKMT_OPENADAPTERFROMHDC OpenAdapterData {};
        OpenAdapterData.hDc = hdc;

        if (D3DKMTOpenAdapterFromHdc(&OpenAdapterData) == STATUS_SUCCESS) {
            DeleteDC(hdc);
        } else {
            DeleteDC(hdc);
            return;
        }

        wait_vblank.hAdapter = OpenAdapterData.hAdapter;
        wait_vblank.hDevice = 0;
        wait_vblank.VidPnSourceId = OpenAdapterData.VidPnSourceId;
        available = true;
#else
        available = true; // DwmFlush fallback
#endif
    }

    virtual void wait_for_vblank() override {
        if (available) {
#if WB_HAS_D3DKMT
            D3DKMTWaitForVerticalBlankEvent(&wait_vblank);
#else
            DwmFlush();
#endif
        } else {
            VsyncProvider::wait_for_vblank();
        }
    }
};
#endif

#ifdef WB_PLATFORM_WINDOWS
std::unique_ptr<VsyncProvider> g_vsync_provider {std::make_unique<VsyncProviderWin32>()};
#else
std::unique_ptr<VsyncProvider> g_vsync_provider {std::make_unique<VsyncProvider>()};
#endif
} // namespace wb