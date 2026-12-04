# ==================================================================================
# Build Manual
#
# Runs XeLaTeX on manual/llngmanual.tex twice so the table of contents and the
# cross references settle. Invoked from cmake/LemonManual.cmake with -D variables:
#   XELATEX     -- path to the xelatex executable
#   SOURCE_DIR  -- directory containing llngmanual.tex and pics/
#   OUTPUT_DIR  -- directory receiving the generated PDF and LaTeX aux files
# ==================================================================================

if(NOT XELATEX OR NOT SOURCE_DIR OR NOT OUTPUT_DIR)
    message(FATAL_ERROR "BuildManual.cmake requires XELATEX, SOURCE_DIR and OUTPUT_DIR")
endif()

# A trailing separator keeps the default search path, so TeX still finds its packages.
if(WIN32)
    set(TEXINPUTS_SEPARATOR ";")
else()
    set(TEXINPUTS_SEPARATOR ":")
endif()

file(MAKE_DIRECTORY "${OUTPUT_DIR}")
set(ENV{TEXINPUTS} "${SOURCE_DIR}${TEXINPUTS_SEPARATOR}")

foreach(pass RANGE 1 2)
    execute_process(
        COMMAND "${XELATEX}" -shell-escape -interaction=nonstopmode -halt-on-error
                "${SOURCE_DIR}/llngmanual.tex"
        WORKING_DIRECTORY "${OUTPUT_DIR}"
        RESULT_VARIABLE result)

    if(NOT result EQUAL 0)
        message(FATAL_ERROR
            "XeLaTeX failed while building the user manual (pass ${pass}, exit code ${result}). "
            "See ${OUTPUT_DIR}/llngmanual.log. Configure with -DBUILD_MANUAL=OFF to build without it.")
    endif()
endforeach()
