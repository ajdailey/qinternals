void Bad() {
  // ruleid: folders-and-moves-by-handle
  CreateDirectoryW(path.c_str(), nullptr);
  // ruleid: folders-and-moves-by-handle
  if (::RemoveDirectoryW(path.c_str()) == 0) {
  }
  // ruleid: folders-and-moves-by-handle
  const bool made(CreateDirectoryExW(from, to, nullptr));
  // ruleid: folders-and-moves-by-handle
  DeleteFileW(path);
  // ruleid: folders-and-moves-by-handle
  MoveFileExW(from, to, MOVEFILE_REPLACE_EXISTING);
  // ruleid: folders-and-moves-by-handle
  CopyFileW(from, to, TRUE);
  // ruleid: folders-and-moves-by-handle
  CopyFile2(from, to, nullptr);
  // ruleid: folders-and-moves-by-handle
  ReplaceFileW(to, from, nullptr, 0, nullptr, nullptr);
}

void Good() {
  // ok: folders-and-moves-by-handle
  RemoveEmptyFolder(folder, name);
  // ok: folders-and-moves-by-handle
  FILE_DISPOSITION_INFO disposition{.DeleteFile = TRUE};
  // ok: folders-and-moves-by-handle
  Log(L"CreateDirectoryW(mock)");
  // ok: folders-and-moves-by-handle
  // A comment may name MoveFileExW(from, to).
}
