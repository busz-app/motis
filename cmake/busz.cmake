# busz: rttransit's GTFS-RT extension (proto/busz.proto, kept identical to
# rttransit's copy), compiled against nigiri's gtfs-realtime.proto so the
# extension registers on the same transit_realtime.VehicleDescriptor.
set(busz-proto-out ${CMAKE_CURRENT_BINARY_DIR}/generated/busz)
add_custom_command(
    OUTPUT ${busz-proto-out}/busz.pb.h
    OUTPUT ${busz-proto-out}/busz.pb.cc
    COMMAND ${CMAKE_COMMAND} -E make_directory ${busz-proto-out}
    COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:protoc>
    --cpp_out=${busz-proto-out}
    --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/proto
    --proto_path=${CMAKE_CURRENT_SOURCE_DIR}/deps/nigiri
    ${CMAKE_CURRENT_SOURCE_DIR}/proto/busz.proto
    DEPENDS protoc
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/proto/busz.proto
    COMMENT "Generating busz protocol buffers C++ code"
)
add_library(busz-proto ${busz-proto-out}/busz.pb.cc)
target_compile_features(busz-proto PUBLIC cxx_std_23)
target_include_directories(busz-proto SYSTEM PUBLIC
    ${busz-proto-out}
    ${CMAKE_CURRENT_BINARY_DIR}/deps/nigiri/generated/gtfsrt)
target_link_libraries(busz-proto gtfsrt protobuf::libprotobuf)
