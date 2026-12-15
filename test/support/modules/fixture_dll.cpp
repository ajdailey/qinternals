// The module tests' fixture DLL: one export, so the linker writes an export table.

extern "C" __declspec(dllexport) int QiFixtureValue() { return 1; }
