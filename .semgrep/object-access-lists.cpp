void Bad() {
  // ruleid: object-access-lists
  SetSecurityDescriptorDacl(&descriptor, TRUE, nullptr, FALSE);
  // ruleid: object-access-lists
  if (::SetSecurityDescriptorDacl(&descriptor, TRUE, NULL, FALSE) == 0) {
  }
  // ruleid: object-access-lists
  pipe.reset(CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_WAIT, 1, 0, 0, 0, &access));
  // ruleid: object-access-lists
  const HANDLE other = ::CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, kMode, 1, 0, 0, 0, nullptr);
  // ruleid: object-access-lists
  const wil::unique_hfile held(CreateNamedPipeW(name, kOpen, PIPE_WAIT, 1, 0, 0, 0, nullptr));
}

void Good() {
  // ok: object-access-lists
  SetSecurityDescriptorDacl(&descriptor, TRUE, dacl, FALSE);
  // ok: object-access-lists
  pipe.reset(CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
                              1, 0, 0, 0, &access));
}
