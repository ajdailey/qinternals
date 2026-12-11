// Planted: a controller source calls CreateFile, the macro for CreateFileW. The build fails
// with C4995 on CreateFileW only if the deprecation reaches calls through the W macros.

namespace qi::planted {

void* Open() { return CreateFile(L"planted", GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); }

}  // namespace qi::planted
