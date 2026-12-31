#include "qi/ui/accessible_names.h"

// clang-format off
#include <windows.h>
#include <objbase.h>
#include <initguid.h>  // Defines the property ids the headers below declare.
#include <oleacc.h>
#include <uiautomationcore.h>
#include <uiautomationcoreapi.h>
// clang-format on

#include <propvarutil.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <wrl/implements.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "qi/common/visible_text.h"
#include "qi/ui_native/list_rows.h"

namespace qi::ui {
namespace {

using Describe = std::function<std::wstring(int row)>;

// Answers the UI Automation FullDescription of a list view's rows (child ids:
// ui_native::RowOfAnnotatedChild). MSAA's description stays the list's own: a row's second and
// later columns.
class RowDescriptions final
    : public Microsoft::WRL::RuntimeClass<
          Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IAccPropServer> {
 public:
  RowDescriptions(wil::com_ptr_nothrow<IAccPropServices> services, Describe describe)
      : services_(std::move(services)), describe_(std::move(describe)) {}

  // Later reads find no description: a client can hold this object past the list's life.
  void Stop() noexcept { describe_ = nullptr; }

  IFACEMETHODIMP GetPropValue(const BYTE* identity, DWORD identity_bytes, MSAAPROPID /*property*/,
                              VARIANT* answer, BOOL* found) noexcept override {
    if (answer == nullptr || found == nullptr) {
      return E_POINTER;
    }
    VariantInit(answer);
    *found = FALSE;
    HWND window = nullptr;
    DWORD object = 0;
    DWORD child = 0;
    if (!describe_ || FAILED(services_->DecomposeHwndIdentityString(identity, identity_bytes,
                                                                    &window, &object, &child))) {
      return S_OK;
    }
    const std::optional<int> row = ui_native::RowOfAnnotatedChild(child);
    if (!row) {
      return S_OK;  // The list itself, or an id that names no row.
    }
    try {
      const std::wstring text = VisibleText(describe_(*row));
      if (!text.empty()) {
        const HRESULT made = InitVariantFromString(text.c_str(), answer);
        *found = SUCCEEDED(made) ? TRUE : FALSE;
        return made;
      }
    } catch (...) {
      return E_OUTOFMEMORY;  // Nothing else throws here: no exception crosses COM.
    }
    return S_OK;
  }

 private:
  wil::com_ptr_nothrow<IAccPropServices> services_;
  Describe describe_;
};

}  // namespace

struct AccessibleNames::Services {
  wil::unique_couninitialize_call apartment;  // First: the interfaces are released before it.
  wil::com_ptr_nothrow<IAccPropServices> annotation;
  Microsoft::WRL::ComPtr<RowDescriptions> rows;
};

wil::unique_mta_usage_cookie LoadAnnotationService() {
  wil::unique_mta_usage_cookie keep;
  // The calling thread joins the multithreaded apartment the cookie holds.
  if (FAILED(CoIncrementMTAUsage(keep.put()))) {
    return keep;
  }
  // Only the loads count: AccessibleNames meets a failure itself.
  wil::com_ptr_nothrow<IAccPropServices> services;
  static_cast<void>(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                     IID_PPV_ARGS(services.put())));
  CLSID proxy{};
  wil::com_ptr_nothrow<IPSFactoryBuffer> factory;
  if (SUCCEEDED(CoGetPSClsid(IID_IAccPropServer, &proxy))) {
    static_cast<void>(
        CoGetClassObject(proxy, CLSCTX_INPROC_SERVER, nullptr, IID_PPV_ARGS(factory.put())));
  }
  return keep;
}

AccessibleNames::AccessibleNames() {
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
    return;
  }
  auto services = std::make_unique<Services>();
  if (SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                 IID_PPV_ARGS(services->annotation.put())))) {
    services_ = std::move(services);
  }
}

AccessibleNames::~AccessibleNames() { Clear(); }

void AccessibleNames::Name(HWND window, const std::wstring& name) {
  if (!services_) {
    return;
  }
  named_.push_back(window);
  static_cast<void>(services_->annotation->SetHwndPropStr(
      window, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, name.c_str()));
}

void AccessibleNames::Live(HWND window) {
  if (!services_) {
    return;
  }
  live_.push_back(window);
  wil::unique_variant polite;
  if (SUCCEEDED(InitVariantFromInt32(Polite, polite.addressof()))) {
    static_cast<void>(services_->annotation->SetHwndProp(
        window, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, LiveSetting_Property_GUID, polite));
  }
}

void AccessibleNames::DescribeRows(HWND list, std::function<std::wstring(int row)> describe) {
  if (!services_ || services_->rows) {
    return;
  }
  services_->rows =
      Microsoft::WRL::Make<RowDescriptions>(services_->annotation, std::move(describe));
  if (!services_->rows) {
    return;
  }
  list_ = list;
  static_cast<void>(services_->annotation->SetHwndPropServer(
      list, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &FullDescription_Property_GUID, 1,
      services_->rows.Get(), ANNO_CONTAINER));
}

void AccessibleNames::Clear() noexcept {
  if (!services_) {
    return;
  }
  for (const HWND window : named_) {
    static_cast<void>(services_->annotation->ClearHwndProps(
        window, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &PROPID_ACC_NAME, 1));
  }
  named_.clear();
  for (const HWND window : live_) {
    static_cast<void>(services_->annotation->ClearHwndProps(
        window, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &LiveSetting_Property_GUID, 1));
  }
  live_.clear();
  if (services_->rows) {
    services_->rows->Stop();
    static_cast<void>(services_->annotation->ClearHwndProps(
        list_, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &FullDescription_Property_GUID, 1));
    services_->rows.Reset();
  }
}

}  // namespace qi::ui
