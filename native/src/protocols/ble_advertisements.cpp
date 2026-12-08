#include "bluetooth_provider.h"

#include "core/win32_support.h"

#include <roapi.h>
#include <robuffer.h>
#include <winstring.h>
#include <windows.devices.bluetooth.advertisement.h>

#include <algorithm>
#include <atomic>
#include <mutex>

namespace pr {
namespace {

namespace ad = ABI::Windows::Devices::Bluetooth::Advertisement;
namespace foundation = ABI::Windows::Foundation;
namespace streams = ABI::Windows::Storage::Streams;
using BufferAccess = Windows::Storage::Streams::IBufferByteAccess;
using Received = foundation::ITypedEventHandler<ad::BluetoothLEAdvertisementWatcher*, ad::BluetoothLEAdvertisementReceivedEventArgs*>;
using ManufacturerData = foundation::Collections::IVectorView<ad::BluetoothLEManufacturerData*>;

template<class T>
class ComPtr {
public:
    ~ComPtr() { if (pointer_) pointer_->Release(); }
    T* operator->() const { return pointer_; }
    T** put() { return &pointer_; }
private:
    T* pointer_{};
};

class AdvertSink final : public Received {
public:
    explicit AdvertSink(std::span<const uint64_t> addresses)
        : addresses_(addresses.begin(), addresses.end()), done_(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        constexpr GUID agile{0x94ea2b94, 0xe9cc, 0x49e0, {0xc0, 0xff, 0xee, 0x64, 0xca, 0x8f, 0x5b, 0x90}};
        if (iid != __uuidof(IUnknown) && iid != __uuidof(Received) && iid != agile) return E_NOINTERFACE;
        *out = static_cast<Received*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }

    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = --refs_;
        if (!remaining) delete this;
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE Invoke(ad::IBluetoothLEAdvertisementWatcher*, ad::IBluetoothLEAdvertisementReceivedEventArgs* args) override {
        try {
            UINT64 address{};
            if (!args || FAILED(args->get_BluetoothAddress(&address)) ||
                std::find(addresses_.begin(), addresses_.end(), address) == addresses_.end()) return S_OK;
            ComPtr<ad::IBluetoothLEAdvertisement> advert;
            if (FAILED(args->get_Advertisement(advert.put()))) return S_OK;
            ComPtr<ManufacturerData> data;
            if (FAILED(advert->GetManufacturerDataByCompanyId(0x004c, data.put()))) return S_OK;
            UINT32 size{};
            if (FAILED(data->get_Size(&size))) return S_OK;
            for (UINT32 i = 0; i < size; ++i) {
                ComPtr<ad::IBluetoothLEManufacturerData> element;
                ComPtr<streams::IBuffer> buffer;
                ComPtr<BufferAccess> access;
                UINT32 length{};
                BYTE* bytes{};
                if (FAILED(data->GetAt(i, element.put())) || FAILED(element->get_Data(buffer.put())) ||
                    FAILED(buffer->get_Length(&length)) || !length ||
                    FAILED(buffer->QueryInterface(__uuidof(BufferAccess), reinterpret_cast<void**>(access.put()))) ||
                    FAILED(access->Buffer(&bytes)) || !bytes) continue;
                if (const auto parsed = parse_airpods_ble_payload({bytes, length})) {
                    std::lock_guard lock(mutex_);
                    readings_.insert_or_assign(address, *parsed);
                    if (done_ && readings_.size() >= addresses_.size()) SetEvent(done_.get());
                }
            }
        } catch (...) { return E_FAIL; }
        return S_OK;
    }

    HANDLE done() const { return done_.get(); }

    std::map<uint64_t, AirPodsBattery> readings() {
        std::lock_guard lock(mutex_);
        return readings_;
    }

private:
    std::atomic<ULONG> refs_{1};
    std::vector<uint64_t> addresses_;
    Handle done_;
    Mutex mutex_;
    std::map<uint64_t, AirPodsBattery> readings_;
};

} // namespace

std::map<uint64_t, AirPodsBattery> read_apple_advertisements(std::span<const uint64_t> addresses, HANDLE stop) {
    if (addresses.empty() || signaled(stop)) return {};
    const auto combase = GetModuleHandleW(L"combase.dll");
    const auto initialize = load_function<decltype(&RoInitialize)>(combase, "RoInitialize");
    const auto uninitialize = load_function<decltype(&RoUninitialize)>(combase, "RoUninitialize");
    const auto activate = load_function<decltype(&RoActivateInstance)>(combase, "RoActivateInstance");
    const auto make_string = load_function<decltype(&WindowsCreateString)>(combase, "WindowsCreateString");
    const auto delete_string = load_function<decltype(&WindowsDeleteString)>(combase, "WindowsDeleteString");
    if (!initialize || !uninitialize || !activate || !make_string || !delete_string) return {};
    if (FAILED(initialize(RO_INIT_MULTITHREADED))) return {};
    struct Apartment { decltype(uninitialize) end; ~Apartment() { end(); } } apartment{uninitialize};
    constexpr wchar_t runtime_class[] = L"Windows.Devices.Bluetooth.Advertisement.BluetoothLEAdvertisementWatcher";
    HSTRING name{};
    if (FAILED(make_string(runtime_class, static_cast<UINT32>(std::size(runtime_class) - 1), &name))) return {};
    ComPtr<IInspectable> instance;
    const auto activated = activate(name, instance.put());
    delete_string(name);
    if (FAILED(activated)) return {};
    ComPtr<ad::IBluetoothLEAdvertisementWatcher> watcher;
    if (FAILED(instance->QueryInterface(__uuidof(ad::IBluetoothLEAdvertisementWatcher),
                                        reinterpret_cast<void**>(watcher.put())))) return {};
    auto* sink = new AdvertSink(addresses);
    struct Release { AdvertSink* sink; ~Release() { sink->Release(); } } release{sink};
    EventRegistrationToken token{};
    if (FAILED(watcher->add_Received(sink, &token))) return {};
    if (SUCCEEDED(watcher->Start())) {
        const HANDLE events[]{sink->done(), stop};
        if (sink->done()) WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, 900);
        watcher->Stop();
    }
    watcher->remove_Received(token);
    return sink->readings();
}

} // namespace pr
