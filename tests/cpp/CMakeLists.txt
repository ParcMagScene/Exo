# ═══════════════════════════════════════════════════════
#  Tests C++ — Qt Test Framework
# ═══════════════════════════════════════════════════════
cmake_minimum_required(VERSION 3.21)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Test Network WebSockets Multimedia TextToSpeech Sql HttpServer Qml)

set(CMAKE_AUTOMOC ON)
set(CMAKE_CXX_STANDARD 17)

# app/ racine : résout "floorplan/FloorPlanModel.h" et "core/LogManager.h"
# depuis les sources compilées dans les cibles API (T-16).
include_directories(${CMAKE_SOURCE_DIR}/app)

# Sources du plan 2D existant, lues par FloorplanAdapter sans modification (T-16).
set(EXO_API_VOICE_SOURCES
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSessionManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSessionManager.h
    ${CMAKE_SOURCE_DIR}/app/api/VoiceController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceController.h
    ${CMAKE_SOURCE_DIR}/app/api/SpeechBridge.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SpeechBridge.h
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioStore.h
    ${CMAKE_SOURCE_DIR}/app/api/VoiceWsHandler.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceWsHandler.h
)

set(EXO_API_PLAN_SOURCES
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanItem.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanItem.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanModel.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanModel.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanSerializer.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanSerializer.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanController.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanController.h
    # Modules média requis par ApiModule (T-28, T-29).
    ${CMAKE_SOURCE_DIR}/app/api/MediaGatewayClient.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MediaGatewayClient.h
    ${CMAKE_SOURCE_DIR}/app/api/StreamSessionManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/StreamSessionManager.h
)

# ── Bibliothèque objet partagée par tous les tests ──
# On compile les modules testables une seule fois.
set(EXO_TEST_SOURCES
    ${CMAKE_SOURCE_DIR}/app/core/ConfigManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/PipelineEvent.cpp
    ${CMAKE_SOURCE_DIR}/app/core/PipelineTracer.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/WebSocketClient.cpp
    ${CMAKE_SOURCE_DIR}/app/core/HealthCheck.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LatencyMetrics.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootController.cpp
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootAutoRepair.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/TTSManager.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/VoicePipeline.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/TTSBackendQt.cpp
    $<$<BOOL:${ENABLE_XTTS}>:${CMAKE_SOURCE_DIR}/app/audio/TTSBackendXTTS.cpp>
    ${CMAKE_SOURCE_DIR}/app/audio/AudioInputQt.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioDeviceManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/MetricsManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/TraceManager.cpp
    ${CMAKE_SOURCE_DIR}/app/llm/ClaudeAPI.cpp
    ${CMAKE_SOURCE_DIR}/app/llm/AIMemoryManager.cpp
    ${CMAKE_SOURCE_DIR}/app/utils/WeatherManager.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanItem.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanModel.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanSerializer.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanController.cpp
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationEntity.cpp
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationScenario.cpp
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationPropagation.cpp
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationResult.cpp
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationEngine.cpp
)

set(EXO_TEST_HEADERS
    ${CMAKE_SOURCE_DIR}/app/core/ConfigManager.h
    ${CMAKE_SOURCE_DIR}/app/core/PipelineEvent.h
    ${CMAKE_SOURCE_DIR}/app/core/PipelineTypes.h
    ${CMAKE_SOURCE_DIR}/app/core/PipelineTracer.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
    ${CMAKE_SOURCE_DIR}/app/core/WebSocketClient.h
    ${CMAKE_SOURCE_DIR}/app/core/HealthCheck.h
    ${CMAKE_SOURCE_DIR}/app/core/LatencyMetrics.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceState.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceDescriptor.h
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootController.h
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootAutoRepair.h
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootEnums.h
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootState.h
    ${CMAKE_SOURCE_DIR}/app/safeboot/SafeBootTimeline.h
    ${CMAKE_SOURCE_DIR}/app/audio/VoicePipeline.h
    ${CMAKE_SOURCE_DIR}/app/audio/TTSManager.h
    ${CMAKE_SOURCE_DIR}/app/audio/TTSBackend.h
    ${CMAKE_SOURCE_DIR}/app/audio/TTSBackendQt.h
    $<$<BOOL:${ENABLE_XTTS}>:${CMAKE_SOURCE_DIR}/app/audio/TTSBackendXTTS.h>
    ${CMAKE_SOURCE_DIR}/app/audio/AudioInput.h
    ${CMAKE_SOURCE_DIR}/app/audio/AudioInputQt.h
    ${CMAKE_SOURCE_DIR}/app/audio/AudioDeviceManager.h
    ${CMAKE_SOURCE_DIR}/app/core/MetricsManager.h
    ${CMAKE_SOURCE_DIR}/app/core/TraceManager.h
    ${CMAKE_SOURCE_DIR}/app/llm/ClaudeAPI.h
    ${CMAKE_SOURCE_DIR}/app/llm/AIMemoryManager.h
    ${CMAKE_SOURCE_DIR}/app/utils/WeatherManager.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanEnums.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanItem.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanModel.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanSerializer.h
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanController.h
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationEnums.h
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationEntity.h
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationScenario.h
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationPropagation.h
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationResult.h
    ${CMAKE_SOURCE_DIR}/app/simulation/SimulationEngine.h
)

add_library(exo_testlib STATIC ${EXO_TEST_SOURCES} ${EXO_TEST_HEADERS})
target_include_directories(exo_testlib PUBLIC
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/audio
    ${CMAKE_SOURCE_DIR}/app/llm
    ${CMAKE_SOURCE_DIR}/app/utils
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app/simulation
    ${CMAKE_SOURCE_DIR}/app/safeboot
)
target_link_libraries(exo_testlib PUBLIC
    Qt6::Core Qt6::Network Qt6::WebSockets
    Qt6::Multimedia Qt6::TextToSpeech Qt6::Sql
)

if(ENABLE_RTAUDIO)
    target_sources(exo_testlib PRIVATE
        ${CMAKE_SOURCE_DIR}/app/audio/AudioInputRtAudio.cpp
    )
    target_include_directories(exo_testlib PUBLIC
        ${CMAKE_SOURCE_DIR}/rtaudio
    )
    target_compile_definitions(exo_testlib PUBLIC ENABLE_RTAUDIO)
    target_link_libraries(exo_testlib PUBLIC rtaudio)
endif()

if(ENABLE_XTTS)
    target_compile_definitions(exo_testlib PUBLIC ENABLE_XTTS)
endif()

# ── Répertoire bin Qt (nécessaire pour que CTest trouve les DLL) ──
get_target_property(_qt_core_loc Qt6::Core LOCATION)
get_filename_component(_qt_bin_dir "${_qt_core_loc}" DIRECTORY)

# ── Macro helper : un test = un exécutable CTest ──
function(exo_add_test NAME)
    add_executable(${NAME} ${NAME}.cpp)
    target_link_libraries(${NAME} PRIVATE exo_testlib Qt6::Test)
    add_test(NAME ${NAME} COMMAND ${NAME})
    set_tests_properties(${NAME} PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
    )
endfunction()

# ── Tests unitaires ──
exo_add_test(test_configmanager)
exo_add_test(test_pipelineevent)
exo_add_test(test_circularaudiobuffer)
exo_add_test(test_audiopreprocessor)
exo_add_test(test_tts_dsp)
exo_add_test(test_pipelinetracer)
exo_add_test(test_healthcheck)
exo_add_test(test_simulation)
exo_add_test(test_safeboot)
exo_add_test(test_claudeapi)
exo_add_test(test_audiodevicemanager)

# ── test_floorplan : autonome (sources du Plan 2D uniquement) ──
add_executable(test_floorplan test_floorplan.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanItem.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanModel.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanSerializer.cpp
    ${CMAKE_SOURCE_DIR}/app/floorplan/FloorPlanController.cpp
)
target_include_directories(test_floorplan PRIVATE
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan)
target_link_libraries(test_floorplan PRIVATE Qt6::Core Qt6::Gui Qt6::Qml Qt6::Network Qt6::WebSockets Qt6::Test)
add_test(NAME test_floorplan COMMAND test_floorplan)
set_tests_properties(test_floorplan PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# ── Jeu de test API (T-02) : appareils simulés, pannes, caméras ──
add_library(exo_api_fakes STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/api/api_fakes.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/api/api_fakes.h
)
target_include_directories(exo_api_fakes PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/api)
target_link_libraries(exo_api_fakes PUBLIC Qt6::Core)

add_executable(test_api_fakes ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_fakes.cpp)
target_compile_definitions(test_api_fakes PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(test_api_fakes PRIVATE exo_api_fakes Qt6::Test)
add_test(NAME test_api_fakes COMMAND test_api_fakes)
set_tests_properties(test_api_fakes PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# ── Routes système API (T-06) : santé, info, état ──
add_executable(test_api_health
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_health.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
)
target_compile_definitions(test_api_health PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_health PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
)
target_link_libraries(test_api_health PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_health COMMAND test_api_health)
set_tests_properties(test_api_health PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# ── Jetons et appairage API (T-07) ──
add_executable(test_api_tokens
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_tokens.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
)
target_include_directories(test_api_tokens PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
)
target_link_libraries(test_api_tokens PRIVATE Qt6::Core Qt6::Test)
add_test(NAME test_api_tokens COMMAND test_api_tokens)
set_tests_properties(test_api_tokens PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Controle des requetes API (T-08) : jeton, role, en-tetes, limites --
add_executable(test_api_requests
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_requests.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
)
target_compile_definitions(test_api_requests PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_requests PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
)
target_link_libraries(test_api_requests PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_requests COMMAND test_api_requests)
set_tests_properties(test_api_requests PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)


# -- Routes jetons et appairage API (T-09) --
add_executable(test_api_token_routes
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_token_routes.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_token_routes PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_token_routes PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
)
target_link_libraries(test_api_token_routes PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_token_routes COMMAND test_api_token_routes)
set_tests_properties(test_api_token_routes PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)


# -- Journal d'audit API (T-10) : entrees, rotation, SC-06 --
add_executable(test_api_audit
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_audit.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_audit PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_audit PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
)
target_link_libraries(test_api_audit PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_audit COMMAND test_api_audit)
set_tests_properties(test_api_audit PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)


# -- Tests d'integration etape 1 (T-12) : SA, JT, RL-04, SC-01/02/03/06 --
add_executable(test_api_socle
    ${CMAKE_CURRENT_SOURCE_DIR}/test_api_socle.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_socle PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_socle PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
target_link_libraries(test_api_socle PRIVATE exo_api_fakes Qt6::Core Qt6::Network Qt6::Gui Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_socle COMMAND test_api_socle)
set_tests_properties(test_api_socle PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)


# -- Bus d'evenements interne (T-13) : sujets, enveloppe, seq, tampon 5 min --
add_executable(test_api_eventbus
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_eventbus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
)
target_include_directories(test_api_eventbus PRIVATE ${CMAKE_SOURCE_DIR}/app/api)
target_link_libraries(test_api_eventbus PRIVATE Qt6::Core Qt6::Test)
add_test(NAME test_api_eventbus COMMAND test_api_eventbus)
set_tests_properties(test_api_eventbus PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- WebSocket d'etat (T-14) : tickets, hello, snapshot, battement, limites --
add_executable(test_api_ws_hub
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_ws_hub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_ws_hub PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_ws_hub PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
target_link_libraries(test_api_ws_hub PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_ws_hub COMMAND test_api_ws_hub)
set_tests_properties(test_api_ws_hub PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Integration WebSocket etape 2 (T-18) : WS, JT-08 a JT-13 --
add_executable(test_api_ws
    ${CMAKE_CURRENT_SOURCE_DIR}/test_api_ws.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_ws PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_ws PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
)
target_link_libraries(test_api_ws PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_ws COMMAND test_api_ws)
set_tests_properties(test_api_ws PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Maison en lecture et routage des evenements (T-15) : HouseAdapter, HouseController, WS-03 --
add_executable(test_api_house
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_house.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_house PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_house PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
)
target_link_libraries(test_api_house PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_house COMMAND test_api_house)
set_tests_properties(test_api_house PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Plan 2D, carte réseau (CM-18) et caméras (T-16) : FloorplanAdapter,
#    NetworkAdapter, CameraAdapter et leurs contrôleurs, événements WS --
add_executable(test_api_plan_reseau_cameras
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_plan_reseau_cameras.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_plan_reseau_cameras PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_plan_reseau_cameras PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_plan_reseau_cameras PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_plan_reseau_cameras COMMAND test_api_plan_reseau_cameras)
set_tests_properties(test_api_plan_reseau_cameras PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Registre des actions et GET /api/v1/actions (T-19, RL-11) --
add_executable(test_api_action_registry
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_action_registry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_action_registry PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_action_registry PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_action_registry PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_action_registry COMMAND test_api_action_registry)
set_tests_properties(test_api_action_registry PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Commandes, lots, délais et événements command.updated (T-20, CM-01 à CM-08) --
add_executable(test_api_commands
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_commands.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_commands PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_commands PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_commands PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_commands COMMAND test_api_commands)
set_tests_properties(test_api_commands PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Idempotence des actions (T-21, ID-01 à ID-07) --
add_executable(test_api_idempotency
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_idempotency.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_idempotency PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_idempotency PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_idempotency PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_idempotency COMMAND test_api_idempotency)
set_tests_properties(test_api_idempotency PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Scènes : lancement, confirmation à risque (T-22, CM-09, CM-10, RL-12, RL-13) --
add_executable(test_api_scenes
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_scenes.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_scenes PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_scenes PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_scenes PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_scenes COMMAND test_api_scenes)
set_tests_properties(test_api_scenes PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

add_executable(test_api_groups
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_groups.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_groups PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_groups PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_groups PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_groups COMMAND test_api_groups)
set_tests_properties(test_api_groups PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

add_executable(test_api_macros
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_macros.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_macros PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_macros PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_macros PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_macros COMMAND test_api_macros)
set_tests_properties(test_api_macros PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Commandes du plan 2D (T-25, CM-14 à CM-16) : FloorplanCommandController --
add_executable(test_api_floorplan_commands
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_floorplan_commands.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_floorplan_commands PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_floorplan_commands PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_floorplan_commands PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_floorplan_commands COMMAND test_api_floorplan_commands)
set_tests_properties(test_api_floorplan_commands PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

add_executable(test_api_assistant
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_assistant.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_assistant PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_assistant PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_assistant PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_assistant COMMAND test_api_assistant)
set_tests_properties(test_api_assistant PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Actions complètes, audit et requêtes forgées (T-27, CM-19, RL-14) --
add_executable(test_api_actions
    ${CMAKE_CURRENT_SOURCE_DIR}/test_api_actions.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiConfig.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiErrors.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiModule.h
    ${EXO_API_VOICE_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditLog.h
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AuditController.h
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ApiAuth.h
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.cpp
    ${CMAKE_SOURCE_DIR}/app/api/EventBus.h
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TopicFilter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HealthController.h
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HttpRouter.h
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/IdempotencyStore.h
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/JsonFileStore.h
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.cpp
    ${CMAKE_SOURCE_DIR}/app/api/PairingService.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenStore.h
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/TokenController.h
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsTicketStore.h
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.cpp
    ${CMAKE_SOURCE_DIR}/app/api/WsHub.h
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/RateLimiter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/HouseController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanController.h
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/FloorplanCommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/NetworkController.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraAdapter.h
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CameraController.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionRegistry.h
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/ActionController.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandManager.h
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/CommandController.h
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SceneExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutValidator.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutStore.h
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/LayoutController.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/GroupController.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroStore.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroExecutor.h
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MacroController.h
    ${EXO_API_PLAN_SOURCES}
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.cpp
    ${CMAKE_SOURCE_DIR}/app/core/ServiceRegistry.h
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.cpp
    ${CMAKE_SOURCE_DIR}/app/core/LogManager.h
)
target_compile_definitions(test_api_actions PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_actions PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_actions PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_actions COMMAND test_api_actions)
set_tests_properties(test_api_actions PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Passerelle video locale go2rtc (T-28) : MediaGatewayClient --
add_executable(test_api_media_gateway
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_media_gateway.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MediaGatewayClient.cpp
    ${CMAKE_SOURCE_DIR}/app/api/MediaGatewayClient.h
)
target_compile_definitions(test_api_media_gateway PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_media_gateway PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_media_gateway PRIVATE Qt6::Core Qt6::Network Qt6::Test)
add_test(NAME test_api_media_gateway COMMAND test_api_media_gateway)
set_tests_properties(test_api_media_gateway PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Sessions de flux vidéo (T-29) : StreamSessionManager, CameraController,
#    CameraAdapter, HttpRouter à deux paramètres, audit et limites.
get_target_property(_stream_session_base_sources test_api_plan_reseau_cameras SOURCES)
set(_stream_session_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_stream_sessions.cpp
)
foreach(_source IN LISTS _stream_session_base_sources)
    if(NOT _source MATCHES "test_api_plan_reseau_cameras\\.cpp$")
        list(APPEND _stream_session_sources ${_source})
    endif()
endforeach()
add_executable(test_api_stream_sessions ${_stream_session_sources})
target_compile_definitions(test_api_stream_sessions PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_stream_sessions PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_stream_sessions PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_stream_sessions COMMAND test_api_stream_sessions)
set_tests_properties(test_api_stream_sessions PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Vidéo (T-30) : capture JPEG et événements caméra.
get_target_property(_video_base_sources test_api_stream_sessions SOURCES)
set(_video_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/test_api_video.cpp
)
foreach(_source IN LISTS _video_base_sources)
    if(NOT _source MATCHES "test_api_stream_sessions\\.cpp$")
        list(APPEND _video_sources ${_source})
    endif()
endforeach()
add_executable(test_api_video ${_video_sources})
target_compile_definitions(test_api_video PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_video PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
)
target_link_libraries(test_api_video PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_video COMMAND test_api_video)
set_tests_properties(test_api_video PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Sessions micro (T-32) : VoiceSessionManager, VoiceController, ticket court,
#    controle panel/pilotage, une seule session par platine.
get_target_property(_voice_base_sources test_api_stream_sessions SOURCES)
set(_voice_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_voice_sessions.cpp
)
foreach(_source IN LISTS _voice_base_sources)
    if(NOT _source MATCHES "test_api_stream_sessions\\.cpp$")
        list(APPEND _voice_sources ${_source})
    endif()
endforeach()
add_executable(test_api_voice_sessions ${_voice_sources})
target_compile_definitions(test_api_voice_sessions PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_voice_sessions PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
target_link_libraries(test_api_voice_sessions PRIVATE Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_voice_sessions COMMAND test_api_voice_sessions)
set_tests_properties(test_api_voice_sessions PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- WebSocket voix (T-33) : Opus binaire, voice.start/stop, 30 s, silence,
#    STT/assistant/TTS, stockage court audio et GET /voice/audio/{audioId}.
get_target_property(_voice_ws_base_sources test_api_stream_sessions SOURCES)
set(_voice_ws_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_voice_ws.cpp
)
foreach(_source IN LISTS _voice_ws_base_sources)
    if(NOT _source MATCHES "test_api_stream_sessions\\.cpp$"
       AND NOT _source MATCHES "/app/core/(LogManager|ServiceRegistry)\\.(cpp|h)$"
       AND NOT _source MATCHES "/app/floorplan/FloorPlan(Item|Model|Serializer|Controller)\\.(cpp|h)$")
        list(APPEND _voice_ws_sources ${_source})
    endif()
endforeach()
add_executable(test_api_voice_ws ${_voice_ws_sources})
target_compile_definitions(test_api_voice_ws PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_voice_ws PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
target_sources(test_api_voice_ws PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSpeechBackend.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSpeechBackend.h
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioCodec.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioCodec.h
    ${CMAKE_SOURCE_DIR}/app/audio/AudioProfiler.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAnomalyDetector.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAutoCorrector.cpp
)
if(ENABLE_RTAUDIO)
    target_sources(test_api_voice_ws PRIVATE ${CMAKE_SOURCE_DIR}/app/audio/TTSAudioSinkRtAudio.cpp)
endif()
target_link_libraries(test_api_voice_ws PRIVATE exo_testlib Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_voice_ws COMMAND test_api_voice_ws)
set_tests_properties(test_api_voice_ws PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Backend voix de production (T-33) : faux serveurs STT/TTS locaux,
#    faux AssistantBackend, décodage Opus, réponse WAV et erreurs.
add_executable(test_api_voice_backend
    ${CMAKE_CURRENT_SOURCE_DIR}/api/test_api_voice_backend.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSpeechBackend.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSpeechBackend.h
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioCodec.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioCodec.h
    ${CMAKE_SOURCE_DIR}/app/api/SpeechBridge.cpp
    ${CMAKE_SOURCE_DIR}/app/api/SpeechBridge.h
    ${CMAKE_SOURCE_DIR}/app/api/AssistantController.h
    ${CMAKE_SOURCE_DIR}/app/audio/AudioProfiler.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAnomalyDetector.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAutoCorrector.cpp
)
target_include_directories(test_api_voice_backend PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/audio
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
if(ENABLE_RTAUDIO)
    target_sources(test_api_voice_backend PRIVATE ${CMAKE_SOURCE_DIR}/app/audio/TTSAudioSinkRtAudio.cpp)
    target_include_directories(test_api_voice_backend PRIVATE ${CMAKE_SOURCE_DIR}/rtaudio)
endif()
target_compile_definitions(test_api_voice_backend PRIVATE EXO_ASSISTANT_BACKEND_ONLY)
target_link_libraries(test_api_voice_backend PRIVATE exo_testlib Qt6::Test Qt6::HttpServer)
if(ENABLE_RTAUDIO)
    target_link_libraries(test_api_voice_backend PRIVATE rtaudio)
endif()
add_test(NAME test_api_voice_backend COMMAND test_api_voice_backend)
set_tests_properties(test_api_voice_backend PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Voix sur Pi, étape 5 (T-35) : VX-01 à VX-09, VX-11 à VX-13, RL-09, RL-10
#    avec le vrai ApiModule et le vrai backend de parole (faux serveurs).
get_target_property(_voice_t35_base_sources test_api_stream_sessions SOURCES)
set(_voice_t35_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/test_api_voice.cpp
)
foreach(_source IN LISTS _voice_t35_base_sources)
    if(NOT _source MATCHES "test_api_stream_sessions\.cpp$"
       AND NOT _source MATCHES "/app/core/(LogManager|ServiceRegistry)\.(cpp|h)$"
       AND NOT _source MATCHES "/app/floorplan/FloorPlan(Item|Model|Serializer|Controller)\.(cpp|h)$")
        list(APPEND _voice_t35_sources ${_source})
    endif()
endforeach()
add_executable(test_api_voice ${_voice_t35_sources})
target_compile_definitions(test_api_voice PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_voice PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
target_sources(test_api_voice PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSpeechBackend.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceSpeechBackend.h
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioCodec.cpp
    ${CMAKE_SOURCE_DIR}/app/api/VoiceAudioCodec.h
    ${CMAKE_SOURCE_DIR}/app/audio/AudioProfiler.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAnomalyDetector.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAutoCorrector.cpp
)
if(ENABLE_RTAUDIO)
    target_sources(test_api_voice PRIVATE ${CMAKE_SOURCE_DIR}/app/audio/TTSAudioSinkRtAudio.cpp)
endif()
target_link_libraries(test_api_voice PRIVATE exo_testlib Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_voice COMMAND test_api_voice)
set_tests_properties(test_api_voice PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Écrans configurables, étape 6 (T-36) : UI-01, UI-02, UI-04 à UI-08,
#    UI-25 avec le vrai ApiModule.
get_target_property(_layouts_t36_base_sources test_api_stream_sessions SOURCES)
set(_layouts_t36_sources
    ${CMAKE_CURRENT_SOURCE_DIR}/test_api_layouts.cpp
)
foreach(_source IN LISTS _layouts_t36_base_sources)
    if(NOT _source MATCHES "test_api_stream_sessions\\.cpp$"
       AND NOT _source MATCHES "/app/core/(LogManager|ServiceRegistry)\\.(cpp|h)$"
       AND NOT _source MATCHES "/app/floorplan/FloorPlan(Item|Model|Serializer|Controller)\\.(cpp|h)$")
        list(APPEND _layouts_t36_sources ${_source})
    endif()
endforeach()
add_executable(test_api_layouts ${_layouts_t36_sources})
target_compile_definitions(test_api_layouts PRIVATE EXO_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(test_api_layouts PRIVATE
    ${CMAKE_SOURCE_DIR}/app/api
    ${CMAKE_SOURCE_DIR}/app/core
    ${CMAKE_SOURCE_DIR}/app/floorplan
    ${CMAKE_SOURCE_DIR}/app
    ${CMAKE_CURRENT_SOURCE_DIR}/api
)
target_sources(test_api_layouts PRIVATE
    ${CMAKE_SOURCE_DIR}/app/audio/AudioProfiler.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAnomalyDetector.cpp
    ${CMAKE_SOURCE_DIR}/app/audio/AudioAutoCorrector.cpp
)
if(ENABLE_RTAUDIO)
    target_sources(test_api_layouts PRIVATE ${CMAKE_SOURCE_DIR}/app/audio/TTSAudioSinkRtAudio.cpp)
endif()
target_link_libraries(test_api_layouts PRIVATE exo_testlib Qt6::Core Qt6::Network Qt6::Gui Qt6::WebSockets Qt6::Test Qt6::HttpServer Qt6::Qml)
add_test(NAME test_api_layouts COMMAND test_api_layouts)
set_tests_properties(test_api_layouts PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin_dir}"
)

# -- Commandes du plan 2D (T-25, CM-14 à CM-16) : FloorplanCommandController --
