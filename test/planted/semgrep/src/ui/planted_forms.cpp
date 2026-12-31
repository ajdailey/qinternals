// Planted: a wait in a lambda's capture and a join in a macro's body. ui-thread-no-blocking fires
// on both.

#define PLANTED_JOIN(worker) (worker).join()

void PlantedForms(State& state) {
  Run([ready = state.changed.wait(state.lock)] { Use(ready); });
}
