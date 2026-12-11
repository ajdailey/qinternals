// Planted: a controller source looks up an account name, which can query a domain controller.
// qi/ui_thread_bans.h deprecates LookupAccountSidW, so the build fails with C4995.

#include <array>

namespace qi::planted {

int Lookup(void* sid) {
  std::array<wchar_t, 1> name{};
  std::array<wchar_t, 1> domain{};
  DWORD name_size = 1;
  DWORD domain_size = 1;
  SID_NAME_USE use{};
  return LookupAccountSidW(nullptr, sid, name.data(), &name_size, domain.data(), &domain_size,
                           &use);
}

}  // namespace qi::planted
