// Planted: a blocking wait in ui code. ui-thread-no-blocking must fire (its directory include).

#include <chrono>
#include <thread>

void PlantedBlock() { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }
