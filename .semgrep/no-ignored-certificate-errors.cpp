void Bad() {
  // ruleid: no-ignored-certificate-errors
  WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &flags, sizeof(flags));
  // ruleid: no-ignored-certificate-errors
  DWORD flags = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_CN_INVALID;
  // ruleid: no-ignored-certificate-errors
  constexpr DWORD kOpen = INTERNET_FLAG_IGNORE_CERT_DATE_INVALID;
}

void Good() {
  // ok: no-ignored-certificate-errors
  WinHttpOpenRequest(connection, L"GET", path, nullptr, nullptr, nullptr, WINHTTP_FLAG_SECURE);
  // ok: no-ignored-certificate-errors
  // A comment may name SECURITY_FLAG_IGNORE_UNKNOWN_CA.
}
