void Bad() {
  // ruleid: child-processes-in-named-files
  if (CreateProcessW(image.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr,
                     &start, &info) == 0) {
  }
  // ruleid: child-processes-in-named-files
  CreateProcessAsUserW(token, image, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start,
                       &info);
  // ruleid: child-processes-in-named-files
  ::ShellExecuteExW(&info);
  // ruleid: child-processes-in-named-files
  ShellExecuteW(nullptr, L"open", target, nullptr, nullptr, SW_SHOWNORMAL);
  // ruleid: child-processes-in-named-files
  const auto start = &CreateProcessWithTokenW;
  // ruleid: child-processes-in-named-files
  WinExec("mock.exe", SW_HIDE);
  // ruleid: child-processes-in-named-files
  _wsystem(command.c_str());
  // ruleid: child-processes-in-named-files
  FILE* pipe = _popen("mock", "r");
  // ruleid: child-processes-in-named-files
  _wspawnl(_P_NOWAIT, L"mock.exe", L"mock.exe", nullptr);
  // ruleid: child-processes-in-named-files
  _wexecvp(L"mock.exe", arguments);
  // ruleid: child-processes-in-named-files
  system("mock");
  // ruleid: child-processes-in-named-files
  const int code = std::system(command.c_str());
  // ruleid: child-processes-in-named-files
  code = system(command.c_str());
  // ruleid: child-processes-in-named-files
  if (system("mock") != 0) {
  }
}

// ok: child-processes-in-named-files
#pragma deprecated(CreateProcessW, ShellExecuteExW)

Refresh::Refresh(Source source)
    : names(std::move(source.names)),
      // ok: child-processes-in-named-files
      system(std::move(source.system)) {}

void Good() {
  // ok: child-processes-in-named-files
  launcher.OpenFolder(folder);
  // ok: child-processes-in-named-files
  const auto drives = source.system();
  // ok: child-processes-in-named-files
  Log(L"CreateProcessW({})", image);
  // ok: child-processes-in-named-files
  // A comment may name ShellExecuteExW(.
  // ok: child-processes-in-named-files
  system().open_handles = 0;
}
