# A component and its model library, for the controller include cases: services links the
# component PRIVATE and the model PUBLIC.
qi_add_model_library(planted_component_model)
qi_add_core_library(planted_component component.cpp)
target_link_libraries(qi_planted_component PUBLIC qi::planted_component_model)
