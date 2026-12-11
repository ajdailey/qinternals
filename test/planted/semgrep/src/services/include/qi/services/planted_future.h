// Planted: a services header returns a future, which a controller could wait on.
// controller-api-no-futures fires.

#include <future>

std::future<int> PlantedRefresh();
