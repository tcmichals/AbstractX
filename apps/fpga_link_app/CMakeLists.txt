add_executable(fpga_link_app src/main.cpp)
target_link_libraries(fpga_link_app PRIVATE abstractx_core etl)
abstractx_e902_firmware(fpga_link_app)
