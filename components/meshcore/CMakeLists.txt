# MeshCore component: vendored MCLite/MeshCore stack + ESP-IDF shims.
#
# Sources:
#   mc/          — MeshCore core (dispatcher, packets, identity, flood routing)
#   mc/helpers/  — BaseChatMesh and friends
#   mc/lib/ed25519/ — Ed25519 (C)
#   mclite/      — MCLite mesh manager + stores (copied from laserir/MCLite)
#   shim/        — Arduino/ESP-IDF compatibility layer + radio bridge (ours)
#   src/         — link layer (ours)

set(MC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

file(GLOB MC_CORE_SRC      ${MC_DIR}/mc/*.cpp)
file(GLOB MC_HELPERS_SRC   ${MC_DIR}/mc/helpers/*.cpp)
file(GLOB MC_ED25519_SRC   ${MC_DIR}/mc/ed25519/*.c)
file(GLOB MC_MCLITE_SRC    ${MC_DIR}/mclite/*.cpp
                           ${MC_DIR}/mclite/config/*.cpp
                           ${MC_DIR}/mclite/hal/*.cpp
                           ${MC_DIR}/mclite/storage/*.cpp
                           ${MC_DIR}/mclite/util/*.cpp)
file(GLOB MC_SHIM_SRC      ${MC_DIR}/shim/util/*.cpp
                           ${MC_DIR}/shim/*.cpp)
set(MC_LINK_SRC            ${MC_DIR}/src/meshcore_link.cpp)

idf_component_register(
    SRCS ${MC_CORE_SRC} ${MC_HELPERS_SRC} ${MC_ED25519_SRC}
         ${MC_MCLITE_SRC} ${MC_SHIM_SRC} ${MC_LINK_SRC}
    INCLUDE_DIRS ${MC_DIR}/include
                 ${MC_DIR}/mc
                 ${MC_DIR}/mc/ed25519
                 ${MC_DIR}/mc/helpers
                 ${MC_DIR}/mclite
                 ${MC_DIR}/mclite/util
                 ${MC_DIR}/mclite/config
                 ${MC_DIR}/shim
                 ${MC_DIR}/shim/util
    PRIV_INCLUDE_DIRS ${MC_DIR}/mclite/config
                      ${MC_DIR}/shim/helpers
                      ${MC_DIR}/shim/hal
                      ${MC_DIR}/shim/companion
    REQUIRES main
    PRIV_REQUIRES mbedtls nvs_flash driver
)

# MeshCore build flags (mirrors MCLite platformio.ini):
#  MAX_CONTACTS 40 = 32 chat contacts + 8 room servers
#  MAX_GROUP_CHANNELS 16 (enables BaseChatMesh group channel support)
#  Logging flags off — the shim Serial routes to ESP_LOG, and packet logging
#  is far too chatty for the watch.
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    MAX_CONTACTS=40
    MAX_GROUP_CHANNELS=16
    MESH_PACKET_LOGGING=0
    BRIDGE_DEBUG=0
    MESH_DEBUG=0
)

# MeshCore is C++; relax the pedantic flags our firmware uses.
target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-deprecated-declarations
    -Wno-format
    -Wno-reorder
)

# Vendored sources reference the Arduino-style include paths directly
# (<Mesh.h>, <helpers/...>, <Stream.h>) which resolve through INCLUDE_DIRS.
# The C interface header is reachable as "meshcore_link.h".
set_directory_properties(PROPERTIES ADDITIONAL_MAKE_CLEAN_FILES "")
