// Planted: a controller source turns off C4995, which would silence the UI-thread bans in this
// file, through a pragma, a pragma split by a line continuation, and an /analyze suppression
// attribute. no-warning-pragmas fires on each.

#pragma warning(disable : 4995)
// clang-format off
#pragma \
    warning(disable : 4995)
// clang-format on

[[gsl::suppress("type.1")]] void PlantedPragma() {}
