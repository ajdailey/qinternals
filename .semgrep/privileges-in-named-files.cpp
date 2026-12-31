void Bad() {
  // ruleid: privileges-in-named-files
  AdjustTokenPrivileges(token, FALSE, &change, 0, nullptr, nullptr);
  // ruleid: privileges-in-named-files
  ::AdjustTokenPrivileges(token, FALSE, &change, 0, nullptr, nullptr);
  // ruleid: privileges-in-named-files
  const auto adjust = resolve("mock", &RtlAdjustPrivilege);
  // ruleid: privileges-in-named-files
  auto debug = native::ScopedPrivilege::Enable(native::Privilege::kDebug);
}

void Good() {
  // ok: privileges-in-named-files
  std::optional<native::ScopedPrivilege> held = startup::EnableDebugPrivilege(log);
  // ok: privileges-in-named-files
  Log(L"AdjustTokenPrivileges({})", name);
  // ok: privileges-in-named-files
  // A comment may name AdjustTokenPrivileges(.
}
