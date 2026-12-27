cmake_minimum_required(VERSION 3.20)

# --- 複数PC・複数OS対応 -------------------------------------------------
# このファイルに特定PCの絶対パスを書かないこと。
# Qt / vcpkg の場所は cmake/KachakachaEnvironment.cmake が
#   明示指定 > 環境変数 > local.cmake > OSごとの標準的な場所
# の順で解決する。詳細は docs/multi-machine-development.md。
list(PREPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
include(KachakachaEnvironment)
kachakacha_include_local_config("${CMAKE_CURRENT_LIST_DIR}")
kachakacha_detect_vcpkg()   # project() より前に呼ぶ必要がある
# -----------------------------------------------------------------------

project(kachakachaCAD
    VERSION 0.1.0
    DESCRIPTION "Wireframe and sheet-material CAD for railway model making"
    LANGUAGES CXX
)

include(KachakachaCompilerRuntime)

option(KACHACAD_BUILD_TESTS "Build kachakachaCAD tests" ON)
option(KACHACAD_BUILD_QT_APP "Build the Qt desktop application when Qt 6 is available" ON)
option(KACHACAD_ENABLE_OCCT "Enable Open CASCADE B-Rep and 3D export support" ON)

# Geometry failures are caught at the command boundary. Stack-owned guards
# must unwind even when a caller overrides CMAKE_CXX_FLAGS in a local preset.
if(MSVC)
    add_compile_options(/EHsc)
endif()

# テスト実行ファイル共通のコンパイル設定を1か所にまとめる。
# /utf-8 が無いと、日本語コメントを含むヘッダで MSVC が C4819 を大量に出す。
function(kachakacha_apply_test_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /MP)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

if(KACHACAD_BUILD_TESTS)
    enable_testing()
    # 応答しなくなったテストでビルド全体が止まらないよう、既定の上限を設ける。
    # プリセット未使用の ctest 実行でも効くよう CMake 側にも入れておく。
    set(CTEST_TEST_TIMEOUT 600)
endif()

add_library(kachakacha_core STATIC
    src/core/kachakacha/geometry/Vector3.cpp
    src/core/kachakacha/io/NumericExpression.cpp
    src/core/kachakacha/io/PartFoldState.cpp
    src/core/kachakacha/io/PartPatterns.cpp
    src/core/kachakacha/io/OutputMesh.cpp
    src/core/kachakacha/io/PlateFlatPattern.cpp
    src/core/kachakacha/io/PlanarExport.cpp
    src/core/kachakacha/io/ProjectScript.cpp
    src/core/kachakacha/model/AutoSurface.cpp
    src/core/kachakacha/model/Body.cpp
    src/core/kachakacha/model/Measurement.cpp
    src/core/kachakacha/model/PartModel.cpp
    src/core/kachakacha/model/Project.cpp
    src/core/kachakacha/model/Plate.cpp
    src/core/kachakacha/model/Sketch.cpp
    src/core/kachakacha/model/Surface.cpp
    src/core/kachakacha/model/Wire.cpp
    src/core/kachakacha/model/WireOperations.cpp
    src/core/kachakacha/model/WorkPlane.cpp
)

target_include_directories(kachakacha_core
    PUBLIC
        src/core
)

target_compile_features(kachakacha_core PUBLIC cxx_std_20)

if(MSVC)
    # /utf-8 が無いと、日本語コメントを含むヘッダで C4819 が大量に出る(既定コードページ932のため)。
    target_compile_options(kachakacha_core PRIVATE /W4 /permissive- /utf-8 /MP)
else()
    target_compile_options(kachakacha_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(KACHACAD_ENABLE_OCCT)
    # vcpkg のツールチェインを使う環境では、インストール済みのOCCTパッケージを最優先する。
    # 過去のキャッシュで OpenCASCADE_DIR が vcpkg の buildtrees(デバッグビルド木)を指したままだと、
    # デバッグ用 freetyped.dll に依存する DLL へリンクされ、exe の直接起動が
    # 「freetyped.dll が見つからない」で失敗する(2026-09-02 に実際に発生)。
    if(DEFINED CMAKE_TOOLCHAIN_FILE AND DEFINED OpenCASCADE_DIR
        AND OpenCASCADE_DIR MATCHES "buildtrees")
        message(STATUS "古い OpenCASCADE_DIR (${OpenCASCADE_DIR}) を無視し、vcpkg のOCCTを使います")
        unset(OpenCASCADE_DIR)
        unset(OpenCASCADE_DIR CACHE)
    endif()
    # 過去の失敗が NOTFOUND としてキャッシュされていると、OCCT設定ファイル内の
    # freetype 解決まで巻き添えで失敗し続ける。掃除してから探し直す。
    foreach(_kachacad_stale IN ITEMS
        FREETYPE_INCLUDE_DIR_freetype2
        FREETYPE_INCLUDE_DIR_ft2build
        FREETYPE_LIBRARY_DEBUG
        FREETYPE_LIBRARY_RELEASE)
        if(DEFINED ${_kachacad_stale} AND "${${_kachacad_stale}}" MATCHES "NOTFOUND")
            unset(${_kachacad_stale} CACHE)
        endif()
    endforeach()
    unset(_kachacad_stale)
    set(KACHACAD_OCCT_BUILDTREE_TARGETS "${OpenCASCADE_DIR}/OpenCASCADETargets.cmake")
    if(EXISTS "${KACHACAD_OCCT_BUILDTREE_TARGETS}"
        AND EXISTS "${OpenCASCADE_DIR}/include/opencascade"
        AND NOT EXISTS "${OpenCASCADE_DIR}/OpenCASCADEFoundationClassesTargets.cmake")
        include("${KACHACAD_OCCT_BUILDTREE_TARGETS}")
        set(OpenCASCADE_FOUND TRUE)
        set(OpenCASCADE_INCLUDE_DIR "${OpenCASCADE_DIR}/include/opencascade")
        set(KACHACAD_OCCT_VERSION "build tree")
    else()
        find_package(OpenCASCADE CONFIG QUIET COMPONENTS
            FoundationClasses
            ModelingData
            ModelingAlgorithms
            Visualization
            ApplicationFramework
            DataExchange
        )
        # 見つからない場合、vcpkg のインストール先を明示して探し直す。
        if(NOT (TARGET TKernel AND TARGET TKDESTEP)
            AND KACHACAD_VCPKG_ROOT AND DEFINED VCPKG_TARGET_TRIPLET
            AND EXISTS "${KACHACAD_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/share/opencascade/OpenCASCADEConfig.cmake")
            set(OpenCASCADE_DIR
                "${KACHACAD_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/share/opencascade"
                CACHE PATH "vcpkg の OpenCASCADE (自動検出)" FORCE)
            find_package(OpenCASCADE CONFIG COMPONENTS
                FoundationClasses
                ModelingData
                ModelingAlgorithms
                Visualization
                ApplicationFramework
                DataExchange
            )
        endif()
        if(TARGET TKernel AND TARGET TKOffset AND TARGET TKMesh
            AND TARGET TKDESTEP AND TARGET TKDESTL)
            set(OpenCASCADE_FOUND TRUE)
        else()
            message(STATUS
                "OpenCASCADE の探索に失敗: DIR=${OpenCASCADE_DIR} "
                "considered=${OpenCASCADE_CONSIDERED_CONFIGS}")
        endif()
        set(KACHACAD_OCCT_VERSION
            "${OpenCASCADE_MAJOR_VERSION}.${OpenCASCADE_MINOR_VERSION}.${OpenCASCADE_MAINTENANCE_VERSION}")
    endif()
    if(OpenCASCADE_FOUND)
        set(KACHACAD_OCCT_INCLUDE_DIR "${OpenCASCADE_INCLUDE_DIR}")
        if(NOT EXISTS "${KACHACAD_OCCT_INCLUDE_DIR}"
            AND EXISTS "${OpenCASCADE_DIR}/include/opencascade")
            set(KACHACAD_OCCT_INCLUDE_DIR "${OpenCASCADE_DIR}/include/opencascade")
        endif()
        add_library(kachakacha_occt STATIC
            src/occt/kachakacha/occt/BodyExport.cpp
            src/occt/kachakacha/occt/BodyExport.h
        )
        target_include_directories(kachakacha_occt
            PUBLIC
                src/occt
            PRIVATE
                ${KACHACAD_OCCT_INCLUDE_DIR}
        )
        target_link_libraries(kachakacha_occt
            PUBLIC
                kachakacha_core
            PRIVATE
                TKOffset
                TKBO
                TKMesh
                TKDESTEP
                TKDESTL
        )
        target_compile_features(kachakacha_occt PUBLIC cxx_std_20)
        if(MSVC)
            target_compile_options(kachakacha_occt PRIVATE /W4 /permissive- /utf-8 /MP)
        else()
            target_compile_options(kachakacha_occt PRIVATE -Wall -Wextra -Wpedantic)
        endif()
        set(KACHACAD_OCCT_RUNTIME_PATH "$<TARGET_FILE_DIR:TKernel>")
        if(KACHACAD_VCPKG_ROOT AND VCPKG_TARGET_TRIPLET
            AND EXISTS "${KACHACAD_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/bin")
            string(APPEND KACHACAD_OCCT_RUNTIME_PATH
                "$<SEMICOLON>${KACHACAD_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/debug/bin"
                "$<SEMICOLON>${KACHACAD_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/bin")
        endif()
        message(STATUS "Open CASCADE shape/export layer enabled: ${KACHACAD_OCCT_VERSION}")
    else()
        message(WARNING "Open CASCADE was not found; the Qt CAD application requires it for verified STL/STEP export.")
    endif()
endif()

# The Qt desktop application is cross-platform: build it whenever Qt 6 and
# Open CASCADE are available, not only on Windows.
if(KACHACAD_BUILD_QT_APP)
        if(NOT DEFINED Qt6_DIR)
            kachakacha_detect_qt(KACHACAD_DETECTED_QT_ROOT)
            if(KACHACAD_DETECTED_QT_ROOT)
                list(PREPEND CMAKE_PREFIX_PATH "${KACHACAD_DETECTED_QT_ROOT}")
            endif()
        endif()

        find_package(Qt6 6.5 COMPONENTS Widgets QUIET)
        if(Qt6_FOUND AND TARGET kachakacha_occt)
            add_executable(kachakacha_cad WIN32
                src/apps/cad/CadViewport.cpp
                src/apps/cad/CadViewport.h
                src/apps/cad/CollapsibleSection.cpp
                src/apps/cad/CollapsibleSection.h
                src/apps/cad/CoreMessageJa.cpp
                src/apps/cad/CoreMessageJa.h
                src/apps/cad/MainWindow.cpp
                src/apps/cad/MainWindow.h
                src/apps/cad/MainWindowMeasure.cpp
                src/apps/cad/MainWindowOutput.cpp
                src/apps/cad/MainWindowPanels.cpp
                src/apps/cad/MainWindowPartModel.cpp
                src/apps/cad/MainWindowSelfTest.cpp
                src/apps/cad/MainWindowSurface.cpp
                src/apps/cad/MainWindowUiHelpers.h
                src/apps/cad/ModelTreeWidget.h
                src/apps/cad/OutputPreviewDialog.cpp
                src/apps/cad/OutputPreviewDialog.h
                src/apps/cad/PartModelPanel.cpp
                src/apps/cad/PartModelPanel.h
                src/apps/cad/PartPatternViewDialog.cpp
                src/apps/cad/PartPatternViewDialog.h
                src/apps/cad/PlatePdfExport.cpp
                src/apps/cad/PlatePdfExport.h
                src/apps/cad/SheetPartPanel.cpp
                src/apps/cad/SheetPartPanel.h
                src/apps/cad/Win95Style.cpp
                src/apps/cad/Win95Style.h
                src/apps/cad/main.cpp
            )

            target_link_libraries(kachakacha_cad
                PRIVATE
                    kachakacha_core
                    kachakacha_occt
                    Qt6::Widgets
            )

            target_compile_features(kachakacha_cad PRIVATE cxx_std_20)
            if(MSVC)
                target_compile_options(kachakacha_cad PRIVATE /W4 /permissive- /utf-8 /MP)
            else()
                target_compile_options(kachakacha_cad PRIVATE -Wall -Wextra -Wpedantic)
            endif()

            qt_finalize_executable(kachakacha_cad)

            if(WIN32)
                add_custom_command(TARGET kachakacha_cad POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        $<TARGET_RUNTIME_DLLS:kachakacha_cad>
                        $<TARGET_FILE_DIR:kachakacha_cad>
                    COMMAND ${CMAKE_COMMAND} -E make_directory
                        $<TARGET_FILE_DIR:kachakacha_cad>/platforms
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        $<TARGET_FILE:Qt6::QWindowsIntegrationPlugin>
                        $<TARGET_FILE:Qt6::QOffscreenIntegrationPlugin>
                        $<TARGET_FILE_DIR:kachakacha_cad>/platforms
                    COMMAND_EXPAND_LISTS
                    COMMENT "Copying Qt and Open CASCADE runtimes next to kachakacha_cad"
                )
                # $<TARGET_RUNTIME_DLLS> は Qt と OCCT 本体しか含まない。
                # OCCT が使うサードパーティDLL(freetype.dll など)が無いと、
                # exe の直接起動が「freetype.dll が見つからない」で失敗する。
                if(KACHACAD_VCPKG_ROOT AND DEFINED VCPKG_TARGET_TRIPLET)
                    file(GLOB KACHACAD_VCPKG_THIRDPARTY_DLLS
                        "${KACHACAD_VCPKG_ROOT}/installed/${VCPKG_TARGET_TRIPLET}/bin/*.dll")
                    list(FILTER KACHACAD_VCPKG_THIRDPARTY_DLLS
                        EXCLUDE REGEX "/TK[^/]*\\.dll$")
                    if(KACHACAD_VCPKG_THIRDPARTY_DLLS)
                        add_custom_command(TARGET kachakacha_cad POST_BUILD
                            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                                ${KACHACAD_VCPKG_THIRDPARTY_DLLS}
                                $<TARGET_FILE_DIR:kachakacha_cad>
                            COMMENT "Copying vcpkg third-party runtimes (freetype etc.)"
                        )
                    endif()
                endif()
            endif()
            message(STATUS "Qt desktop application enabled: ${Qt6_VERSION}")

            if(KACHACAD_BUILD_TESTS)
                get_filename_component(KACHACAD_QT_PREFIX "${Qt6_DIR}/../../.." ABSOLUTE)
                add_test(
                    NAME qt_cad_smoke
                    COMMAND ${CMAKE_COMMAND} -E env
                        "QT_QPA_PLATFORM=offscreen"
                        "QT_PLUGIN_PATH=${KACHACAD_QT_PREFIX}/plugins"
                        "PATH=$<TARGET_FILE_DIR:Qt6::Core>$<SEMICOLON>${KACHACAD_OCCT_RUNTIME_PATH}$<SEMICOLON>$ENV{PATH}"
                        $<TARGET_FILE:kachakacha_cad>
                        --self-test
                        --project "${CMAKE_SOURCE_DIR}/examples/first-check.kcd"
                )
                add_test(
                    NAME qt_surface_sample_smoke
                    COMMAND ${CMAKE_COMMAND} -E env
                        "QT_QPA_PLATFORM=offscreen"
                        "QT_PLUGIN_PATH=${KACHACAD_QT_PREFIX}/plugins"
                        "PATH=$<TARGET_FILE_DIR:Qt6::Core>$<SEMICOLON>${KACHACAD_OCCT_RUNTIME_PATH}$<SEMICOLON>$ENV{PATH}"
                        $<TARGET_FILE:kachakacha_cad>
                        --project "${CMAKE_SOURCE_DIR}/examples/curved-panel-light-holes.kcd"
                        --snapshot "${CMAKE_CURRENT_BINARY_DIR}/surface-sample-smoke.png"
                )
                add_test(
                    NAME qt_acceptance_model_smoke
                    COMMAND ${CMAKE_COMMAND} -E env
                        "QT_QPA_PLATFORM=offscreen"
                        "QT_PLUGIN_PATH=${KACHACAD_QT_PREFIX}/plugins"
                        "PATH=$<TARGET_FILE_DIR:Qt6::Core>$<SEMICOLON>${KACHACAD_OCCT_RUNTIME_PATH}$<SEMICOLON>$ENV{PATH}"
                        $<TARGET_FILE:kachakacha_cad>
                        --project "${CMAKE_SOURCE_DIR}/examples/railway-nose-acceptance.kcd"
                        --snapshot "${CMAKE_CURRENT_BINARY_DIR}/railway-nose-acceptance.png"
                )

                # Qtアプリを起動するテストは、ダイアログ等で無応答になると
                # ctest が永久に待ってしまう。必ず上限を設ける。
                set_tests_properties(
                    qt_cad_smoke
                    qt_surface_sample_smoke
                    qt_acceptance_model_smoke
                    PROPERTIES TIMEOUT 300)

                add_executable(kachakacha_plate_pdf_tests
                    src/apps/cad/PlatePdfExport.cpp
                    src/apps/cad/PlatePdfExport.h
                    tests/plate_pdf_tests.cpp
                )
                target_include_directories(kachakacha_plate_pdf_tests PRIVATE src/apps/cad)
                target_link_libraries(kachakacha_plate_pdf_tests PRIVATE kachakacha_core Qt6::Gui)
                add_test(
                    NAME plate_pdf_tests
                    COMMAND ${CMAKE_COMMAND} -E env
                        "QT_QPA_PLATFORM=offscreen"
                        "QT_PLUGIN_PATH=${KACHACAD_QT_PREFIX}/plugins"
                        "PATH=$<TARGET_FILE_DIR:Qt6::Core>$<SEMICOLON>${KACHACAD_OCCT_RUNTIME_PATH}$<SEMICOLON>$ENV{PATH}"
                        $<TARGET_FILE:kachakacha_plate_pdf_tests>
                        "${CMAKE_CURRENT_BINARY_DIR}/plate-pdf-test.pdf"
                        "${CMAKE_SOURCE_DIR}/examples/curved-panel-light-holes.kcd"
                )
    kachakacha_apply_test_options(kachakacha_plate_pdf_tests)
            endif()
        elseif(NOT Qt6_FOUND)
            message(WARNING "Qt 6.5 or newer was not found; kachakacha_cad will not be built.")
        else()
            message(WARNING "Open CASCADE was not found; kachakacha_cad will not be built.")
        endif()
endif()

if(KACHACAD_BUILD_TESTS)
    add_executable(kachakacha_numeric_expression_tests
        tests/numeric_expression_tests.cpp
    )

    target_link_libraries(kachakacha_numeric_expression_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_numeric_expression_tests)

    add_test(NAME numeric_expression_tests COMMAND kachakacha_numeric_expression_tests)

    add_executable(kachakacha_workplane_tests
        tests/workplane_tests.cpp
    )

    target_link_libraries(kachakacha_workplane_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_workplane_tests)

    add_test(NAME workplane_tests COMMAND kachakacha_workplane_tests)

    add_executable(kachakacha_sketch_wire_tests
        tests/sketch_wire_tests.cpp
    )

    target_link_libraries(kachakacha_sketch_wire_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_sketch_wire_tests)

    add_test(NAME sketch_wire_tests COMMAND kachakacha_sketch_wire_tests)

    add_executable(kachakacha_project_script_tests
        tests/project_script_tests.cpp
    )

    target_link_libraries(kachakacha_project_script_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_project_script_tests)

    add_test(
        NAME project_script_tests
        COMMAND kachakacha_project_script_tests
            "${CMAKE_SOURCE_DIR}/examples/115-front-guided-loft.kcd"
            "${CMAKE_SOURCE_DIR}/examples/er1-er2-round-cab-1-87.kcd"
    )

    add_executable(kachakacha_wire_operations_tests
        tests/wire_operations_tests.cpp
    )

    target_link_libraries(kachakacha_wire_operations_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_wire_operations_tests)

    add_test(NAME wire_operations_tests COMMAND kachakacha_wire_operations_tests)

    add_executable(kachakacha_measurement_tests
        tests/measurement_tests.cpp
    )

    target_link_libraries(kachakacha_measurement_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_measurement_tests)

    add_test(NAME measurement_tests COMMAND kachakacha_measurement_tests)

    add_executable(kachakacha_output_mesh_tests
        tests/output_mesh_tests.cpp
    )

    target_link_libraries(kachakacha_output_mesh_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_output_mesh_tests)

    add_test(NAME output_mesh_tests COMMAND kachakacha_output_mesh_tests)

    add_executable(kachakacha_planar_export_tests
        tests/planar_export_tests.cpp
    )

    target_link_libraries(kachakacha_planar_export_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_planar_export_tests)

    add_test(NAME planar_export_tests COMMAND kachakacha_planar_export_tests)

    add_executable(kachakacha_plate_flat_pattern_tests
        tests/plate_flat_pattern_tests.cpp
    )

    target_link_libraries(kachakacha_plate_flat_pattern_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_plate_flat_pattern_tests)

    add_test(
        NAME plate_flat_pattern_tests
        COMMAND kachakacha_plate_flat_pattern_tests
            "${CMAKE_SOURCE_DIR}/examples/curved-panel-light-holes.kcd"
            "${CMAKE_SOURCE_DIR}/examples/railway-nose-acceptance.kcd"
            "${CMAKE_CURRENT_BINARY_DIR}/railway-nose-papercraft.svg"
    )

    add_executable(kachakacha_part_model_tests
        tests/part_model_tests.cpp
    )

    target_link_libraries(kachakacha_part_model_tests
        PRIVATE
            kachakacha_core
    )

    kachakacha_apply_test_options(kachakacha_part_model_tests)
    add_test(NAME part_model_tests COMMAND kachakacha_part_model_tests)

    add_executable(kachakacha_surface_tests
        tests/surface_tests.cpp
    )

    target_link_libraries(kachakacha_surface_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_surface_tests)

    add_test(NAME surface_tests COMMAND kachakacha_surface_tests)

    add_executable(kachakacha_plate_tests
        tests/plate_tests.cpp
    )

    target_link_libraries(kachakacha_plate_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_plate_tests)

    add_test(NAME plate_tests COMMAND kachakacha_plate_tests)

    add_executable(kachakacha_body_tests
        tests/body_tests.cpp
    )

    target_link_libraries(kachakacha_body_tests
        PRIVATE
            kachakacha_core
    )
    kachakacha_apply_test_options(kachakacha_body_tests)

    add_test(
        NAME body_tests
        COMMAND kachakacha_body_tests
            "${CMAKE_SOURCE_DIR}/examples/railway-nose-acceptance.kcd"
    )

    if(TARGET kachakacha_occt)
        add_executable(kachakacha_occt_body_export_tests
            tests/occt_body_export_tests.cpp
        )
        target_link_libraries(kachakacha_occt_body_export_tests
            PRIVATE
                kachakacha_occt
        )
    kachakacha_apply_test_options(kachakacha_occt_body_export_tests)
        target_include_directories(kachakacha_occt_body_export_tests
            PRIVATE
                ${KACHACAD_OCCT_INCLUDE_DIR}
        )
        add_test(
            NAME occt_body_export_tests
            COMMAND ${CMAKE_COMMAND} -E env
                "PATH=${KACHACAD_OCCT_RUNTIME_PATH}$<SEMICOLON>$ENV{PATH}"
                $<TARGET_FILE:kachakacha_occt_body_export_tests>
                "${CMAKE_CURRENT_BINARY_DIR}/occt-body-export"
                "${CMAKE_SOURCE_DIR}/examples/railway-nose-acceptance.kcd"
        )
    endif()

endif()

# =======================================================================
# Wire-first V2 (移行中)
#
# 現行の kachakacha_cad と並行してビルドする。受入が全部通るまで現行版は消さない。
# ここより上の現行ターゲットに影響を与えないこと(WP-01の条件)。
# 依存方向: kachakacha_v2_core は Qt にも OCCT にも依存しない(AT-ARC-001)。
# =======================================================================

add_library(kachakacha_v2_core STATIC
    src/next/kachakacha/app/CommandCatalog.cpp
    src/next/kachakacha/app/CursorInput.cpp
    src/next/kachakacha/app/EvaluationQueue.cpp
    src/next/kachakacha/app/ExportContent.cpp
    src/next/kachakacha/app/SampleDocument.cpp
    src/next/kachakacha/app/RailwayNoseSample.cpp
    src/next/kachakacha/app/SceneBuilder.cpp
    src/next/kachakacha/app/Selection.cpp
    src/next/kachakacha/app/SemanticState.cpp
    src/next/kachakacha/app/ExportPanel.cpp
    src/next/kachakacha/app/CommandAvailability.cpp
    src/next/kachakacha/app/CommandParameters.cpp
    src/next/kachakacha/app/DisplaySettings.cpp
    src/next/kachakacha/app/EscapeAction.cpp
    src/next/kachakacha/app/GrabToMove.cpp
    src/next/kachakacha/app/PointerGesture.cpp
    src/next/kachakacha/app/ProfileRegion.cpp
    src/next/kachakacha/app/ProfileNetwork.cpp
    src/next/kachakacha/app/DrawingShelfRows.cpp
    src/next/kachakacha/app/DiagnosticReport.cpp
    src/next/kachakacha/app/ExtrudePlan.cpp
    src/next/kachakacha/app/FacePushPull.cpp
    src/next/kachakacha/app/GroupTree.cpp
    src/next/kachakacha/app/PanelAdvice.cpp
    src/next/kachakacha/app/RailwayNoseHoDocument.cpp
    src/next/kachakacha/app/RailwayNoseHoSample.cpp
    src/next/kachakacha/app/SurfaceFacing.cpp
    src/next/kachakacha/app/ExtrudeDrag.cpp
    src/next/kachakacha/app/PointerCursor.cpp
    src/next/kachakacha/app/ControlPointPick.cpp
    src/next/kachakacha/app/ShapeRebuild.cpp
    src/next/kachakacha/app/GuideTableBuild.cpp
    src/next/kachakacha/app/GuideSegmentReferences.cpp
    src/next/kachakacha/app/SurfaceNetwork.cpp
    src/next/kachakacha/app/OriginPlanes.cpp
    src/next/kachakacha/app/SubDocument.cpp
    src/next/kachakacha/app/FabricationOpenings.cpp
    src/next/kachakacha/app/ExtrudeOptions.cpp
    src/next/kachakacha/app/WorkPlaneOptions.cpp
    src/next/kachakacha/app/FabricationEvaluate.cpp
    src/next/kachakacha/app/EntityNaming.cpp
    src/next/kachakacha/app/MeasureOverlay.cpp
    src/next/kachakacha/app/MeasurePanel.cpp
    src/next/kachakacha/app/ExportService.cpp
    src/next/kachakacha/app/PointSources.cpp
    src/next/kachakacha/app/ProcessSteps.cpp
    src/next/kachakacha/app/CursorInputSolve.cpp
    src/next/kachakacha/app/DirectWireEntry.cpp
    src/next/kachakacha/app/LoopGraph.cpp
    src/next/kachakacha/app/GptSurface.cpp
    src/next/kachakacha/app/GptSurfaceAuto.cpp
    src/next/kachakacha/app/DocumentIds.cpp
    src/next/kachakacha/app/LoopFaces.cpp
    src/next/kachakacha/app/WireFacts.cpp
    src/next/kachakacha/app/OuterLoopSplit.cpp
    src/next/kachakacha/app/IntersectionPoints.cpp
    src/next/kachakacha/app/EntityEdit.cpp
    src/next/kachakacha/app/RevolveSurface.cpp
    src/next/kachakacha/app/FabricationOptions.cpp
    src/next/kachakacha/app/SurfaceJig.cpp
    src/next/kachakacha/app/DrawingSession.cpp
    src/next/kachakacha/app/OperationGuide.cpp
    src/next/kachakacha/app/UiMode.cpp
    src/next/kachakacha/base/Diagnostic.cpp
    src/next/kachakacha/base/Ids.cpp
    src/next/kachakacha/base/Uuid.cpp
    src/next/kachakacha/base/Version.cpp
    src/next/kachakacha/document/BrokenReference.cpp
    src/next/kachakacha/document/Commands.cpp
    src/next/kachakacha/document/Dimension.cpp
    src/next/kachakacha/document/DimensionSolver.cpp
    src/next/kachakacha/app/SelectionEdit.cpp
    src/next/kachakacha/modeling/SpurGear.cpp
    src/next/kachakacha/document/Document.cpp
    src/next/kachakacha/document/FeatureReevaluation.cpp
    src/next/kachakacha/modeling/GridModel.cpp
    src/next/kachakacha/modeling/GuideSurfaceTable.cpp
    src/next/kachakacha/modeling/GuideSurfaceSampling.cpp
    src/next/kachakacha/modeling/LoftInput.cpp
    src/next/kachakacha/modeling/FourEdgeInput.cpp
    src/next/kachakacha/modeling/SurfaceCardinality.cpp
    src/next/kachakacha/modeling/GordonGrid.cpp
    src/next/kachakacha/modeling/SurfaceDeviationLimit.cpp
    src/next/kachakacha/app/ArrayPlan.cpp
    src/next/kachakacha/app/ExtrudeInputState.cpp
    src/next/kachakacha/app/ExtrudePreview.cpp
    src/next/kachakacha/app/SurfaceInputState.cpp
    src/next/kachakacha/app/SurfacePreview.cpp
    src/next/kachakacha/app/ApproxInput.cpp
    src/next/kachakacha/app/BooleanInputState.cpp
    src/next/kachakacha/app/ThickenInputState.cpp
    src/next/kachakacha/app/SurfaceEditInputState.cpp
    src/next/kachakacha/app/SurfaceAnalysis.cpp
    src/next/kachakacha/app/SurfaceRoleAssist.cpp
    src/next/kachakacha/app/SurfaceRoleTopology.cpp
    src/next/kachakacha/app/Ribbon.cpp
    src/next/kachakacha/app/ExplorerModel.cpp
    src/next/kachakacha/app/ToolRoleLabels.cpp
    src/next/kachakacha/app/ToolFooter.cpp
    src/next/kachakacha/app/PanelFrame.cpp
    src/next/kachakacha/app/SolidInputState.cpp
    src/next/kachakacha/app/EdgeFinishInputState.cpp
    src/next/kachakacha/app/ShellSplitInputState.cpp
    src/next/kachakacha/app/HoverEditPlan.cpp
    src/next/kachakacha/app/StatusLine.cpp
    src/next/kachakacha/app/DrawingMethodCards.cpp
    src/next/kachakacha/app/ToolKeys.cpp
    src/next/kachakacha/app/ToolTargeting.cpp
    src/next/kachakacha/app/NameFilter.cpp
    src/next/kachakacha/app/PlaneFocus.cpp
    src/next/kachakacha/app/ShelfLayout.cpp
    src/next/kachakacha/modeling/MeshPick.cpp
    src/next/kachakacha/modeling/ShapeMesh.cpp
    src/next/kachakacha/view/FacingPlan.cpp
    src/next/kachakacha/view/PatternView.cpp
    src/next/kachakacha/view/ShapeShading.cpp
    src/next/kachakacha/fabrication/GptPanelMesh.cpp
    src/next/kachakacha/fabrication/GptApproximation.cpp
    src/next/kachakacha/modeling/ImagePlacement.cpp
    src/next/kachakacha/view/ImageRaster.cpp
    src/next/kachakacha/view/SurfaceRaster.cpp
    src/next/kachakacha/view/ViewOrientation.cpp
    src/next/kachakacha/modeling/GuideSurfaceInput.cpp
    src/next/kachakacha/modeling/ExtrudeInput.cpp
    src/next/kachakacha/modeling/SolidInput.cpp
    src/next/kachakacha/exporters/PatternExport.cpp
    src/next/kachakacha/exporters/PatternMarks.cpp
    src/next/kachakacha/exporters/PdfWriter.cpp
    src/next/kachakacha/fabrication/Assembly.cpp
    src/next/kachakacha/fabrication/ClosedLoop.cpp
    src/next/kachakacha/fabrication/CurvatureAnalysis.cpp
    src/next/kachakacha/fabrication/FabricationSettings.cpp
    src/next/kachakacha/fabrication/OpeningClip.cpp
    src/next/kachakacha/fabrication/FreezeState.cpp
    src/next/kachakacha/fabrication/FreezeMaterialize.cpp
    src/next/kachakacha/fabrication/ManualRole.cpp
    src/next/kachakacha/fabrication/PanelStrategy.cpp
    src/next/kachakacha/fabrication/PatternLayout.cpp
    src/next/kachakacha/fabrication/CurvedPanel.cpp
    src/next/kachakacha/fabrication/PlanarPanel.cpp
    src/next/kachakacha/fabrication/ReliefCut.cpp
    src/next/kachakacha/fabrication/Unfold.cpp
    src/next/kachakacha/fabrication/BandApproximation.cpp
    src/next/kachakacha/fabrication/SurfacePatchCrop.cpp
    src/next/kachakacha/fabrication/WrapProjection.cpp
    src/next/kachakacha/fabrication/BandDevelop.cpp
    src/next/kachakacha/fabrication/BandMaterialRegion.cpp
    src/next/kachakacha/fabrication/BandRailSampling.cpp
    src/next/kachakacha/fabrication/BandBendRadius.cpp
    src/next/kachakacha/fabrication/BandPartition.cpp
    src/next/kachakacha/fabrication/BendRadius.cpp
    src/next/kachakacha/fabrication/PanelEdit.cpp
    src/next/kachakacha/fabrication/BandFold.cpp
    src/next/kachakacha/fabrication/BandMap.cpp
    src/next/kachakacha/fabrication/SurfaceProjection.cpp
    src/next/kachakacha/modeling/SnapEngine.cpp
    src/next/kachakacha/modeling/WorkPlane.cpp
    src/next/kachakacha/modeling/DrawingConstraint.cpp
    src/next/kachakacha/modeling/TransformInput.cpp
    src/next/kachakacha/modeling/ToolController.cpp
    src/next/kachakacha/modeling/SubshapeKey.cpp
    src/next/kachakacha/modeling/WireCage.cpp
    src/next/kachakacha/io/AtomicFile.cpp
    src/next/kachakacha/io/DocumentArchive.cpp
    src/next/kachakacha/io/Json.cpp
    src/next/kachakacha/io/Zip.cpp
    src/next/kachakacha/io/DocumentFile.cpp
    src/next/kachakacha/io/DocumentFileRead.cpp
    src/next/kachakacha/io/KcdImport.cpp
    src/next/kachakacha/geometry/ArcBuilders.cpp
    src/next/kachakacha/geometry/SplineThroughPoints.cpp
    src/next/kachakacha/geometry/CurveSampling.cpp
    src/next/kachakacha/geometry/PolylineCorners.cpp
    src/next/kachakacha/geometry/CurveIntersection.cpp
    src/next/kachakacha/geometry/CurvePlaneIntersection.cpp
    src/next/kachakacha/geometry/CurveTrim.cpp
    src/next/kachakacha/geometry/CornerCurves.cpp
    src/next/kachakacha/geometry/CurveSegment.cpp
    src/next/kachakacha/geometry/CurveRange.cpp
    src/next/kachakacha/geometry/Expression.cpp
    src/next/kachakacha/geometry/Measurement.cpp
    src/next/kachakacha/geometry/ScreenMapping.cpp
    src/next/kachakacha/geometry/CurveProjection.cpp
    src/next/kachakacha/geometry/WireChain.cpp
    src/next/kachakacha/geometry/WireConnect.cpp
    src/next/kachakacha/geometry/WireEdit.cpp
    src/next/kachakacha/geometry/PlanarWireOffset.cpp
    src/next/kachakacha/geometry/PlanarFreeCurveOffset.cpp
    src/next/kachakacha/geometry/PlanarCurvedContourOffset.cpp
    src/next/kachakacha/geometry/ChainTrim.cpp
    src/next/kachakacha/geometry/CurveFit.cpp
    src/next/kachakacha/geometry/ControlPointEdit.cpp
)
target_include_directories(kachakacha_v2_core PUBLIC src/next)
target_compile_features(kachakacha_v2_core PUBLIC cxx_std_20)
target_compile_definitions(kachakacha_v2_core
    PUBLIC KACHACAD_V2_VERSION="${PROJECT_VERSION}")
if(MSVC)
    target_compile_options(kachakacha_v2_core PRIVATE /W4 /permissive- /utf-8 /MP)
else()
    target_compile_options(kachakacha_v2_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_library(kachakacha_v2_occt STATIC
    src/next_occt/kachakacha/kernel/KernelInfo.cpp
    src/next_occt/kachakacha/kernel/OcctCurveConversion.cpp
    src/next_occt/kachakacha/kernel/OcctGuideSurface.cpp
    src/next_occt/kachakacha/kernel/OcctLoftSurface.cpp
    src/next_occt/kachakacha/kernel/OcctDomePatch.cpp
    src/next_occt/kachakacha/kernel/OcctDomeProfile.cpp
    src/next_occt/kachakacha/kernel/OcctDomeSkirt.cpp
    src/next_occt/kachakacha/kernel/OcctGptFabrication.cpp
    src/next_occt/kachakacha/kernel/OcctGptSurface.cpp
    src/next_occt/kachakacha/kernel/OcctSurfaceEdit.cpp
    src/next_occt/kachakacha/kernel/OcctSurfaceRefit.cpp
    src/next_occt/kachakacha/kernel/OcctWireProjection.cpp
    src/next_occt/kachakacha/kernel/OcctProjectedRegions.cpp
    src/next_occt/kachakacha/kernel/OcctWireWrap.cpp
    src/next_occt/kachakacha/kernel/OcctProjectionVisibility.cpp
    src/next_occt/kachakacha/kernel/OcctProjectionConnections.cpp
    src/next_occt/kachakacha/kernel/OcctSurfaceAnalysis.cpp
    src/next_occt/kachakacha/kernel/OcctExtrude.cpp
    src/next_occt/kachakacha/kernel/OcctSurfaceExtrude.cpp
    src/next_occt/kachakacha/kernel/OcctSweptMaterial.cpp
    src/next_occt/kachakacha/kernel/OcctSweepPartition.cpp
    src/next_occt/kachakacha/kernel/OcctCylindricalMaterial.cpp
    src/next_occt/kachakacha/kernel/OcctRadialMaterial.cpp
    src/next_occt/kachakacha/kernel/OcctNormalMaterial.cpp
    src/next_occt/kachakacha/kernel/OcctSurfaceRegion.cpp
    src/next_occt/kachakacha/kernel/OcctCurvedEmboss.cpp
    src/next_occt/kachakacha/kernel/OcctExtrudeToFace.cpp
    src/next_occt/kachakacha/kernel/OcctContactStop.cpp
    src/next_occt/kachakacha/kernel/OcctContactThickness.cpp
    src/next_occt/kachakacha/kernel/OcctContactNormalCone.cpp
    src/next_occt/kachakacha/kernel/OcctContactBandContours.cpp
    src/next_occt/kachakacha/kernel/OcctContactBandCheck.cpp
    src/next_occt/kachakacha/kernel/OcctNearPlanarContact.cpp
    src/next_occt/kachakacha/kernel/OcctSolidContactEntrances.cpp
    src/next_occt/kachakacha/kernel/OcctPlanarContactStart.cpp
    src/next_occt/kachakacha/kernel/OcctPartitionedGuideStops.cpp
    src/next_occt/kachakacha/kernel/OcctPlanarExtrudeClosure.cpp
    src/next_occt/kachakacha/kernel/OcctFaceAdjacency.cpp
    src/next_occt/kachakacha/kernel/OcctFaceQuery.cpp
    src/next_occt/kachakacha/kernel/OcctFabricationSampling.cpp
    src/next_occt/kachakacha/kernel/OcctFabricationRegion.cpp
    src/next_occt/kachakacha/kernel/OcctFabricationTrim.cpp
    src/next_occt/kachakacha/kernel/OcctMatchedRuled.cpp
    src/next_occt/kachakacha/kernel/OcctPanelSolid.cpp
    src/next_occt/kachakacha/kernel/OcctTessellate.cpp
    src/next_occt/kachakacha/kernel/OcctMeshCache.cpp
    src/next_occt/kachakacha/kernel/OcctBoundaryDistance.cpp
    src/next_occt/kachakacha/kernel/OcctTrimmedExtents.cpp
    src/next_occt/kachakacha/kernel/OcctFiniteDistance.cpp
    src/next_occt/kachakacha/kernel/OcctMeshPlanarFaces.cpp
    src/next_occt/kachakacha/kernel/OcctStlPlanarTips.cpp
    src/next_occt/kachakacha/kernel/OcctStlCurvedDiagonals.cpp
    src/next_occt/kachakacha/kernel/OcctMassProperties.cpp
    src/next_occt/kachakacha/kernel/OcctThicken.cpp
    src/next_occt/kachakacha/kernel/OcctSpanThicken.cpp
    src/next_occt/kachakacha/kernel/OcctThickenSource.cpp
    src/next_occt/kachakacha/kernel/OcctPlanarSplineThicken.cpp
    src/next_occt/kachakacha/kernel/OcctBilinearSupport.cpp
    src/next_occt/kachakacha/kernel/OcctThickenToFace.cpp
    src/next_occt/kachakacha/kernel/OcctCorrectedThicken.cpp
    src/next_occt/kachakacha/kernel/OcctFittedContactPaths.cpp
    src/next_occt/kachakacha/kernel/OcctFittedContactShadow.cpp
    src/next_occt/kachakacha/kernel/OcctFittedConeContact.cpp
    src/next_occt/kachakacha/kernel/OcctFittedThicknessContact.cpp
    src/next_occt/kachakacha/kernel/OcctContactPatches.cpp
    src/next_occt/kachakacha/kernel/OcctDirectionalThicken.cpp
    src/next_occt/kachakacha/kernel/OcctOppositeSkinFit.cpp
    src/next_occt/kachakacha/kernel/OcctFoldedBandThicken.cpp
    src/next_occt/kachakacha/kernel/OcctRuledBand.cpp
    src/next_occt/kachakacha/kernel/OcctFoldedBandOffset.cpp
    src/next_occt/kachakacha/kernel/OcctPlanarSheetThicken.cpp
    src/next_occt/kachakacha/kernel/OcctRevolvedThicken.cpp
    src/next_occt/kachakacha/kernel/OcctMatchedLoft.cpp
    src/next_occt/kachakacha/kernel/OcctWireCage.cpp
    src/next_occt/kachakacha/kernel/OcctShapeCache.cpp
    src/next_occt/kachakacha/kernel/OcctShapeTransfer.cpp
    src/next_occt/kachakacha/kernel/OcctSolidExport.cpp
    src/next_occt/kachakacha/kernel/OcctIntersectionPartition.cpp
    src/next_occt/kachakacha/kernel/OcctBoundaryCurves.cpp
    src/next_occt/kachakacha/kernel/OcctBoolean.cpp
    src/next_occt/kachakacha/kernel/OcctRuledCut.cpp
    src/next_occt/kachakacha/kernel/OcctImage.cpp
    src/next_occt/kachakacha/kernel/OcctOutput.cpp
    src/next_occt/kachakacha/kernel/OcctStepRoundTrip.cpp
    src/next_occt/kachakacha/kernel/OcctContact.cpp
    src/next_occt/kachakacha/kernel/OcctRegionSplit.cpp
    src/next_occt/kachakacha/kernel/OcctLocalTrim.cpp
    src/next_occt/kachakacha/kernel/OcctTransform.cpp
    src/next_occt/kachakacha/kernel/OcctSolid.cpp
    src/next_occt/kachakacha/kernel/OcctEdgeFinish.cpp
    src/next_occt/kachakacha/kernel/OcctShellSplit.cpp
)
target_include_directories(kachakacha_v2_occt PUBLIC src/next_occt)
target_link_libraries(kachakacha_v2_occt PUBLIC kachakacha_v2_core)
target_compile_features(kachakacha_v2_occt PUBLIC cxx_std_20)
if(MSVC)
    target_compile_options(kachakacha_v2_occt PRIVATE /W4 /permissive- /utf-8 /MP)
else()
    target_compile_options(kachakacha_v2_occt PRIVATE -Wall -Wextra -Wpedantic)
endif()
if(KACHACAD_ENABLE_OCCT AND TARGET kachakacha_occt)
    target_compile_definitions(kachakacha_v2_occt PUBLIC KACHACAD_V2_WITH_OCCT)
    # OCCT のヘッダは、この層とその試験だけが見る。core からは見えない(AT-ARC-001)。
    target_include_directories(kachakacha_v2_occt PUBLIC ${KACHACAD_OCCT_INCLUDE_DIR})
    target_link_libraries(kachakacha_v2_occt
        PRIVATE
            TKOffset
            TKBO
            TKMesh
            TKDESTEP
            TKDESTL
    )
    add_executable(kachakacha_inspect_brep tools/inspect_brep.cpp)
    add_executable(kachakacha_volume_probe tools/probe_volume.cpp)
    add_executable(kachakacha_assembly_probe tools/probe_assembly.cpp)
    target_link_libraries(kachakacha_assembly_probe PRIVATE kachakacha_v2_occt TKBO TKTopAlgo TKBRep TKMath TKernel)
    target_compile_features(kachakacha_assembly_probe PRIVATE cxx_std_20)
    target_link_libraries(kachakacha_volume_probe PRIVATE kachakacha_v2_occt TKTopAlgo TKBRep TKMath TKernel)
    target_compile_features(kachakacha_volume_probe PRIVATE cxx_std_20)
    add_executable(kachakacha_probe_practical_geometry tools/probe_practical_geometry.cpp)
    target_link_libraries(kachakacha_probe_practical_geometry PRIVATE kachakacha_v2_occt TKOffset TKBO TKTopAlgo TKBRep TKMath TKernel)
    target_compile_features(kachakacha_probe_practical_geometry PRIVATE cxx_std_20)
    target_link_libraries(kachakacha_inspect_brep PRIVATE kachakacha_v2_occt TKDESTEP TKBO TKTopAlgo TKBRep TKMath TKernel)
    target_compile_features(kachakacha_inspect_brep PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kachakacha_inspect_brep PRIVATE /utf-8 /EHsc)
        target_compile_options(kachakacha_probe_practical_geometry PRIVATE /utf-8 /EHsc)
        target_compile_options(kachakacha_volume_probe PRIVATE /utf-8 /EHsc)
        target_compile_options(kachakacha_assembly_probe PRIVATE /utf-8 /EHsc)
    endif()
    # 辺の丸め・面取り(BRepFilletAPI、P-12)。TKOffset から間接に入ることが多いが、名指しで結ぶ。
    if(TARGET TKFillet)
        target_link_libraries(kachakacha_v2_occt PRIVATE TKFillet)
    endif()
endif()

if(KACHACAD_BUILD_TESTS)
    # V2の試験。1件失敗しても残りが走る土台(src/next/kachakacha/base/TestHarness.h)を使う。
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME verification_infrastructure_tests
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/tests.py")
    function(kachakacha_add_v2_test name source)
        add_executable(kachakacha_v2_${name} ${source})
        target_link_libraries(kachakacha_v2_${name} PRIVATE kachakacha_v2_core)
        target_compile_definitions(kachakacha_v2_${name}
            PRIVATE KACHACAD_V2_REPO_ROOT="${CMAKE_SOURCE_DIR}")
        kachakacha_apply_test_options(kachakacha_v2_${name})
        add_test(NAME v2_${name} COMMAND ${Python3_EXECUTABLE}
            "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
            --name v2_${name} -- $<TARGET_FILE:kachakacha_v2_${name}>)
    endfunction()

    add_executable(kachakacha_v2_write_sample tools/write_sample/main.cpp)
    target_link_libraries(kachakacha_v2_write_sample PRIVATE kachakacha_v2_core)
    kachakacha_apply_test_options(kachakacha_v2_write_sample)

    kachakacha_add_v2_test(harness_tests tests_v2/harness_tests.cpp)
    kachakacha_add_v2_test(architecture_tests tests_v2/architecture_tests.cpp)
    kachakacha_add_v2_test(scaffold_tests tests_v2/scaffold_tests.cpp)
    kachakacha_add_v2_test(foundation_tests tests_v2/foundation_tests.cpp)
    kachakacha_add_v2_test(curve_tests tests_v2/curve_tests.cpp)
    kachakacha_add_v2_test(expression_tests tests_v2/expression_tests.cpp)
    kachakacha_add_v2_test(wire_chain_tests tests_v2/wire_chain_tests.cpp)
    kachakacha_add_v2_test(arc_builder_tests tests_v2/arc_builder_tests.cpp)
    kachakacha_add_v2_test(wire_connect_tests tests_v2/wire_connect_tests.cpp)
    kachakacha_add_v2_test(wire_edit_tests tests_v2/wire_edit_tests.cpp)
    kachakacha_add_v2_test(loop_faces_tests tests_v2/loop_faces_tests.cpp)
    kachakacha_add_v2_test(wire_facts_tests tests_v2/wire_facts_tests.cpp)
    kachakacha_add_v2_test(document_ids_tests tests_v2/document_ids_tests.cpp)
    kachakacha_add_v2_test(corner_curves_tests tests_v2/corner_curves_tests.cpp)
    kachakacha_add_v2_test(curve_sampling_tests tests_v2/curve_sampling_tests.cpp)
    kachakacha_add_v2_test(profile_region_tests tests_v2/profile_region_tests.cpp)
    kachakacha_add_v2_test(guide_surface_tests tests_v2/guide_surface_tests.cpp)
    kachakacha_add_v2_test(image_placement_tests tests_v2/image_placement_tests.cpp)
    kachakacha_add_v2_test(work_plane_tests tests_v2/work_plane_tests.cpp)
    kachakacha_add_v2_test(extrude_tests tests_v2/extrude_tests.cpp)
    kachakacha_add_v2_test(wire_cage_tests tests_v2/wire_cage_tests.cpp)
    kachakacha_add_v2_test(snap_tests tests_v2/snap_tests.cpp)
    target_sources(kachakacha_v2_snap_tests PRIVATE tests_v2/snap_extension_tests.cpp)
    kachakacha_add_v2_test(snap_hysteresis_tests tests_v2/snap_hysteresis_tests.cpp)
    kachakacha_add_v2_test(grid_tests tests_v2/grid_tests.cpp)
    kachakacha_add_v2_test(loft_input_tests tests_v2/loft_input_tests.cpp)
    kachakacha_add_v2_test(gordon_grid_tests tests_v2/gordon_grid_tests.cpp)
    kachakacha_add_v2_test(curve_fit_tests tests_v2/curve_fit_tests.cpp)
    kachakacha_add_v2_test(surface_edit_input_state_tests tests_v2/surface_edit_input_state_tests.cpp)
    kachakacha_add_v2_test(surface_analysis_tests tests_v2/surface_analysis_tests.cpp)
    kachakacha_add_v2_test(surface_role_assist_tests tests_v2/surface_role_assist_tests.cpp)
    kachakacha_add_v2_test(fabrication_tests tests_v2/fabrication_tests.cpp)
    kachakacha_add_v2_test(opening_clip_tests tests_v2/opening_clip_tests.cpp)
    kachakacha_add_v2_test(assembly_tests tests_v2/assembly_tests.cpp)
    kachakacha_add_v2_test(closed_loop_tests tests_v2/closed_loop_tests.cpp)
    kachakacha_add_v2_test(freeze_state_tests tests_v2/freeze_state_tests.cpp)
    kachakacha_add_v2_test(pattern_tests tests_v2/pattern_tests.cpp)
    kachakacha_add_v2_test(panel_strategy_tests tests_v2/panel_strategy_tests.cpp)
    kachakacha_add_v2_test(planar_panel_tests tests_v2/planar_panel_tests.cpp)
    kachakacha_add_v2_test(export_tests tests_v2/export_tests.cpp)
    kachakacha_add_v2_test(tool_tests tests_v2/tool_tests.cpp)
    kachakacha_add_v2_test(pdf_tests tests_v2/pdf_tests.cpp)
    kachakacha_add_v2_test(session_tests tests_v2/session_tests.cpp)
    kachakacha_add_v2_test(coverage_tests tests_v2/coverage_tests.cpp)
    kachakacha_add_v2_test(diagnostic_catalog_tests tests_v2/diagnostic_catalog_tests.cpp)
    kachakacha_add_v2_test(command_catalog_tests tests_v2/command_catalog_tests.cpp)
    kachakacha_add_v2_test(operation_guide_tests tests_v2/operation_guide_tests.cpp)
    kachakacha_add_v2_test(ui_mode_tests tests_v2/ui_mode_tests.cpp)
    kachakacha_add_v2_test(view_orientation_tests tests_v2/view_orientation_tests.cpp)
    kachakacha_add_v2_test(facing_plan_tests tests_v2/facing_plan_tests.cpp)
    kachakacha_add_v2_test(bend_radius_tests tests_v2/bend_radius_tests.cpp)
    kachakacha_add_v2_test(band_bend_radius_tests tests_v2/band_bend_radius_tests.cpp)
    kachakacha_add_v2_test(band_partition_tests tests_v2/band_partition_tests.cpp)
    kachakacha_add_v2_test(group_tree_tests tests_v2/group_tree_tests.cpp)
    kachakacha_add_v2_test(railway_nose_ho_tests tests_v2/railway_nose_ho_tests.cpp)
    kachakacha_add_v2_test(shelf_layout_tests tests_v2/shelf_layout_tests.cpp)
    kachakacha_add_v2_test(status_line_tests tests_v2/status_line_tests.cpp)
    kachakacha_add_v2_test(drawing_method_cards_tests tests_v2/drawing_method_cards_tests.cpp)
    kachakacha_add_v2_test(tool_keys_tests tests_v2/tool_keys_tests.cpp)
    kachakacha_add_v2_test(extrude_input_state_tests tests_v2/extrude_input_state_tests.cpp)
    kachakacha_add_v2_test(extrude_preview_tests tests_v2/extrude_preview_tests.cpp)
    kachakacha_add_v2_test(surface_input_state_tests tests_v2/surface_input_state_tests.cpp)
    kachakacha_add_v2_test(surface_preview_tests tests_v2/surface_preview_tests.cpp)
    kachakacha_add_v2_test(approx_input_tests tests_v2/approx_input_tests.cpp)
    kachakacha_add_v2_test(boolean_input_tests tests_v2/boolean_input_tests.cpp)
    kachakacha_add_v2_test(thicken_input_state_tests tests_v2/thicken_input_state_tests.cpp)
    kachakacha_add_v2_test(ribbon_tests tests_v2/ribbon_tests.cpp)
    kachakacha_add_v2_test(explorer_model_tests tests_v2/explorer_model_tests.cpp)
    kachakacha_add_v2_test(surface_deviation_limit_tests tests_v2/surface_deviation_limit_tests.cpp)
    kachakacha_add_v2_test(tool_role_labels_tests tests_v2/tool_role_labels_tests.cpp)
    kachakacha_add_v2_test(tool_footer_tests tests_v2/tool_footer_tests.cpp)
    kachakacha_add_v2_test(panel_frame_tests tests_v2/panel_frame_tests.cpp)
    kachakacha_add_v2_test(solid_input_tests tests_v2/solid_input_tests.cpp)
    kachakacha_add_v2_test(solid_input_state_tests tests_v2/solid_input_state_tests.cpp)
    kachakacha_add_v2_test(edge_finish_input_state_tests tests_v2/edge_finish_input_state_tests.cpp)
    kachakacha_add_v2_test(shell_split_input_state_tests tests_v2/shell_split_input_state_tests.cpp)
    kachakacha_add_v2_test(curve_trim_tests tests_v2/curve_trim_tests.cpp)
    kachakacha_add_v2_test(hover_edit_plan_tests tests_v2/hover_edit_plan_tests.cpp)
    kachakacha_add_v2_test(name_filter_tests tests_v2/name_filter_tests.cpp)
    kachakacha_add_v2_test(plane_focus_tests tests_v2/plane_focus_tests.cpp)
    kachakacha_add_v2_test(shape_mesh_tests tests_v2/shape_mesh_tests.cpp)
    kachakacha_add_v2_test(pattern_view_tests tests_v2/pattern_view_tests.cpp)
    kachakacha_add_v2_test(array_plan_tests tests_v2/array_plan_tests.cpp)
    kachakacha_add_v2_test(tool_targeting_tests tests_v2/tool_targeting_tests.cpp)
    kachakacha_add_v2_test(guide_surface_table_tests tests_v2/guide_surface_table_tests.cpp)
    kachakacha_add_v2_test(cursor_input_tests tests_v2/cursor_input_tests.cpp)
    kachakacha_add_v2_test(evaluation_queue_tests tests_v2/evaluation_queue_tests.cpp)
    kachakacha_add_v2_test(feature_reevaluation_tests tests_v2/feature_reevaluation_tests.cpp)
    kachakacha_add_v2_test(active_group_tests tests_v2/active_group_tests.cpp)
    kachakacha_add_v2_test(broken_reference_tests tests_v2/broken_reference_tests.cpp)
    kachakacha_add_v2_test(process_step_tests tests_v2/process_step_tests.cpp)
    kachakacha_add_v2_test(export_content_tests tests_v2/export_content_tests.cpp)
    kachakacha_add_v2_test(command_availability_tests tests_v2/command_availability_tests.cpp)
    kachakacha_add_v2_test(curved_panel_tests tests_v2/curved_panel_tests.cpp)
    kachakacha_add_v2_test(command_parameter_tests tests_v2/command_parameter_tests.cpp)
    kachakacha_add_v2_test(input_scheme_tests tests_v2/input_scheme_tests.cpp)
kachakacha_add_v2_test(transform_input_tests tests_v2/transform_input_tests.cpp)
kachakacha_add_v2_test(grab_to_move_tests tests_v2/grab_to_move_tests.cpp)
kachakacha_add_v2_test(pointer_gesture_tests tests_v2/pointer_gesture_tests.cpp)
kachakacha_add_v2_test(drawing_shelf_rows_tests tests_v2/drawing_shelf_rows_tests.cpp)
kachakacha_add_v2_test(diagnostic_report_tests tests_v2/diagnostic_report_tests.cpp)
kachakacha_add_v2_test(extrude_plan_tests tests_v2/extrude_plan_tests.cpp)
kachakacha_add_v2_test(extrude_drag_tests tests_v2/extrude_drag_tests.cpp)
kachakacha_add_v2_test(control_point_edit_tests tests_v2/control_point_edit_tests.cpp)
kachakacha_add_v2_test(entity_naming_tests tests_v2/entity_naming_tests.cpp)
kachakacha_add_v2_test(core_ui_wiring_tests tests_v2/core_ui_wiring_tests.cpp)
kachakacha_add_v2_test(shape_rebuild_tests tests_v2/shape_rebuild_tests.cpp)
kachakacha_add_v2_test(extrude_options_tests tests_v2/extrude_options_tests.cpp)
kachakacha_add_v2_test(work_plane_options_tests tests_v2/work_plane_options_tests.cpp)
kachakacha_add_v2_test(band_approximation_tests tests_v2/band_approximation_tests.cpp)
kachakacha_add_v2_test(surface_projection_tests tests_v2/surface_projection_tests.cpp)
kachakacha_add_v2_test(fabrication_openings_tests tests_v2/fabrication_openings_tests.cpp)
kachakacha_add_v2_test(fabrication_evaluate_tests tests_v2/fabrication_evaluate_tests.cpp)
kachakacha_add_v2_test(guide_table_build_tests tests_v2/guide_table_build_tests.cpp)
kachakacha_add_v2_test(origin_planes_tests tests_v2/origin_planes_tests.cpp)
kachakacha_add_v2_test(direct_wire_entry_tests tests_v2/direct_wire_entry_tests.cpp)
kachakacha_add_v2_test(intersection_points_tests tests_v2/intersection_points_tests.cpp)
kachakacha_add_v2_test(entity_edit_tests tests_v2/entity_edit_tests.cpp)
kachakacha_add_v2_test(revolve_surface_tests tests_v2/revolve_surface_tests.cpp)
kachakacha_add_v2_test(fabrication_options_tests tests_v2/fabrication_options_tests.cpp)
kachakacha_add_v2_test(surface_jig_tests tests_v2/surface_jig_tests.cpp)
kachakacha_add_v2_test(wrap_projection_tests tests_v2/wrap_projection_tests.cpp)
kachakacha_add_v2_test(polyline_corners_tests tests_v2/polyline_corners_tests.cpp)
kachakacha_add_v2_test(kcd_import_tests tests_v2/kcd_import_tests.cpp)
kachakacha_add_v2_test(sub_document_tests tests_v2/sub_document_tests.cpp)
    kachakacha_add_v2_test(display_settings_tests tests_v2/display_settings_tests.cpp)
    kachakacha_add_v2_test(curve_projection_tests tests_v2/curve_projection_tests.cpp)
    kachakacha_add_v2_test(dimension_tests tests_v2/dimension_tests.cpp)
    kachakacha_add_v2_test(spur_gear_tests tests_v2/spur_gear_tests.cpp)
    kachakacha_add_v2_test(measure_panel_tests tests_v2/measure_panel_tests.cpp)
    kachakacha_add_v2_test(manual_tests tests_v2/manual_tests.cpp)
    kachakacha_add_v2_test(sample_document_tests tests_v2/sample_document_tests.cpp)
    kachakacha_add_v2_test(railway_nose_sample_tests tests_v2/railway_nose_sample_tests.cpp)
    kachakacha_add_v2_test(scene_builder_tests tests_v2/scene_builder_tests.cpp)
    kachakacha_add_v2_test(selection_tests tests_v2/selection_tests.cpp)
    kachakacha_add_v2_test(semantic_state_tests tests_v2/semantic_state_tests.cpp)
    kachakacha_add_v2_test(export_panel_tests tests_v2/export_panel_tests.cpp)
    kachakacha_add_v2_test(export_service_tests tests_v2/export_service_tests.cpp)
    kachakacha_add_v2_test(acceptance_er_tests tests_v2/acceptance_er_tests.cpp)
    kachakacha_add_v2_test(theme_layout_tests tests_v2/theme_layout_tests.cpp)
    kachakacha_add_v2_test(plane_follow_tests tests_v2/plane_follow_tests.cpp)
    kachakacha_add_v2_test(point_source_tests tests_v2/point_source_tests.cpp)
    kachakacha_add_v2_test(robustness_tests tests_v2/robustness_tests.cpp)
    kachakacha_add_v2_test(scale_tests tests_v2/scale_tests.cpp)
    kachakacha_add_v2_test(measurement_tests tests_v2/measurement_tests.cpp)
    kachakacha_add_v2_test(document_tests tests_v2/document_tests.cpp)
    kachakacha_add_v2_test(compound_abort_tests tests_v2/compound_abort_tests.cpp)
    kachakacha_add_v2_test(json_tests tests_v2/json_tests.cpp)
    kachakacha_add_v2_test(zip_tests tests_v2/zip_tests.cpp)
    kachakacha_add_v2_test(document_file_tests tests_v2/document_file_tests.cpp)
    kachakacha_add_v2_test(feature_definition_tests tests_v2/feature_definition_tests.cpp)
    kachakacha_add_v2_test(atomic_file_tests tests_v2/atomic_file_tests.cpp)

    target_link_libraries(kachakacha_v2_scaffold_tests PRIVATE kachakacha_v2_occt)

    # 画面のコードの型検査。Qt の当て木だけで -fsyntax-only を通す。
    # 雲(Qt が入らない)でも、core の関数名の取り違えをここで捕まえる。
    # 本物の組み立てと画面の試験は、Qt のある側で行う。
    if(UNIX)
        add_test(
            NAME v2_qt_stub_typecheck
            COMMAND ${CMAKE_SOURCE_DIR}/tools/qtstub/typecheck.sh
                ${CMAKE_SOURCE_DIR} ${CMAKE_CXX_COMPILER}
        )
        set_tests_properties(v2_qt_stub_typecheck PROPERTIES TIMEOUT 300)
    endif()

    # カーネル層に触る試験。OCCT が無い構成でも「無いと断る」ことを確かめるため常に作る。
    # OCCT 有りのときは、実行時に OCCT のDLLが見えるように PATH を足して走らせる。
    function(kachakacha_add_v2_kernel_test name source)
        add_executable(kachakacha_v2_${name} ${source})
        target_link_libraries(kachakacha_v2_${name}
            PRIVATE
                kachakacha_v2_core
                kachakacha_v2_occt
        )
        target_compile_definitions(kachakacha_v2_${name}
            PRIVATE KACHACAD_V2_REPO_ROOT="${CMAKE_SOURCE_DIR}")
        kachakacha_apply_test_options(kachakacha_v2_${name})
        if(KACHACAD_ENABLE_OCCT AND TARGET kachakacha_occt)
            add_test(
                NAME v2_${name}
                COMMAND ${CMAKE_COMMAND} -E env
                    "PATH=${KACHACAD_OCCT_RUNTIME_PATH}$<SEMICOLON>$ENV{PATH}"
                    ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
                    --name v2_${name} --
                    $<TARGET_FILE:kachakacha_v2_${name}>
            )
        else()
            add_test(NAME v2_${name} COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
                --name v2_${name} -- $<TARGET_FILE:kachakacha_v2_${name}>)
        endif()
        set_tests_properties(v2_${name} PROPERTIES TIMEOUT 900)
    endfunction()

    kachakacha_add_v2_kernel_test(kernel_surface_tests tests_v2/kernel_surface_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_folded_offset_tests tests_v2/kernel_folded_offset_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_folded_offset_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
    kachakacha_add_v2_kernel_test(gpt_surface_tests tests_v2/gpt_surface_tests.cpp)
    kachakacha_add_v2_kernel_test(gpt_fabrication_tests tests_v2/gpt_fabrication_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_loft_tests tests_v2/kernel_loft_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_dome_tests tests_v2/kernel_dome_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_surface_edit_tests tests_v2/kernel_surface_edit_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_surface_edit_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
    kachakacha_add_v2_kernel_test(kernel_wire_projection_tests tests_v2/kernel_wire_projection_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_surface_analysis_tests tests_v2/kernel_surface_analysis_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_extrude_tests tests_v2/kernel_extrude_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_extrude_topology_tests tests_v2/kernel_extrude_topology_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_contact_stop_matrix_tests tests_v2/kernel_contact_stop_matrix_tests.cpp)
    target_sources(kachakacha_v2_kernel_contact_stop_matrix_tests PRIVATE tests_v2/kernel_partial_curved_contact_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_plane_closure_tests tests_v2/kernel_plane_closure_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_plane_closure_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
    kachakacha_add_v2_kernel_test(curved_emboss_tests tests_v2/curved_emboss_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_boolean_tests tests_v2/kernel_boolean_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_boolean_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
    kachakacha_add_v2_kernel_test(kernel_region_split_tests tests_v2/kernel_region_split_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_place_tests tests_v2/kernel_place_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_solid_tests tests_v2/kernel_solid_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_thicken_quality_tests tests_v2/kernel_thicken_quality_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_swept_material_tests tests_v2/kernel_swept_material_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_thicken_quality_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
    kachakacha_add_v2_kernel_test(kernel_warped_thicken_tests tests_v2/kernel_warped_thicken_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_ruled_band_tests tests_v2/kernel_ruled_band_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_loft_envelope_tests tests_v2/kernel_loft_envelope_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_edge_finish_tests tests_v2/kernel_edge_finish_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_shell_split_tests tests_v2/kernel_shell_split_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_shell_split_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
    kachakacha_add_v2_kernel_test(kernel_wire_cage_tests tests_v2/kernel_wire_cage_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_curve_round_trip_tests tests_v2/kernel_curve_round_trip_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_er_export_tests tests_v2/kernel_er_export_tests.cpp)
    kachakacha_add_v2_kernel_test(kernel_export_tests tests_v2/kernel_export_tests.cpp)
    target_compile_definitions(kachakacha_v2_kernel_export_tests PRIVATE
        KACHACAD_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests_v2/fixtures")
endif()

if(KACHACAD_BUILD_QT_APP AND TARGET Qt6::Widgets)
    add_executable(kachakacha_cad_next WIN32
        src/apps/cad_next/main.cpp
        src/apps/cad_next/V2DesktopStartup.cpp
        src/apps/cad_next/V2DesktopStartup.h
        src/apps/cad_next/V2SelfTest.cpp
        src/apps/cad_next/V2SelfTestReporting.cpp
        src/apps/cad_next/V2SelfTestReporting.h
        src/apps/cad_next/V2ThickenPreviewState.h
        src/apps/cad_next/V2ContactThicknessCache.h
        src/apps/cad_next/V2SelfTestBasics.cpp
        src/apps/cad_next/V2SelfTestMenu.cpp
        src/apps/cad_next/V2SelfTestInput.cpp
        src/apps/cad_next/V2SelfTestModeling.cpp
        src/apps/cad_next/V2SelfTestGuide.cpp
        src/apps/cad_next/V2SelfTestHumanPath.cpp
        src/apps/cad_next/V2SelfTestHumanPathApprox.cpp
        src/apps/cad_next/V2SelfTestPrimitiveUi.cpp
        src/apps/cad_next/V2SelfTestGenerationLatency.cpp
        src/apps/cad_next/V2SelfTestHistoryRebuild.cpp
        src/apps/cad_next/V2SelfTestHumanPathBoolean.cpp
          src/apps/cad_next/V2SelfTestFaceApproximation.cpp
        src/apps/cad_next/V2SelfTestHumanPathCorner.cpp
        src/apps/cad_next/V2SelfTestRibbon.cpp
        src/apps/cad_next/V2SelfTestExplorer.cpp
        src/apps/cad_next/V2SelfTestStatusLine.cpp
        src/apps/cad_next/V2SelfTestDrawingMethods.cpp
        src/apps/cad_next/V2SelfTestPartPanel.cpp
        src/apps/cad_next/V2SelfTestArray.cpp
        src/apps/cad_next/V2SelfTestPanelFrame.cpp
        src/apps/cad_next/V2SelfTestPartPlace.cpp
        src/apps/cad_next/V2SelfTestSolid.cpp
        src/apps/cad_next/V2SelfTestEdgeFinish.cpp
        src/apps/cad_next/V2SelfTestShellSplit.cpp
        src/apps/cad_next/V2SelfTestHoverEdit.cpp
        src/apps/cad_next/V2SelfTestTrimPreservation.cpp
        src/apps/cad_next/V2SelfTestLoopFaces.cpp
        src/apps/cad_next/V2SelfTestLoopFacesHrubber.cpp
        src/apps/cad_next/V2SelfTestPanelSupport.cpp
        src/apps/cad_next/V2SelfTestApproxOutline.cpp
        src/apps/cad_next/V2SelfTestPractical.cpp
        src/apps/cad_next/V2SelfTestPracticalFreeze.cpp
        src/apps/cad_next/V2SelfTestDome.cpp
        src/apps/cad_next/V2SelfTestGeneration.cpp
        src/apps/cad_next/V2SelfTestGptFabrication.cpp
    src/apps/cad_next/V2SelfTestGptSurface.cpp
        src/apps/cad_next/V2SelfTestGenerate.cpp
        src/apps/cad_next/V2SelfTestUnfold.cpp
        src/apps/cad_next/V2SelfTestThicken.cpp
        src/apps/cad_next/V2SelfTestDocumentOpen.cpp
        src/apps/cad_next/V2SelfTestAutosave.cpp
        src/apps/cad_next/V2SelfTestSurfaceEdit.cpp
        src/apps/cad_next/V2SelfTestGenericShapes.cpp
        src/apps/cad_next/V2SelfTestUiReplay.cpp
        src/apps/cad_next/V2SelfTestSurfaceAnalysis.cpp
        src/apps/cad_next/V2SelfTestWorkPlanePreview.cpp
        src/apps/cad_next/V2SelfTestRegressions.cpp
        src/apps/cad_next/V2SelfTestFabrication.cpp
        src/apps/cad_next/V2SelfTestPartEdit.cpp
        src/apps/cad_next/V2SelfTestPlanes.cpp
        src/apps/cad_next/V2SelfTestPointPicking.cpp
        src/apps/cad_next/V2SelfTestFaceDrawing.cpp
        src/apps/cad_next/V2SelfTestFaceDrawingFixture.cpp
        src/apps/cad_next/V2SelfTestSelectionRoutes.cpp
        src/apps/cad_next/V2SelfTestScreen.cpp
        src/apps/cad_next/V2SelfTestSemantics.cpp
        src/apps/cad_next/V2SelfTestPointer.cpp
        src/apps/cad_next/V2DiagnosticsCommand.cpp
        src/apps/cad_next/V2ExtrudePlanCommand.cpp
        src/apps/cad_next/V2BendRadiusCommands.cpp
        src/apps/cad_next/V2PanelEditCommands.cpp
        src/apps/cad_next/V2EntityTree.cpp
        src/apps/cad_next/V2TreeViewState.cpp
        src/apps/cad_next/V2SelfTestTreeViewState.cpp
        src/apps/cad_next/V2TreeIcons.cpp
        src/apps/cad_next/V2TreeIcons.h
        src/apps/cad_next/V2GroupCommands.cpp
        src/apps/cad_next/V2FacePushPull.cpp
        src/apps/cad_next/V2SelfTestExtrudePromise.cpp
        src/apps/cad_next/V2SelfTestFaceExtrude.cpp
        src/apps/cad_next/V2SelfTestExtrudeGraph.cpp
        src/apps/cad_next/V2SelfTestApproxFlow.cpp
        src/apps/cad_next/V2SelfTestFacing.cpp
        src/apps/cad_next/V2SelfTestGroup.cpp
        src/apps/cad_next/V2SelfTestHoModel.cpp
        src/apps/cad_next/V2ExtrudeHandle.cpp
        src/apps/cad_next/V2ExtrudeInteractive.cpp
        src/apps/cad_next/V2SurfaceExtrude.cpp
        src/apps/cad_next/V2SweptMaterialNote.cpp
        src/apps/cad_next/V2SelfTestSweptMaterial.cpp
        src/apps/cad_next/V2SurfaceExtrudeSource.cpp
        src/apps/cad_next/V2ExtrudeReferences.cpp
        src/apps/cad_next/V2ContactStopInput.cpp
        src/apps/cad_next/V2ContactStopExtrude.cpp
        src/apps/cad_next/V2ArrayCommands.cpp
        src/apps/cad_next/V2ArrayDock.cpp
        src/apps/cad_next/V2ArrayDock.h
        src/apps/cad_next/V2PartDock.cpp
        src/apps/cad_next/V2PendingCommand.cpp
        src/apps/cad_next/V2SurfaceCommands.cpp
        src/apps/cad_next/V2SurfaceDock.cpp
        src/apps/cad_next/V2SurfaceSlots.cpp
        src/apps/cad_next/V2ApproxCommands.cpp
        src/apps/cad_next/V2ApproxPreview.cpp
        src/apps/cad_next/V2FabricationMaterial.cpp
        src/apps/cad_next/V2BooleanCommands.cpp
        src/apps/cad_next/V2SelfTestImage.cpp
        src/apps/cad_next/V2FlowLayout.cpp
        src/apps/cad_next/V2ToolIllustrations.cpp
        src/apps/cad_next/V2ToolIcons.cpp
        src/apps/cad_next/V2ErgonomicStyle.cpp
        src/apps/cad_next/V2ToolChooser.cpp
        src/apps/cad_next/V2QuickDisplayControls.cpp
        src/apps/cad_next/V2ViewFocus.cpp
        src/apps/cad_next/V2SelfTestToolContracts.cpp
        src/apps/cad_next/V2SelfTestToolContinuity.cpp
        src/apps/cad_next/V2CurvePointsTool.cpp
        src/apps/cad_next/V2SelfTestUsability.cpp
        src/apps/cad_next/V2SelfTestWireOcclusion.cpp
        src/apps/cad_next/V2ExtrudeGapFeedback.cpp
        src/apps/cad_next/V2WirePaintLayer.cpp
        src/apps/cad_next/V2WorkPlaneCrossingCache.cpp
        src/apps/cad_next/V2SelfTestExtrudeGaps.cpp
        src/apps/cad_next/V2ImageTool.cpp
        src/apps/cad_next/V2InstructionWorkspace.cpp
        src/apps/cad_next/V2InstructionControls.cpp
        src/apps/cad_next/V2InstructionSceneBrowser.cpp
        src/apps/cad_next/V2InstructionSettings.cpp
        src/apps/cad_next/V2InstructionSheetSettings.cpp
        src/apps/cad_next/V2InstructionSheet.cpp
        src/apps/cad_next/V2InstructionSheetActions.cpp
        src/apps/cad_next/V2InstructionSheetEditing.cpp
        src/apps/cad_next/V2InstructionSheetFile.cpp
        src/apps/cad_next/V2SelfTestInstructionArrows.cpp
        src/apps/cad_next/V2SelfTestInstructionSheets.cpp
        src/apps/cad_next/V2InstructionMode.cpp
        src/apps/cad_next/V2InstructionCapture.cpp
        src/apps/cad_next/V2InstructionFile.cpp
        src/apps/cad_next/V2InstructionScene.cpp
        src/apps/cad_next/V2InstructionRender.cpp
        src/apps/cad_next/V2InstructionLegacy.cpp
        src/apps/cad_next/V2SelfTestInstructionWorkspace.cpp
        src/apps/cad_next/V2SelfTestInstructionBrowser.cpp
        src/apps/cad_next/V2SelfTestInstructionUsability.cpp
        src/apps/cad_next/V2SelfTestInstructionPerformance.cpp
        src/apps/cad_next/V2SelfTestAlternateRoutes.cpp
        src/apps/cad_next/V2SelfTestInstructions.cpp
        src/apps/cad_next/V2ImageToolUi.cpp
        src/apps/cad_next/V2ImageToolPick.cpp
        src/apps/cad_next/V2ImageViews.cpp
        src/apps/cad_next/V2FaceActions.cpp
        src/apps/cad_next/V2FaceDrawingSupport.cpp
        src/apps/cad_next/V2DrawingPlaneProjection.cpp
        src/apps/cad_next/V2FaceOutlineTool.cpp
        src/apps/cad_next/V2RevolveAxisInput.cpp
        src/apps/cad_next/V2RevolveOutput.cpp
        src/apps/cad_next/V2FaceExtraction.cpp
        src/apps/cad_next/V2ContactCommands.cpp
        src/apps/cad_next/V2MixedTrim.cpp
        src/apps/cad_next/V2ContactOptions.cpp
        src/apps/cad_next/V2SelfTestOutput.cpp
        src/apps/cad_next/V2SelfTestOutputMerge.cpp
        src/apps/cad_next/V2OutputElements.cpp
        src/apps/cad_next/V2OutputTool.cpp
        src/apps/cad_next/V2OutputCache.cpp
        src/apps/cad_next/V2OutputGeneration.cpp
        src/apps/cad_next/V2OutputSave.cpp
        src/apps/cad_next/V2OutputMergeTarget.cpp
        src/apps/cad_next/V2OutputPlacementUi.cpp
        src/apps/cad_next/V2OutputPreview.cpp
        src/apps/cad_next/V2OverlapBrowser.cpp
        src/apps/cad_next/V2ThickenCommands.cpp
        src/apps/cad_next/V2ContactThicknessCache.cpp
        src/apps/cad_next/V2ThickenReferences.cpp
        src/apps/cad_next/V2SolidOutputPreview.cpp
        src/apps/cad_next/V2GeometryJob.cpp
        src/apps/cad_next/V2Calculation.cpp
        src/apps/cad_next/V2PreparedDocument.cpp
        src/apps/cad_next/V2RenderSelection.cpp
        src/apps/cad_next/V2DrawingSelection.cpp
        src/apps/cad_next/V2ToolSelection.cpp
        src/apps/cad_next/V2NavigatorHighlight.cpp
        src/apps/cad_next/V2DocumentCache.cpp
        src/apps/cad_next/V2EvaluationCache.cpp
        src/apps/cad_next/V2DocumentOpen.cpp
        src/apps/cad_next/V2DocumentWorker.cpp
        src/apps/cad_next/V2PreparedMeshes.cpp
        src/apps/cad_next/V2GuideBuildJobs.cpp
        src/apps/cad_next/V2ExtrudeBuildJobs.cpp
        src/apps/cad_next/V2OffsetTool.cpp
        src/apps/cad_next/V2CornerPreview.cpp
        src/apps/cad_next/V2WorkPlanePreview.cpp
        src/apps/cad_next/V2Ribbon.cpp
        src/apps/cad_next/V2ToolbarRow.cpp
        src/apps/cad_next/V2ScreenLayout.cpp
        src/apps/cad_next/V2PointTransform.cpp
        src/apps/cad_next/V2ExplorerBuild.cpp
    src/apps/cad_next/V2ExplorerUpdates.cpp
    src/apps/cad_next/V2GeneratedCurves.cpp
    src/apps/cad_next/V2GeneratedBoundaryRuns.cpp
    src/apps/cad_next/V2GeneratedWirePicking.cpp
    src/apps/cad_next/V2SelfTestExplorerUpdates.cpp
    src/apps/cad_next/V2SelfTestWindowHoleOwner.cpp
        src/apps/cad_next/V2ExplorerMenu.cpp
        src/apps/cad_next/V2Menus.cpp
        src/apps/cad_next/V2StatusLine.cpp
        src/apps/cad_next/V2ViewportHud.cpp
        src/apps/cad_next/V2ViewportCursor.cpp
        src/apps/cad_next/V2RibbonCommands.cpp
        src/apps/cad_next/V2BooleanDock.cpp
        src/apps/cad_next/V2ThickenDock.cpp
        src/apps/cad_next/V2SurfaceEditDock.cpp
        src/apps/cad_next/V2SurfaceEditTool.cpp
        src/apps/cad_next/V2SolidDock.cpp
        src/apps/cad_next/V2SolidTool.cpp
        src/apps/cad_next/V2EdgeFinishDock.cpp
        src/apps/cad_next/V2EdgeFinishTool.cpp
        src/apps/cad_next/V2CurvedEmbossTool.cpp
        src/apps/cad_next/V2CurvedEmbossUi.cpp
        src/apps/cad_next/V2ProjectionTool.cpp
        src/apps/cad_next/V2ProjectionUi.cpp
        src/apps/cad_next/V2ProjectionMarks.cpp
        src/apps/cad_next/V2ProjectionRegions.cpp
        src/apps/cad_next/V2ProjectionTargets.cpp
        src/apps/cad_next/V2FaceRoleColors.cpp
        src/apps/cad_next/V2SelfTestProjection.cpp
        src/apps/cad_next/V2SelfTestPanoramaProjection.cpp
        src/apps/cad_next/V2SelfTestOwnerProjection.cpp
        src/apps/cad_next/V2SelfTestCurvedEmboss.cpp
        src/apps/cad_next/V2ShellSplitDock.cpp
        src/apps/cad_next/V2ShellSplitTool.cpp
        src/apps/cad_next/V2HoverEditTool.cpp
        src/apps/cad_next/V2LoopFacesDock.cpp
        src/apps/cad_next/V2ToolPreviewFaces.cpp
        src/apps/cad_next/V2MaterialPreview.cpp
        src/apps/cad_next/V2GpuRenderer.cpp
        src/apps/cad_next/V2GpuImages.cpp
          src/apps/cad_next/V2NativeCanvas.cpp
        src/apps/cad_next/V2SurfaceRendering.cpp
        src/apps/cad_next/V2WireOcclusion.cpp
        src/apps/cad_next/V2WireDepth.cpp
        src/apps/cad_next/V2GptFabricationTool.cpp
    src/apps/cad_next/V2GptFabricationIntegration.cpp
    src/apps/cad_next/V2GptSurfaceTool.cpp
        src/apps/cad_next/V2GptSurfaceAssist.cpp
        src/apps/cad_next/V2LoopFacesTool.cpp
        src/apps/cad_next/V2LoopFacesNetwork.cpp
        src/apps/cad_next/V2LoopFacesSupport.cpp
        src/apps/cad_next/V2LoopFacesTranslatedSupport.cpp
        src/apps/cad_next/V2LoopFacesSolidBoundary.cpp
        src/apps/cad_next/V2LoopFacesPreview.cpp
        src/apps/cad_next/V2UiShotStatesTools.cpp
        src/apps/cad_next/V2SurfaceAnalysisDock.cpp
        src/apps/cad_next/V2SurfaceDockRoles.cpp
        src/apps/cad_next/V2SurfaceRoles.cpp
        src/apps/cad_next/V2SurfaceAnalysisTool.cpp
        src/apps/cad_next/V2ToolKeys.cpp
        src/apps/cad_next/V2ToolRoleLabels.cpp
        src/apps/cad_next/V2UiShotStates.cpp
        src/apps/cad_next/V2UiShotStatesMore.cpp
        src/apps/cad_next/V2UiShotStatesResponsive.cpp
        src/apps/cad_next/V2SelfTestResponsive.cpp
        src/apps/cad_next/V2SelfTestViewportPerformance.cpp
        src/apps/cad_next/V2SelfTestCopyDrawing.cpp
        src/apps/cad_next/V2TransformPreview.cpp
        src/apps/cad_next/V2SelfTestGpuImages.cpp
        src/apps/cad_next/V2SelfTestNavigation.cpp
        src/apps/cad_next/V2SelfTestDrawingAccuracy.cpp
        src/apps/cad_next/V2SelfTestBoundaryFill.cpp
        src/apps/cad_next/V2PatternDock.cpp
        src/apps/cad_next/V2ShapeViews.cpp
        src/apps/cad_next/V2Shelves.cpp
        src/apps/cad_next/V2OperationPanelHost.cpp
        src/apps/cad_next/V2OperationPanelHost.h
        src/apps/cad_next/V2PanelFrame.cpp
        src/apps/cad_next/V2PartPlaceCommands.cpp
        src/apps/cad_next/V2PanelFrame.h
        src/apps/cad_next/V2MainWindowTypes.h
        src/apps/cad_next/V2SelfTestDimension.cpp
        src/apps/cad_next/V2SelfTestDrawing.cpp
        src/apps/cad_next/V2SelfTestMeasureLayout.cpp
        src/apps/cad_next/V2SelfTestEdit.cpp
        src/apps/cad_next/V2SelfTestDrawingSelection.cpp
        src/apps/cad_next/V2ExportCommands.cpp
        src/apps/cad_next/V2GenerationCommands.cpp
        src/apps/cad_next/V2FabricationGenerationUi.cpp
        src/apps/cad_next/V2FreezeCommands.cpp
      src/apps/cad_next/V2FreezePlanar.cpp
      src/apps/cad_next/V2PlanarCurves.cpp
        src/apps/cad_next/V2GuideCommands.cpp
        src/apps/cad_next/V2GuideTableCommands.cpp
        src/apps/cad_next/V2TreeCommands.cpp
        src/apps/cad_next/V2ViewCommands.cpp
        src/apps/cad_next/V2SelectionUpdates.cpp
        src/apps/cad_next/V2OperationGuide.cpp
        src/apps/cad_next/V2DeleteCommands.cpp
        src/apps/cad_next/V2DeletionConfirmation.cpp
        src/apps/cad_next/V2TrimSourcePolicy.cpp
        src/apps/cad_next/V2SectionView.cpp
        src/apps/cad_next/V2ExportDock.cpp
        src/apps/cad_next/V2ExtrudeDialog.cpp
        src/apps/cad_next/V2ExtrudeDock.cpp
        src/apps/cad_next/V2WorkPlaneDock.cpp
        src/apps/cad_next/V2WorkPlaneRoleInputs.cpp
        src/apps/cad_next/V2SelectionRoleInputs.cpp
        src/apps/cad_next/V2EndCapInput.cpp
        src/apps/cad_next/V2WorkPlaneDock.h
        src/apps/cad_next/V2DrawingDock.cpp
        src/apps/cad_next/V2DrawingDock.h
        src/apps/cad_next/V2GridDock.cpp
        src/apps/cad_next/V2GridDock.h
        src/apps/cad_next/V2DisplayDock.cpp
        src/apps/cad_next/V2DisplayDock.h
        src/apps/cad_next/V2ChoiceDialog.cpp
        src/apps/cad_next/V2ParameterDock.cpp
        src/apps/cad_next/V2ParameterDock.h
        src/apps/cad_next/V2DimensionTool.cpp
        src/apps/cad_next/V2SelectionEditUi.cpp
        src/apps/cad_next/V2SketchText.cpp
        src/apps/cad_next/V2SpurGear.cpp
        src/apps/cad_next/V2InstructionNavigator.cpp
        src/apps/cad_next/V2StockPanel.cpp
        src/apps/cad_next/V2DimensionUi.cpp
        src/apps/cad_next/V2DimensionDraw.cpp
        src/apps/cad_next/V2MeasureOverlay.cpp
        src/apps/cad_next/V2MeasureOverlayLayout.cpp
        src/apps/cad_next/V2SelectionMeasurement.cpp
        src/apps/cad_next/V2MeasureDock.cpp
        src/apps/cad_next/V2MeasureDock.h
        src/apps/cad_next/V2EditDock.cpp
        src/apps/cad_next/V2EditDock.h
        src/apps/cad_next/V2CornerDock.cpp
        src/apps/cad_next/V2CornerDock.h
        src/apps/cad_next/V2FabricationDock.cpp
        src/apps/cad_next/V2FabricationAdvancedUi.cpp
        src/apps/cad_next/V2FabricationSources.cpp
        src/apps/cad_next/V2FabricationDock.h
        src/apps/cad_next/V2EditCommands.cpp
        src/apps/cad_next/V2HistoryShapePlan.cpp
        src/apps/cad_next/V2ExportDock.h
        src/apps/cad_next/V2ToolEvidence.cpp
        src/apps/cad_next/V2ToolLifecycle.cpp
        src/apps/cad_next/V2CommandState.cpp
        src/apps/cad_next/V2MainWindow.cpp
        src/apps/cad_next/V2Autosave.cpp
        src/apps/cad_next/V2Autosave.h
        src/apps/cad_next/V2ModeBar.cpp
        src/apps/cad_next/V2ManualStates.cpp
        src/apps/cad_next/V2FabricationCommands.cpp
        src/apps/cad_next/V2PartCommands.cpp
        src/apps/cad_next/V2RebuildCommands.cpp
        src/apps/cad_next/V2PlaneCommands.cpp
        src/apps/cad_next/V2WireCommands.cpp
        src/apps/cad_next/V2WireJoin.cpp
        src/apps/cad_next/V2MainWindow.h
        src/apps/cad_next/V2Viewport.cpp
        src/apps/cad_next/V2ViewportSelection.cpp
        src/apps/cad_next/V2PointPicking.cpp
        src/apps/cad_next/V2PointTarget.cpp
        src/apps/cad_next/V2SourceOutlineSelection.cpp
        src/apps/cad_next/V2ViewportInput.cpp
        src/apps/cad_next/V2ProfileRegionPicking.cpp
        src/apps/cad_next/V2ViewportDraw.cpp
        src/apps/cad_next/V2ViewportAnalysis.cpp
        src/apps/cad_next/V2ViewportPanel.cpp
        src/apps/cad_next/V2Viewport.h
        src/apps/cad_next/Win95Style.cpp
        src/apps/cad_next/Win95Style.h
    )
    target_link_libraries(kachakacha_cad_next
        PRIVATE
            kachakacha_v2_core
            kachakacha_v2_occt
            Qt6::Widgets
    )
    find_package(Qt6 QUIET COMPONENTS OpenGL)
    if(TARGET Qt6::OpenGL)
        target_link_libraries(kachakacha_cad_next PRIVATE Qt6::OpenGL)
        target_compile_definitions(kachakacha_cad_next PRIVATE KACHACAD_GPU_VIEW=1)
        if(WIN32)
            add_custom_command(TARGET kachakacha_cad_next POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    $<TARGET_FILE:Qt6::OpenGL> $<TARGET_FILE_DIR:kachakacha_cad_next>
                COMMAND_EXPAND_LISTS)
        endif()
    endif()
    find_package(Qt6 QUIET COMPONENTS OpenGLWidgets)
    if(WIN32 AND TARGET Qt6::OpenGLWidgets AND TARGET Qt6::OpenGL)
        target_link_libraries(kachakacha_cad_next PRIVATE Qt6::OpenGLWidgets)
        target_compile_definitions(kachakacha_cad_next PRIVATE KACHACAD_NATIVE_VIEWPORT=1)
        add_custom_command(TARGET kachakacha_cad_next POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:Qt6::OpenGLWidgets> $<TARGET_FILE_DIR:kachakacha_cad_next>
            COMMAND_EXPAND_LISTS)
    endif()
    if(WIN32)
        target_link_libraries(kachakacha_cad_next PRIVATE bcrypt shell32)
        # Keep the developer executable's image formats consistent with windeployqt packages.
        foreach(KACHACAD_IMAGE_PLUGIN QJpegPlugin QGifPlugin QICNSPlugin QICOPlugin QTgaPlugin QTiffPlugin QWbmpPlugin QWebpPlugin)
            if(TARGET Qt6::${KACHACAD_IMAGE_PLUGIN})
                add_custom_command(TARGET kachakacha_cad_next POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:kachakacha_cad_next>/imageformats
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:Qt6::${KACHACAD_IMAGE_PLUGIN}>
                        $<TARGET_FILE_DIR:kachakacha_cad_next>/imageformats
                    VERBATIM)
            endif()
        endforeach()
    endif()
    # 診断情報に載せる版と枝。分からなければ空のままにする(嘘は書かない)。
    # 組み立てたときの値なので、あとから枝を替えても更新されない。
    # 「これは組み立て時の値である」と分かるよう、診断の側でそう書いてある。
    set(KACHACAD_GIT_COMMIT "")
    set(KACHACAD_GIT_BRANCH "")
    find_package(Git QUIET)
    if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            OUTPUT_VARIABLE KACHACAD_GIT_COMMIT
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --abbrev-ref HEAD
            WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
            OUTPUT_VARIABLE KACHACAD_GIT_BRANCH
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    endif()
    target_compile_definitions(kachakacha_cad_next PRIVATE
        KACHACAD_APP_VERSION="${PROJECT_VERSION}")
    set_property(SOURCE src/apps/cad_next/V2DiagnosticsCommand.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        KACHACAD_GIT_COMMIT="${KACHACAD_GIT_COMMIT}"
        KACHACAD_GIT_BRANCH="${KACHACAD_GIT_BRANCH}")
    target_compile_features(kachakacha_cad_next PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(kachakacha_cad_next PRIVATE /W4 /permissive- /utf-8 /MP)
        # Normal desktop launch has no console; diagnostic mode reuses parent output.
        set_target_properties(kachakacha_cad_next PROPERTIES WIN32_EXECUTABLE TRUE)
    else()
        target_compile_options(kachakacha_cad_next PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(KACHACAD_BUILD_TESTS)
        add_test(
            NAME v2_cad_next_smoke
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
                --name v2_cad_next_smoke --ui-suite direct -- $<TARGET_FILE:kachakacha_cad_next> --self-test --self-test-all
        )
        if(WIN32)
            add_test(NAME v2_desktop_startup
                COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
                    --name v2_desktop_startup --
                    ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/desktop_startup.py"
                    --exe $<TARGET_FILE:kachakacha_cad_next>
                    --output "${CMAKE_BINARY_DIR}/desktop-startup")
            set_tests_properties(v2_desktop_startup PROPERTIES
                RESOURCE_LOCK cad_gui_package TIMEOUT 90)
            foreach(startup_case ordinary unicode-space missing broken future)
                add_test(NAME v2_desktop_document_${startup_case}
                    COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
                        --name v2_desktop_document_${startup_case} --
                        ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/desktop_startup.py"
                        --exe $<TARGET_FILE:kachakacha_cad_next>
                        --output "${CMAKE_BINARY_DIR}/desktop-document-${startup_case}"
                        --case ${startup_case})
                set_tests_properties(v2_desktop_document_${startup_case} PROPERTIES
                    RESOURCE_LOCK cad_gui_package TIMEOUT 90)
            endforeach()
        endif()
        # 全件は同じ1プロセス・同じ順序。各ケースの進捗停止はwrapperが180秒で失敗にする。
        # 1091件の配布試験が旧総上限1800秒へ到達したため、総上限と個々の停止判定を分ける。
        set_tests_properties(v2_cad_next_smoke PROPERTIES
            ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
            RESOURCE_LOCK cad_gui_package
            TIMEOUT 3600
        )

        # 配る形そのものを試す(WP-12)。
        # 組み立てが通ることと、配ったものが動くことは別である。
        # 実際、Qt の実行時ファイルが1つ足りないだけで、
        # 開発機では動くのに配った先では起動しない、ということが起きる。
        # 道具がそろっていない機械では 77 を返して「飛ばした」と言う。
        if(WIN32)
            add_test(
                NAME v2_package_zip
                COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/verification/isolated_test.py"
                    --name v2_package_zip --ui-suite package -- powershell -NoProfile -ExecutionPolicy Bypass
                    -File "${CMAKE_CURRENT_SOURCE_DIR}/scripts/package-v2.ps1"
                    -BuildDir "$<SHELL_PATH:${CMAKE_BINARY_DIR}>"
                    -Config "$<CONFIG>"
                    -SkipBuild
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            )
            set_tests_properties(v2_package_zip PROPERTIES
                SKIP_RETURN_CODE 77
                RESOURCE_LOCK cad_gui_package
                RUN_SERIAL TRUE
                TIMEOUT 3600
            )
        endif()
    endif()
endif()

# Independent native/core processes have isolated TEMP/cache. Legacy GUI output stays serialized.
if(KACHACAD_BUILD_TESTS)
    get_property(kachakacha_registered_tests DIRECTORY PROPERTY TESTS)
    foreach(test_name IN LISTS kachakacha_registered_tests)
        if(test_name MATCHES "^v2_kernel_")
            set_tests_properties(${test_name} PROPERTIES LABELS "v2;kernel")
        elseif(test_name STREQUAL "v2_cad_next_smoke")
            set_tests_properties(${test_name} PROPERTIES LABELS "v2;ui")
        elseif(test_name STREQUAL "v2_package_zip")
            set_tests_properties(${test_name} PROPERTIES LABELS "v2;package")
        elseif(test_name MATCHES "^v2_")
            set_tests_properties(${test_name} PROPERTIES LABELS "v2;core")
        elseif(NOT test_name STREQUAL "verification_infrastructure_tests")
            set_tests_properties(${test_name} PROPERTIES RESOURCE_LOCK cad_gui_package LABELS "legacy")
        endif()
    endforeach()
endif()
