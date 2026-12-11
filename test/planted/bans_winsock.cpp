// Planted: a controller source reads from a socket. qi/ui_thread_bans.h deprecates recv, so the
// build fails with C4995.

namespace qi::planted {

int Read(SOCKET socket) {
  char byte = 0;
  return recv(socket, &byte, 1, 0);
}

}  // namespace qi::planted
