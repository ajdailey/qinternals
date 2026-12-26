// Planted: a launcher opens a folder through Explorer's automation object.
// child-processes-in-named-files names this file and stays silent.

#include <shldisp.h>

void PlantedOpen(IShellDispatch2* shell, BSTR folder, VARIANT none) {
  shell->ShellExecute(folder, none, none, none, none);
}
