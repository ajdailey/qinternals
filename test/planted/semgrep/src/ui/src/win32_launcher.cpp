// Planted: the launcher opens a folder in the shell. child-processes-in-named-files names this file
// and stays silent.

#include <windows.h>

void PlantedLaunch(SHELLEXECUTEINFOW& info) { ShellExecuteExW(&info); }
