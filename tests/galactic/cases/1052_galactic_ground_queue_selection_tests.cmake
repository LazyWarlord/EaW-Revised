eawr_add_galactic_area_case(
    AREA galactic_area_checkpoint
    NO_ARGS
    NAME galactic_ground_queue_selection_tests
    SOURCES ground_queue_selection_tests.cpp
        "${PROJECT_SOURCE_DIR}/apps/viewer/src/galactic/planet_hud.cpp"
    LIBS eawr::checkpoint eawr::platform
    TESTS galactic_ground_queue_selection_contracts
)
