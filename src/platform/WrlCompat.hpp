#pragma once

#if defined(_MSC_VER)
#include <wrl/client.h>
#include <wrl/event.h>
#include <wrl/implements.h>
#else
#include <wrl/client.h>

#include <atomic>
#include <type_traits>
#include <utility>

namespace Microsoft::WRL {

template <typename Interface, typename Fn, typename InvokeSig>
class CompatCallbackImpl;

template <typename Interface, typename Fn, typename R, typename C, typename... Args>
class CompatCallbackImpl<Interface, Fn, R (C::*)(Args...)> final : public Interface {
public:
    explicit CompatCallbackImpl(Fn fn) : fn_(std::move(fn)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(Interface)) {
            *ppv = static_cast<Interface*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return ref_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG next = ref_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (next == 0) {
            delete this;
        }
        return next;
    }

    R STDMETHODCALLTYPE Invoke(Args... args) override {
        return fn_(std::forward<Args>(args)...);
    }

private:
    std::atomic<ULONG> ref_{1};
    Fn fn_;
};

template <typename Interface, typename Fn>
[[nodiscard]] ComPtr<Interface> Callback(Fn&& fn) {
    ComPtr<Interface> out;
    out.Attach(new CompatCallbackImpl<Interface, std::decay_t<Fn>, decltype(&Interface::Invoke)>(
        std::forward<Fn>(fn)));
    return out;
}

}  // namespace Microsoft::WRL
#endif
