# ==================================================================================
# Lemon Manual
#
# Compiles manual/llngmanual.tex into a PDF in the build tree and exposes the
# result as a Qt resource (:/manual/llngmanual.pdf) that the "Help > Guides >
# Manual" action exports, so the embedded manual always matches the sources.
# ==================================================================================

option(BUILD_MANUAL "Build and embed the PDF user manual (requires XeLaTeX)" ON)
LEMONLOG(BUILD_MANUAL)

set(LEMON_MANUAL_QRC "")

if(BUILD_MANUAL)
    find_program(XELATEX_EXECUTABLE NAMES xelatex)

    if(XELATEX_EXECUTABLE)
        set(LEMON_MANUAL_SOURCE_DIR ${CMAKE_SOURCE_DIR}/manual)
        set(LEMON_MANUAL_OUTPUT_DIR ${CMAKE_BINARY_DIR}/manual)
        set(LEMON_MANUAL_PDF ${LEMON_MANUAL_OUTPUT_DIR}/llngmanual.pdf)

        file(GLOB LEMON_MANUAL_IMAGES CONFIGURE_DEPENDS ${LEMON_MANUAL_SOURCE_DIR}/pics/*)

        add_custom_command(
            OUTPUT ${LEMON_MANUAL_PDF}
            COMMAND ${CMAKE_COMMAND}
                -DXELATEX=${XELATEX_EXECUTABLE}
                -DSOURCE_DIR=${LEMON_MANUAL_SOURCE_DIR}
                -DOUTPUT_DIR=${LEMON_MANUAL_OUTPUT_DIR}
                -P ${CMAKE_CURRENT_LIST_DIR}/BuildManual.cmake
            DEPENDS ${CMAKE_CURRENT_LIST_DIR}/BuildManual.cmake
                    ${LEMON_MANUAL_SOURCE_DIR}/llngmanual.tex ${LEMON_MANUAL_IMAGES}
            COMMENT "Building the PDF user manual"
            VERBATIM)

        add_custom_target(manual DEPENDS ${LEMON_MANUAL_PDF})

        # Paths inside a .qrc are relative to the .qrc file, so the generated copy
        # lives in the build root next to manual/llngmanual.pdf.
        configure_file(${LEMON_MANUAL_SOURCE_DIR}/manual.qrc ${CMAKE_BINARY_DIR}/manual.qrc COPYONLY)
        set(LEMON_MANUAL_QRC ${CMAKE_BINARY_DIR}/manual.qrc)

        message("LemonLime user manual: ${LEMON_MANUAL_PDF}")
    else()
        message(WARNING
            "XeLaTeX not found, so the offline user manual will not be embedded. "
            "Install a TeX distribution that provides xelatex, or configure with -DBUILD_MANUAL=OFF.")
    endif()
endif()
