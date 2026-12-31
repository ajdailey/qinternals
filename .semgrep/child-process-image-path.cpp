void Bad() {
  // ruleid: child-process-image-path
  CreateProcessW(nullptr, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &info);
  // ruleid: child-process-image-path
  if (::CreateProcessW(NULL, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                       nullptr, &start, &info) == 0) {
  }
  // ruleid: child-process-image-path
  CreateProcessA(0, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &info);
  // ruleid: child-process-image-path
  const bool ended = RunToEnd(CreateProcessW(nullptr, line, a, b, FALSE, 0, c, d, &start, &info));
}

void Good() {
  // ok: child-process-image-path
  CreateProcessW(image.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start,
                 &info);
  // ok: child-process-image-path
  // CreateProcessW(nullptr, line, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &info);
}
